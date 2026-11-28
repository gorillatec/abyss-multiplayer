#pragma once

#include "types.hpp"

#include <algorithm>
#include <cmath>

namespace abyss {

// Advances a stock action from its received phase using local elapsed time.
inline float action_seconds(const ActionAnimation& action, std::uint64_t elapsed_ms) {
    return action.position + static_cast<float>(elapsed_ms) * 0.001f * action.play_rate;
}

// Bounds the authored segment to the receiver's stock asset.
inline float action_clip_end(const ActionAnimation& action, float length) {
    return action.clip_end > 0 ? std::min(action.clip_end, length) : length;
}

// Samples only the authored range, including when a montage loops part of a sequence.
inline float action_pose_time(const ActionAnimation& action, float length, std::uint64_t elapsed_ms) {
    const auto end = action_clip_end(action, length);
    const auto start = std::clamp(action.clip_start, 0.0f, end);
    const auto seconds = action_seconds(action, elapsed_ms);
    return action.looping && end > start ?
        start + std::fmod(std::max(0.0f, seconds - start), end - start) :
        std::clamp(seconds, start, end);
}

// Finishes nearby end frames while keeping early cancellations, paused actions, and loops responsive.
inline bool finish_action_tail(const ActionAnimation& action, float length, float presented,
                               std::uint64_t elapsed_ms) {
    constexpr float MaxTailSeconds = 0.5f; // A clear cannot leave an action on screen indefinitely.
    constexpr float ObservationSlack = 0.032f; // Allows one montage sampling interval at the blend boundary.
    const auto tail = std::clamp(action.blend_out + ObservationSlack, 0.0f, MaxTailSeconds);
    const auto end = action_clip_end(action, length);
    return !action.looping && action.play_rate > 0 && presented >= action.clip_start && presented < end &&
           action_seconds(action, elapsed_ms) + tail * action.play_rate >= end;
}

} // namespace abyss
