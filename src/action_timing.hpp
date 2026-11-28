#pragma once

#include "types.hpp"

#include <algorithm>
#include <cmath>

namespace abyss {

// The fallback matches the regular cosmetic crossfade.
inline constexpr std::uint64_t DefaultActionBlendMs = 110;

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

// Converts the stock fade duration to the same clock used to guard overlapping blends.
inline std::uint64_t action_blend_ms(float seconds) {
    constexpr float MaxBlendSeconds = 0.5f; // Bounds the time spent releasing a remote pose.
    if (!std::isfinite(seconds) || seconds <= 0.0f) {
        return DefaultActionBlendMs;
    }
    return static_cast<std::uint64_t>(std::max(1L, std::lround(std::min(seconds, MaxBlendSeconds) * 1000.0f)));
}

} // namespace abyss
