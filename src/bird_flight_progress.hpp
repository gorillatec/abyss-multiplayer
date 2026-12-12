#pragma once

#include "types.hpp"

namespace abyss {

/// A short, rising arc for FlyMoveTo. Turn with actual altitude gain so a stalled bird never spins.
struct BirdCarryCourse {
    float ceiling{}, peak{}, heading{}, side{}; ///< Centimetres, degrees and preferred turn direction.
    float last_x{}, last_y{}; ///< Previous position on the actual flight path.

    /// Begin at the bird's heading and limit the total climb from the pickup point.
    void start(const Pose& bird, bool right) {
        ceiling = bird.z + 1600.f;
        peak = bird.z;
        heading = bird.yaw;
        side = right ? 1.f : -1.f;
        last_x = bird.x;
        last_y = bird.y;
    }

    /// Look a metre along the actual curve. The next steering target can be behind a banking bird.
    Pose facing_point(const Pose& at, const Pose& goal) {
        const float dx = at.x - last_x, dy = at.y - last_y;
        last_x = at.x;
        last_y = at.y;
        const float travel = std::hypot(dx, dy);
        if (travel < .2f) return goal; // Turn toward the open lane when starting or stopped.
        return {at.x + 100.f * dx / travel, at.y + 100.f * dy / travel, at.z};
    }

    /// Try the curve first, then steer around obstructions or climb out of a tight clearing.
    template<class Clear>
    std::optional<Pose> next(const Pose& at, Clear clear) {
        constexpr float Radians = 0.01745329252f;
        const float turn = std::clamp((at.z - peak) * .2f, 0.f, 20.f);
        struct Leg { float offset, forward; }; // Degrees and centimetres of clear flight to request.
        constexpr Leg legs[]{{0, 500}, {40, 500}, {-40, 500}, {80, 500}, {-80, 500}, {15, 125}};
        for (const auto& [offset, forward] : legs) {
            const float yaw = std::remainder(heading + side * (turn + offset), 360.f);
            const Pose goal{at.x + forward * std::cos(yaw * Radians), at.y + forward * std::sin(yaw * Radians),
                            std::min(ceiling, at.z + 260.f), yaw};
            if (!clear(at, goal).value_or(false)) continue;
            if (offset < 0) side = -side;
            peak = std::max(peak, at.z);
            heading = yaw;
            return goal;
        }
        return std::nullopt;
    }
};

/// Close to normal swoop height before lining up the talons, including when the target is uphill.
inline bool bird_needs_pursuit(const Pose& bird, const Pose& target) {
    const float height = bird.z - target.z;
    return std::hypot(bird.x - target.x, bird.y - target.y) > 1200.0f || height > 1200.0f || height < 80.0f;
}

/// Fly one checked leg toward a point above the target so long chases can follow its movement.
inline Pose bird_pursuit_waypoint(const Pose& bird, const Pose& target) {
    const float dx = target.x - bird.x, dy = target.y - bird.y, dz = target.z + 450.0f - bird.z;
    const float fraction = 1200.0f / std::max(1200.0f, std::hypot(dx, dy, dz));
    return {bird.x + dx * fraction, bird.y + dy * fraction, bird.z + dz * fraction};
}

/// Blend from the actual pickup position as the animated talons move through their first quarter second.
inline Pose bird_closing_grip(const Pose& pickup, Pose grip, std::uint64_t elapsed_ms) {
    const auto t = static_cast<float>(std::min<std::uint64_t>(elapsed_ms, 250)) / 250.0f;
    const auto blend = [t](float start, float end) { return (1.0f - t) * start + t * end; };
    grip.x = blend(pickup.x, grip.x);
    grip.y = blend(pickup.y, grip.y);
    grip.z = std::max(pickup.z, blend(pickup.z, grip.z));
    return grip;
}

/// A guest can receive the grip before the stock hit reaction, bird and supporter are ready together.
inline bool bird_wait_for_contact(bool companion, bool was_attached, std::uint64_t elapsed_ms) {
    return !was_attached && elapsed_ms < (companion ? 750u : 450u);
}

/// A supporter may resume walking when a hit montage ends. Never override a scripted movement mode.
inline bool bird_relock_movement(bool companion, unsigned retries, std::uint8_t mode, std::uint64_t elapsed_ms) {
    return mode >= 1 && mode <= 3 && retries < (companion ? 2u : 1u) && elapsed_ms <= (companion ? 500u : 300u);
}

/// A carry uses verified net ascent from its actual pickup height, independent of packet jitter.
inline bool bird_reaches_curse_height(float pickup_z, float current_z, float gauge_max, float accumulation) {
    const float gain = current_z - pickup_z;
    return std::isfinite(gain) && std::isfinite(gauge_max) && gauge_max > 0.0f &&
           std::isfinite(accumulation) && accumulation > 0.0f && gain > 0.0f &&
           std::floor(gain / 100.0f) * accumulation >= gauge_max;
}

/// Limit the visible nose-up angle while preserving the underlying stock animation.
inline float bird_attack_lean(float body_degrees, float applied_degrees, float dt) {
    if (!std::isfinite(applied_degrees)) return 0.0f;
    if (!std::isfinite(body_degrees) || !std::isfinite(dt) || dt <= 0) return applied_degrees;
    const float wanted = std::clamp(applied_degrees + 25.0f - body_degrees, -75.0f, 0.0f);
    const float step = 360.0f * std::min(dt, 0.1f);
    return applied_degrees + std::clamp(wanted - applied_degrees, -step, step);
}

/// Lead only the flight path. The actual player capsule is always used for sight and contact.
inline Pose bird_intercept(const Pose& bird, Pose target) {
    const auto& v = target.velocity;
    const float speed = std::hypot(v.x, v.y);
    if (!std::isfinite(speed) || speed < 10.0f) return target;
    const float range = std::hypot(target.x - bird.x, target.y - bird.y);
    const float seconds = std::min(std::clamp(range / 2400.0f, 0.025f, 0.10f), 50.0f / speed);
    target.x += seconds * v.x;
    target.y += seconds * v.y;
    return target;
}

/// The strike must close inside the overlap margin of the stock 80 cm attack sphere.
inline constexpr float BirdStrikeArrival = 10.0f;

/// Animated centre and scaled radius of the stock TalonsAttackCapsule, which is spherical on this bird.
struct BirdTalonVolume {
    Pose center{};
    float radius{};

    /// Keep the attack sphere touching the target from above and the bird's movement capsule above its feet.
    Pose strike_origin(const Pose& bird, float root_half_height, const Pose& target, float target_half_height) const {
        const float top = target.z + target_half_height;
        const float ground_clearance = target.z - target_half_height + root_half_height + 2.0f;
        return {bird.x + target.x - center.x, bird.y + target.y - center.y,
                std::max(ground_clearance, bird.z + top + radius * 0.5f - center.z)};
    }

    /// Plan the route to the air above the player. Tucked feet can trail the body by
    /// two metres, so their current offset can put a clear run-in behind a tree.
    Pose entry_goal(const Pose& target, float root_half_height, float target_half_height) const {
        return {target.x, target.y, target.z + root_half_height + target_half_height + radius * 0.5f};
    }

    /// Face the prey on approach. Once the prey lies below the claws, preserve heading through contact.
    Pose facing_point(const Pose& bird, const Pose& target) const {
        const float claw_offset = std::hypot(center.x - bird.x, center.y - bird.y);
        return std::hypot(target.x - bird.x, target.y - bird.y) <= claw_offset + radius ? bird : target;
    }

    /// In the stock dive the feet trail the body. Start the forward swing before passing overhead.
    bool in_dive_window(const Pose& bird, const Pose& target, float root_half_height, float target_half_height) const {
        const float dx = target.x - bird.x, dy = target.y - bird.y;
        const float distance = std::hypot(dx, dy);
        const float height = bird.z - target.z;
        if (distance > root_half_height + radius || height < 0.0f ||
            height > root_half_height + target_half_height + 2.5f * radius) return false;
        constexpr float Radians = 0.01745329252f;
        return dx * std::cos(bird.yaw * Radians) + dy * std::sin(bird.yaw * Radians) >= 0.7f * distance;
    }

    /// The talons swing from behind the bird to in front. Check the next body movement
    /// instead of sending the bird through the player to reach the pre-swing claw offset.
    Pose closing_step(const Pose& bird, const Pose& goal) const {
        const float range = std::sqrt(loot_distance_squared(bird, goal));
        if (range <= 2.0f * radius) return goal;
        const float t = 2.0f * radius / range;
        return {bird.x + (goal.x - bird.x) * t, bird.y + (goal.y - bird.y) * t, bird.z + (goal.z - bird.z) * t};
    }

    /// At ground clearance, a pre-strike pose can hold the claws above a short companion until the attack plays.
    bool can_begin_strike(const Pose& bird, const Pose& goal, float gap_squared) const {
        return gap_squared < 220.0f * 220.0f || loot_distance_squared(bird, goal) <= radius * radius;
    }
};

/// Tests a direct run-in, the opposite entry and two flanks before asking the stock AI to dive.
template <class Check>
std::optional<Pose> bird_run_in(const Pose& bird, const Pose& strike, const Pose& preferred, Check clear,
                               unsigned first_lane = 0) {
    const float x = preferred.x - strike.x, y = preferred.y - strike.y;
    const std::array<Pose, 4> entries{preferred, Pose{strike.x - x, strike.y - y, preferred.z},
        Pose{strike.x - y, strike.y + x, preferred.z}, Pose{strike.x + y, strike.y - x, preferred.z}};
    const auto passable = [&](const Pose& from, const Pose& to) {
        return loot_distance_squared(from, to) < 0.01f || clear(from, to).value_or(false);
    };
    for (std::size_t lane = 0; lane < entries.size(); ++lane) {
        const auto& entry = entries[(first_lane + lane) % entries.size()];
        if (passable(bird, entry) && passable(entry, strike)) return entry;
        if (x == 0.0f && y == 0.0f) break;
    }
    // A bird above a clearing can descend directly even if none of the side run-ins fit.
    if (loot_distance_squared(bird, preferred) >= 0.01f && passable(bird, strike)) return bird;
    return {};
}

/// Measures actual movement along the commanded path. A moving waypoint alone cannot count as progress.
class BirdFlightProgress {
    Pose start_{};
    std::optional<std::uint64_t> moving_since_, turning_since_;

public:
    void reset() { moving_since_.reset(); turning_since_.reset(); }

    bool update(const Pose& at, const Pose& goal, bool turning, std::uint64_t now, float arrival = 40.0f) {
        const float distance = std::sqrt(loot_distance_squared(at, goal));
        if (!std::isfinite(distance)) return false;
        if (distance <= arrival) { reset(); return true; }
        if (turning) {
            moving_since_.reset();
            if (!turning_since_) turning_since_ = now;
            return now - *turning_since_ < 1200;
        }
        turning_since_.reset();
        // Compare both real positions to the same goal so a new bearing can count real motion.
        if (!moving_since_ || std::sqrt(loot_distance_squared(start_, goal)) - distance >= 12.0f) {
            moving_since_ = now;
            start_ = at;
        }
        return now - *moving_since_ < 600;
    }
};

} // namespace abyss
