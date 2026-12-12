#pragma once

#include "types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace abyss {

/// Presents an authoritative peer pose on a slightly delayed render timeline.
class PoseBuffer {
public:
    /// Starts a new appearance at its first authoritative pose.
    void reset(const RemotePlayer& player, std::uint64_t received_at) {
        samples_[0] = {player.pose, received_at};
        count_ = 1;
        appearance_ = player.appearance;
        sequence_ = player.sequence;
        correction_ = {};
        corrected_at_ = received_at;
        rendered_at_ = 0;
        fallback_until_ = 0;
    }

    /// Accepts one fresh pose from the active appearance, including sequence wrap.
    bool push(const RemotePlayer& player, std::uint64_t received_at) {
        if (count_ == 0) {
            reset(player, received_at);
            return true;
        }
        const auto difference = static_cast<std::uint16_t>(player.sequence - sequence_);
        if (player.appearance != appearance_ || difference == 0 || difference >= 0x8000u) {
            return false;
        }

        const auto& newest = samples_[count_ - 1];
        const float dx = player.pose.x - newest.pose.x;
        const float dy = player.pose.y - newest.pose.y;
        const float dz = player.pose.z - newest.pose.z;
        /// Large authority jumps should not pull the visual across the map.
        if (dx * dx + dy * dy + dz * dz > TeleportDistance * TeleportDistance) {
            reset(player, received_at);
            return true;
        }

        /// A fresh packet only changes the display instantly if we had been predicting.
        const auto view_time = render_time(received_at);
        const bool predicted = view_time > newest.received_at;
        const Pose before = predicted ? present_at(view_time, received_at) : Pose{};
        const auto time = std::max(received_at, newest.received_at + 1);
        if (count_ == samples_.size()) {
            std::move(samples_.begin() + 1, samples_.end(), samples_.begin());
            --count_;
        }
        samples_[count_++] = {player.pose, time};
        sequence_ = player.sequence;
        if (predicted) {
            const auto after = evaluate(view_time);
            correction_ = {before.x - after.x, before.y - after.y, before.z - after.z,
                           std::remainder(before.yaw - after.yaw, 360.0f)};
            corrected_at_ = received_at;
        }
        return true;
    }

    /// Samples once per render frame without adding a continuous low-pass delay.
    Pose sample(std::uint64_t now) {
        if (count_) {
            const auto& newest = samples_[count_ - 1];
            const auto& velocity = newest.pose.velocity;
            /// Idle peers do not send snapshots regularly. Check moving gaps against 35 ms
            /// even during fallback so repeated gaps do not constantly switch the delay.
            if ((velocity.x != 0 || velocity.y != 0 || velocity.z != 0) &&
                elapsed_since(now, newest.received_at) > NormalDelay) {
                fallback_until_ = now + FallbackHold;
            }
        }
        rendered_at_ = render_time(now);
        return present_at(rendered_at_, now);
    }

private:
    /// Evaluates the display at a specified time without advancing the render cursor.
    Pose present_at(std::uint64_t time, std::uint64_t now) const {
        auto pose = evaluate(time);
        if (now >= corrected_at_ && now - corrected_at_ < CorrectionDuration) {
            const auto elapsed = now - corrected_at_;
            const float remaining = 1.0f - static_cast<float>(elapsed) /
                                               static_cast<float>(CorrectionDuration);
            pose.x += correction_.x * remaining;
            pose.y += correction_.y * remaining;
            pose.z += correction_.z * remaining;
            pose.yaw += correction_.yaw * remaining;
        }
        return pose;
    }

    /// Use the longer buffer during gaps, then recover 1 ms per 10 ms of calm time.
    static constexpr std::uint64_t NormalDelay = 35;
    static constexpr std::uint64_t FallbackDelay = 65;
    static constexpr std::uint64_t FallbackHold = 1000;
    static constexpr std::uint64_t RecoveryStep = 10;
    /// Bound prediction to limit overshoot on stops and turns.
    static constexpr std::uint64_t PredictionLimit = 50;
    static constexpr std::uint64_t CorrectionDuration = 65;
    static constexpr std::uint64_t LongestBlend = 110;
    static constexpr float TeleportDistance = 450.0f;

    /// An accepted network snapshot and its time on this machine.
    struct Snapshot {
        Pose pose{};
        std::uint64_t received_at{};
    };

    /// Saturating subtraction also handles a future recovery deadline.
    static std::uint64_t elapsed_since(std::uint64_t now, std::uint64_t then) {
        return now > then ? now - then : 0;
    }

    /// Growing the buffer may briefly hold the cursor, never move it backward.
    std::uint64_t render_time(std::uint64_t now) const {
        const auto recovered = std::min(FallbackDelay - NormalDelay,
                                        elapsed_since(now, fallback_until_) / RecoveryStep);
        const auto delay = fallback_until_ ? FallbackDelay - recovered : NormalDelay;
        return std::max(rendered_at_, elapsed_since(now, delay));
    }

    /// Blends the position and velocity while turning along the shorter arc.
    static Pose interpolate(const Pose& a, const Pose& b, float mix) {
        const auto blend = [mix](float from, float to) { return from + (to - from) * mix; };
        return {blend(a.x, b.x), blend(a.y, b.y), blend(a.z, b.z),
                a.yaw + std::remainder(b.yaw - a.yaw, 360.0f) * mix,
                {blend(a.velocity.x, b.velocity.x), blend(a.velocity.y, b.velocity.y),
                 blend(a.velocity.z, b.velocity.z)},
                {blend(a.stride.speed, b.stride.speed), blend(a.stride.rate, b.stride.rate)}};
    }

    /// Finds the surrounding snapshots or predicts briefly past the newest one.
    Pose evaluate(std::uint64_t time) const {
        if (count_ == 0) {
            return {};
        }
        if (time < samples_[0].received_at) {
            auto held = samples_[0].pose;
            held.velocity = {};
            held.stride = {};
            return held;
        }
        for (std::size_t i = 1; i < count_; ++i) {
            const auto& next = samples_[i];
            if (time > next.received_at) {
                continue;
            }
            const auto& previous = samples_[i - 1];
            const auto duration = std::min(next.received_at - previous.received_at, LongestBlend);
            const auto start = next.received_at - duration;
            /// An idle pose can be seconds old. Start the blend near the new sample.
            if (time < start) {
                auto held = previous.pose;
                held.velocity = {};
                held.stride = {};
                return held;
            }
            const float mix = static_cast<float>(time - start) / static_cast<float>(duration);
            return interpolate(previous.pose, next.pose, mix);
        }

        const auto& newest = samples_[count_ - 1];
        auto pose = newest.pose;
        const auto ahead = time - newest.received_at;
        const float seconds = static_cast<float>(std::min(ahead, PredictionLimit)) * 0.001f;
        pose.x += pose.velocity.x * seconds;
        pose.y += pose.velocity.y * seconds;
        pose.z += pose.velocity.z * seconds;
        if (ahead >= PredictionLimit) {
            pose.velocity = {};
            pose.stride = {};
        }
        return pose;
    }

    /// Retain the 65 ms interpolation bracket at 60 Hz, including brief bursts.
    std::array<Snapshot, 8> samples_{};
    std::size_t count_{};
    std::uint32_t appearance_{};
    std::uint16_t sequence_{};
    std::uint64_t rendered_at_{}; // Most recent time actually presented.
    std::uint64_t fallback_until_{}; // End of the hold after the latest moving gap.

    /// Keeps the rendered pose continuous when a new sample corrects prediction.
    Pose correction_{};
    std::uint64_t corrected_at_{};
};

} // namespace abyss
