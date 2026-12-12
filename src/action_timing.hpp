#pragma once

#include "types.hpp"

#include <algorithm>
#include <cmath>

namespace abyss {

/// The fallback matches the regular cosmetic crossfade.
inline constexpr std::uint64_t DefaultActionBlendMs = 110;

/// Maps the stock two-axis wall input to an authored cardinal clip or the hanging idle.
inline std::array<float, 2> wall_climb_direction(float x, float y) {
    constexpr float DeadZone = 0.05f;
    if (!std::isfinite(x) || !std::isfinite(y) || std::max(std::abs(x), std::abs(y)) < DeadZone) {
        return {};
    }
    if (std::abs(x) > std::abs(y)) {
        return {std::copysign(1.0f, x), 0.0f};
    }
    return {0.0f, std::copysign(1.0f, y)};
}

/// Advances a stock action from its received phase using local elapsed time.
inline float action_seconds(const ActionAnimation& action, std::uint64_t elapsed_ms) {
    return action.position + static_cast<float>(elapsed_ms) * 0.001f * action.play_rate;
}

/// Bounds the authored segment to the receiver's stock asset.
inline float action_clip_end(const ActionAnimation& action, float length) {
    return action.clip_end > 0 ? std::min(action.clip_end, length) : length;
}

/// Samples only the authored range, including when a montage loops part of a sequence.
inline float action_pose_time(const ActionAnimation& action, float length, std::uint64_t elapsed_ms) {
    const auto end = action_clip_end(action, length);
    const auto start = std::clamp(action.clip_start, 0.0f, end);
    const auto seconds = action_seconds(action, elapsed_ms);
    return action.looping && end > start ?
        start + std::fmod(std::max(0.0f, seconds - start), end - start) :
        std::clamp(seconds, start, end);
}

/// A single enemy section can repeat the entire montage even with a segment LoopingCount of one.
template <class Name>
bool enemy_section_loops(Name section, Name next, float link_value) {
    return section != Name{} && section == next && link_value == 0.0f;
}

/// On a verified loop a large backwards jump is the short forward step across the seam.
inline bool enemy_segment_restarted(float previous, float current, float range, bool section_loop) {
    const float rewind = previous - current;
    return rewind > 0.04f && (!section_loop || rewind <= range * 0.5f);
}

/// Converts the stock fade duration to the same clock used to guard overlapping blends.
inline std::uint64_t action_blend_ms(float seconds) {
    constexpr float MaxBlendSeconds = 0.5f; // Bounds the time spent releasing a remote pose.
    if (!std::isfinite(seconds) || seconds <= 0.0f) {
        return DefaultActionBlendMs;
    }
    return static_cast<std::uint64_t>(std::max(1L, std::lround(std::min(seconds, MaxBlendSeconds) * 1000.0f)));
}

} // namespace abyss
