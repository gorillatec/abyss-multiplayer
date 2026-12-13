#include "bird_flight_progress.hpp"
#include "bird_retry.hpp"

#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace abyss;

namespace {

void require(bool condition, const char* description) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", description);
        std::exit(1);
    }
}

/// Model the stock flight controller advancing toward each new clear waypoint.
void carries_in_a_climbing_turn() {
    const auto clear = [](const Pose&, const Pose&) { return std::optional<bool>{true}; };
    for (bool right : {true, false}) {
        BirdCarryCourse course;
        Pose at{0, 0, 500, 170};
        course.start(at, right);
        float distance{}, rotation{};
        for (unsigned step = 0; step < 75 && at.z < course.ceiling - 50; ++step) {
            const auto goal = course.next(at, clear);
            require(goal && goal->z > at.z && goal->z <= course.ceiling, "carry keeps a bounded ascent");
            const float turn = std::remainder(goal->yaw - at.yaw, 360.f);
            require(std::abs(turn) <= 20.01f && (right ? turn >= 0 : turn <= 0), "smooth turn across yaw wrap");
            rotation += turn;
            const float dx = (goal->x - at.x) * .2f, dy = (goal->y - at.y) * .2f;
            distance += std::hypot(dx, dy);
            at = {at.x + dx, at.y + dy, at.z + (goal->z - at.z) * .2f, goal->yaw};
        }
        require(distance >= 2800 && std::abs(rotation) >= 250, "the carrier flies around the clearing");
        require(bird_reaches_curse_height(500, at.z, 12, 1), "the turn still reaches stock curse height");
    }
    BirdCarryCourse course;
    const Pose at{};
    course.start(at, true);
    const Pose behind{-500, 0, 260};
    require(course.facing_point(at, behind).x == behind.x, "a stationary bird can turn toward the open lane");
    const auto look = course.facing_point({3, 4, 2}, behind);
    require(std::abs(look.x - 63) < .01f && std::abs(look.y - 84) < .01f,
            "face the actual flight path even when the next steering point is behind the bird");
    const auto left = course.next(at, [](const Pose&, const Pose& to) { return std::optional<bool>{to.y < 0}; });
    require(left && left->y < 0 && course.side < 0, "turn away when a trunk blocks the preferred side");
    const auto tight = course.next(at, [](const Pose&, const Pose& to) {
        return std::optional<bool>{std::hypot(to.x, to.y) < 200};
    });
    require(tight && std::hypot(tight->x, tight->y) > 100, "the steep escape still moves forward");
    unsigned probes{};
    require(!course.next(at, [&](const Pose&, const Pose&) { ++probes; return std::optional<bool>{}; }) && probes <= 6,
            "a missing clearance check cannot move the carrier");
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
    require(!blocked && probes <= 9, "four alternate entries and one direct probe still reject an obstructed final leg");
    const auto vertical = bird_run_in(bird, strike, preferred, [&](const Pose& from, const Pose& to) {
        return std::optional<bool>{loot_distance_squared(from, bird) == 0 && loot_distance_squared(to, strike) == 0};
    });
    require(vertical && loot_distance_squared(*vertical, bird) == 0, "when the side routes are blocked a clear direct descent remains available");
    require(!bird_run_in(bird, strike, preferred, [](const Pose&, const Pose&) { return std::optional<bool>{}; }),
            "an unavailable world collision query cannot authorize a path");
    const auto direct = bird_run_in(preferred, strike, preferred, [&](const Pose& from, const Pose& to) -> std::optional<bool> {
        if (from.x == to.x && from.y == to.y && from.z == to.z) return {};
        return true;
    });
    require(direct && direct->x == preferred.x && direct->y == preferred.y,
            "a bird already at the approach entry needs a sweep only for the moving leg");
}

/// Consecutive swoops enter from different lanes, even when the bird and target start in the same place.
void cycles_swoop_lanes() {
    const Pose bird{100, 100, 400}, strike{800, 200, 150}, preferred{530, 150, 340};
    const std::array<Pose, 4> lanes{preferred, Pose{1070, 250, 340}, Pose{850, -70, 340}, Pose{750, 470, 340}};
    const auto same_position = [](const Pose& a, const Pose& b) { return loot_distance_squared(a, b) < 0.01f; };
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        unsigned sweeps{};
        const auto chosen = bird_run_in(bird, strike, preferred, [&](const Pose& from, const Pose& to) {
            const auto& lane = lanes[attempt % lanes.size()];
            ++sweeps;
            return std::optional<bool>{sweeps == 1 ? same_position(from, bird) && same_position(to, lane)
                                                  : same_position(from, lane) && same_position(to, strike)};
        }, attempt);
        require(chosen && same_position(*chosen, lanes[attempt % lanes.size()]) && sweeps == 2,
                "each repeated swoop starts with the next lane and validates both legs");
    }

    const auto alternate = bird_run_in(bird, strike, preferred, [&](const Pose& from, const Pose& to) {
        return std::optional<bool>{!(same_position(from, lanes[1]) && same_position(to, strike))};
    }, 1);
    require(alternate && same_position(*alternate, lanes[2]),
            "a blocked final leg skips the selected lane and tries the next one");

    unsigned probes{};
    const auto direct = bird_run_in(bird, strike, preferred, [&](const Pose& from, const Pose& to) {
        ++probes;
        return std::optional<bool>{same_position(from, bird) && same_position(to, strike)};
    }, 3);
    require(direct && same_position(*direct, bird) && probes == 5,
            "a verified direct descent is tried only after all rotated entry lanes fail");
}

/// A rejected target can move or be passed over without preventing a different target's swoop.
void retries_current_targets() {
    BirdRetryHistory history;
    const BirdCarry player{65}, other_player{66}, companion{65, 0, 1, 8}, replacement{65, 0, 1, 9};
    const Pose initial{0, 0, 100}, jitter{240, 180, 100}, relocated{241, 180, 100};
    require(history.ready(player, initial, 100) && !history.attempts(player, initial, 100),
            "a fresh target starts without failures or backoff");
    history.fail(player, initial, 100);
    require(history.attempts(player, initial, 100) == 1 && !history.ready(player, initial, 699) &&
            history.ready(player, initial, 700), "the first failure cools down for 600 milliseconds");
    require(history.ready(other_player, initial, 200) && history.ready(companion, initial, 200),
            "a blocked player does not exclude another player or their companion at the same position");
    require(!history.ready(player, jitter, 200) && history.ready(player, relocated, 200) &&
            !history.attempts(player, relocated, 200), "actual movement beyond the same area permits an immediate retry");

    history.fail(companion, initial, 200);
    auto held_companion = companion;
    held_companion.serial = 27;
    require(!history.ready(held_companion, initial, 201) && history.ready(replacement, initial, 201),
            "changing a grab serial keeps the cooldown while a different occupant of the slot is eligible");
    history.succeeded(held_companion);
    require(history.ready(companion, initial, 201) && !history.ready(player, initial, 201),
            "a successful pass resets only the winning target's history");
    history.fail(player, relocated, 202);
    require(history.attempts(player, relocated, 203) == 1 && history.ready(player, relocated, 802),
            "a failed pass at a new location starts its own short cooldown");

    BirdRetryHistory repeated;
    for (const auto& [failed_at, wait] : std::array<std::pair<std::uint64_t, std::uint64_t>, 5>{
             std::pair{100ull, 600ull}, {700, 1200}, {1900, 2400}, {4300, 4000}, {8300, 4000}}) {
        repeated.fail(player, initial, failed_at);
        require(!repeated.ready(player, initial, failed_at + wait - 1) &&
                repeated.ready(player, initial, failed_at + wait),
                "repeated failures increase the cooldown without exceeding its cap");
    }
    require(repeated.attempts(player, initial, 23299) > 0 && !repeated.attempts(player, initial, 23300),
            "old failures expire at the retention deadline");

    BirdRetryHistory full;
    for (unsigned witness = 1; witness <= 9; ++witness)
        full.fail(BirdCarry{witness}, initial, 100 + witness);
    require(full.ready(BirdCarry{1}, initial, 200) && !full.ready(BirdCarry{9}, initial, 200),
            "the fixed history evicts its oldest failure and keeps its latest one");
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

    progress.reset();
    const Pose flank{0, 900, 0}, turn_progress{0, 24, 0};
    require(progress.update(start, goal, false, 9000) &&
            progress.update(turn_progress, flank, false, 9450) &&
            progress.update(turn_progress, flank, false, 9720),
            "actual progress toward a new bearing refreshes the timer after the previous leg's deadline");
    require(!progress.update(turn_progress, flank, false, 10051),
            "the watchdog resumes normally after advancing toward a new bearing");
}

/// The movement watchdog uses each maneuver's arrival radius when deciding whether a stop is legitimate.
void honors_contact_tolerance() {
    const Pose start{100, 0, 0}, goal{130, 0, 0}, contact{120, 0, 0};
    BirdFlightProgress progress;
    require(progress.update(start, goal, false, 100) && progress.update(start, goal, false, 900),
            "a stock waypoint can settle inside the ordinary arrival radius");
    require(progress.update(start, goal, false, 1000, BirdStrikeArrival) &&
            !progress.update(start, goal, false, 1650, BirdStrikeArrival),
            "a strike that stops outside its tighter contact radius is still stalled");
    progress.reset();
    require(progress.update(start, goal, false, 2000, BirdStrikeArrival) &&
            progress.update(contact, goal, false, 2700, BirdStrikeArrival) &&
            progress.update(contact, goal, false, 3400, BirdStrikeArrival),
            "actual arrival at the strike radius clears the timer and can hold contact");

    // The previous 45 cm stopping radius could brake while the talons still missed by 4 cm.
    const Pose prey{0, 0, 58};
    const BirdTalonVolume claws{{0, 0, 200}, 80};
    const Pose high{0, 0, 300};
    const auto reach = claws.radius + 30;
    const auto aim = claws.strike_origin(high, 200, prey, 58);
    require(bird_talon_gap_squared(claws.center, prey, 30, 58) > reach * reach &&
            high.z - aim.z > BirdStrikeArrival, "keep descending until the real attack volume can reach the player");
}

void leads_only_the_flight_path() {
    const Pose bird{0, 0, 400};
    Pose target{600, 0, 58};
    require(bird_intercept(bird, target) == target, "stationary players have no artificial offset");
    target.velocity = {0, 450, 200};
    const auto led = bird_intercept(bird, target);
    require(led.y > 0 && led.y <= 50 && led.z == target.z && target.y == 0,
            "lead a crossing player horizontally without moving the collision sample");
    target.velocity.y = -450;
    require(bird_intercept(bird, target).y == -led.y, "a reversal does not keep aiming at the old point");
    target.velocity = {3000, 4000, 0};
    require(loot_distance_squared(bird_intercept(bird, target), target) <= 2501,
            "large velocities cannot pull the bird into a distant lane");
    target.velocity.x = std::numeric_limits<float>::infinity();
    require(bird_intercept(bird, target) == target, "discard unusable velocity samples");
}

/// Map 10, body half-height 200 cm. During the dive the attack sphere trails the root.
void starts_before_the_talons_swing_forward() {
    const Pose prey{};
    const Pose inbound{258, 0, 437, 180};
    const BirdTalonVolume tucked{{363, 0, 185}, 80};
    const auto entry = tucked.entry_goal(prey, 200, 58);
    require(entry.x == prey.x && entry.y == prey.y && entry.z > 200,
            "do not reject a clear approach because a tree is beyond the target");
    const auto gap = bird_talon_gap_squared(tucked.center, prey, 30, 58);
    require(!tucked.can_begin_strike(inbound, tucked.strike_origin(inbound, 200, prey, 58), gap) &&
            tucked.in_dive_window(inbound, prey, 200, 58) && gap > 110 * 110,
            "begin the stock animation while the trailing claws are still outside contact");
    require(!tucked.in_dive_window({258, 0, 437, 0}, prey, 200, 58) &&
            !tucked.in_dive_window({258, 0, 650, 180}, prey, 200, 58) &&
            !tucked.in_dive_window({550, 0, 400, 180}, prey, 200, 58),
            "do not commit with the player behind the bird, too low or too far away");
    const Pose near{160, 0, 395};
    const auto through = tucked.closing_step(inbound, {-110, -160, 350});
    require(tucked.closing_step(inbound, near) == near && through.x > prey.x &&
            std::abs(std::sqrt(loot_distance_squared(inbound, through)) - 160.0f) < 0.01f,
            "the strike checks a short body segment without chasing an animated foot through an obstacle");
}

/// Exercise the measured stock talon pose and the original forward-flight pose at both update rates.
void limits_attack_lean() {
    for (const int rate : {30, 60}) {
        const float dt = 1.0f / rate;
        float lean = 0.0f;
        for (int frame = 0; frame < rate; ++frame) {
            const float next = bird_attack_lean(89.0f + lean, lean, dt);
            require(next <= lean && lean - next <= 360.0f * dt + 0.001f, "pitch correction eases into the talon strike");
            lean = next;
        }
        require(std::abs(89.0f + lean - 25.0f) < 0.001f, "a near-vertical strike settles at the same angle at 30 and 60 FPS");
        require(std::abs(bird_attack_lean(25.0f, lean, dt) - lean) < 0.001f, "sampling the corrected pose does not add more tilt");
        for (int frame = 0; frame < rate; ++frame) {
            const float next = bird_attack_lean(8.0f + lean, lean, dt);
            require(next >= lean && next - lean <= 360.0f * dt + 0.001f, "the authored forward-flight angle returns smoothly");
            lean = next;
        }
        require(std::abs(lean) < 0.001f, "forward flight fully restores the mesh angle");
    }
    require(bird_attack_lean(-38.0f, 0.0f, 0.1f) == 0.0f, "an already descending bird keeps its stock pose");
    require(std::abs(bird_attack_lean(25.7f, -70.0f, 0.1f) + 70.7f) < 0.001f,
            "the stock strike frame that leans behind vertical still settles at 25 degrees");
    require(bird_attack_lean(85.0f, -75.0f, 0.1f) == -75.0f, "the correction cannot rotate the mesh past its limit");
    const auto invalid = std::numeric_limits<float>::quiet_NaN();
    require(bird_attack_lean(invalid, -12.0f, 0.01f) == -12.0f && bird_attack_lean(86.0f, -12.0f, invalid) == -12.0f,
            "an invalid pose or timestep preserves the last valid correction");
    require(bird_attack_lean(86.0f, invalid, 0.01f) == 0.0f, "an invalid previous correction safely resets");
}

/// Check when pursuit hands back to the swoop and how far a single flight clearance query can reach.
void pursues_distant_targets() {
    const Pose target{120, -250, 100};
    const Pose entry{target.x, target.y, target.z + 450};
    require(!bird_needs_pursuit({target.x + 600, target.y, target.z + 450}, target),
            "a nearby bird above the player can start the ordinary attack");
    require(bird_needs_pursuit({target.x + 1000, target.y - 1000, entry.z}, target),
            "the horizontal pursuit threshold uses radial distance across both axes");
    require(bird_needs_pursuit({target.x, target.y, target.z + 50}, target),
            "a low bird climbs to a safe approach height");
    for (const auto& bird : std::array{Pose{-50000, 60000, -9000}, Pose{45000, -75000, 18000},
                                       Pose{target.x, target.y, target.z + 3000}, Pose{target.x, target.y, target.z - 3000}}) {
        require(bird_needs_pursuit(bird, target), "an out-of-range bird must close on the player");
        const auto next = bird_pursuit_waypoint(bird, target);
        const float distance = std::sqrt(loot_distance_squared(bird, entry));
        const float step = std::sqrt(loot_distance_squared(bird, next));
        require(std::isfinite(step) && std::abs(step - 1200.0f) < 0.01f, "a distant pursuit uses a bounded 3-D segment");
        const float fraction = step / distance;
        require(std::abs(next.x - (bird.x + (entry.x - bird.x) * fraction)) < 0.01f &&
                std::abs(next.y - (bird.y + (entry.y - bird.y) * fraction)) < 0.01f &&
                std::abs(next.z - (bird.z + (entry.z - bird.z) * fraction)) < 0.01f,
                "the waypoint advances toward the overhead entry from any direction, including directly above or below");
    }
    for (const auto& bird : std::array{entry, Pose{entry.x - 10, entry.y + 60, entry.z - 100}}) {
        const auto next = bird_pursuit_waypoint(bird, target);
        require(loot_distance_squared(next, entry) < 0.001f,
                "the last pursuit segment stops at the entry point, even if the bird already reached it");
    }
}

} // namespace

int main() {
    // The stock pelvis-mounted attack shape leads the bird and can still hit while the movement capsule clears the ground.
    const BirdTalonVolume strike{{175, 10, 420}, 80};
    const Pose bird{100, 0, 500}, player{700, 50, 80};
    const Pose aim = strike.strike_origin(bird, 200, player, 80);
    require(aim.x == 625 && aim.y == 40 && aim.z == 280, "the stock hit shape aims half a radius above the target's head");
    const Pose floor = BirdTalonVolume{{175, 10, 550}, 80}.strike_origin(bird, 200, player, 80);
    require(floor.z > 200, "the commanded movement capsule clears the target's ground plane despite animation offsets");
    const Pose perched{0, 0, 205}, companion{0, 0, 45};
    const BirdTalonVolume tucked{{150, 0, 285}, 80};
    const auto closing = tucked.strike_origin(perched, 200, companion, 45);
    require(closing.x < 0 && tucked.facing_point(perched, companion).x == perched.x,
            "above a short companion the root may need to slide backward without turning the bird away");
    require(tucked.facing_point(perched, {500, -300, 45}).y == -300,
            "the bird tracks the prey's actual heading on the incoming flight");
    require(!tucked.can_begin_strike(perched, closing, 250 * 250) &&
             tucked.can_begin_strike({closing.x, closing.y, closing.z + 9}, closing, 250 * 250),
            "standing over the correct floor-limited point can trigger the strike from a tucked pose");
    selects_clear_approach();
    carries_in_a_climbing_turn();
    cycles_swoop_lanes();
    retries_current_targets();
    bounded_progress();
    honors_contact_tolerance();
    leads_only_the_flight_path();
    require(bird_wait_for_contact(true, false, 500) && !bird_wait_for_contact(true, false, 750) &&
            !bird_wait_for_contact(false, false, 450) && !bird_wait_for_contact(true, true, 100),
            "a delayed supporter can join the grip, but a broken attachment cannot restart it");
    require(bird_relock_movement(true, 1, 1, 270) && bird_relock_movement(true, 1, 3, 490) &&
            !bird_relock_movement(true, 2, 1, 270) && !bird_relock_movement(true, 0, 1, 501) &&
            !bird_relock_movement(true, 0, 5, 200) && !bird_relock_movement(false, 1, 1, 270),
            "only a companion's brief stock movement recovery can take a second movement lock");
    starts_before_the_talons_swing_forward();
    limits_attack_lean();
    pursues_distant_targets();
    const Pose pickup{0, 100, 80}, toes{100, 300, 180};
    require(loot_distance_squared(bird_closing_grip(pickup, toes, 0), pickup) == 0,
            "fast-moving talons cannot displace the captive at the instant of contact");
    require(loot_distance_squared(bird_closing_grip(pickup, toes, 125), Pose{50, 200, 130}) == 0 &&
            loot_distance_squared(bird_closing_grip(pickup, toes, 320), toes) == 0,
            "claw closure eases toward the current animated grip and then follows it exactly");
    require(bird_closing_grip(pickup, {30, 80, 20}, 80).z == pickup.z,
            "an early downward claw motion cannot pull the captive under the starting floor");
    require(!bird_reaches_curse_height(400, 1599, 12, 1) && bird_reaches_curse_height(400, 1600, 12, 1),
            "curse exposure depends on actual ascent through the stock metre steps");
    require(!bird_reaches_curse_height(400, 350, 12, 1) && !bird_reaches_curse_height(400, 2400, 12, 0) &&
            !bird_reaches_curse_height(400, 2400, 12, std::numeric_limits<float>::quiet_NaN()),
            "falls and unknown stock settings cannot start a carry curse");
    CharacterEffect symptom{};
    symptom.asset = StockCurseVomit;
    symptom.socket = "base-Neck";
    require(uses_stock_curse_socket(symptom), "the stock companion curse burst can use its authored socket");
    symptom.asset = StockAssaultParticle;
    require(!uses_stock_curse_socket(symptom), "unrelated effects cannot use the curse socket exception");
}
