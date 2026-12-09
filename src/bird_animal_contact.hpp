#pragma once

#include "types.hpp"

namespace abyss {

/// One upright stock capsule, or a sphere if its height equals its radius.
struct BirdContactCapsule {
    float radius{};
    float half_height{};

    float axis() const { return half_height - radius; }
    bool operator==(const BirdContactCapsule& other) const {
        return radius == other.radius && half_height == other.half_height;
    }
};

/// Returns the point in time where two sampled upright capsules came closest, if their surfaces touched.
inline std::optional<float> bird_capsule_contact(const Pose& bird_start, const Pose& bird_end, BirdContactCapsule bird,
                                                const Pose& animal_start, const Pose& animal_end, BirdContactCapsule animal) {
    const float x = bird_start.x - animal_start.x, y = bird_start.y - animal_start.y, z = bird_start.z - animal_start.z;
    const float dx = bird_end.x - animal_end.x - x, dy = bird_end.y - animal_end.y - y, dz = bird_end.z - animal_end.z - z;
    const float axis = bird.axis() + animal.axis();
    const float radius = bird.radius + animal.radius;
    const auto cross = [&](float edge) { return dz == 0.0f ? 0.0f : std::clamp((edge - z) / dz, 0.0f, 1.0f); };
    std::array edges{0.0f, 1.0f, cross(-axis), cross(axis)};
    std::sort(edges.begin(), edges.end());

    float best = std::numeric_limits<float>::infinity();
    float contact{};
    for (std::size_t i = 1; i < edges.size(); ++i) {
        const auto lower = edges[i - 1], upper = edges[i];
        const auto middle_z = z + dz * (lower + upper) * 0.5f;
        // Between the two axis endpoints, vertical separation contributes no distance.
        const float height = middle_z > axis ? z - axis : middle_z < -axis ? z + axis : 0.0f;
        const float vz = std::abs(middle_z) > axis ? dz : 0.0f;
        const float speed = dx * dx + dy * dy + vz * vz;
        const float nearest = speed > 0.0f ? std::clamp(-(x * dx + y * dy + height * vz) / speed, lower, upper) : lower;
        const float gap_z = std::max(0.0f, std::abs(z + dz * nearest) - axis);
        const float gap_x = x + dx * nearest, gap_y = y + dy * nearest;
        const float distance = gap_x * gap_x + gap_y * gap_y + gap_z * gap_z;
        if (distance < best) { best = distance; contact = nearest; }
    }
    return best <= radius * radius ? std::optional<float>{contact} : std::nullopt;
}

/// Restrict a segment to consecutive physics samples, so teleport, travel and respawn never become contacts.
inline bool bird_contact_segment(const Pose& start, const Pose& end, std::uint64_t elapsed_ms) {
    return elapsed_ms > 0 && elapsed_ms <= 200 && loot_distance_squared(start, end) <= 500.0f * 500.0f;
}

} // namespace abyss
