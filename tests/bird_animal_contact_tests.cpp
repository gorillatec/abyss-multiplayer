#include "bird_animal_contact.hpp"

#include <cstdlib>
#include <iostream>

using namespace abyss;

namespace {

void require(bool passed, const char* reason) {
    if (passed) return;
    std::cerr << reason << '\n';
    std::exit(1);
}

/// Stationary and flying shape pairs exercise the exact combat boundaries.
void physical_contact() {
    constexpr BirdContactCapsule bird{200, 200};
    constexpr BirdContactCapsule animal{30, 80};
    const Pose creature{};
    const Pose side{230, 0, 0};
    const Pose above{0, 0, 280};
    require(bird_capsule_contact(side, side, bird, creature, creature, animal).has_value(),
            "a side tangent reaches both real capsule surfaces");
    require(bird_capsule_contact(above, above, bird, creature, creature, animal).has_value(),
            "a downward tangent reaches a tall animal's rounded end");
    require(!bird_capsule_contact({230.01f, 0, 0}, {230.01f, 0, 0}, bird, creature, creature, animal),
            "outside the body radius is a miss");
    require(!bird_capsule_contact({-350, 0, 281}, {350, 0, 281}, bird, creature, creature, animal),
            "flying directly over another animal above both surfaces is a miss");
    require(!bird_capsule_contact({230, 0, 280}, {230, 0, 280}, bird, creature, creature, animal),
            "a diagonal outside both rounded tips is a miss even if the axis-aligned bounds meet");
    const auto dive = bird_capsule_contact({-250, 0, 430}, {250, 0, -120}, bird, creature, creature, animal);
    require(dive && *dive > 0.0f && *dive < 1.0f, "a real diagonal pass can cross two moving-shape intervals");
}

/// Laterally moving animals must be compared at the same time as the bird.
void moving_capsules() {
    constexpr BirdContactCapsule bird{200, 200};
    constexpr BirdContactCapsule animal{30, 80};
    const auto crossing = bird_capsule_contact({-350, 0, 20}, {350, 0, 20}, bird,
                                                {0, -350, 0}, {0, 350, 0}, animal);
    require(crossing && std::abs(*crossing - 0.5f) < 0.001f,
            "opposing creature movement converges between samples and would be missed by endpoint tests");
    require(!bird_capsule_contact({-400, 0, 0}, {0, 0, 0}, bird, {0, 0, 0}, {0, 400, 0}, animal),
            "the bird flying through a position an animal just left is a miss");
    require(!bird_capsule_contact({-360, 0, 0}, {0, 0, 0}, bird, {0, 0, 0}, {360, 0, 0}, animal),
            "parallel motion preserves clearance throughout");
}

/// Clear discontinuities must never be interpreted as flight through another creature.
void excludes_teleports() {
    require(bird_contact_segment({0, 0, 20}, {60, 0, 55}, 34), "a normal fast step is sampled");
    require(!bird_contact_segment({0, 0, 20}, {60, 0, 55}, 0), "same-tick replacement supplies only an endpoint");
    require(!bird_contact_segment({0, 0, 20}, {501, 0, 20}, 34), "an unexpected location leap supplies only an endpoint");
    require(!bird_contact_segment({0, 0, 20}, {60, 0, 55}, 201), "a stale sample supplies only an endpoint");
}

} // namespace

int main() {
    physical_contact();
    moving_capsules();
    excludes_teleports();
}
