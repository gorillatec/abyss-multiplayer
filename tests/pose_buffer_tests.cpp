#include "action_timing.hpp"
#include "pose_buffer.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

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
    buffer.reset(sample(1, 0.0f, 1000.0f), 100);
    check(near(buffer.sample(190).x, 25.0f), "uses velocity during a brief gap");
    const auto stalled = buffer.sample(1000);
    check(near(stalled.x, 50.0f) && near(stalled.velocity.x, 0.0f), "caps long extrapolation");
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

// Verifies an action-end message can finish a short tail without prolonging cancellations.
void finishes_only_short_one_shot_tails() {
    abyss::ActionAnimation action;
    action.position = 0.1f;
    action.clip_end = 1.0f;
    action.blend_out = 0.2f;
    check(near(abyss::action_seconds(action, 830), 0.93f), "playhead advances from the transmitted phase");
    check(!abyss::finish_action_tail(action, 1.0f, 0.4f, 300), "an early cancellation switches immediately");
    check(abyss::finish_action_tail(action, 1.0f, 0.81f, 720), "the stock blend lead keeps a natural ending");
    check(abyss::finish_action_tail(action, 1.0f, 0.92f, 830), "a short tail gets time to reach its final frame");
    check(!abyss::finish_action_tail(action, 1.0f, 1.0f, 900), "the final frame returns to locomotion");
    action.looping = true;
    check(!abyss::finish_action_tail(action, 1.0f, 0.92f, 830), "clearing a looping action skips the tail");
    action.looping = false;
    action.play_rate = 0;
    check(!abyss::finish_action_tail(action, 1.0f, 0.92f, 830), "clearing a paused action skips the tail");
}

// A short segment can end or repeat without exposing frames from the rest of the asset.
void presents_only_authored_action_range() {
    abyss::ActionAnimation action;
    action.position = 0.6f;
    action.clip_start = 0.25f;
    action.clip_end = 0.75f;
    action.blend_out = 0.2f;
    check(near(abyss::action_pose_time(action, 1.5f, 250), 0.75f), "one shot clamps at the authored end");
    check(abyss::finish_action_tail(action, 1.5f, 0.6f, 30), "tail is measured against the segment end");
    check(!abyss::finish_action_tail(action, 1.5f, 0.75f, 250), "the segment's final pose clears the tail");
    check(near(abyss::action_pose_time(action, 0.7f, 250), 0.7f), "local asset length still bounds sampling");
    action.looping = true;
    check(near(abyss::action_pose_time(action, 1.5f, 250), 0.35f), "a trimmed loop wraps within its authored range");
    check(!abyss::finish_action_tail(action, 1.5f, 0.6f, 30), "a trimmed loop clears immediately on stop");
}

} // namespace

// Runs isolated motion regressions without UE4SS or Steam.
int main() {
    interpolates_bursts();
    retains_the_render_bracket_at_sixty_hz();
    adapts_delay_without_rewinding();
    ignores_idle_packet_gaps();
    bounds_prediction_and_holds_idle();
    corrects_prediction();
    rejects_old_samples_and_resets_teleports();
    finishes_only_short_one_shot_tails();
    presents_only_authored_action_range();
}
