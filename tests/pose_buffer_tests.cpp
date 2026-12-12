#include "action_timing.hpp"
#include "pose_buffer.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {

// Constructs a peer sample for a deterministic one-axis motion test.
abyss::RemotePlayer sample(std::uint16_t sequence, float x, float speed = 0.0f,
                          float yaw = 0.0f, std::uint32_t appearance = 1) {
    return {11, 22, {x, 0.0f, 0.0f, yaw, {speed, 0.0f, 0.0f}}, appearance, sequence};
}

// Reports failures in Release builds as well as Debug.
void check(bool ok, const char* description) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", description);
        std::exit(EXIT_FAILURE);
    }
}

// Allows only the rounding error from float operations.
bool near(float observed, float expected) {
    return std::abs(observed - expected) < 0.001f;
}

// Bursts should not discard the older samples surrounding render time.
void interpolates_bursts() {
    abyss::PoseBuffer buffer;
    buffer.reset(sample(10, 0.0f, 1000.0f, 350.0f), 100);
    buffer.push(sample(11, 20.0f, 1000.0f, 10.0f), 120);
    buffer.push(sample(12, 30.0f, 1000.0f, 20.0f), 130);
    buffer.push(sample(13, 40.0f, 1000.0f, 30.0f), 140);
    const auto presented = buffer.sample(145);
    check(near(presented.x, 10.0f), "bursts retain the old interpolation bracket");
    check(near(std::remainder(presented.yaw, 360.0f), 0.0f), "heading crosses zero along short arc");
}

// The stock graph can still be blending a step when opposite velocities cancel.
void interpolates_stride_during_reversals() {
    abyss::PoseBuffer buffer;
    auto right = sample(1, 0.0f, 200.0f);
    auto left = sample(2, 4.0f, -200.0f);
    right.pose.stride = {0.5f, 1.125f};
    left.pose.stride = {0.25f, 0.625f};
    buffer.reset(right, 100);
    check(near(buffer.sample(100).stride.speed, 0.0f), "the first held pose does not run in place");
    buffer.push(left, 120);
    const auto turn = buffer.sample(145); // Render time 110 ms, halfway through the reversal.
    check(near(turn.x, 2.0f) && near(turn.velocity.x, 0.0f) && near(turn.z, 0.0f),
          "the buffered turn stays level and crosses zero velocity");
    check(near(turn.stride.speed, 0.375f) && near(turn.stride.rate, 0.875f),
          "speed and play rate follow the same delayed timeline as position");
    buffer.push(sample(3, 4.0f), 500);
    check(near(buffer.sample(300).stride.speed, 0.0f), "a long gap holds the last position without a stride");
}

// The longer fallback still has a matching sample pair at 60 Hz.
void retains_the_render_bracket_at_sixty_hz() {
    abyss::PoseBuffer buffer;
    buffer.reset(sample(0, 0.0f, 1000.0f), 1000);
    buffer.sample(1040);
    for (std::uint16_t sequence = 1; sequence <= 8; ++sequence) {
        const auto elapsed_ms = 40 + sequence * 1000 / 60;
        buffer.push(sample(sequence, static_cast<float>(elapsed_ms)), 1000 + elapsed_ms);
    }
    check(near(buffer.sample(1173).x, 108.0f), "60 Hz history spans the 65 ms fallback");
}

// A moving packet gap raises delay without rewinding the visible timeline.
void adapts_delay_without_rewinding() {
    abyss::PoseBuffer buffer;
    buffer.reset(sample(0, 0.0f, 1000.0f), 1000);
    buffer.push(sample(1, 17.0f, 1000.0f), 1017);
    buffer.push(sample(2, 34.0f, 1000.0f), 1034);
    buffer.push(sample(3, 51.0f, 1000.0f), 1051);
    check(near(buffer.sample(1080).x, 45.0f), "steady motion presents 35 ms behind the received samples");
    check(near(buffer.sample(1087).x, 45.0f), "entering fallback holds the last rendered time");

    buffer.push(sample(4, 100.0f, 1000.0f), 1100);
    for (std::uint16_t tick = 1; tick <= 84; ++tick) {
        const auto now = 1100 + tick * 16;
        buffer.push(sample(static_cast<std::uint16_t>(4 + tick), static_cast<float>(now - 1000), 1000.0f), now);
        const auto pose = buffer.sample(now);
        if (tick == 60) {
            check(near(pose.x, 995.0f), "fallback holds for a second after the gap");
        } else if (tick == 65) {
            check(near(pose.x, 1080.0f), "delay eases down during recovery");
        }
    }
    check(near(buffer.sample(2444).x, 1409.0f), "buffer returns to 35 ms after regular arrivals");
}

// Remaining still does not cause the next movement to start with extra delay.
void ignores_idle_packet_gaps() {
    abyss::PoseBuffer buffer;
    buffer.reset(sample(1, 10.0f), 100);
    check(near(buffer.sample(10000).x, 10.0f), "the idle pose stays pinned");
    buffer.push(sample(2, 10.0f, 1000.0f), 10010);
    buffer.push(sample(3, 27.0f, 1000.0f), 10027);
    buffer.push(sample(4, 44.0f, 1000.0f), 10044);
    check(near(buffer.sample(10062).x, 27.0f), "moving after idle still uses 35 ms");
}

// Predicted motion freezes after 50 milliseconds and supplies no animation velocity.
void bounds_prediction_and_holds_idle() {
    abyss::PoseBuffer buffer;
    auto moving = sample(1, 0.0f, 1000.0f);
    moving.pose.stride = {0.8f, 1.25f};
    buffer.reset(moving, 100);
    const auto predicted = buffer.sample(190);
    check(near(predicted.x, 25.0f) && near(predicted.stride.speed, 0.8f) && near(predicted.stride.rate, 1.25f),
          "brief prediction preserves the last moving stride");
    const auto stalled = buffer.sample(1000);
    check(near(stalled.x, 50.0f) && near(stalled.velocity.x, 0.0f), "caps long extrapolation");
    check(near(stalled.stride.speed, 0.0f) && near(stalled.stride.rate, 1.0f), "expired prediction restores idle");
    buffer.reset(sample(1, 10.0f), 100);
    buffer.push(sample(2, 35.0f), 10000);
    check(near(buffer.sample(6000).x, 10.0f), "idle time is not interpolated across seconds");
    check(near(buffer.sample(10065).x, 35.0f), "resumed movement reaches its target");
}

// When a new packet corrects a prediction, continuity is visual only.
void corrects_prediction() {
    abyss::PoseBuffer buffer;
    buffer.reset(sample(1, 0.0f, 1000.0f), 100);
    buffer.push(sample(2, 80.0f, 1000.0f), 180);
    const auto before = buffer.sample(300);
    buffer.push(sample(3, 100.0f, 0.0f), 300);
    check(near(buffer.sample(300).x, before.x), "new packet does not snap an incorrect prediction");
    check(near(buffer.sample(365).x, 100.0f), "correction decays back to authoritative stop");
}

// Older packets and earlier appearances cannot pull a replica backwards.
void rejects_old_samples_and_resets_teleports() {
    abyss::PoseBuffer buffer;
    buffer.reset(sample(65535, 0.0f), 100);
    check(buffer.push(sample(0, 10.0f), 180), "accepts sequence wrap");
    check(!buffer.push(sample(0, 900.0f), 190), "rejects a duplicate");
    check(!buffer.push(sample(65535, 900.0f), 190), "rejects a reordered older sample");
    check(!buffer.push(sample(1, 900.0f, 0.0f, 0.0f, 2), 190), "rejects another appearance");
    check(buffer.push(sample(1, 1000.0f), 200), "accepts authoritative teleport");
    check(near(buffer.sample(200).x, 1000.0f), "teleport clears old interpolation");
}

// Uses the authored duration for the release and bounds the native blend window.
void bounds_stock_action_fades() {
    check(abyss::action_blend_ms(0.2f) == 200, "authored stock fade duration is retained");
    check(abyss::action_blend_ms(0.75f) == 500, "long stock fades are bounded");
    check(abyss::action_blend_ms(0.0001f) == 1, "a positive stock fade keeps at least one millisecond");
    check(abyss::action_blend_ms(0.0f) == 110, "zero stock fade uses the cosmetic fallback");
    check(abyss::action_blend_ms(std::numeric_limits<float>::quiet_NaN()) == 110,
          "missing stock fade uses the cosmetic fallback");
}

// A short segment can end or repeat without exposing frames from the rest of the asset.
void presents_only_authored_action_range() {
    abyss::ActionAnimation action;
    action.position = 0.6f;
    action.clip_start = 0.25f;
    action.clip_end = 0.75f;
    action.blend_out = 0.2f;
    check(near(abyss::action_pose_time(action, 1.5f, 125), 0.725f),
          "an active one shot can sample right up to the authored end during its blend window");
    check(abyss::action_pose_time(action, 1.5f, 250) == action.clip_end, "one shot clamps at the exact authored end");
    check(near(abyss::action_pose_time(action, 0.7f, 250), 0.7f), "local asset length still bounds sampling");
    action.looping = true;
    check(near(abyss::action_pose_time(action, 1.5f, 250), 0.35f), "a trimmed loop wraps within its authored range");
}

// AM_1100_Move_Fwd plays a one-second segment once per self-linked Default section.
void keeps_enemy_section_loops_running() {
    constexpr std::string_view section = "Default";
    abyss::ActionAnimation action;
    action.position = 0.97f;
    action.clip_end = 1.0f;
    action.looping = abyss::enemy_section_loops(section, section, 0.0f);
    check(action.looping && near(abyss::action_pose_time(action, 1.0f, 2100), 0.07f),
          "a guest keeps playing the stock flight loop between transitions");
    check(!abyss::enemy_segment_restarted(0.97f, 0.02f, 1.0f, action.looping),
          "wrapping a self-linked section keeps the same enemy action instance");
    check(abyss::enemy_segment_restarted(0.35f, 0.0f, 1.0f, action.looping),
          "an early restart within a loop still publishes a new instance");
    check(!abyss::enemy_section_loops(section, std::string_view{}, 0.0f) &&
          !abyss::enemy_section_loops(section, std::string_view{"End"}, 0.0f) &&
          !abyss::enemy_section_loops(std::string_view{}, std::string_view{}, 0.0f) &&
          !abyss::enemy_section_loops(section, section, 0.2f),
          "missing names, exits and partial section links keep their authored transitions");
    check(abyss::enemy_segment_restarted(0.55f, 0.02f, 0.567f, false) &&
          !abyss::enemy_segment_restarted(0.55f, 0.52f, 0.567f, false),
          "a repeated talon strike restarts while ordinary sample jitter is ignored");
}

// Uses the same axis directions as the stock wall-climbing BlendSpace.
void selects_wall_climb_direction() {
    check(abyss::wall_climb_direction(0.02f, -0.03f) == std::array{0.0f, 0.0f}, "small input keeps the hanging idle");
    check(abyss::wall_climb_direction(0.15f, 0.6f) == std::array{0.0f, 1.0f}, "dominant up input climbs up");
    check(abyss::wall_climb_direction(0.15f, -0.6f) == std::array{0.0f, -1.0f}, "dominant down input climbs down");
    check(abyss::wall_climb_direction(0.7f, 0.2f) == std::array{1.0f, 0.0f}, "dominant right input traverses right");
    check(abyss::wall_climb_direction(-0.7f, 0.2f) == std::array{-1.0f, 0.0f}, "dominant left input traverses left");
    check(abyss::wall_climb_direction(0.8f, 0.8f) == std::array{0.0f, 1.0f}, "diagonal ties consistently favor vertical");
}

} // namespace

// Runs isolated motion regressions without UE4SS or Steam.
int main() {
    interpolates_bursts();
    interpolates_stride_during_reversals();
    retains_the_render_bracket_at_sixty_hz();
    adapts_delay_without_rewinding();
    ignores_idle_packet_gaps();
    bounds_prediction_and_holds_idle();
    corrects_prediction();
    rejects_old_samples_and_resets_teleports();
    bounds_stock_action_fades();
    presents_only_authored_action_range();
    keeps_enemy_section_loops_running();
    selects_wall_climb_direction();
}
