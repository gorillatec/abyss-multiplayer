#include "bird_flight_progress.hpp"

#include <cstdio>
#include <cstdlib>

using namespace abyss;

namespace {

void require(bool condition, const char* description) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", description);
        std::exit(1);
    }
}

/// Fake only the native sweep result. The production path chooser decides which legs are flyable.
void selects_clear_approach() {
    const Pose bird{0, 0, 600}, strike{800, 0, 100}, preferred{500, 0, 350};
    const auto clear = [](const Pose&, const Pose&) { return std::optional<bool>{true}; };
    const auto first = bird_run_in(bird, strike, preferred, clear);
    require(first && first->x == preferred.x && first->z == preferred.z, "an unobstructed preferred approach is used");

    const auto alternate = bird_run_in(bird, strike, preferred, [&](const Pose& from, const Pose& to) {
        return std::optional<bool>{!(from.x == preferred.x && to.x == strike.x)};
    });
    require(alternate && alternate->x > strike.x && alternate->z == preferred.z,
            "a trunk on the final preferred leg selects a clear run from the far side");

    const auto flank = bird_run_in(bird, strike, preferred, [&](const Pose& from, const Pose& to) {
        return std::optional<bool>{!(to.x == strike.x && to.y == strike.y && from.y == 0)};
    });
    require(flank && flank->x == strike.x && flank->y != strike.y && flank->z == preferred.z,
            "a trunk blocking both straight run-ins can be approached from the side");

    unsigned probes{};
    const auto blocked = bird_run_in(bird, strike, preferred, [&](const Pose&, const Pose& to) {
        ++probes;
        return std::optional<bool>{!(to.x == strike.x && to.y == strike.y && to.z == strike.z)};
    });
    require(!blocked && probes <= 8, "a blocked final leg on every candidate cancels the pass within four two-leg checks");
    require(!bird_run_in(bird, strike, preferred, [](const Pose&, const Pose&) { return std::optional<bool>{}; }),
            "an unavailable world collision query cannot authorize a path");
    const auto direct = bird_run_in(preferred, strike, preferred, [&](const Pose& from, const Pose& to) -> std::optional<bool> {
        if (from.x == to.x && from.y == to.y && from.z == to.z) return {};
        return true;
    });
    require(direct && direct->x == preferred.x && direct->y == preferred.y,
            "a bird already at the approach entry needs a sweep only for the moving leg");
}

/// A blocked capsule and repeated lateral motion cannot hold the movement lease indefinitely.
void bounded_progress() {
    BirdFlightProgress progress;
    const Pose start{}, goal{900, 0, 0};
    require(progress.update(start, goal, false, 100), "watchdog starts with the first movement sample");
    require(progress.update(start, goal, false, 400), "a short stall is tolerated");
    require(!progress.update(start, goal, false, 701), "a bird stalled at a trunk abandons its pass");

    progress.reset();
    require(progress.update(start, goal, false, 800), "start an approach to a moving player");
    require(!progress.update(start, {500, 0, 0}, false, 1400),
            "a player stepping toward a stationary bird cannot impersonate flight progress");

    progress.reset();
    require(progress.update(start, goal, false, 1401), "a fresh flight can start after a blocked pass");
    require(progress.update({0, 35, 0}, goal, false, 1701), "a short lateral slide is tolerated");
    require(!progress.update({-18, 70, 0}, goal, false, 2001), "sliding sideways and retreating cannot rearm progress");

    progress.reset();
    require(progress.update(start, goal, false, 2000), "new movement begins");
    require(progress.update({18, 0, 0}, goal, false, 2450), "advancing toward the target extends the movement window");
    require(progress.update({18, 0, 0}, goal, false, 2800), "the original deadline does not interrupt real progress");
    require(!progress.update({18, 0, 0}, goal, false, 3051), "a second obstruction eventually cancels movement");

    progress.reset();
    require(progress.update(start, goal, true, 4000) && progress.update(start, goal, true, 4700),
            "a deliberate turn may outlast the translation timeout");
    require(!progress.update(start, goal, true, 5201), "an endless turn also times out");
    progress.reset();
    require(progress.update(start, goal, true, 6000) && progress.update(start, goal, false, 6850),
            "finishing a turn begins a separate motion window");
    require(progress.update(start, goal, false, 7300), "movement gets time to accelerate after turning");
    require(progress.update({875, 0, 0}, goal, false, 7800), "reaching the waypoint satisfies the current leg");
    require(progress.update({875, 0, 0}, goal, false, 8600), "holding a reached waypoint does not count as a stall");
}

} // namespace

int main() {
    selects_clear_approach();
    bounded_progress();
}
