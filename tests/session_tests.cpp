#include "mod_channel_mailbox.hpp"
#include "enemy_retry.hpp"
#include "enemy_materials.hpp"
#include "session.hpp"
#include "emote_assets.hpp"
#include "festive_hat.hpp"
#include "pvp_threats.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

using namespace abyss;

namespace {

// Stable peer IDs and two unrelated map IDs for deterministic local tests.
constexpr PeerId Host = 1, A = 2, B = 3, C = 4;
constexpr MapId First = 111, Second = 222;
// Two optional add-ons share one session while their data stays on separate channels.
const ModChannelKey TableChannel{"tests.table", 1};
const ModChannelKey ChatChannel{"tests.chat", 1};
constexpr LootReach TestPickupReach{{}, 60.0f, 60.0f}; // Spherical overlap for synthetic stock sources.

// These assertions also stay active in Release builds.
void require(bool condition, const char* description) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", description);
        std::exit(1);
    }
}

// Creates a position snapshot using only the coordinates varied in these cases.
LocalPlayer sample(MapId map, float x = 0, Velocity velocity = {}) {
    return {map, {x, 12, -47, 90, velocity}};
}

// Moves one outgoing message into the test network.
SessionPacket take(Session& session) {
    const auto* pending = session.next_packet();
    require(pending, "outbound message is queued");
    auto result = *pending;
    session.finish_packet();
    return result;
}

// Represents one authenticated transport delivery.
void deliver(Session& session, PeerId from, const SessionPacket& packet) {
    session.on_message(from, packet.bytes.data(), packet.bytes.size(), packet.reliable);
}

// Facilitates protocol tests without a Steam library or game process.
class Network {
public:
    // Opens one host and the requested number of guest sessions.
    explicit Network(std::initializer_list<PeerId> peers) {
        sessions[Host].reset(SessionRole::host, Host);
        for (auto peer : peers) {
            sessions[peer].reset(SessionRole::guest, peer);
            sessions[peer].on_peer_joined(Host);
            sessions[Host].on_peer_joined(peer);
        }
    }

    // Drains each endpoint until routing no longer generates additional messages.
    void flush() {
        bool sent;
        do {
            sent = false;
            for (auto& [from, session] : sessions) {
                while (session.next_packet()) {
                    const auto outgoing = take(session);
                    auto target = sessions.find(outgoing.peer);
                    require(target != sessions.end(), "all recipients are known");
                    deliver(target->second, from, outgoing);
                    sent = true;
                }
            }
        } while (sent);
    }

    // Interaction requests need a confirmed map owner even in an empty test world.
    void seed_loot_owner(std::uint64_t now = 0) {
        sessions.at(Host).update_enemies({First, {}}, now);
        flush();
    }

    // One endpoint per synthetic Steam identity.
    std::map<PeerId, Session> sessions;
};

// Returns a copy of one visible peer for exact state assertions.
std::optional<RemotePlayer> visible(const Session& session, PeerId peer) {
    for (const auto& remote : session.visible_remotes()) {
        if (remote.peer == peer) {
            return remote;
        }
    }
    return std::nullopt;
}

// Reads one visible peer's position with a useful missing-peer failure.
Pose peer_pose(const Session& session, PeerId peer) {
    const auto remote = visible(session, peer);
    require(remote.has_value(), "peer is visible before reading position");
    return remote->pose;
}

// Finds a reported health sample independently of map visibility.
std::optional<PlayerHealth> health_of(const Session& session, PeerId peer) {
    const auto roster = session.peer_health();
    const auto found = std::find_if(roster.begin(), roster.end(), [peer](const PeerHealth& entry) {
        return entry.peer == peer;
    });
    return found == roster.end() ? std::nullopt : std::optional<PlayerHealth>{found->health};
}

// Exercises matching maps, bandwidth, repair, unreliable ordering, and travel.
void stationary_head_turns() {
    Network net{A,B,C};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& peer = net.sessions[B];
    auto& away = net.sessions[C];
    for (auto& [id, session] : net.sessions) session.update(sample(id == C ? Second : First), 0);
    net.flush();
    auto player = sample(First);
    const auto left = HeadRotation{0,0,0.5f,0.8660254f}.pack();
    const auto right = HeadRotation{0,0,-0.5f,0.8660254f}.pack();
    const auto stock = visible(peer,A)->pose;
    const auto serial = visible(peer,A)->sequence;
    player.head = left;
    host.update(sample(First),100);
    guest.update(player,100);
    const auto first = take(guest);
    require(!first.reliable && first.bytes.size()==11 && !guest.next_packet(), "a head turn needs no body packet or sender id");
    auto invalid = first;
    std::fill(invalid.bytes.end()-4, invalid.bytes.end(), std::uint8_t{127});
    deliver(host,A,invalid);
    require(visible(host,A)->head == HeadSample{}, "reject invalid rotations before updating sequence");
    deliver(host,A,first);
    net.flush();
    require(visible(host,A)->head==left && visible(peer,A)->head==left && !visible(away,A) &&
            visible(guest,Host)->head==HeadSample{} && visible(peer,A)->pose==stock && visible(peer,A)->sequence==serial,
            "only the originating head turns, even at rest");
    player.head = right;
    guest.update(player,110);
    require(!guest.next_packet(), "coalesce rapid samples");
    player.pose.x += 10;
    host.update(sample(First),180);
    guest.update(player,180);
    net.flush();
    require(visible(peer,A)->head==right && visible(peer,A)->pose.x==10, "walking never supersedes the head or vice versa");
    host.update(sample(First),260);
    deliver(host,A,first);
    net.flush();
    require(visible(peer,A)->head==right && visible(host,A)->head==right, "delayed samples cannot turn a head back");
    auto local = sample(First);
    local.head = left;
    host.update(local,350);
    net.flush();
    require(visible(guest,Host)->head==left && visible(guest,B)->head==HeadSample{}, "host look reaches guests independently");
    guest.update(sample(Second),420);
    net.flush();
    guest.update(sample(First),500);
    net.flush();
    deliver(host,A,first);
    require(visible(host,A)->head==HeadSample{}, "a previous map visit cannot turn a new character");
    guest.update(sample(First),2500);
    require(visible(guest,Host)->head==HeadSample{}, "lost updates yield back to local animation");
}

void shared_headlamps() {
    Network net{A,B,C};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& peer = net.sessions[B];
    auto& late = net.sessions[C];
    for (auto& [id, endpoint] : net.sessions) endpoint.update(sample(id == C ? Second : First), 0);
    net.flush();
    auto local = sample(First), other = local;
    local.lamp[0] = {{9,1,22}, -1750, 2300, 35, 20, 20, 30};
    local.lamp[2] = {{30,6,3}, 0, 0, 10, 6};
    other.lamp[0] = {{8,-3,20}, 1250, -3200, 100, 40, 35, 45};
    host.update(local,100);
    guest.update(other,100);
    const auto first = take(guest);
    require(!first.reliable && first.bytes.size()==24, "one spot adds 13 bytes to the stationary head sample");
    auto invalid = first;
    invalid.bytes[12] = 255;
    deliver(host,A,invalid);
    invalid = first;
    invalid.bytes.pop_back();
    deliver(host,A,invalid);
    require(visible(host,A)->lamp==Headlamp{}, "out-of-range or incomplete lamp data cannot commit");
    deliver(host,A,first);
    net.flush();
    require(visible(host,A)->lamp==other.lamp && visible(guest,Host)->lamp==local.lamp &&
            visible(peer,A)->lamp==other.lamp && visible(peer,Host)->lamp==local.lamp &&
            !visible(late,A) && !visible(late,Host), "each lit helmet reaches only same-map viewers");
    late.update(sample(First),175);
    net.flush();
    host.update(local,900);
    guest.update(other,900);
    net.flush();
    require(visible(late,A)->lamp==other.lamp && visible(late,Host)->lamp==local.lamp,
            "late arrivals receive stationary lights on refresh");
    other.lamp[0].yaw = 800;
    other.lamp[1] = {{11,3,12}, 4400, 800, 200, 8, 70, 85};
    host.update(sample(First),1000);
    guest.update(other,1000);
    net.flush();
    require(visible(peer,Host)->lamp==Headlamp{} && visible(peer,A)->lamp==other.lamp,
            "an off toggle clears only its own beam while climbing updates the other");
    host.update(sample(First),1100);
    guest.update(sample(First),1100);
    net.flush();
    host.update(sample(First),1200);
    deliver(host,A,first);
    net.flush();
    require(visible(host,A)->lamp==Headlamp{} && visible(peer,A)->lamp==Headlamp{},
            "reordered aim cannot relight a switched-off helmet");
    host.update(local,1300);
    net.flush();
    peer.update(sample(First),3300);
    require(visible(peer,Host)->lamp==Headlamp{}, "a lost light-off packet cannot strand a beam");
    host.update(sample(Second),3500);
    net.flush();
    guest.update(other,3550);
    net.flush();
    require(!visible(host,A) && visible(peer,A)->lamp==other.lamp && visible(late,A)->lamp==other.lamp,
            "a host on another map still relays lights between same-map guests");
    guest.update(sample(Second),3650);
    net.flush();
    require(!visible(peer,A) && !visible(late,A) && visible(host,A)->lamp==Headlamp{},
            "travel clears both the old replica and the new visit's beam");
}

void simulator_camera_offsets() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& a = net.sessions[A];
    auto& b = net.sessions[B];
    auto player = sample(First);
    for (auto& [id, endpoint] : net.sessions) endpoint.update(player, 0);
    net.flush();
    host.update_enemies({First, {}}, 10);
    net.flush();
    using Offset = std::array<std::int8_t, 3>;
    const Offset eye{-40, 15, 10};
    player.camera_offset = eye;
    host.update(sample(First), 250);
    a.update(player, 250);
    const auto camera = take(a);
    require(!camera.reliable && camera.bytes.size() == 8, "camera sample has no sender or world position");
    auto invalid = camera;
    invalid.bytes.back() = 127;
    deliver(host, A, invalid);
    require(visible(host, A)->camera_offset == Offset{}, "reject a viewpoint outside the camera boom");
    deliver(host, A, camera);
    net.flush();
    require(visible(host, A)->camera_offset == eye && visible(b, A)->camera_offset == Offset{} &&
            visible(host, A)->pose == player.pose, "only the simulator needs an offset, never a movement correction");
    a.update(player, 300);
    require(!a.next_packet(), "stationary cameras do not flood movement");
    host.update(sample(First), 2300);
    require(visible(host, A)->camera_offset == Offset{}, "stale camera falls back to the peer position");
    a.update(sample(Second), 2400);
    net.flush();
    a.update(player, 2500);
    net.flush();
    deliver(host, A, camera);
    require(visible(host, A) && visible(host, A)->camera_offset == Offset{}, "ignore the preceding visit's camera");

    Network away{A, B};
    auto& relay = away.sessions[Host];
    auto& owner = away.sessions[A];
    auto& guest = away.sessions[B];
    relay.update(sample(Second), 0);
    owner.update(sample(First), 0);
    guest.update(sample(First), 1);
    away.flush();
    owner.update_enemies({First, {}}, 10);
    away.flush();
    guest.update(player, 250);
    owner.update(sample(First), 250);
    relay.update(sample(Second), 250);
    away.flush();
    require(owner.local_enemy_owner() && visible(owner, B) && visible(owner, B)->camera_offset == eye &&
            !visible(relay, B), "the off-map host forwards an authenticated camera to the guest simulator");
}

void visibility_and_movement() {
    Network net{A, B, C};
    net.sessions[Host].update(sample(First), 0);
    net.sessions[A].update(sample(First, 40), 0);
    net.sessions[B].update(sample(First, 60), 0);
    net.sessions[C].update(sample(Second, 90), 0);
    net.flush();
    require(net.sessions[Host].visible_remotes().size() == 2, "host sees only its map");
    require(net.sessions[A].visible_remotes().size() == 2, "guest sees same-map host and peer");
    require(net.sessions[C].visible_remotes().empty(), "distinct map sees no peers");

    net.sessions[A].update(sample(First, 45), 16);
    require(!net.sessions[A].next_packet(), "movement obeys the send interval");
    net.sessions[A].update(sample(First, 45.125f, {119.25f, -41.125f, 200.5f}), 17);
    const auto motion = take(net.sessions[A]);
    require(!motion.reliable && motion.bytes.size() == 35, "guest motion is 35 unreliable bytes");
    deliver(net.sessions[Host], A, motion);
    const auto forwarded = take(net.sessions[Host]);
    require(forwarded.peer == B && !forwarded.reliable && forwarded.bytes.size() == 39,
            "host forwards only to the same-map guest");
    require(!net.sessions[Host].next_packet(), "guest does not receive an echo");
    const auto host_pose = peer_pose(net.sessions[Host], A);
    require(host_pose.x == 45.125f, "host preserves raw position precision");
    require(host_pose.velocity.x == 119.25f && host_pose.velocity.y == -41.125f &&
            host_pose.velocity.z == 200.5f, "host preserves raw signed velocity");
    const auto remote = visible(net.sessions[Host], A);
    require(remote && remote->appearance != 0 && remote->sequence == 1,
            "renderer sees the appearance and latest motion sequence");

    net.sessions[A].update(sample(First, 53, {160, -60, 400}), 134);
    deliver(net.sessions[Host], A, take(net.sessions[A]));
    take(net.sessions[Host]); // Drop the latest motion snapshot.
    net.sessions[A].update(sample(First, 53, {160, -60, 400}), 334);
    const auto settled = take(net.sessions[A]);
    require(settled.reliable, "settlement uses one reliable message");
    deliver(net.sessions[Host], A, settled);
    net.flush();
    const auto final_pose = peer_pose(net.sessions[B], A);
    require(final_pose.x == 53, "reliable settlement heals a lost final snapshot");
    require(final_pose.velocity.x == 0 && final_pose.velocity.y == 0 && final_pose.velocity.z == 0,
            "settlement clears momentum");
    deliver(net.sessions[B], Host, forwarded);
    require(peer_pose(net.sessions[B], A).x == 53, "late unreliable snapshot leaves a settled pose intact");
    net.sessions[A].update(sample(First, 53, {160, -60, 400}), 10'000);
    require(!net.sessions[A].next_packet(), "idle sends no recurring state");

    net.sessions[A].update(sample(Second, 19), 10'100);
    require(net.sessions[A].visible_remotes().empty(), "travel clears the guest view immediately");
    net.flush();
    require(!visible(net.sessions[Host], A) && !visible(net.sessions[B], A), "departure hides both old-map replicas");
    require(visible(net.sessions[A], C).has_value() && peer_pose(net.sessions[C], A).x == 19,
            "host relays visibility between matching guests on a map the host is not in");
    deliver(net.sessions[B], Host, forwarded);
    require(!visible(net.sessions[B], A), "late snapshots cannot respawn a departed player");
    net.sessions[A].update(std::nullopt, 10'200);
    net.flush();
    require(!visible(net.sessions[C], A), "unloaded gameplay retires the previous appearance");
}

// Adds one synthetic stock supporter in the same layout used by the local game capture.
CompanionSample companion(std::uint16_t id, std::uint32_t instance, float x) {
    auto assets = std::make_shared<CharacterAppearance>();
    assets->meshes[0] = "/Game/MadeInAbyss/Characters/Test/SK_Supporter.SK_Supporter";
    return {id, instance, sample(First, x).pose, 0, std::move(assets)};
}

// Verifies reliable admission, campaign routing, replacement and retirement of stock Party slots.
void shares_stock_companions() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& observer = net.sessions[B];
    auto& other = net.sessions[C];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    auto host_player = here;
    host_player.companions[1] = companion(2, 1, 70);
    auto joined = here;
    joined.companions[0] = companion(1, 1, 120);
    joined.companions[3] = companion(150, 2, 130); // An audited named-only stock actor.
    auto another_campaign = here;
    another_campaign.campaign = Campaign::hello;
    host.update(host_player, 0);
    owner.update(joined, 0);
    require(!owner.next_packet(), "a stationary supporter can be captured before guest admission");
    observer.update(here, 0);
    other.update(another_campaign, 0);
    net.flush();

    const auto remote = visible(observer, A);
    require(remote && remote->companions[0].stock_id == 1 && remote->companions[3].stock_id == 150 &&
            remote->companions[0].pose.x == 120 && remote->companions[0].assets &&
            *remote->companions[0].assets == *joined.companions[0].assets && visible(host, A)->companions[3].stock_id == 150,
            "admission publishes the stationary stock occupants and their exact appearance");
    require(visible(owner, Host)->companions[1].stock_id == 2 && !visible(owner, A) &&
            !visible(other, A) && !visible(other, Host),
            "the host owns its supporters and relays without echo or cross-campaign publication");

    joined.companions[0] = companion(1, 3, 150);
    owner.update(joined, 25);
    const auto replacement = take(owner);
    require(replacement.reliable && !owner.next_packet(), "a slot replacement is one reliable descriptor");
    auto malformed = replacement;
    malformed.bytes[10] = 255;
    malformed.bytes[11] = 255; // Outside the bounded stock ID envelope.
    deliver(host, A, malformed);
    malformed = replacement;
    malformed.reliable = false;
    deliver(host, A, malformed);
    require(visible(host, A)->companions[0].instance == 1 && !host.next_packet(), "host rejects unsupported or unreliable descriptors");
    deliver(host, A, replacement);
    const auto forwarded = take(host);
    require(forwarded.peer == B && forwarded.reliable && !host.next_packet(), "the owner's roster update only targets its viewer");
    deliver(observer, C, forwarded);
    require(visible(observer, A)->companions[0].instance == 1, "a different guest cannot spoof the host's roster");
    deliver(observer, Host, forwarded);
    require(visible(observer, A)->companions[0].instance == 3, "the same stock supporter can occupy a new lifetime in the same slot");

    joined.companions[3] = {};
    owner.update(joined, 26);
    net.flush();
    require(!visible(observer, A)->companions[3].stock_id, "a reliable slot clear retires the old actor");
    joined.campaign = Campaign::hello;
    owner.update(joined, 30);
    net.flush();
    require(!visible(observer, A) && !visible(host, A) && visible(other, A) &&
            visible(other, A)->companions[0].instance == 3, "campaign-only travel clears old viewers and baselines new viewers");
    deliver(observer, Host, forwarded);
    require(!visible(observer, A), "a retired player's appearance cannot bring back old slots");

    joined.map = Second;
    owner.update(joined, 40);
    net.flush();
    require(!visible(other, A), "owner travel retires the entire companion roster");
    joined.map = First;
    joined.campaign = Campaign::deep;
    owner.update(joined, 50);
    net.flush();
    require(visible(observer, A)->companions[0].instance == 3, "same-map reentry sends stationary slots again");
    owner.on_peer_left(Host);
    host.on_peer_left(A);
    net.flush();
    require(!visible(observer, A), "owner disconnect removes its companion visuals with its player");
    owner.on_peer_joined(Host);
    host.on_peer_joined(A);
    net.flush();
    require(visible(observer, A)->companions[0].instance == 3, "same-map reconnect reestablishes the owner's complete baseline");
}

// Verifies independent 20 Hz companion poses, unreliable replay filtering and reliable settling.
void streams_stock_companion_motion() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& observer = net.sessions[B];
    auto player = sample(First);
    player.companions[0] = companion(1, 1, 120);
    host.update(sample(First), 0);
    owner.update(player, 0);
    observer.update(sample(First), 0);
    net.flush();

    auto& follower = player.companions[0];
    follower.pose.x = 155;
    follower.pose.velocity.x = 180;
    owner.update(player, 49);
    require(!owner.next_packet(), "companion movement has its own 20 Hz budget");
    player.pose.x = 10;
    owner.update(player, 50);
    const auto dropped = take(owner);
    const auto player_pose = take(owner);
    require(!dropped.reliable && dropped.bytes.size() == 40 && !player_pose.reliable && player_pose.bytes.size() == 35,
            "stock supporter poses carry no outfit data and queue independently from player motion");
    deliver(host, A, player_pose);
    net.flush();
    require(visible(observer, A)->pose.x == 10 && visible(observer, A)->companions[0].pose.x == 120,
            "player movement does not disturb the separate supporter baseline");

    follower.pose.x = 179;
    owner.update(player, 100);
    net.flush();
    deliver(host, A, dropped);
    require(visible(host, A)->companions[0].pose.x == 179 && !host.next_packet() &&
            visible(observer, A)->companions[0].pose.velocity.x == 180 && visible(observer, A)->companions[0].sequence == 2,
            "the next best-effort pose repairs loss and a replay cannot move the supporter backwards");

    follower.pose.x = 180;
    follower.pose.velocity = {};
    owner.update(player, 150);
    const auto settled = take(owner);
    require(settled.reliable && settled.bytes.size() == 40, "the last exact supporter pose settles reliably");
    net.flush(); // A possible separate player position settlement is independent.
    deliver(host, A, settled);
    net.flush();
    require(visible(observer, A)->companions[0].pose.x == 180 && !visible(observer, A)->companions[0].pose.velocity.x,
            "reliable settlement preserves the final pose and ends prediction");
    owner.update(player, 400);
    net.flush();
    owner.update(player, 450);
    require(!owner.next_packet(), "stationary supporters send no per-frame traffic");
}

// Checks independent per-slot ordering, reliable repair, and coalescing under backpressure.
void sparse_companion_motion() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto player = sample(First);
    player.companions[0] = companion(1, 1, 120);
    player.companions[1] = companion(2, 2, 130);
    player.companions[2] = companion(3, 3, 140);
    player.companions[3] = companion(4, 4, 150);
    host.update(sample(First), 0);
    viewer.update(sample(First), 0);
    owner.update(player, 0);
    net.flush();

    auto& first = player.companions[0];
    auto& last = player.companions[3];
    last.pose.x = 175;
    last.pose.velocity.x = 100;
    owner.update(player, 50);
    const auto single = take(owner);
    require(single.bytes.size() == 40 && single.bytes[5] == 8 && !single.reliable && !owner.next_packet(),
            "one moving slot out of four carries only one guest pose");
    auto invalid = single;
    invalid.bytes[5] = 16;
    deliver(host, A, invalid);
    invalid = single;
    invalid.bytes.pop_back();
    deliver(host, A, invalid);
    require(!host.next_packet() && visible(host, A)->companions[3].pose.x == 150,
            "unknown slots and truncated motion never mutate an accepted pose");
    deliver(host, A, single);
    const auto relay = take(host);
    require(relay.peer == B && relay.bytes.size() == 52 && relay.bytes[17] == 8 && !host.next_packet(),
            "the relay preserves the sparse mask and suppresses sender echo");
    deliver(viewer, Host, relay);

    first.pose.x = 190;
    last.pose.x = 210;
    owner.update(player, 100);
    const auto both = take(owner);
    require(both.bytes.size() == 74 && both.bytes[5] == 9, "two moved slots share one header");
    auto truncated = both;
    truncated.bytes.pop_back();
    deliver(host, A, truncated);
    require(!host.next_packet() && visible(host, A)->companions[0].pose.x == 120,
            "malformed second row leaves the first row untouched");
    last.pose.x = 220;
    owner.update(player, 150);
    deliver(host, A, take(owner));
    net.flush();
    deliver(host, A, both);
    const auto late = take(host);
    require(late.bytes.size() == 52 && late.bytes[17] == 1,
            "an out-of-order packet relays just its previously unseen slot");
    deliver(viewer, Host, late);
    deliver(host, A, both);
    require(!host.next_packet() && visible(viewer, A)->companions[0].pose.x == 190 &&
            visible(viewer, A)->companions[3].pose.x == 220, "a late companion update cannot roll back another slot");

    first.pose.x = 200;
    owner.update(player, 200);
    last.pose.x = 250;
    owner.update(player, 250);
    const auto merged = take(owner);
    require(merged.bytes[5] == 9 && !owner.next_packet(), "coalescing retains unsent rows for different companions");
    // Lose the merged packet. The first follower is now stationary with zero velocity.
    last.pose.x = 265;
    owner.update(player, 400);
    const auto repair = take(owner);
    const auto moving = take(owner);
    require(repair.reliable && repair.bytes[5] == 1 && !moving.reliable && moving.bytes[5] == 8,
            "one final pose is repaired reliably while the other slot continues moving");
    deliver(host, A, repair);
    deliver(host, A, moving);
    net.flush();
    const auto repaired = visible(viewer, A);
    require(repaired && repaired->companions[0].pose.x == 200 && repaired->companions[3].pose.x == 265 &&
            repaired->companions[1].sequence == 0, "independent repair leaves untouched followers unchanged");

    last.pose.x = 320;
    owner.update(player, 450);
    const auto retired = take(owner);
    last = companion(4, 9, 500);
    owner.update(player, 500);
    net.flush();
    deliver(host, A, retired);
    require(!host.next_packet() && visible(host, A)->companions[3].pose.x == 500,
            "an old slot revision cannot move the newly supplied occupant");
    first.pose.x = 320;
    last.pose.x = 520;
    owner.update(player, 550);
    const auto mixed = take(owner);
    require(mixed.bytes[5] == 9, "two slots are in flight before one leaves");
    last = {};
    owner.update(player, 600);
    net.flush();
    deliver(host, A, retired);
    require(!host.next_packet() && !visible(host, A)->companions[3].stock_id, "a vacant slot rejects stale movement");
    deliver(host, A, mixed);
    net.flush();
    const auto after_removal = visible(viewer, A);
    require(after_removal && after_removal->companions[0].pose.x == 320 && !after_removal->companions[3].stock_id,
            "reordered slot removal does not discard an unrelated follower's newest pose");
}

// Companion cosmetics and gait change independently of the unreliable pose.
void shares_companion_appearance() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto& late = net.sessions[C];
    auto player = sample(First);
    auto& follower = player.companions[0];
    follower = companion(9, 1, 100);
    auto outfit = std::make_shared<CharacterAppearance>(*follower.assets);
    outfit->meshes[static_cast<std::size_t>(MeshSlot::glasses)] =
        "/Game/MadeInAbyss/Characters/0010Riko/Meshes/SK_0010_Glasses.SK_0010_Glasses";
    outfit->meshes[static_cast<std::size_t>(MeshSlot::headlamp)] =
        "/Game/MadeInAbyss/Characters/Seeker/Meshes/Hat/SK_3301Headlamp_OFF.SK_3301Headlamp_OFF";
    outfit->meshes[static_cast<std::size_t>(MeshSlot::whistle)] =
        "/Game/MadeInAbyss/Characters/Seeker/Meshes/Whistle/SK_4307Whistle.SK_4307Whistle";
    follower.assets = outfit;
    const auto idle = std::make_shared<const std::string>("Seeker/BlendSpaces/Default/BS_Seeker_M_IdleWalkRun");
    follower.locomotion = idle;
    host.update(sample(First), 0);
    owner.update(player, 0);
    viewer.update(sample(First), 0);
    late.update(sample(Second), 0);
    net.flush();
    const auto first = visible(viewer, A)->companions[0];
    require(first.locomotion && *first.locomotion == *idle && *first.assets == *outfit &&
            !visible(late, A), "the current companion outfit and stance arrive only in the same map");
    follower.locomotion = std::make_shared<const std::string>("Seeker/BlendSpaces/Machete/BS_Seeker_M_Machete_IdleWalkRun");
    owner.update(player, 10);
    const auto blend = take(owner);
    require(blend.reliable && !owner.next_packet() && blend.bytes.size() == 15 + follower.locomotion->size(),
            "one stock stance change sends one reliable key");
    auto invalid = blend;
    invalid.bytes.back() = '.';
    deliver(host, A, invalid);
    invalid = blend;
    invalid.reliable = false;
    deliver(host, A, invalid);
    require(!host.next_packet() && *visible(host, A)->companions[0].locomotion == *idle,
            "malformed or unreliable stances leave the previous blend intact");
    deliver(host, A, blend);
    net.flush();
    require(*visible(viewer, A)->companions[0].locomotion == *follower.locomotion, "host relays the active AI stance");
    follower.locomotion = std::make_shared<const std::string>(*follower.locomotion);
    owner.update(player, 11);
    require(!owner.next_packet(), "unchanged blend and worn items never repeat");
    follower.pose.x += 9;
    owner.update(player, 50);
    const auto movement = take(owner);
    require(!movement.reliable && movement.bytes.size() == 40, "gear and gait add no pose bytes");
    deliver(host, A, movement);
    late.update(sample(First), 51);
    net.flush();
    const auto joined = visible(late, A)->companions[0];
    require(joined.locomotion && *joined.locomotion == *follower.locomotion && *joined.assets == *outfit,
            "the current companion gear and stance reach late viewers");
    follower.locomotion.reset();
    owner.update(player, 52);
    net.flush();
    deliver(host, A, blend);
    require(!visible(viewer, A)->companions[0].locomotion && !host.next_packet(), "a stale blend cannot revive a cleared stance");

    auto bow = std::make_shared<HeldItemAppearance>();
    bow->mesh = "/Game/MadeInAbyss/Items/4389Bow/SK_4389Bow.SK_4389Bow";
    bow->socket = "WeaponSocketL";
    bow->skeletal = true;
    auto child = std::make_shared<HeldItemAppearance>();
    child->mesh = "/Game/MadeInAbyss/Items/3201Arrow/S_3201Arrow.S_3201Arrow";
    child->socket = "MuzzleSocket";
    follower.held_item = bow;
    follower.attachment = child;
    owner.update(player, 61);
    const auto equipped = take(owner);
    require(equipped.reliable && !owner.next_packet(), "equipped item and its visible child form one event");
    auto partial = equipped;
    partial.bytes.pop_back();
    deliver(host, A, partial);
    require(!visible(host, A)->companions[0].held_item && !host.next_packet(), "a partial attachment rejects the whole event");
    deliver(host, A, equipped);
    net.flush();
    const auto drawn = visible(viewer, A)->companions[0];
    require(drawn.held_item && *drawn.held_item == *bow && drawn.attachment && *drawn.attachment == *child,
            "the second visual follows the same authenticated slot as its parent");
    follower.attachment.reset();
    owner.update(player, 70);
    net.flush();
    const auto released = visible(viewer, A)->companions[0];
    require(released.held_item && !released.attachment, "clearing a transient child preserves its parent");
}

// Carries one stock held tool on its owner's authenticated slot without changing movement packets.
void shares_stock_companion_tools() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto& outsider = net.sessions[C];
    auto deep = sample(First);
    deep.campaign = Campaign::deep;
    auto hello = deep;
    hello.campaign = Campaign::hello;
    auto controlled = deep;
    auto pick = std::make_shared<HeldItemAppearance>();
    pick->mesh = "/Game/MadeInAbyss/Items/4396Pickel/S_4396Pickel.S_4396Pickel";
    pick->socket = "Hand_R";
    pick->location = {2.5f, 11.0f, -5.0f};
    auto& follower = controlled.companions[0];
    follower = companion(2, 1, 130);
    follower.held_item = pick;
    host.update(deep, 0);
    owner.update(controlled, 0);
    viewer.update(deep, 0);
    outsider.update(hello, 0);
    net.flush();
    require(visible(host, A)->companions[0].held_item && visible(viewer, A)->companions[0].held_item &&
            *visible(viewer, A)->companions[0].held_item == *pick && !visible(outsider, A),
            "an equipped companion is visible on first admission only in the owner's campaign");

    auto sword = std::make_shared<HeldItemAppearance>(*pick);
    sword->mesh = "/Game/MadeInAbyss/Items/4403Machete/S_4403Machete.S_4403Machete";
    sword->rotation = {0, 80, -10};
    follower.held_item = sword;
    owner.update(controlled, 20);
    const auto changed = take(owner);
    require(changed.reliable && !owner.next_packet(), "a tool change produces a single reliable detail");
    auto malformed = changed;
    malformed.bytes.push_back(123);
    deliver(host, A, malformed);
    auto unreliable = changed;
    unreliable.reliable = false;
    deliver(host, A, unreliable);
    require(!host.next_packet() && *visible(host, A)->companions[0].held_item == *pick,
            "bad or unreliable details cannot replace held tools");
    deliver(host, A, changed);
    const auto relayed = take(host);
    require(relayed.peer == B && relayed.reliable && !host.next_packet(), "tool details relay only to matching viewers and never echo");
    deliver(viewer, C, relayed);
    require(*visible(viewer, A)->companions[0].held_item == *pick, "another guest cannot impersonate the host");
    deliver(viewer, Host, relayed);
    require(*visible(viewer, A)->companions[0].held_item == *sword, "the authenticated owner changes only its companion tool");

    follower.held_item = std::make_shared<HeldItemAppearance>(*sword);
    owner.update(controlled, 21);
    require(!owner.next_packet(), "equivalent gear does not resend");
    follower.pose.x += 8;
    owner.update(controlled, 50);
    const auto motion = take(owner);
    require(!motion.reliable && motion.bytes.size() == 40 && !owner.next_packet(), "the active companion tool adds no pose bytes");
    deliver(host, A, motion);
    net.flush();
    outsider.update(deep, 51);
    net.flush();
    require(visible(outsider, A)->companions[0].held_item && *visible(outsider, A)->companions[0].held_item == *sword,
            "late viewers get the current tool without a new equipment change");

    follower.held_item.reset();
    owner.update(controlled, 52);
    const auto clear = take(owner);
    require(clear.reliable && clear.bytes.size() == 14 && !owner.next_packet(), "clearing the tool sends an empty reliable detail");
    deliver(host, A, clear);
    net.flush();
    deliver(host, A, changed);
    deliver(viewer, Host, relayed);
    require(!host.next_packet() && !visible(viewer, A)->companions[0].held_item &&
            !visible(outsider, A)->companions[0].held_item, "an older revision cannot revive a cleared tool");

    ++follower.instance;
    owner.update(controlled, 53);
    net.flush();
    deliver(host, A, changed);
    deliver(viewer, Host, relayed);
    require(!host.next_packet() && visible(viewer, A)->companions[0].instance == 2 &&
            !visible(viewer, A)->companions[0].held_item, "an old occupant's tool cannot bind to a replacement in the same slot");
}

// Publishes each companion's measured stock collision with its reliable slot baseline only.
void shares_stock_companion_capsules() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto player = sample(First);
    auto& follower = player.companions[0];
    follower = companion(2, 1, 130);
    const CompanionCapsule stock{35.0f, 62.0f, {4.5f, -1.25f, 62.0f}};
    follower.capsule = stock;
    host.update(sample(First), 0);
    owner.update(player, 0);
    viewer.update(sample(Second), 0);
    net.flush();
    require(visible(host, A)->companions[0].capsule == stock && !visible(viewer, A),
            "the host accepts measured dimensions and keeps them in the owner world");
    viewer.update(sample(First), 1);
    net.flush();
    require(visible(viewer, A)->companions[0].capsule == stock, "a late viewer gets the exact stock center offset");

    follower.capsule->half_height = 64.0f;
    owner.update(player, 2);
    const auto shape = take(owner);
    require(shape.reliable && !owner.next_packet(), "a shape change sends one independent reliable baseline");
    constexpr std::size_t ShapeFlag = 46; // After slot identity and initial pose in the guest descriptor.
    auto malformed = shape;
    malformed.bytes[ShapeFlag] = 2;
    deliver(host, A, malformed);
    malformed = shape;
    std::fill_n(malformed.bytes.begin() + ShapeFlag + 1, 4, std::uint8_t{0}); // Invalid radius of zero.
    deliver(host, A, malformed);
    require(visible(host, A)->companions[0].capsule == stock && !host.next_packet(), "malformed geometry cannot change the active slot");
    deliver(host, A, shape);
    net.flush();
    require(visible(viewer, A)->companions[0].capsule == follower.capsule, "valid refreshed dimensions reach the viewer");

    follower.pose.x += 5;
    owner.update(player, 50);
    const auto move = take(owner);
    require(!move.reliable && move.bytes.size() == 40, "movement carries no collision dimensions");
    deliver(host, A, move);
    net.flush();
    require(visible(viewer, A)->companions[0].capsule == follower.capsule, "ordinary movement preserves the reliable shape");

    follower.capsule->offset[0] = std::numeric_limits<float>::quiet_NaN();
    owner.update(player, 51);
    net.flush();
    require(!visible(viewer, A)->companions[0].capsule && visible(viewer, A)->companions[0].instance == 1,
            "invalid local measurements omit the blocker while preserving the companion visual");
    follower = {};
    owner.update(player, 52);
    const auto removed = take(owner);
    require(removed.reliable && removed.bytes.size() == 12, "slot removal keeps its short reliable format");
    deliver(host, A, removed);
    net.flush();
    require(!visible(viewer, A)->companions[0].stock_id, "vacating a slot clears its geometry");
}

// A stop takes the next send slot even if its final position has changed.
void sends_a_prompt_stop() {
    Network net{A, B};
    net.sessions[Host].update(sample(First), 0);
    net.sessions[A].update(sample(First), 0);
    net.sessions[B].update(sample(First), 0);
    net.flush();

    net.sessions[A].update(sample(First, 10, {200, 0, 0}), 17);
    net.flush();
    require(peer_pose(net.sessions[B], A).velocity.x == 200, "forwarded motion carries velocity");

    auto stopped = sample(First, 16);
    stopped.pose.stride = {0.6f, 1.25f}; // A door prompt can leave the graph one frame behind the pawn.
    net.sessions[A].update(stopped, 33);
    require(!net.sessions[A].next_packet(), "stop still obeys the send limit");
    net.sessions[A].update(stopped, 34);
    const auto stop = take(net.sessions[A]);
    require(stop.reliable, "stop takes the next send slot reliably");
    deliver(net.sessions[Host], A, stop);
    net.flush();
    const auto final_pose = peer_pose(net.sessions[B], A);
    require(final_pose.x == 16 && final_pose.velocity.x == 0, "peer sees stopped authoritative pose");
    require(final_pose.stride.speed == 0, "stopping clears a stale graph stride");

    net.sessions[A].update(stopped, 400);
    require(!net.sessions[A].next_packet(), "stop does not repeat while idle");
}

// Only a change of stock BlendSpace needs a reliable update. Reversals fit the regular pose.
void replicates_player_stride() {
    Network net{A, B};
    auto& owner = net.sessions.at(A);
    auto& host = net.sessions.at(Host);
    auto& viewer = net.sessions.at(B);
    auto player = sample(First);
    for (auto& entry : net.sessions) entry.second.update(player, 0);
    net.flush();

    for (const auto key : {"Default/BS_Seeker_F_IdleWalkRun_Bkpk", "Default/BS_Seeker_F_IdleRun"}) {
        player.locomotion_animation = std::make_shared<const std::string>(key);
        owner.update(player, 1);
        const auto detail = take(owner);
        require(detail.reliable && !owner.next_packet(), "a new ground blend sends one reliable detail");
        auto invalid = detail;
        invalid.bytes.back() = 'X'; // Neither suffix is a stock blend name after this edit.
        deliver(host, A, invalid);
        require(!host.next_packet(), "the host rejects an invalid blend key");
        deliver(host, A, detail);
        const auto forwarded = take(host);
        require(forwarded.reliable && forwarded.peer == B && !host.next_packet(), "one reliable blend per viewer");
        deliver(viewer, Host, forwarded);
        const auto remote = visible(viewer, A);
        require(remote && remote->locomotion_animation && *remote->locomotion_animation == key,
                "the viewer keeps the authored blend key");
    }

    auto invalid_action = std::make_shared<ActionAnimation>();
    invalid_action->asset = *player.locomotion_animation;
    invalid_action->instance = 1;
    invalid_action->clip_end = 1.0f;
    player.action_animation = invalid_action;
    player.locomotion_animation = std::make_shared<const std::string>("Default/../BS_Seeker_F_IdleRun");
    owner.update(player, 2);
    require(!owner.next_packet(), "relative traversal and blend keys in action slots are rejected");
    player.action_animation.reset();
    player.locomotion_animation = std::make_shared<const std::string>("Default/BS_Seeker_F_IdleRun");

    for (const float direction : {1.0f, -1.0f}) {
        player.pose.x = 8.0f * direction;
        player.pose.yaw = 137.456f * direction;
        player.pose.velocity.x = 240.0f * direction;
        player.pose.stride = direction > 0 ? Stride{0.5f, 1.34f} : Stride{0.25f, 0.75f};
        owner.update(player, direction > 0 ? 17 : 34);
        const auto motion = take(owner);
        require(!motion.reliable && motion.bytes.size() == 35 && !owner.next_packet(), "stride adds no guest traffic");
        deliver(host, A, motion);
        const auto forwarded = take(host);
        require(!forwarded.reliable && forwarded.peer == B && forwarded.bytes.size() == 39 && !host.next_packet(),
                "a reversal fits the existing forwarded pose");
        deliver(viewer, Host, forwarded);
        for (const auto* endpoint : {&host, &viewer}) {
            const auto pose = peer_pose(*endpoint, A);
            require(std::abs(std::remainder(pose.yaw - 137.46f * direction, 360.0f)) < 0.001f &&
                    pose.velocity.x == player.pose.velocity.x, "heading rounds to hundredths without changing velocity");
            require(std::abs(pose.stride.speed - (direction > 0 ? 128.0f : 64.0f) / 255.0f) < 0.0001f &&
                    pose.stride.rate == (direction > 0 ? 86.0f : 48.0f) / 64.0f, "host and viewer decode the same stride");
        }
    }
}

// A wall climber or vine rider does not need an installed rope or a locomotion clip.
void shares_raid_traversal() {
    Network net{A, B};
    auto& host = net.sessions.at(Host);
    auto& rider = net.sessions.at(A);
    auto& viewer = net.sessions.at(B);
    auto here = sample(First);
    here.campaign = Campaign::deep;
    here.level = 5;
    here.health = PlayerHealth{50, 100};
    here.raid_clock = 300.f;
    for (auto& entry : net.sessions) entry.second.update(here, 0);
    net.flush();
    host.update_enemies({First, {}}, 0);
    net.flush();
    auto climb = here;
    climb.raid_traversal = true;
    rider.update(climb, 1);
    const auto claim = take(rider);
    auto malformed = claim;
    malformed.bytes.push_back(1);
    deliver(host, A, malformed);
    require(claim.reliable && !visible(host, A)->raid_traversal, "malformed traversal detail rejected");
    deliver(host, A, claim);
    net.flush();
    const auto at = visible(host, A);
    require(at && at->raid_traversal && !at->rope_anchor && !at->locomotion_animation &&
            visible(viewer, A)->raid_traversal && !visible(viewer, Host)->raid_traversal,
            "climbing is local to one rider and cannot create a rope grip");
    viewer.update(sample(Second), 20);
    net.flush();
    viewer.update(here, 40);
    net.flush();
    require(visible(viewer, A)->raid_traversal, "late viewer receives a clipless climbing state");
    host.update(here, 1000);
    require(visible(host, A)->raid_seconds == 0.f, "a paused raid clock gives no time to the rider");
    here.raid_clock += 1.f;
    host.update(here, 2000);
    net.flush();
    require(visible(host, A)->raid_seconds == 1.f, "only enabled map time counts for the living rider");
    rider.update(here, 2001);
    net.flush();
    require(!visible(host, A)->raid_traversal && !visible(viewer, A)->raid_traversal,
            "ending a climb clears the state even when both clips are empty");
}

// Tunnel clips can keep the native low-walk capsule. Only the reliable loop may select this offset.
void replicates_retained_crawl_height() {
    const auto loop = [](const std::string& name) {
        return std::make_shared<const std::string>("/Game/MadeInAbyss/Characters/Seeker/Animations/Default/" + name + "." + name);
    };
    for (const auto* suffix : {"Idle", "Fwd_Crawl", "Bwd_Crawl", "Fwd_Crawl_TurnLt", "Fwd_Crawl_TurnRt",
                               "Bwd_Crawl_TurnLt", "Bwd_Crawl_TurnRt"}) {
        require(stock_crawl_loop(*loop(std::string("A_Seeker_C_Crouch_") + suffix)), "stock crawl sample accepted");
    }
    Network net{A, B};
    auto& owner = net.sessions.at(A);
    auto& host = net.sessions.at(Host);
    auto& viewer = net.sessions.at(B);
    auto player = sample(First);
    for (auto& entry : net.sessions) entry.second.update(player, 0);
    net.flush();
    player.locomotion_animation = loop("A_Seeker_C_Crouch_Idle");
    owner.update(player, 1);
    const auto plain = take(owner);
    deliver(host, A, plain);
    const auto relay = take(host);
    deliver(viewer, Host, relay);
    require(plain.reliable && !visible(viewer, A)->crawl_at_middle_waist, "ordinary crawl uses the short legacy detail");

    player.crawl_at_middle_waist = true;
    owner.update(player, 2);
    const auto retained = take(owner);
    auto expected = plain.bytes;
    expected.push_back(1);
    require(retained.reliable && retained.bytes == expected && !owner.next_packet(), "stance alone sends one reliable marker");
    for (const auto* name : {"A_Seeker_C_Crouch_To_Idle", "A_Seeker_C_Crouch_Light_On_Off", "A_Seeker_C_Crouch_Idle_X",
                             "A_Seeker_C_Pickel_MidWaist_Idle", "A_Seeker_C_Idle"}) {
        auto invalid = retained;
        const auto path = loop(name);
        invalid.bytes.resize(plain.bytes.size() - player.locomotion_animation->size() - 1);
        invalid.bytes.push_back(static_cast<std::uint8_t>(path->size()));
        invalid.bytes.insert(invalid.bytes.end(), path->begin(), path->end());
        invalid.bytes.push_back(1);
        deliver(host, A, invalid);
        require(!stock_crawl_loop(*path) && !host.next_packet(), "marker rejected outside the stock crawl BlendSpace");
    }
    for (const auto marker : {0, 2, 255}) {
        auto bad = retained;
        bad.bytes.back() = static_cast<std::uint8_t>(marker);
        deliver(host, A, bad);
        auto bad_relay = relay;
        bad_relay.bytes.push_back(static_cast<std::uint8_t>(marker));
        deliver(viewer, Host, bad_relay);
    }
    auto trailing = retained;
    trailing.bytes.push_back(1);
    deliver(host, A, trailing);
    require(!host.next_packet() && !visible(host, A)->crawl_at_middle_waist && !visible(viewer, A)->crawl_at_middle_waist &&
            *visible(host, A)->locomotion_animation == *player.locomotion_animation, "bad markers cannot partially change a loop");
    deliver(host, A, retained);
    net.flush();
    require(visible(host, A)->crawl_at_middle_waist && visible(viewer, A)->crawl_at_middle_waist,
            "same clip keeps the native low capsule on both receivers");
    owner.update(player, 3);
    require(!owner.next_packet(), "the retained stance is not repeated");
    viewer.update(sample(Second), 4);
    net.flush();
    viewer.update(sample(First), 5);
    net.flush();
    require(visible(viewer, A)->crawl_at_middle_waist, "late appearance includes the retained stance");
    player.pose.velocity.x = 100;
    player.pose.x += 8;
    owner.update(player, 17);
    const auto motion = take(owner);
    require(!motion.reliable && motion.bytes.size() == 35 && !owner.next_packet(), "crawl stance adds no movement bytes");
    deliver(host, A, motion);
    const auto forwarded = take(host);
    require(!forwarded.reliable && forwarded.bytes.size() == 39 && !host.next_packet(), "relay movement size unchanged");
    deliver(viewer, Host, forwarded);
    require(visible(viewer, A)->crawl_at_middle_waist && peer_pose(viewer, A) == player.pose, "visual stance leaves the pawn pose intact");
    player.crawl_at_middle_waist = false;
    owner.update(player, 18);
    const auto reverted = take(owner);
    require(reverted.reliable && reverted.bytes == plain.bytes, "same clip reverts with the original detail");
    deliver(host, A, reverted);
    net.flush();
    require(!visible(host, A)->crawl_at_middle_waist && !visible(viewer, A)->crawl_at_middle_waist,
            "same clip reverts the retained height");
    player.crawl_at_middle_waist = true;
    owner.update(player, 19);
    net.flush();
    player.locomotion_animation.reset();
    owner.update(player, 20);
    net.flush();
    require(!visible(viewer, A)->crawl_at_middle_waist && !visible(viewer, A)->locomotion_animation,
            "an explicit clear also clears the stance");
    player.locomotion_animation = loop("A_Seeker_C_Idle");
    host.update(player, 21);
    net.flush();
    require(!visible(viewer, Host)->crawl_at_middle_waist && visible(viewer, Host)->locomotion_animation,
            "a stale local flag is suppressed for upright loops");
}

// A full second of available motion uses 60 slots without accumulating rounding drift.
void sends_sixty_movement_updates_per_second() {
    Network net{A};
    net.sessions[A].update(sample(First), 0);
    net.flush();

    int updates = 0;
    for (std::uint64_t now_ms = 1; now_ms <= 1000; ++now_ms) {
        net.sessions[A].update(sample(First, static_cast<float>(now_ms)), now_ms);
        if (net.sessions[A].next_packet()) {
            require(!take(net.sessions[A]).reliable, "continuous motion uses unreliable updates");
            ++updates;
        }
    }
    require(updates == 60, "continuous motion sends 60 updates per second without drift");
}

// Travel keeps the last playable checkpoint. Rejoin publishes only after restoration.
void restores_last_playable_location() {
    Network net{A};
    auto destination = sample(Second, 130, {300, 0, 0});
    destination.level = 4;
    destination.campaign = Campaign::deep;
    net.sessions[A].update(destination, 0);
    net.flush();
    net.sessions[A].update(std::nullopt, 20);
    net.flush();

    const auto saved = net.sessions[Host].checkpoints();
    require(saved.size() == 1 && saved[0].first == A, "host associates a checkpoint with the authenticated guest");
    const auto checkpoint = saved[0].second;
    require(checkpoint.map == Second && checkpoint.level == 4 && checkpoint.campaign == Campaign::deep &&
            checkpoint.pose.x == 130 && checkpoint.pose.velocity.x == 0,
            "leaving the map preserves the last playable location without velocity");

    net.sessions[Host].on_peer_left(A);
    net.sessions[A].reset(SessionRole::guest, A);
    net.sessions[A].on_peer_joined(Host);
    net.sessions[Host].on_peer_joined(A, checkpoint);
    net.sessions[A].update(sample(First, 2), 30);
    require(!net.sessions[A].next_packet(), "guest waits for host admission");
    net.flush();
    const auto restore = net.sessions[A].take_restore();
    require(restore && restore->map == Second && restore->pose.x == 130, "host sends the saved location on rejoin");
    net.sessions[A].update(sample(First, 12), 60);
    require(!net.sessions[A].next_packet(), "pre-restore gameplay cannot replace the checkpoint");
    require(net.sessions[Host].checkpoints().empty(), "host waits for the actual restored map");
    net.sessions[A].complete_restore(true);
    net.sessions[A].update(destination, 80);
    net.flush();
    require(net.sessions[Host].checkpoints().size() == 1 &&
            net.sessions[Host].checkpoints()[0].second.map == Second, "restored map is published after completion");
}

/// Party controls send reliable destinations only to authenticated guests in the right context.
void checkpoint_during_defeat() {
    for (const bool race : {false,true}) {
        Network net{A, B};
        auto& host = net.sessions[Host];
        auto& guest = net.sessions[A];
        auto& witness = net.sessions[B];
        auto here = sample(First, -12);
        here.campaign = Campaign::deep;
        here.level = 19;
        here.health = PlayerHealth{76,100};
        host.update(here, 0);
        guest.update(here, 0);
        witness.update(here, 0);
        net.flush();
        const PlayerCheckpoint dest{Second, 8, Campaign::deep, sample(Second, 128).pose, PlayerVitals{72,70,15}};
        if (race) require(host.restore_peer(A, dest, true), "restore can race a lethal hit");
        guest.update(std::nullopt, 10, false, false, true);
        net.flush();
        if (!race) {
            auto older = dest;
            older.pose.x = 2;
            require(host.restore_peer(A, older, true) && host.restore_peer(A, dest, true),
                    "a newer selection replaces an older one during defeat");
        }
        host.update(here, 20);
        net.flush();
        require(!guest.take_peer_restore() && guest.take_checkpoint_retry() && !guest.take_checkpoint_retry() &&
                !witness.take_checkpoint_retry(), "only the defeated guest is asked to retry once");
        host.update(here, 42000);
        net.flush();
        require(host.take_peer_restore_results().empty() && !guest.take_checkpoint_retry(),
                "death movie time is outside the checkpoint reply deadline");
        guest.update(here, 42100);
        net.flush();
        const auto pending = guest.take_peer_restore();
        require(pending && pending->reload_world && !pending->teleport && pending->checkpoint.map == Second &&
                pending->checkpoint.level == 8 && pending->checkpoint.pose.x == 128 && pending->checkpoint.vitals &&
                pending->checkpoint.vitals->health == 72, "new living visit receives the selected map and saved character");
        auto there = here;
        there.map = Second;
        there.level = 8;
        there.pose = dest.pose;
        guest.complete_peer_restore(true);
        guest.update(there, 42300);
        net.flush();
        const auto ack = host.take_peer_restore_results();
        require(ack.size()==1 && ack[0].peer==A && ack[0].restored && !guest.take_peer_restore(),
                "defeat recovery ends in one acknowledged restore");
    }
}

void checkpoint_replaces_delegated_world() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto current = sample(First);
    current.level = 19;
    current.campaign = Campaign::deep;
    auto other = current;
    other.map = Second;
    other.level = 11;
    host.update(other, 0);
    owner.update(current, 0);
    viewer.update(current, 0);
    net.flush();
    EnemyView old{First, {{7, std::string(ZariganiBody), current.pose, {831,1200}}}};
    owner.update_enemies(old, 20);
    net.flush();
    require(owner.local_enemy_owner() && viewer.visible_enemies().enemies.size() == 1,
            "a guest has a live world before loading a named checkpoint");
    const PlayerCheckpoint slot{First, current.level, Campaign::deep, current.pose, PlayerVitals{64,25,16}};
    host.replace_world(slot);
    require(host.restore_peer(A, slot, true) && host.restore_peer(B, slot, true), "same-map visitors receive world reloads");
    net.flush();
    for (auto* guest : {&owner,&viewer}) {
        const auto restore = guest->take_peer_restore();
        require(restore && restore->reload_world && !restore->teleport && !restore->same_map_only,
                "a native checkpoint must reload an already occupied map");
        guest->update(current, 40);
    }
    net.flush();
    host.update(current, 55);
    net.flush();
    require(host.local_enemy_owner() && host.visible_enemies().enemies.empty() &&
            host.enemy_restore_seed().enemies.empty(), "old simulator cannot reseed the restored host");
    for (auto* guest : {&owner,&viewer}) {
        guest->complete_peer_restore(true);
        guest->update(current, 70);
    }
    net.flush();
    old.enemies[0].health.current = 1127;
    host.update_enemies(old, 90);
    net.flush();
    for (auto* guest : {&owner,&viewer})
        require(guest->remote_enemy_owner() == Host && guest->visible_enemies().enemies.size() == 1 &&
                guest->visible_enemies().enemies[0].health.current == 1127, "both guests see the restored world roster");
}

void routes_party_teleports_and_slot_restores() {
    constexpr PeerId different_campaign = 5;
    Network net{A, B, C, different_campaign};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& second = net.sessions[B];
    auto& other_map = net.sessions[C];
    auto current = sample(First, 12, {40, 0, 0});
    current.level = 1;
    current.campaign = Campaign::deep;
    auto other = sample(Second, 19);
    other.level = 11;
    other.campaign = Campaign::deep;
    auto incompatible = current;
    incompatible.campaign = Campaign::hello;
    {
        Network isolated{different_campaign};
        auto& leader = isolated.sessions[Host];
        leader.update(current, 30);
        isolated.sessions[different_campaign].update(incompatible, 30);
        isolated.flush();
        require(!leader.request_party_action(PartyAction::bring_all) && !leader.next_packet(),
                "bring all reports failure and queues nothing when every guest is in another campaign");
    }
    host.update(current, 30);
    first.update(current, 30);
    second.update(current, 30);
    other_map.update(other, 30);
    net.sessions[different_campaign].update(incompatible, 30);
    net.flush();

    require(!first.request_party_action(PartyAction::bring, B) && !host.request_party_action(PartyAction::bring, Host) &&
            !host.request_party_action(PartyAction::bring, different_campaign),
            "guest, self and cross-campaign party teleports are rejected");
    require(host.request_party_action(PartyAction::bring, A), "host can teleport one same-map guest");
    const auto target = take(host);
    require(target.peer == A && target.reliable && !host.next_packet(), "selected teleport is a single reliable event");
    deliver(first, B, target);
    deliver(host, A, target);
    auto unreliable = target;
    unreliable.reliable = false;
    deliver(first, Host, unreliable);
    require(!first.take_peer_restore() && !host.next_packet(), "only the authenticated host's reliable command is accepted");
    deliver(first, Host, target);
    const auto moved = first.take_peer_restore();
    require(moved && moved->same_map_only && moved->checkpoint.map == First && moved->checkpoint.pose.x == 12 &&
            moved->checkpoint.pose.velocity.x == 0 && !moved->checkpoint.vitals,
            "teleport uses the host's position without touching the guest's gauges or velocity");
    deliver(first, Host, target);
    require(!first.take_peer_restore(), "replaying an accepted teleport has no effect");

    require(host.request_party_action(PartyAction::bring_all), "host can teleport the party");
    std::set<PeerId> recipients{A, B, C};
    while (!recipients.empty()) {
        const auto command = take(host);
        require(command.reliable && recipients.erase(command.peer) == 1, "each eligible guest receives one reliable teleport");
        deliver(net.sessions.at(command.peer), Host, command);
    }
    require(!host.next_packet(), "party teleport produces exactly three commands");
    net.flush();
    const auto cross_map = other_map.take_peer_restore();
    require(first.take_peer_restore() && second.take_peer_restore() && cross_map && !cross_map->same_map_only &&
            cross_map->checkpoint.map == First && !cross_map->checkpoint.vitals &&
            !net.sessions[different_campaign].take_peer_restore(), "party teleport can travel within the same campaign");
    other_map.complete_peer_restore(true);
    require(!other_map.next_packet(), "an ordinary cross-map teleport sends no named-slot acknowledgment");

    const PlayerCheckpoint saved{Second, other.level, Campaign::deep, other.pose, PlayerVitals{64, 25, 16}};
    const auto checkpoint_for = [&host](PeerId id) -> std::optional<PlayerCheckpoint> {
        for (const auto& [peer, checkpoint] : host.checkpoints()) if (peer == id) return checkpoint;
        return std::nullopt;
    };
    require(checkpoint_for(A).has_value(), "guest has a checkpoint before loading a named slot");
    require(!first.restore_peer(B, saved) && !host.restore_peer(Host, saved) && !host.restore_peer(90, saved),
            "only the host can load a slot for a connected guest");
    auto wrong_campaign = saved;
    wrong_campaign.campaign = Campaign::hello;
    require(!host.restore_peer(A, wrong_campaign), "slot cannot switch the guest campaign");
    require(host.restore_peer(A, saved), "same-campaign slot restore may use a different map");
    require(!checkpoint_for(A), "stale checkpoint stops being writable as soon as a named restore is queued");
    const auto load = take(host);
    auto damaged = load;
    damaged.bytes.pop_back();
    deliver(first, Host, damaged);
    require(!first.take_peer_restore(), "an incomplete slot restore is rejected");
    deliver(first, Host, load);
    const auto restore = first.take_peer_restore();
    require(restore && !restore->reload_world && !restore->same_map_only && restore->checkpoint.map == Second &&
            restore->checkpoint.vitals == saved.vitals && !first.take_restore(),
            "a valid slot restores both saved destination and gauges without touching admission");
    first.complete_peer_restore(true);
    const auto ack = take(first);
    deliver(host, B, ack);
    auto unreliable_ack = ack;
    unreliable_ack.reliable = false;
    deliver(host, A, unreliable_ack);
    require(host.take_peer_restore_results().empty(), "restoration acknowledgment must be reliable and belong to its recipient");
    deliver(host, A, ack);
    deliver(host, A, ack);
    const auto restored = host.take_peer_restore_results();
    require(restored.size() == 1 && restored[0].peer == A && restored[0].restored && !checkpoint_for(A),
            "successful native completion is acknowledged once without exposing a stale checkpoint");
    other.vitals = saved.vitals;
    first.update(other, 60);
    net.flush();
    require(checkpoint_for(A) && checkpoint_for(A)->map == Second && checkpoint_for(A)->vitals == saved.vitals,
            "the fresh reliable map sample and gauges resume saving after successful restore");

    require(host.restore_peer(B, saved), "second guest can attempt the same named checkpoint");
    net.flush();
    require(second.take_peer_restore().has_value(), "second guest receives a separate command");
    second.complete_peer_restore(false);
    second.update(other, 60);
    net.flush();
    const auto failure = host.take_peer_restore_results();
    require(failure.size() == 1 && failure[0].peer == B && !failure[0].restored && !checkpoint_for(B),
            "a failed command cannot be written over by later guest map or vitals packets");

    require(host.restore_peer(A, saved), "a new reliable command is scoped to the current guest visit");
    const auto old_visit = take(host);
    first.update(current, 90);
    first.update(other, 120);
    deliver(first, Host, old_visit);
    require(!first.take_peer_restore(), "travel and return reject an unsent command from the old visit");
    net.flush();
    const auto interrupted = host.take_peer_restore_results();
    require(interrupted.size() == 1 && interrupted[0].peer == A && interrupted[0].interrupted &&
            !interrupted[0].restored && checkpoint_for(A) && checkpoint_for(A)->map == Second,
            "the new visit releases the old restore and resumes saving on a fresh playable sample");
    require(host.heal_peer(A) && host.request_party_action(PartyAction::bring, A) && !checkpoint_for(B),
            "an interrupted guest can receive host actions without unlocking a failed native restore");
}

/// A valid cross-map restore can pass through an empty world, and a lost result cannot hold the party forever.
void recover_interrupted_restores() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto here = sample(First);
    here.level = 1;
    here.campaign = Campaign::deep;
    auto there = sample(Second, 100);
    there.level = 11;
    there.campaign = Campaign::deep;
    const PlayerCheckpoint destination{Second, 11, Campaign::deep, there.pose};
    const auto saved = [&host]() -> std::optional<PlayerCheckpoint> {
        for (const auto& [peer, point] : host.checkpoints()) if (peer == A) return point;
        return std::nullopt;
    };
    host.update(here, 0);
    guest.update(here, 0);
    net.flush();

    require(host.restore_peer(A, destination), "a named restore can start on another map");
    net.flush();
    require(guest.take_peer_restore().has_value(), "guest began the native cross-map restore");
    guest.update(std::nullopt, 20);
    guest.update(there, 40);
    net.flush();
    require(host.take_peer_restore_results().empty() && !saved(), "loading waits for native completion");
    guest.complete_peer_restore(true);
    guest.update(there, 60);
    net.flush();
    const auto success = host.take_peer_restore_results();
    require(success.size() == 1 && success.front().restored && !success.front().interrupted &&
            saved() && saved()->map == Second, "a native restore can complete after a loading gap");

    require(host.restore_peer(A, destination), "another named restore can be queued");
    net.flush();
    require(guest.take_peer_restore().has_value(), "guest accepts a request whose reply will be delayed");
    guest.complete_peer_restore(true);
    const auto delayed = take(guest);
    host.update(here, 40000);
    require(!saved() && host.take_peer_restore_results().empty(),
            "expiry alone cannot overwrite a protected slot with the old position");
    deliver(host, A, delayed);
    require(host.take_peer_restore_results().empty(), "a late success from an expired serial is ignored");
    guest.update(there, 40001);
    net.flush();
    const auto expired = host.take_peer_restore_results();
    require(expired.size() == 1 && expired.front().interrupted && saved() && saved()->map == Second,
            "a fresh visit after a timeout is reported once and can be saved");

    require(host.restore_peer(A, destination), "pending without transport delivery can time out");
    host.update(here, 80000);
    require(!host.next_packet() && !saved(), "expiry retires unsent restores and preserves their disk seed");
    there.pose.x = 130;
    guest.update(there, 80000);
    net.flush();
    require(saved() && saved()->pose.x == 130 && host.heal_peer(A) && host.request_party_action(PartyAction::bring, A),
            "a fresh movement sample recovers a guest who never received the expired command");
    const auto recovered = host.take_peer_restore_results();
    require(recovered.size() == 1 && recovered.front().interrupted,
            "host persistence can resume for the expired command after movement");
}

// Exercises one-shot host healing without the Steam client or game SDK.
void routes_host_heals() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& other = net.sessions[B];
    net.flush();
    require(!host.heal_peer(A) && !host.heal_peer(Host) && !guest.heal_peer(B),
            "heals require the host and a connected playable guest");

    auto wounded = sample(First);
    wounded.health = PlayerHealth{20, 90};
    host.update(sample(First), 30);
    guest.update(wounded, 30);
    other.update(sample(Second), 30);
    net.flush();

    require(host.heal_peer(A), "host can heal one selected guest already in gameplay");
    const auto targeted = take(host);
    require(targeted.reliable && targeted.peer == A && targeted.bytes.size() == 9 && !host.next_packet(),
            "heal uses one small reliable command to the selected guest");
    auto invalid = targeted;
    invalid.reliable = false;
    deliver(guest, Host, invalid);
    invalid.reliable = true;
    invalid.bytes.push_back(0);
    deliver(guest, Host, invalid);
    deliver(guest, B, targeted);
    deliver(host, A, targeted);
    require(!guest.take_heal() && !host.take_heal(), "reject malformed, unreliable, and non-host heals");

    deliver(guest, Host, targeted);
    require(guest.take_heal() == First && !other.take_heal(), "only the selected guest receives the heal");
    deliver(guest, Host, targeted);
    require(!guest.take_heal(), "replayed heal is ignored");

    require(host.heal_peer(B), "hosts can heal authenticated guests on another map");
    net.flush();
    require(other.take_heal() == Second, "heal belongs to the target's current map");

    require(host.heal_peer(A), "a new command can be queued for the same visit");
    const auto old_visit = take(host);
    guest.update(sample(Second), 60);
    guest.update(wounded, 90);
    net.flush();
    deliver(guest, Host, old_visit);
    require(!guest.take_heal(), "returning to the same map invalidates the old visit's heal");

    require(host.heal_peer(A), "can issue a heal on the new map visit");
    net.flush();
    guest.update(std::nullopt, 120);
    require(!guest.take_heal(), "a queued heal retires when the player leaves the map");

    wounded.health = PlayerHealth{0, 90};
    guest.update(wounded, 150);
    net.flush();
    require(!host.heal_peer(A), "heal cannot target a player reported dead");
}

// The host authenticates the sender, and a new connection never inherits old privileges.
void guards_admin_requests() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& admin = net.sessions[A];
    auto& guest = net.sessions[B];
    auto player = sample(First);
    player.level = 1;
    player.campaign = Campaign::deep;
    for (auto& entry : net.sessions) entry.second.update(player, 0);
    net.flush();
    require(!guest.set_admin(B, true) && !host.set_admin(Host, true) && !host.set_admin(C, true) &&
            !guest.request_party_action(PartyAction::ban, A), "only the host grants rights to connected guests");
    require(host.set_admin(A, true), "host delegates party controls");
    const auto roster = take(host);
    require(roster.reliable, "role updates are reliable");
    auto& recipient = net.sessions.at(roster.peer);
    deliver(recipient, B, roster);
    require(!recipient.is_admin(A), "only the authenticated host publishes roles");
    auto partial = roster;
    partial.bytes.resize(partial.bytes.size() - sizeof(PeerId) - 1);
    deliver(recipient, Host, partial);
    require(!recipient.is_admin(A), "losing a full member row invalidates the roster");
    deliver(recipient, Host, roster);
    net.flush();
    require(admin.is_admin(A) && guest.is_admin(A) && !admin.set_admin(B, true), "admin cannot grant privileges");
    auto& late = net.sessions[C];
    late.reset(SessionRole::guest, C);
    late.on_peer_joined(Host);
    host.on_peer_joined(C);
    late.update(player, 0);
    net.flush();
    require(late.is_admin(A), "a late joiner learns the existing admin roster");

    std::uint64_t now = 0;
    const auto advance = [&] { host.update(player, now += 500); };
    advance();
    require(admin.request_party_action(PartyAction::kick, B), "admin can request a kick");
    const auto request = take(admin);
    require(request.reliable && request.peer == Host && !admin.next_packet(), "one reliable action goes to the host");
    auto protected_target = request;
    protected_target.bytes[protected_target.bytes.size() - sizeof(PeerId)] = Host;
    deliver(host, A, protected_target);
    require(!host.take_moderation(), "a forged admin target cannot remove the host");
    deliver(host, B, request);
    auto broken = request;
    broken.bytes.pop_back();
    deliver(host, A, broken);
    broken = request;
    broken.reliable = false;
    deliver(host, A, broken);
    require(!host.take_moderation(), "forged, incomplete and unreliable requests are ignored");
    advance();
    deliver(host, A, request);
    const auto kick = host.take_moderation();
    require(kick && kick->action == PartyAction::kick && kick->target == B, "host approves the selected kick");
    advance();
    deliver(host, A, request);
    require(!host.take_moderation(), "a replay cannot kick the target again");
    require(admin.request_party_action(PartyAction::ban, B), "admin can request a ban");
    const auto delayed = take(admin);
    require(host.set_admin(A, false), "host can revoke an admin");
    net.flush();
    deliver(recipient, Host, roster);
    require(!guest.is_admin(A) && !admin.is_admin(A), "the previous roster cannot restore a revoked role");
    require(host.set_admin(A, true), "host grants a fresh admin role");
    net.flush();
    advance();
    deliver(host, A, delayed);
    require(!host.take_moderation(), "regranting the role does not revive a pre-revocation request");
    advance();
    require(admin.request_party_action(PartyAction::ban, B), "new grant can issue a new request");
    net.flush();
    const auto ban = host.take_moderation();
    require(ban && ban->action == PartyAction::ban && ban->target == B, "host approves an ordinary guest ban");

    host.on_peer_left(A);
    admin.on_peer_left(Host);
    net.flush();
    require(!host.is_admin(A) && !guest.is_admin(A) && !admin.is_admin(A), "disconnect clears delegated rights");
    admin.on_peer_joined(Host);
    host.on_peer_joined(A);
    net.flush();
    require(!admin.is_admin(A) && !admin.request_party_action(PartyAction::kick, B), "rejoining requires a new grant");
}

// Party teleports borrow only a destination. The recipient keeps their own character.
void routes_admin_actions() {
    constexpr PeerId other_campaign = 5;
    Network net{A, B, C, other_campaign};
    auto& host = net.sessions[Host];
    auto& admin = net.sessions[A];
    auto& guest = net.sessions[B];
    auto& second_admin = net.sessions[C];
    auto home = sample(First, 12);
    home.level = 1;
    home.campaign = Campaign::deep;
    auto away = sample(Second, 37, {150, 0, 0});
    away.level = 11;
    away.campaign = Campaign::deep;
    away.vitals = PlayerVitals{120, 80, 65};
    auto other = home;
    other.campaign = Campaign::hello;
    auto nearby = home;
    nearby.pose.x = 83;
    host.update(home, 0);
    admin.update(away, 0);
    guest.update(nearby, 0);
    second_admin.update(home, 0);
    net.sessions[other_campaign].update(other, 0);
    net.flush();
    require(!host.request_party_action(PartyAction::visit, other_campaign) &&
            host.request_party_action(PartyAction::visit, A), "host can visit only compatible campaigns");
    const auto visit = host.take_peer_restore();
    require(visit && !visit->same_map_only && visit->checkpoint.map == Second && visit->checkpoint.level == 11 &&
            visit->checkpoint.pose.x == 37 && visit->checkpoint.pose.velocity == Velocity{} &&
            !visit->checkpoint.vitals && !visit->checkpoint.stock && !visit->checkpoint.live,
            "host receives only the other player's position for cross-map travel");
    require(host.set_admin(A, true) && host.set_admin(C, true), "multiple admins can manage the party");
    net.flush();
    std::uint64_t now = 0;
    const auto send = [&](PartyAction action, PeerId target = 0) {
        host.update(home, now += 500);
        admin.request_party_action(action, target);
        net.flush();
    };
    for (auto target : {Host, B}) {
        send(PartyAction::visit, target);
        const auto destination = admin.take_peer_restore();
        require(destination && !destination->same_map_only && destination->checkpoint.map == First &&
                destination->checkpoint.pose.x == (target == Host ? 12 : 83),
                "admin visits the host or a different guest across maps");
    }
    send(PartyAction::visit, other_campaign);
    require(!admin.take_peer_restore(), "admins cannot change campaigns by teleporting");
    for (auto action : {PartyAction::bring, PartyAction::bring_all}) {
        send(action, action == PartyAction::bring ? B : 0);
        const auto moved = guest.take_peer_restore();
        require(moved && moved->checkpoint.map == Second && moved->checkpoint.pose.x == 37 &&
                !moved->checkpoint.vitals && !host.take_peer_restore() && !second_admin.take_peer_restore() &&
                !admin.take_peer_restore() && !net.sessions[other_campaign].take_peer_restore(),
                "bring uses the requesting admin's location and only moves eligible guests");
    }
    for (auto target : {Host, A, B, C}) {
        send(PartyAction::heal, target);
        require(net.sessions[target].take_heal() == (target == A ? Second : First), "admin heals the selected player");
    }
    for (auto target : {Host, A, C}) {
        send(PartyAction::bring, target);
        send(PartyAction::kick, target);
        send(PartyAction::ban, target);
        require(!net.sessions[target].take_peer_restore() && !host.take_moderation(),
                "admins cannot force-move, kick or ban themselves, the host or another admin");
    }
}

// Persists valid guest stats at low cadence and privately sends them back on rejoin.
void restores_guest_vitals() {
    Network net{A, B};
    auto player = sample(First, 30);
    player.level = 1;
    player.campaign = Campaign::deep;
    net.sessions[A].update(player, 0);
    net.sessions[B].update(sample(First), 0);
    net.flush();

    player.vitals = PlayerVitals{233.5f, 80, 64.25f};
    net.sessions[A].update(player, 2);
    const auto first = take(net.sessions[A]);
    require(first.reliable && first.bytes.size() == 13, "initial vitals use one small reliable update");
    auto malformed = first;
    malformed.bytes.pop_back();
    deliver(net.sessions[Host], A, malformed);
    malformed = first;
    malformed.reliable = false;
    deliver(net.sessions[Host], A, malformed);
    deliver(net.sessions[Host], C, first);
    require(!net.sessions[Host].checkpoints().front().second.vitals,
            "invalid, unreliable and unauthenticated vitals are ignored");
    deliver(net.sessions[Host], A, first);
    require(net.sessions[Host].checkpoints().front().second.vitals == player.vitals &&
            !net.sessions[Host].next_packet(), "host saves vitals without forwarding them");

    player.vitals = PlayerVitals{210, 75, 45};
    net.sessions[A].update(player, 501);
    require(!net.sessions[A].next_packet(), "changed vitals wait for the 500 ms send interval");
    net.sessions[A].update(player, 502);
    deliver(net.sessions[Host], A, take(net.sessions[A]));
    player.pose.x += 10;
    net.sessions[A].update(player, 520);
    const auto move = take(net.sessions[A]);
    require(!move.reliable && move.bytes.size() == 35 && !net.sessions[A].next_packet(),
            "movement stays 35 bytes and does not repeat saved vitals");
    deliver(net.sessions[Host], A, move);
    net.flush();

    net.sessions[A].update(std::nullopt, 540);
    net.flush();
    auto arrived = sample(Second, 99);
    arrived.level = 4;
    arrived.campaign = Campaign::deep;
    net.sessions[A].update(arrived, 600);
    net.flush();
    const auto checkpoint = net.sessions[Host].checkpoints().front().second;
    require(checkpoint.map == Second && checkpoint.vitals == player.vitals,
            "new map retains the last valid vitals when the arrival sample is missing");

    net.sessions[Host].on_peer_left(A);
    net.sessions[A].on_peer_left(Host);
    net.flush();
    net.sessions[A].on_peer_joined(Host);
    net.sessions[Host].on_peer_joined(A, checkpoint);
    const auto join = take(net.sessions[Host]);
    require(join.reliable && join.bytes.size() == 54, "checkpoint adds only a 12-byte vitals trailer");
    malformed = join;
    malformed.bytes.pop_back();
    deliver(net.sessions[A], Host, malformed);
    require(!net.sessions[A].take_restore(), "a truncated checkpoint vitals trailer is rejected");
    deliver(net.sessions[A], Host, join);
    const auto restore = net.sessions[A].take_restore();
    require(restore && restore->map == Second && restore->vitals == player.vitals,
            "rejoin gives the guest its own saved location and all three vitals");
    arrived.vitals = PlayerVitals{300, 100, 100};
    net.sessions[A].complete_restore(false);
    net.sessions[A].update(arrived, 1200);
    net.flush();
    const auto retained = net.sessions[Host].take_saved_players(true);
    require(retained.contains(A) && retained.at(A).vitals == checkpoint.vitals &&
            net.sessions[Host].checkpoints().empty(),
            "a failed restore keeps the last saved vitals and excludes the fallback pawn from shutdown");
}

// Rich checkpoints cross the reliable channel once and stay private to their owner and host.
// A native save receipt carries the actual pose and inventory, independent of motion thresholds.
void personal_and_party_save_events() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& a = net.sessions[A];
    auto& b = net.sessions[B];
    const auto point = [](MapId map, float x, int money) {
        auto stock = std::make_shared<PlayerStockCheckpoint>();
        stock->money = money;
        stock->bags[0].resize(510, PlayerSavedItem{4302, 1, 0});
        return PlayerCheckpoint{map, map == First ? 1u : 2u, Campaign::deep,
            {x, 12, -47, 90}, PlayerVitals{70, 40, 10}, stock, PlayerLiveCheckpoint{}};
    };
    const auto visit = [&](Session& session, MapId map, std::uint64_t now) {
        auto player = sample(map, 10);
        player.level = map == First ? 1 : 2;
        player.campaign = Campaign::deep;
        session.update(player, now);
    };
    visit(host,First,0); visit(a,First,0); visit(b,Second,0);
    net.flush();
    visit(host,First,60000);
    net.flush();
    require(host.take_saved_players().empty(), "idle time and networking never commit a player");
    require(a.publish_save({SaveReason::arrival, point(First,11,4)}), "guest arrival receipt");
    auto arrival = take(a);
    require(arrival.reliable && arrival.bytes.size() > MaxSessionPayload, "a complete save fits the reliable checkpoint envelope");
    auto partial = arrival;
    partial.bytes.pop_back();
    deliver(host,A,partial);
    partial = arrival;
    partial.reliable = false;
    deliver(host,A,partial);
    deliver(host,B,arrival);
    require(host.take_saved_players().empty(), "wrong world, truncated and unreliable saves are rejected");
    deliver(host,A,arrival);
    auto saved = host.take_saved_players();
    require(saved.size()==1 && saved.at(A).pose.x==11 && saved.at(A).stock->money==4 &&
            !host.take_party_save(), "only the arriving player saves, including sub-threshold movement");
    deliver(host,A,arrival);
    require(host.take_saved_players().empty(), "no replayed save");
    require(host.publish_save({SaveReason::teleport,point(First,27,5)}), "host teleport");
    saved = host.take_saved_players();
    require(saved.size()==1 && saved.at(Host).pose.x==27 && !host.next_packet(), "teleport saves only the moved player");
    require(a.publish_save({SaveReason::balloon, point(First,12,8)}), "guest balloon receipt");
    const auto balloon = take(a);
    deliver(host,A,balloon);
    const auto other = take(host);
    require(other.peer==B && !host.next_packet(), "request each other playable guest once across maps");
    deliver(b,A,other);
    require(!b.take_party_save(), "a guest cannot command another guest to save");
    deliver(b,Host,other);
    auto for_b = b.take_party_save();
    auto for_host = host.take_party_save();
    require(for_b && for_host && for_b->map==Second && for_host->map==First && !a.take_party_save(),
            "the user keeps their chosen row and each recipient gets their own map");
    deliver(host,A,balloon);
    deliver(b,Host,other);
    require(!b.take_party_save() && !host.take_party_save() && !host.next_packet(), "no duplicate party work");
    require(host.publish_save({SaveReason::party,point(First,10,100),for_host->serial}) &&
            b.publish_save({SaveReason::party,point(Second,10,200),for_b->serial}), "recipient native writes");
    const auto response = take(b);
    deliver(host,B,response);
    saved = host.take_saved_players();
    require(saved.size()==3 && saved.at(A).stock->money==8 && saved.at(Host).stock->money==100 &&
            saved.at(B).stock->money==200 && saved.at(B).map==Second && !host.next_packet(),
            "guest balloon saves distinct personal snapshots without recursively triggering another balloon");
    deliver(host,B,response);
    require(host.take_saved_players().empty(), "late party receipt rejected");
    visit(host,First,70000);
    require(host.publish_save({SaveReason::balloon,point(First,20,300)}), "host balloon receipt");
    net.flush();
    require(a.take_party_save() && b.take_party_save() && !host.take_party_save(), "host balloon addresses all active guests");
    host.take_saved_players();
    require(a.publish_save({SaveReason::balloon, point(First,13,86)}), "commit the balloon before travel");
    visit(a,Second,71000);
    require(a.publish_save({SaveReason::arrival, point(Second,21,87)}), "new world commits an independent receipt");
    net.flush();
    saved = host.take_saved_players();
    require(host.take_party_save() && b.take_party_save() && saved.at(A).map == Second && saved.at(A).stock->money == 87,
            "the following entrance never cancels a balloon in transit or copies the sender's location to others");
    deliver(host,A,balloon);
    require(host.take_saved_players().empty() && !host.take_party_save(), "old visit cannot trigger another party save");
    host.on_peer_left(A);
    saved = host.take_saved_players();
    require(saved.size()==1 && saved.at(A).map==Second && saved.at(A).stock->money==87,
            "a dropped connection freezes only that guest before the roster is purged");
    host.on_peer_left(A);
    require(host.take_saved_players().empty(), "a repeated departure cannot overwrite anybody");
    net.flush();
    auto manual = point(First, 460, 900);
    manual.live->flags = PlayerLiveCheckpoint::Climbing | PlayerLiveCheckpoint::Wall;
    require(host.publish_save({SaveReason::manual, manual}), "host saves after moving away");
    saved = host.take_saved_players();
    require(saved.size()==1 && saved.at(Host).pose.x==460 && saved.at(Host).stock->money==900 &&
            saved.at(Host).live->wall() && !host.next_packet(), "a host slot uses the new pawn and never broadcasts a balloon");
    require(b.take_saved_players(true).empty(), "a guest cannot flush party locations by leaving");
    const auto shutdown = host.take_saved_players(true);
    require(shutdown.size()==2 && shutdown.count(Host) && shutdown.at(B).stock->money==200 &&
            !shutdown.count(A) && !shutdown.count(C), "shutdown flushes only active players, including a pending balloon reply");
    const auto loading = host.take_saved_players(true, true);
    require(loading.size()==1 && loading.count(B), "a restoring host keeps its disk seed and saves the remaining guest");

    auto leaving = point(Second, 182, 207);
    leaving.live->flags = PlayerLiveCheckpoint::Climbing | PlayerLiveCheckpoint::Rope;
    leaving.live->rope_anchor = 21;
    require(b.publish_save({SaveReason::departure, leaving}) && b.departure_pending(), "clean guest exit sends a terminal capture");
    deliver(host, B, take(b));
    const auto receipt = take(host);
    deliver(b, C, receipt);
    require(b.departure_pending(), "only the host can acknowledge the final sample");
    deliver(b, Host, receipt);
    require(!b.departure_pending() && !b.take_party_save(), "a receipt never triggers party-wide saves");
    host.on_peer_left(B);
    saved = host.take_saved_players();
    require(saved.size()==1 && saved.at(B).pose.x==182 && saved.at(B).stock->money==207 &&
            saved.at(B).live->rope_anchor==21 && saved.at(B).vitals==leaving.vitals,
            "closing guest retains fresh inventory, gauges and rope data");
}

void persists_player_checkpoint_details() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    net.flush();
    auto player = sample(First, 20);
    player.level = 1;
    player.campaign = Campaign::deep;
    guest.update(player, 50);
    net.flush();

    auto stock = std::make_shared<PlayerStockCheckpoint>();
    stock->money = 1725;
    stock->backpack_id = 4820;
    stock->selected_item = 4396;
    stock->bags[0] = {{4396, 1, 23}, {3801, 4, 0}, {3102, 5, 0}, {3201, 5, 0}, {4374, 1, 0}};
    stock->setting_items = PlayerStockCheckpoint::Settings{3102, 3201, 4374};
    stock->bags[1].resize(450, PlayerSavedItem{4400, 1, 17}); // Exceeds the ordinary 4 KiB motion envelope.
    stock->bags[2] = {{3222, 1, 0}};
    stock->companions = {7, 0, -1};
    stock->equipped_items = {4396, 0};
    stock->costume = {3322, 0};
    stock->bags[0].insert(stock->bags[0].end(), {{3322, 1, 0}, {4610, 1, 0}});
    auto& gear = stock->equipment.emplace();
    gear.accessories = {{0, 4610, 1}};
    gear.reservations[0] = {0, 0, 0, 0, 0, 1, 11};
    gear.reservations[1].resize(stock->bags[1].size());
    gear.reservations[2] = {0};
    player.stock = stock;
    player.live = PlayerLiveCheckpoint{PlayerLiveCheckpoint::Climbing, 8, {0, 0, 0, 120.0f, 0, 0}};
    guest.update(player, 100);
    const auto details = take(guest);
    require(details.reliable && details.bytes.size() > MaxSessionPayload &&
            details.bytes.front() == PlayerDetailsOpcode, "inventory has its own bounded reliable envelope");
    auto malformed = details;
    malformed.bytes.pop_back();
    deliver(host, A, malformed);
    malformed = details;
    malformed.reliable = false;
    deliver(host, A, malformed);
    deliver(host, C, details);
    require(!host.checkpoints().front().second.stock, "truncated, unreliable and unknown-peer inventory is ignored");
    deliver(host, A, details);
    auto stored = host.checkpoints().front().second;
    require(same_stock_checkpoint(stored.stock, player.stock) && stored.live == player.live &&
            !host.next_packet(), "the host saves the correct player's data without forwarding it");

    player.live->timers[3] = 117;
    guest.update(player, 1200);
    const auto live = take(guest);
    require(live.bytes.front() == PlayerDetailsOpcode && live.bytes.size() < 64,
            "changing a condition timer does not resend inventory");
    host.update(std::nullopt, 1200);
    deliver(host, A, live);
    stored = host.checkpoints().front().second;
    require(same_stock_checkpoint(stored.stock, player.stock) && stored.live == player.live,
            "condition updates leave the stock snapshot intact");
    guest.update(player, 2500);
    require(!guest.next_packet(), "identical persistent state is not sent again");

    auto changed = std::make_shared<PlayerStockCheckpoint>(*stock);
    (*changed->setting_items)[0] = 0;
    player.stock = changed;
    guest.update(player, 3600);
    const auto choice = take(guest);
    require(choice.reliable && choice.bytes.front() == PlayerDetailsOpcode, "a selection-only change must reach the host");
    deliver(host, A, choice);
    stored = host.checkpoints().front().second;
    require(same_stock_checkpoint(stored.stock, player.stock) && stored.live == player.live,
            "clearing a choice preserves the bag and live status");

    require(host.restore_peer(A, stored), "the host can request a full named-slot restore");
    const auto restore = take(host);
    require(restore.reliable && restore.bytes.front() == PlayerRestoreOpcode &&
            restore.bytes.size() > MaxSessionPayload && restore.bytes.size() <= MaxPlayerCheckpointPacket,
            "full restores use only the authenticated host's extended opcode");
    deliver(guest, B, restore);
    require(!guest.take_peer_restore(), "another guest cannot restore a player's inventory");
    deliver(guest, Host, restore);
    const auto request = guest.take_peer_restore();
    require(request && same_stock_checkpoint(request->checkpoint.stock, player.stock) &&
            request->checkpoint.live == player.live, "named slots restore the full stock and live data");

    host.on_peer_left(A);
    guest.on_peer_left(Host);
    net.flush();
    guest.on_peer_joined(Host);
    stored.vitals = PlayerVitals{210, 75, 45};
    host.on_peer_joined(A, stored);
    const auto join = take(host);
    deliver(guest, Host, join);
    const auto reconnect = guest.take_restore();
    require(reconnect && same_stock_checkpoint(reconnect->stock, player.stock) && reconnect->live == player.live,
            "rejoin restores the saved inventory and conditions to the owning player");
    auto fallback = stored;
    auto initial = std::make_shared<PlayerStockCheckpoint>();
    initial->money = 17;
    fallback.stock = initial;
    player.stock = initial;
    player.vitals = fallback.vitals;
    guest.complete_restore(false);
    guest.update(player, 3700);
    net.flush();
    for (const auto reason : {SaveReason::arrival, SaveReason::manual, SaveReason::balloon,
                              SaveReason::teleport, SaveReason::departure})
        require(!guest.publish_save({reason, fallback}), "a failed admission cannot publish the fallback character");
    require(!guest.departure_pending() && host.checkpoints().empty() && !host.take_saved_players(true).contains(A),
            "failed admission excludes the fallback pawn from the host shutdown snapshot");
    host.on_peer_left(A);
    guest.on_peer_left(Host);
    net.flush();
    require(!host.take_saved_players().contains(A), "disconnect after a failed restore must keep the previous record");
    guest.on_peer_joined(Host);
    host.on_peer_joined(A, stored);
    net.flush();
    const auto retry = guest.take_restore();
    require(retry && retry->stock && retry->stock->money == 1725 && retry->vitals == stored.vitals,
            "the next rejoin still receives the original character");
    guest.complete_restore(true);
    player.stock = stored.stock;
    guest.update(player, 3900);
    net.flush();
    require(guest.publish_save({SaveReason::departure, stored}), "a successful rejoin enables F8 again");
    net.flush();
    require(!guest.departure_pending(), "the host accepted the restored departure");
    host.on_peer_left(A);
    const auto writes = host.take_saved_players();
    require(writes.contains(A) && same_stock_checkpoint(writes.at(A).stock, stored.stock),
            "departing after a verified rejoin preserves inventory");
}

// Stock outfit paths follow one reliable presence and survive unreliable pose updates.
void replicates_outfit_once() {
    Network net{A, B};
    auto player = sample(First, 15);
    auto assets = std::make_shared<CharacterAppearance>();
    assets->meshes[0] = "/Game/MadeInAbyss/Characters/Test/SK_Body.SK_Body";
    const auto backpack = static_cast<std::size_t>(MeshSlot::backpack);
    assets->meshes[backpack] = "/Game/MadeInAbyss/Items/Test/SK_Backpack.SK_Backpack";
    player.appearance_assets = assets;
    net.sessions[Host].update(sample(First), 0);
    net.sessions[A].update(player, 0);
    net.sessions[B].update(sample(First), 0);
    net.flush();
    auto peer = visible(net.sessions[B], A);
    require(peer && peer->appearance_assets && *peer->appearance_assets == *assets,
            "host supplies the guest's outfit to a same-map viewer");
    player.appearance_assets = std::make_shared<CharacterAppearance>(*assets);
    net.sessions[A].update(player, 20);
    require(!net.sessions[A].next_packet(), "unchanged outfit does not resend");
    player.pose.x = 45;
    net.sessions[A].update(player, 40);
    require(net.sessions[A].next_packet() && !net.sessions[A].next_packet()->reliable,
            "moving still sends only the unreliable pose");
    net.flush();
    peer = visible(net.sessions[B], A);
    require(peer && peer->pose.x == 45 && peer->appearance_assets && *peer->appearance_assets == *assets,
            "a pose update keeps the existing outfit");

    auto new_pack = std::make_shared<CharacterAppearance>(*assets);
    new_pack->meshes[backpack] = "/Game/MadeInAbyss/Items/Test/SK_OtherPack.SK_OtherPack";
    player.appearance_assets = new_pack;
    net.sessions[A].update(player, 60);
    require(net.sessions[A].next_packet() && net.sessions[A].next_packet()->reliable,
            "an equipment change uses the reliable channel");
    net.flush();
    peer = visible(net.sessions[B], A);
    require(peer && peer->appearance_assets && *peer->appearance_assets == *new_pack,
            "a backpack change replaces the old outfit record");

    auto invalid = std::make_shared<CharacterAppearance>(*new_pack);
    invalid->meshes[0] = "/Game/MadeInAbyss/Characters/../SK_Body.SK_Body";
    player.appearance_assets = invalid;
    net.sessions[A].update(player, 80);
    require(!net.sessions[A].next_packet(), "asset paths cannot traverse through the stock directory");

    auto colored = std::make_shared<CharacterAppearance>(*new_pack);
    colored->colors = SeekerColors{6, 10, 8, 2, 4};
    player.appearance_assets = colored;
    net.sessions[A].update(player, 90);
    auto palette = take(net.sessions[A]);
    require(palette.reliable && !net.sessions[A].next_packet(), "a palette change sends one reliable outfit");
    for (int bad : {0, 7, 255}) {
        auto malformed = palette;
        malformed.bytes.back() = static_cast<std::uint8_t>(bad);
        deliver(net.sessions[Host], A, malformed);
    }
    auto truncated = palette;
    truncated.bytes.pop_back();
    deliver(net.sessions[Host], A, truncated);
    auto extra = palette;
    extra.bytes.push_back(0);
    deliver(net.sessions[Host], A, extra);
    require(!net.sessions[Host].next_packet() && *visible(net.sessions[Host], A)->appearance_assets == *new_pack,
            "bad palette ranges or incomplete colors cannot replace the last good outfit");
    deliver(net.sessions[Host], A, palette);
    net.flush();
    require(*visible(net.sessions[B], A)->appearance_assets == *colored,
            "the host forwards both eye colors, skin, hair and inner color without changing meshes");
    player.appearance_assets = std::make_shared<CharacterAppearance>(*colored);
    net.sessions[A].update(player, 100);
    require(!net.sessions[A].next_packet(), "the same colors never cause repeated outfit events");
    net.sessions[B].update(sample(Second), 110);
    net.flush();
    net.sessions[B].update(sample(First), 120);
    net.flush();
    require(*visible(net.sessions[B], A)->appearance_assets == *colored,
            "the current color choices reach a returning viewer");
}

// Stock equipment and animation state reach late viewers without changing movement packets.
void replicates_held_items_and_actions() {
    Network net{A};
    auto player = sample(First, 15);
    auto item = std::make_shared<HeldItemAppearance>();
    item->mesh = "/Game/MadeInAbyss/Items/Test/SM_Item.SM_Item";
    item->socket = "hand_r";
    item->location = {0, 1, 2};
    item->stance = "Pickel/BS_Seeker_F_Pickel_IdleWalkRun_Bkpk"; // A combined stance remains valid.
    auto action = std::make_shared<ActionAnimation>();
    action->asset = "/Game/MadeInAbyss/Characters/Test/Animations/A_Action.A_Action";
    action->instance = 1;
    action->position = 0.5f;
    action->clip_start = 0.25f;
    action->clip_end = 1.25f;
    action->blend_out = 0.2f;
    const auto idle = std::make_shared<const std::string>(
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Default/A_Seeker_C_Idle.A_Seeker_C_Idle");
    player.held_item = item;
    player.action_animation = action;
    player.locomotion_animation = idle;
    net.sessions[Host].update(sample(First), 0);
    net.sessions[A].update(player, 0);
    net.flush();

    net.sessions[B].reset(SessionRole::guest, B);
    net.sessions[B].on_peer_joined(Host);
    net.sessions[Host].on_peer_joined(B);
    net.sessions[B].update(sample(First), 0);
    net.flush();
    auto remote = visible(net.sessions[B], A);
    require(remote && remote->held_item && *remote->held_item == *item &&
            remote->action_animation && *remote->action_animation == *action &&
            remote->locomotion_animation && *remote->locomotion_animation == *idle,
            "late same-map viewers receive current held equipment, action and idle clip");

    player.locomotion_animation = std::make_shared<const std::string>(*idle);
    net.sessions[A].update(player, 20);
    require(!net.sessions[A].next_packet(), "unchanged presentation state does not resend");
    player.pose.x += 10;
    net.sessions[A].update(player, 40);
    const auto motion = take(net.sessions[A]);
    require(!motion.reliable && motion.bytes.size() == 35, "motion still has its original wire format");
    deliver(net.sessions[Host], A, motion);
    net.flush();
    remote = visible(net.sessions[B], A);
    require(remote && remote->held_item && remote->action_animation &&
            remote->locomotion_animation && *remote->locomotion_animation == *idle, "motion preserves visual state");

    auto stance = std::make_shared<HeldItemAppearance>(*item); // Keep the same item and grip.
    stance->stance = "Pickel/BS_Seeker_F_Pickel_IdleWalk";
    player.held_item = stance;
    net.sessions[A].update(player, 45);
    const auto stance_change = take(net.sessions[A]);
    require(stance_change.reliable && !net.sessions[A].next_packet(), "stance alone sends one reliable item update");

    auto invalid = stance_change; // The last byte belongs to the stance name.
    invalid.bytes.back() = '.';
    deliver(net.sessions[Host], A, invalid);
    remote = visible(net.sessions[Host], A);
    require(remote && remote->held_item && *remote->held_item == *item && !net.sessions[Host].next_packet(),
            "invalid stance preserves the last valid item");

    deliver(net.sessions[Host], A, stance_change);
    net.flush();
    remote = visible(net.sessions[B], A);
    require(remote && remote->held_item && *remote->held_item == *stance, "viewer receives the stance-only change");
    player.held_item = std::make_shared<HeldItemAppearance>(*stance);
    net.sessions[A].update(player, 50);
    require(!net.sessions[A].next_packet(), "equal item and stance data do not resend");
    auto bad_stance = std::make_shared<HeldItemAppearance>(*stance);
    bad_stance->stance = "Pickel/../BS_Seeker_F_Pickel_IdleWalkRun";
    player.held_item = bad_stance;
    net.sessions[A].update(player, 55);
    require(!net.sessions[A].next_packet(), "a local stance cannot traverse the stock folder");
    require(!valid_held_stance("Pickel/BS_Seeker_F_Pickel_IdleRun"),
            "the run sibling is derived locally from a split stance");
    player.held_item = stance;

    const auto run = std::make_shared<const std::string>(
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Default/A_Seeker_F_Jog_Bkpk.A_Seeker_F_Jog_Bkpk");
    player.locomotion_animation = run;
    net.sessions[A].update(player, 56);
    const auto gait_change = take(net.sessions[A]);
    require(gait_change.reliable && !net.sessions[A].next_packet(), "idle to run sends one reliable gait update");
    invalid = gait_change;
    invalid.bytes.back() = 'X'; // The name after the dot must match the package name.
    deliver(net.sessions[Host], A, invalid);
    remote = visible(net.sessions[Host], A);
    require(remote && remote->locomotion_animation && *remote->locomotion_animation == *idle &&
            !net.sessions[Host].next_packet(), "malformed gait paths preserve the old clip");
    deliver(net.sessions[Host], A, gait_change);
    net.flush();
    remote = visible(net.sessions[B], A);
    require(remote && remote->locomotion_animation && *remote->locomotion_animation == *run,
            "the host forwards the selected running clip to the matching viewer");

    auto repeated = std::make_shared<ActionAnimation>(*action);
    ++repeated->instance;
    player.action_animation = repeated;
    net.sessions[A].update(player, 60);
    require(net.sessions[A].next_packet() && net.sessions[A].next_packet()->reliable,
            "replaying the same sequence sends a new action instance");
    const auto replay = take(net.sessions[A]);
    deliver(net.sessions[Host], A, replay);
    net.flush();
    deliver(net.sessions[Host], A, replay);
    require(!net.sessions[Host].next_packet(), "the host does not rebroadcast an identical action");
    remote = visible(net.sessions[B], A);
    require(remote && remote->action_animation && remote->action_animation->instance == repeated->instance,
            "viewers can restart the same action");

    player.pose.x += 10;
    net.sessions[A].update(player, 64);
    const auto run_motion = take(net.sessions[A]);
    require(!run_motion.reliable && run_motion.bytes.size() == 35 && !net.sessions[A].next_packet(),
            "running sends the unchanged movement payload without resending the gait");
    deliver(net.sessions[Host], A, run_motion);
    net.flush();
    remote = visible(net.sessions[B], A);
    require(remote && remote->locomotion_animation && *remote->locomotion_animation == *run,
            "movement preserves the selected running clip");

    player.held_item.reset();
    player.action_animation.reset();
    player.locomotion_animation.reset();
    net.sessions[A].update(player, 80);
    const auto clear_item = take(net.sessions[A]);
    const auto clear_action = take(net.sessions[A]);
    const auto clear_gait = take(net.sessions[A]);
    require(clear_item.reliable && clear_action.reliable && clear_gait.reliable && !net.sessions[A].next_packet(),
            "each clear sends exactly one reliable control message");
    deliver(net.sessions[Host], A, clear_item);
    deliver(net.sessions[Host], A, clear_action);
    deliver(net.sessions[Host], A, clear_gait);
    net.flush();
    deliver(net.sessions[Host], A, clear_item);
    deliver(net.sessions[Host], A, clear_action);
    deliver(net.sessions[Host], A, clear_gait);
    require(!net.sessions[Host].next_packet(), "the host does not rebroadcast redundant clears");
    remote = visible(net.sessions[B], A);
    require(remote && !remote->held_item && !remote->action_animation && !remote->locomotion_animation,
            "clears remove the equipment, action and locomotion clip");
}

// Provides one body emitter and one held-weapon trail in a single active set.
std::shared_ptr<CharacterEffects> sample_effects() {
    auto effects = std::make_shared<CharacterEffects>();
    CharacterEffect eating{}; // An emitter attached directly to the character.
    eating.asset = "/Game/MadeInAbyss/Effects/Test/PS_Eating.PS_Eating";
    eating.socket = "head";
    eating.location = {0, 1, 2};
    eating.instance = 1;
    CharacterEffect swing{}; // A trail attached to the held equipment.
    swing.asset = "/Game/MadeInAbyss/Effects/Test/PS_Swing.PS_Swing";
    swing.trail_start = "TrailStart";
    swing.trail_end = "TrailEnd";
    swing.anchor = EffectAnchor::held_item;
    swing.trail_width_mode = 2;
    swing.trail_width = 1.5f;
    swing.instance = 2;
    effects->active = {eating, swing};
    return effects;
}

// Exercises reliable, owner-scoped combat detail without changing the motion rate.
void shares_companion_combat_details() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto& other = net.sessions[C];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    auto other_campaign = here;
    other_campaign.campaign = Campaign::hello;
    auto controlled = here;
    controlled.companions[0] = companion(1, 1, 100);
    host.update(here, 0);
    owner.update(controlled, 0);
    viewer.update(here, 0);
    other.update(other_campaign, 0);
    net.flush();

    auto swing = std::make_shared<ActionAnimation>();
    swing->asset = "/Game/MadeInAbyss/Characters/Test/Animations/A_Attack.A_Attack";
    swing->instance = 1;
    swing->clip_end = 1.0f;
    const auto effects = sample_effects();
    controlled.companions[0].action_animation = swing;
    controlled.companions[0].effects = effects;
    owner.update(controlled, 17);
    const auto action_packet = take(owner);
    const auto effects_packet = take(owner);
    require(action_packet.reliable && effects_packet.reliable && !owner.next_packet(),
            "stationary companion publishes just one reliable action and effect change");
    auto invalid = action_packet;
    invalid.bytes[5] = 0xff; // Slots are limited to four native Party entries.
    deliver(host, A, invalid);
    invalid = effects_packet;
    invalid.reliable = false;
    deliver(host, A, invalid);
    invalid = effects_packet;
    invalid.bytes.pop_back();
    deliver(host, A, invalid);
    require(!host.next_packet(), "invalid slots, unreliable or incomplete companion details never relay");
    deliver(host, A, action_packet);
    deliver(host, A, effects_packet);
    const auto relayed_action = take(host);
    const auto relayed_effects = take(host);
    require(relayed_action.reliable && relayed_effects.reliable && relayed_action.peer == B &&
            relayed_effects.peer == B && !host.next_packet(), "details only reach the same-campaign viewer and do not echo");
    deliver(viewer, C, relayed_action);
    require(!visible(viewer, A)->companions[0].action_animation, "another guest cannot impersonate the host");
    deliver(viewer, Host, relayed_action);
    deliver(viewer, Host, relayed_effects);
    const auto shown = visible(viewer, A)->companions[0];
    require(shown.action_animation && *shown.action_animation == *swing && shown.effects && *shown.effects == *effects,
            "same-map companion receives its stock action and cosmetics");

    auto later = std::make_shared<ActionAnimation>(*swing);
    later->position = 0.25f;
    controlled.companions[0].action_animation = later;
    owner.update(controlled, 18);
    require(!owner.next_packet(), "a newer playback phase alone uses no packet");
    other.update(here, 19);
    net.flush();
    const auto late_view = visible(other, A)->companions[0];
    require(late_view.action_animation && late_view.effects, "same-map reentry receives active details after the slot baseline");
    other.update(other_campaign, 20);
    net.flush();

    controlled.pose.x = 25;
    owner.update(controlled, 34);
    net.flush();
    require(visible(viewer, A)->companions[0].action_animation && visible(viewer, A)->companions[0].effects,
            "owner motion leaves the companion action and effects active");
    controlled.companions[0].action_animation.reset();
    controlled.companions[0].effects = std::make_shared<CharacterEffects>();
    owner.update(controlled, 35);
    net.flush();
    deliver(host, A, action_packet);
    deliver(host, A, effects_packet);
    deliver(viewer, Host, relayed_action);
    deliver(viewer, Host, relayed_effects);
    require(!host.next_packet() && !visible(viewer, A)->companions[0].action_animation &&
            !visible(viewer, A)->companions[0].effects, "explicit clears are reliable and repeated data cannot revive them");

    controlled.companions[0] = companion(1, 2, 120);
    owner.update(controlled, 36);
    net.flush();
    deliver(viewer, Host, relayed_action);
    require(visible(viewer, A)->companions[0].instance == 2 && !visible(viewer, A)->companions[0].action_animation,
            "a replacement baseline rejects details from the former occupant");
    controlled.map = Second;
    owner.update(controlled, 51);
    net.flush();
    deliver(viewer, Host, relayed_effects);
    require(!visible(viewer, A), "world travel retires companion details and blocks late delivery");
}

/// One supporter's timed curse clears while Reg's airborne loop continues independently.
void clears_carried_companion_effect() {
    Network net{A, B};
    auto party = sample(First);
    party.companions[0] = companion(2, 1, 60);
    party.companions[1] = companion(3, 1, 90);
    net.sessions[Host].update(sample(First), 0);
    net.sessions[B].update(sample(First), 0);
    auto& owner = net.sessions[A];
    owner.update(party, 0);
    net.flush();

    const auto loop = std::make_shared<ActionAnimation>(ActionAnimation{
        "/Game/MadeInAbyss/Characters/0025Reg/Animations/A_0025_Jump_Loop.A_0025_Jump_Loop",
        1, 0, 1, 0, 0.13354f, 0, true});
    CharacterEffect symptom;
    symptom.asset = StockCurseVomit;
    symptom.socket = "base-Neck";
    symptom.instance = 1;
    party.companions[0].action_animation = loop;
    party.companions[1].effects = std::make_shared<CharacterEffects>(CharacterEffects{{symptom}});
    owner.update(party, 50);
    net.flush();
    require(visible(net.sessions[B], A)->companions[1].effects != nullptr, "the human symptom reaches a viewer");
    owner.update(party, 200);
    require(!owner.next_packet(), "a repeating fall pose does not need a new action message");
    party.companions[1].effects.reset();
    owner.update(party, 550);
    net.flush();
    for (auto viewer : {Host, B}) {
        const auto remote = visible(net.sessions[viewer], A);
        require(remote && !remote->companions[0].effects && !remote->companions[1].effects &&
                remote->companions[0].action_animation && *remote->companions[0].action_animation == *loop,
                "the timed effect clears on both viewers without resetting the other companion");
    }
}

// The action channel owns the bursts that otherwise replay after the swing ends.
void routes_authored_swing_bursts_only_through_actions() {
    require(authored_swing_burst("/Game/MadeInAbyss/Effects/Item/Machete/PS_Slash.PS_Slash"),
            "the stock Machete arc is owned by the action");
    require(authored_swing_burst("/Game/MadeInAbyss/Effects/Item/Stick/PS_Stick_Combo_01.PS_Stick_Combo_01"),
            "the stock first pickaxe arc is owned by the action");
    require(authored_swing_burst("/Game/MadeInAbyss/Effects/Item/Stick/PS_Stick_Combo_02_Wind.PS_Stick_Combo_02_Wind"),
            "a separate authored wind layer also has one playback route");
    require(authored_swing_burst(StockAssaultParticle) && !authored_swing_burst(
                "/Game/MadeInAbyss/Effects/Character/0001/PS_Chr0001_Assault_01.Other"),
            "the authored attack movement burst has one playback route");
    require(!authored_swing_burst("/Game/MadeInAbyss/Effects/Item/Machete/PS_Slash_Trail_1.PS_Slash_Trail_1") &&
            !authored_swing_burst("/Game/MadeInAbyss/Effects/Item/Machete/PS_Slash_Particle.PS_Slash_Particle"),
            "stock hit particles and conditional blade trails remain observable");
    require(!authored_swing_burst("/Game/MadeInAbyss/Effects/Item/Machete/PS_Slash.Other") &&
            !authored_swing_burst("/Game/MadeInAbyss/Effects/Test/PS_Slash.PS_Slash"),
            "the route matches only the exact stock package and object");
}

/// A guest's excavation reaches the host and a same-map viewer as a single action.
void mining_feedback_uses_action_only() {
    Network net{A, B, C};
    auto miner = sample(First);
    for (auto peer : {Host, A, B, C}) net.sessions[peer].update(sample(peer == C ? Second : First), 0);
    net.flush();

    CharacterEffect debris;
    debris.asset = StockMiningDebris;
    debris.socket = "@00";
    debris.instance = 1;
    require(authored_swing_burst(debris.asset) && !uses_stock_root_socket(debris),
            "the local animation owns debris without allowing a remote root emitter");
    const std::string path = "/Game/MadeInAbyss/Characters/Seeker/Animations/WallClimb/"
                             "A_Seeker_C_WallClimb_Pickel_Dig.A_Seeker_C_WallClimb_Pickel_Dig";
    for (unsigned strike : {1u, 2u}) {
        miner.action_animation = std::make_shared<ActionAnimation>(ActionAnimation{path, strike, 0, 1, 0, 4.0f / 3.0f});
        net.sessions[A].update(miner, strike * 100);
        const auto action = take(net.sessions[A]);
        require(action.reliable && action.peer == Host && !net.sessions[A].next_packet(),
                "one reliable action per dig and no separate effect packet");
        deliver(net.sessions[Host], A, action);
        net.flush();
        for (auto peer : {Host, B}) {
            const auto remote = visible(net.sessions[peer], A);
            require(remote && remote->action_animation && remote->action_animation->instance == strike &&
                    remote->action_animation->asset == path && !remote->effects,
                    "both viewers get the exact repeated clip without a duplicate particle");
        }
        require(!visible(net.sessions[C], A) && !visible(net.sessions[A], A), "no distant or local mining replay");
        net.sessions[A].update(miner, strike * 100 + 20);
        require(!net.sessions[A].next_packet(), "no mining playhead updates");
    }
}

// Stock item bursts and audited blood particles can attach to the stock root socket.
void replicates_stock_root_socket() {
    Network net{A, B};
    auto player = sample(First);
    net.sessions[Host].update(sample(First), 0);
    net.sessions[A].update(player, 0);
    net.sessions[B].update(sample(First), 0);
    net.flush();

    CharacterEffect blood{};
    blood.asset = "/Game/MadeInAbyss/Effects/Common/Blood/PS_Blood_S.PS_Blood_S";
    blood.socket = "@00";
    blood.location = {0, 0, 65};
    blood.instance = 1;
    player.effects = std::make_shared<CharacterEffects>(CharacterEffects{{blood}});
    net.sessions[A].update(player, 20);
    require(net.sessions[A].next_packet() && net.sessions[A].next_packet()->reliable, "stock blood is a reliable effect update");
    net.flush();
    const auto remote = visible(net.sessions[B], A);
    require(remote && remote->effects && remote->effects->active == std::vector<CharacterEffect>{blood},
            "the stock blood socket and offset reach peers");

    auto slash = blood;
    slash.asset = "/Game/MadeInAbyss/Effects/Item/Machete/PS_Slash.PS_Slash";
    slash.instance = 2;
    player.effects = std::make_shared<CharacterEffects>(CharacterEffects{{slash}});
    net.sessions[A].update(player, 40);
    net.flush();
    const auto swinging = visible(net.sessions[B], A);
    require(swinging && swinging->effects && swinging->effects->active == std::vector<CharacterEffect>{slash},
            "the stock machete slash can use the root socket");

    auto pickaxe = slash;
    pickaxe.asset = "/Game/MadeInAbyss/Effects/Item/Stick/PS_Stick_Combo_02.PS_Stick_Combo_02";
    pickaxe.instance = 3;
    auto wind = pickaxe;
    wind.asset = "/Game/MadeInAbyss/Effects/Item/Stick/PS_Stick_Combo_02_Wind.PS_Stick_Combo_02_Wind";
    wind.instance = 4;
    player.effects = std::make_shared<CharacterEffects>(CharacterEffects{{pickaxe, wind}});
    net.sessions[A].update(player, 60);
    net.flush();
    const auto combo = visible(net.sessions[B], A);
    require(combo && combo->effects && combo->effects->active == std::vector<CharacterEffect>{pickaxe, wind},
            "a stock pickaxe combo can carry the arc and wind on the same root socket");

    slash.asset = "/Game/MadeInAbyss/Effects/Test/PS_Eating.PS_Eating";
    player.effects = std::make_shared<CharacterEffects>(CharacterEffects{{slash}});
    net.sessions[A].update(player, 80);
    require(!net.sessions[A].next_packet(), "other particle systems cannot use the stock root socket");

    CharacterEffect poison;
    poison.asset = "/Game/MadeInAbyss/Effects/Common/Abnormal_State/PS_Tamaugachi_Poison.PS_Tamaugachi_Poison";
    poison.socket = "base-Head";
    poison.instance = 5;
    player.effects = std::make_shared<CharacterEffects>(CharacterEffects{{poison}});
    net.sessions[A].update(player, 100);
    require(net.sessions[A].next_packet() && net.sessions[A].next_packet()->reliable,
            "an observed poison activation is sent reliably");
    net.flush();
    const auto poisoned = visible(net.sessions[B], A);
    require(poisoned && poisoned->effects && poisoned->effects->active == std::vector<CharacterEffect>{poison},
            "the stock poison template and head attachment follow the remote pawn");
    poison.asset = slash.asset;
    player.effects = std::make_shared<CharacterEffects>(CharacterEffects{{poison}});
    net.sessions[A].update(player, 120);
    require(!net.sessions[A].next_packet(), "unrelated particles cannot use the poison attachment exception");
    player.effects.reset();
    net.sessions[A].update(player, 140);
    net.flush();
    require(visible(net.sessions[B], A) && !visible(net.sessions[B], A)->effects,
            "the native poison's disappearance retires the mirrored effect");
}

// Confirms that effects follow presence through reliable, change-only messages.
void replicates_cosmetic_effects() {
    Network net{A, C};
    auto player = sample(First);
    net.sessions[Host].update(sample(First), 0);
    net.sessions[A].update(player, 0);
    net.sessions[C].update(sample(Second), 0);
    net.flush();

    const auto effects = sample_effects();
    player.effects = effects;
    net.sessions[A].update(player, 10);
    const auto activation = take(net.sessions[A]);
    require(activation.reliable && !net.sessions[A].next_packet(), "one reliable message starts the active set");
    deliver(net.sessions[Host], A, activation);
    auto remote = visible(net.sessions[Host], A);
    require(remote && remote->effects && *remote->effects == *effects, "host keeps each emitter and trail field");
    require(!net.sessions[Host].next_packet(), "effects stay on the same map and are not echoed");

    net.sessions[B].reset(SessionRole::guest, B);
    net.sessions[B].on_peer_joined(Host);
    net.sessions[Host].on_peer_joined(B);
    net.sessions[B].update(sample(First), 0);
    net.flush();
    remote = visible(net.sessions[B], A);
    require(remote && remote->effects && *remote->effects == *effects, "late viewers get the current active effects");

    player.effects = std::make_shared<CharacterEffects>(*effects);
    net.sessions[A].update(player, 20);
    require(!net.sessions[A].next_packet(), "unchanged effect content is not resent");
    player.pose.x = 8;
    net.sessions[A].update(player, 40);
    const auto motion = take(net.sessions[A]);
    require(!motion.reliable && motion.bytes.size() == 35, "guest movement still carries only the pose");
    deliver(net.sessions[Host], A, motion);
    const auto forwarded_motion = take(net.sessions[Host]);
    require(!forwarded_motion.reliable && forwarded_motion.bytes.size() == 39, "forwarded pose carries no effects");
    deliver(net.sessions[B], Host, forwarded_motion);
    remote = visible(net.sessions[B], A);
    require(remote && remote->effects && *remote->effects == *effects, "received motion retains the active effects");

    auto changed = std::make_shared<CharacterEffects>(*effects);
    changed->active.pop_back();
    player.effects = changed;
    net.sessions[A].update(player, 60);
    const auto change = take(net.sessions[A]);
    auto malformed = change;
    malformed.bytes[5] = 5; // Count exceeds the four-component limit.
    deliver(net.sessions[Host], A, malformed);
    malformed = change;
    malformed.bytes[7] = 'X'; // The first asset no longer has a stock object path.
    deliver(net.sessions[Host], A, malformed);
    malformed = change;
    malformed.bytes.pop_back();
    deliver(net.sessions[Host], A, malformed);
    malformed = change;
    malformed.reliable = false;
    deliver(net.sessions[Host], A, malformed);
    deliver(net.sessions[Host], 100, change);
    remote = visible(net.sessions[Host], A);
    require(remote && remote->effects && *remote->effects == *effects && !net.sessions[Host].next_packet(),
            "invalid, unreliable, or unauthenticated changes preserve the last good effects");

    deliver(net.sessions[Host], A, change);
    deliver(net.sessions[Host], A, change);
    const auto stale = take(net.sessions[Host]);
    require(stale.peer == B && stale.reliable && !net.sessions[Host].next_packet(),
            "one reliable change goes to the matching guest even if repeated upstream");
    deliver(net.sessions[B], Host, stale);
    remote = visible(net.sessions[B], A);
    require(remote && remote->effects && *remote->effects == *changed, "the stop removes only the ended trail");

    player.effects.reset();
    net.sessions[A].update(player, 80);
    const auto clear = take(net.sessions[A]);
    require(clear.reliable && clear.bytes.size() == 5 && !net.sessions[A].next_packet(), "clear is one empty RPC");
    deliver(net.sessions[Host], A, clear);
    net.flush();
    remote = visible(net.sessions[B], A);
    require(remote && !remote->effects, "clear retires the last effect");

    net.sessions[A].update(sample(Second), 100);
    net.flush();
    require(!visible(net.sessions[B], A), "travel retires the previous appearance and effects");
    net.sessions[A].update(sample(First), 120);
    net.flush();
    deliver(net.sessions[Host], A, activation); // Stale owner map generation.
    deliver(net.sessions[B], Host, stale); // Stale subject appearance generation.
    remote = visible(net.sessions[B], A);
    const auto host_remote = visible(net.sessions[Host], A);
    require(remote && !remote->effects && host_remote && !host_remote->effects,
            "previous map generations cannot restore old effects");

    auto host_player = sample(First);
    host_player.effects = effects;
    net.sessions[Host].update(host_player, 140);
    net.flush();
    remote = visible(net.sessions[B], Host);
    require(remote && remote->effects && *remote->effects == *effects, "host-owned effects use the same viewer path");
}

// Unsent changes collapse to one pending state within the reliable outbox.
void coalesces_cosmetic_backlog() {
    Network net{A};
    auto player = sample(First);
    net.sessions[A].update(player, 0);
    net.flush();
    for (std::uint32_t instance = 3; instance < 150; ++instance) {
        auto effects = sample_effects();
        effects->active[0].instance = instance;
        player.effects = effects;
        net.sessions[A].update(player, instance);
    }
    const auto latest = take(net.sessions[A]);
    require(latest.reliable && !net.sessions[A].next_packet() && !net.sessions[A].overflowed(),
            "cosmetic backlog retains one reliable message instead of ending the session");
    net.sessions[Host].update(sample(First), 150);
    deliver(net.sessions[Host], A, latest);
    const auto remote = visible(net.sessions[Host], A);
    require(remote && remote->effects && *remote->effects == *player.effects, "backlog includes the latest effects");
}

// Routes health across maps and restores the roster for a newly connected client.
void replicates_session_health() {
    Network net{A, C};
    auto host = sample(First);
    host.health = PlayerHealth{420, 460};
    auto player = sample(First, 15);
    player.health = PlayerHealth{295.5f, 340};
    net.sessions[Host].update(host, 0);
    net.sessions[A].update(player, 0);
    net.sessions[C].update(sample(Second), 0);
    net.flush();
    require(health_of(net.sessions[Host], A) == player.health &&
            health_of(net.sessions[C], A) == player.health && health_of(net.sessions[C], Host) == host.health &&
            !health_of(net.sessions[A], A) && !visible(net.sessions[C], A),
            "health follows the session and includes the host without echo");

    net.sessions[A].update(player, 20);
    require(!net.sessions[A].next_packet(), "unchanged health stays off the wire");
    player.pose.x += 10;
    net.sessions[A].update(player, 40);
    const auto movement = take(net.sessions[A]);
    require(!movement.reliable && movement.bytes.size() == 35 && !net.sessions[A].next_packet(),
            "movement retains its 35-byte format independently of health");
    deliver(net.sessions[Host], A, movement);
    net.flush();

    net.sessions[A].update(std::nullopt, 50);
    net.flush();
    require(health_of(net.sessions[C], A) == player.health && health_of(net.sessions[Host], A) == player.health,
            "a missing gameplay observation preserves the reported health");

    const auto prior = player.health;
    player.map = 0; // Health can update even without a playable map.
    player.health = PlayerHealth{0, 380};
    net.sessions[A].update(player, 60);
    const auto changed = take(net.sessions[A]);
    require(changed.reliable && changed.bytes.size() == 9 && !net.sessions[A].next_packet(),
            "guest sends two health values in one reliable message");

    auto invalid = changed; // A zero maximum is invalid even with zero current health.
    std::fill(invalid.bytes.end() - 4, invalid.bytes.end(), std::uint8_t{0});
    deliver(net.sessions[Host], A, invalid);
    invalid = changed;
    invalid.bytes.pop_back();
    deliver(net.sessions[Host], A, invalid);
    invalid = changed;
    invalid.reliable = false;
    deliver(net.sessions[Host], A, invalid);
    deliver(net.sessions[Host], B, changed);
    require(health_of(net.sessions[Host], A) == prior && !health_of(net.sessions[Host], B) &&
            !net.sessions[Host].next_packet(), "invalid or unauthenticated health cannot change the roster");

    deliver(net.sessions[Host], A, changed);
    deliver(net.sessions[Host], A, changed);
    const auto forwarded = take(net.sessions[Host]);
    require(forwarded.reliable && forwarded.peer == C && forwarded.bytes.size() == 17 &&
            !net.sessions[Host].next_packet(), "the host forwards one update with the authenticated identity");
    deliver(net.sessions[C], Host, forwarded);
    require(health_of(net.sessions[C], A) == player.health, "zero health and the new maximum reach the viewer");

    net.sessions[B].reset(SessionRole::guest, B);
    net.sessions[B].on_peer_joined(Host);
    const PlayerCheckpoint checkpoint{First, 1, Campaign::deep, {}};
    net.sessions[Host].on_peer_joined(B, checkpoint);
    net.flush();
    require(net.sessions[B].take_restore().has_value() && health_of(net.sessions[B], A) == player.health &&
            health_of(net.sessions[B], Host) == host.health, "new guests receive the roster while restoration is pending");

    net.sessions[Host].on_peer_left(A);
    net.sessions[A].on_peer_left(Host);
    net.flush();
    require(!health_of(net.sessions[Host], A) && !health_of(net.sessions[C], A) &&
            !health_of(net.sessions[B], A) && net.sessions[A].peer_health().empty(),
            "connection loss removes bars and clears the disconnected roster");

    net.sessions[A].on_peer_joined(Host);
    net.sessions[Host].on_peer_joined(A);
    net.sessions[A].update(player, 70); // Recapture the same health before the join arrives.
    net.flush();
    require(health_of(net.sessions[Host], A) == player.health && health_of(net.sessions[C], A) == player.health,
            "rejoining republishes the first cached sample even if it matches the old session");
}

// The stock combat proxy eligibility follows only the matching peer's authenticated health.
void combat_presence_follows_peer_health() {
    Network net{A, B};
    auto host = sample(First);
    host.health = PlayerHealth{210, 300};
    auto guest = sample(First);
    net.sessions[Host].update(host, 0);
    net.sessions[A].update(guest, 0);
    net.sessions[B].update(sample(First), 0);
    net.flush();
    require(visible(net.sessions[Host], A)->combat_alive, "unknown health keeps the ordinary guest presence");

    guest.health = PlayerHealth{0, 320};
    net.sessions[A].update(guest, 100);
    net.flush();
    require(!visible(net.sessions[Host], A)->combat_alive && !visible(net.sessions[B], A)->combat_alive &&
            visible(net.sessions[Host], B)->combat_alive && health_of(net.sessions[B], Host) == host.health,
            "one guest's death removes only that guest from combat eligibility");

    guest.health = PlayerHealth{120, 320};
    net.sessions[A].update(guest, 200);
    net.flush();
    require(visible(net.sessions[Host], A)->combat_alive && visible(net.sessions[B], A)->combat_alive,
            "valid health after a respawn restores combat eligibility");
}

// The host can return to Map 19 while the guest is still in the stock defeat sequence.
void staggered_party_respawn() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto ready = sample(First, 180);
    ready.level = 19;
    ready.campaign = Campaign::deep;
    host.update(ready, 0);
    auto fallen = ready;
    fallen.pose.x = 25;
    guest.update(fallen, 0);
    net.flush();
    auto death = std::make_shared<ActionAnimation>();
    death->asset = "/Game/MadeInAbyss/Characters/Seeker/Animations/Default/A_Seeker_C_Die_Down.A_Seeker_C_Die_Down";
    death->instance = 1;
    death->clip_end = 1;
    fallen.action_animation = death;
    guest.update(fallen, 25);
    const auto old_action = take(guest);
    deliver(host, A, old_action);
    const auto prior = visible(host, A);
    require(prior && prior->action_animation, "the original visit shows the guest's death animation");
    host.update(std::nullopt, 50, true, true);
    guest.update(std::nullopt, 50);
    net.flush();
    host.update(ready, 500);
    guest.update(std::nullopt, 500);
    net.flush();
    require(host.visible_remotes().empty(), "the host respawn cannot restore a guest still in the defeat scene");
    guest.update(ready, 2000);
    net.flush();
    const auto current = visible(host, A);
    require(current && current->appearance != prior->appearance, "the guest returns under a fresh appearance");
    guest.update(ready, 2100);
    deliver(host, A, old_action);
    net.flush();
    const auto peers = host.visible_remotes();
    require(peers.size() == 1 && peers.front().appearance == current->appearance &&
            peers.front().pose == ready.pose && !peers.front().action_animation,
            "repeated recovery and late death packets leave one fresh guest at the new position");
}

// Keeps the newest health and effects independently while the sender is backlogged.
void coalesces_health_backlog() {
    Network net{A};
    auto player = sample(First);
    net.sessions[Host].update(sample(First), 0);
    net.sessions[A].update(player, 0);
    net.flush();
    player.effects = sample_effects();
    for (std::uint64_t index = 1; index <= 150; ++index) {
        player.health = PlayerHealth{static_cast<float>(index), 340};
        net.sessions[A].update(player, index);
    }
    const auto effects = take(net.sessions[A]);
    const auto health = take(net.sessions[A]);
    require(effects.reliable && health.reliable && !net.sessions[A].next_packet() && !net.sessions[A].overflowed(),
            "one health update and one effect update remain pending");
    deliver(net.sessions[Host], A, effects);
    deliver(net.sessions[Host], A, health);
    const auto remote = visible(net.sessions[Host], A);
    require(health_of(net.sessions[Host], A) == player.health && remote && remote->effects &&
            *remote->effects == *player.effects, "each queued state retains its newest value");
}

// A reconnect with the same ID must reject old data and preserve departure controls.
void reconnect_and_departure() {
    Network net{A, B, C};
    net.sessions[Host].update(sample(First), 0);
    net.sessions[A].update(sample(First, 1), 0);
    net.sessions[B].update(sample(First, 2), 0);
    net.sessions[C].update(sample(Second, 3), 0);
    net.flush();
    net.sessions[A].update(sample(First, 20), 68);
    deliver(net.sessions[Host], A, take(net.sessions[A]));
    const auto stale = take(net.sessions[Host]);

    // This queues the departure from B's map before the host sees a disconnect.
    net.sessions[A].update(sample(Second, 5), 80);
    deliver(net.sessions[Host], A, take(net.sessions[A]));
    net.sessions[Host].on_peer_left(A);
    net.flush();
    require(!visible(net.sessions[B], A) && !visible(net.sessions[C], A),
            "queued departures survive a subsequent disconnect");

    net.sessions[A].reset(SessionRole::guest, A);
    net.sessions[A].on_peer_joined(Host);
    net.sessions[Host].on_peer_joined(A);
    net.sessions[A].update(sample(First, 55), 0);
    net.flush();
    require(peer_pose(net.sessions[B], A).x == 55, "reconnecting peer appears in its new session");
    deliver(net.sessions[B], Host, stale);
    require(peer_pose(net.sessions[B], A).x == 55, "old incarnation cannot overwrite a reconnect");
}

// Invalid control and malformed data must leave visible state consistent.
void invalid_inputs() {
    Network net{A};
    net.sessions[Host].update(sample(First), 0);
    deliver(net.sessions[A], Host, take(net.sessions[Host])); // Admit the guest before sampling a map.
    net.sessions[A].update(sample(First, -810.25f, {std::numeric_limits<float>::max(),
                          -std::numeric_limits<float>::max(), std::numeric_limits<float>::quiet_NaN()}), 0);
    auto arrival = take(net.sessions[A]);
    require(arrival.reliable && arrival.bytes.size() == 46, "map RPC includes its travel ID, campaign and pose");
    auto unreliable = arrival;
    unreliable.reliable = false;
    deliver(net.sessions[Host], A, unreliable);
    auto long_message = arrival;
    long_message.bytes.push_back(0);
    deliver(net.sessions[Host], A, long_message);
    auto bad_position = arrival;
    const std::uint8_t ieee_nan[]{0x00, 0x00, 0xc0, 0x7f};
    std::copy_n(ieee_nan, 4, bad_position.bytes.begin() + 18);
    deliver(net.sessions[Host], A, bad_position);
    for (std::size_t bytes = 0; bytes < arrival.bytes.size(); ++bytes) {
        net.sessions[Host].on_message(A, arrival.bytes.data(), bytes, true);
    }
    deliver(net.sessions[Host], B, arrival);
    require(net.sessions[Host].visible_remotes().empty(), "truncated, forged, and unreliable control is rejected");
    deliver(net.sessions[Host], A, arrival);
    net.flush();
    const auto decoded = peer_pose(net.sessions[Host], A);
    require(decoded.x == -810.25f, "negative fractional coordinate decoded correctly");
    require(decoded.velocity.x == 0 && decoded.velocity.y == 0 && decoded.velocity.z == 0,
            "invalid local velocity is cleared before sending");

    // Retain the last good sample on a brief numeric failure in the same world.
    net.sessions[A].update(sample(First, std::numeric_limits<float>::quiet_NaN()), 100);
    require(!net.sessions[A].next_packet(), "bad pose in current map retains last valid presence");
    net.sessions[A].update(sample(Second, std::numeric_limits<float>::infinity()), 200);
    net.flush();
    require(net.sessions[Host].visible_remotes().empty(), "invalid pose during travel removes old visibility");
}

// A slow Steam peer must not stall the lobby or receive its own reliable events out of order.
void isolates_reliable_backpressure() {
    Network net{A, B, C};
    for (auto& [id, endpoint] : net.sessions) endpoint.update(sample(First), 0);
    net.flush();
    auto& host = net.sessions.at(Host);
    require(host.heal_peer(A) && host.heal_peer(B) && host.heal_peer(A), "queue interleaved reliable events");
    const auto first = host.next_packet()->bytes;
    int tries = 0;
    const auto slow_a = [&](const SessionPacket& packet) {
        if (packet.peer == A) {
            ++tries;
            return false;
        }
        deliver(net.sessions.at(packet.peer), Host, packet);
        return true;
    };
    require(host.drain_packets(10, 256, slow_a).empty() && tries == 1 && net.sessions.at(B).take_heal() == First,
            "one failed send skips later sends to the same guest only");
    require(host.next_packet() && host.next_packet()->bytes == first, "first unsent command remains at the front");
    std::vector<SessionPacket> recovered;
    const auto retry = [&](const SessionPacket& packet) { recovered.push_back(packet); return true; };
    require(host.drain_packets(900, 256, retry).empty() && recovered.size() == 2 &&
            recovered[0].bytes == first && recovered[1].bytes != first && !host.next_packet(),
            "a recovered peer receives both commands in order");
    require(host.heal_peer(A) && host.heal_peer(C), "queue a fresh blockage");
    require(host.drain_packets(2000, 256, slow_a).empty() && net.sessions.at(C).take_heal() == First,
            "recovery resets only the old stall deadline");
    host.update(sample(First, 20), 2100);
    require(host.drain_packets(3999, 256, slow_a).empty() && peer_pose(net.sessions.at(B), Host).x == 20,
            "healthy viewers keep moving before the stall deadline");
    require(host.drain_packets(4000, 256, slow_a) == std::set<PeerId>{A}, "only the persistently blocked peer times out");
    host.on_peer_left(A);
    net.flush();
    const std::string mesh = "/Game/MadeInAbyss/Items/3915InsectBody/S_3915InsectBody.S_3915InsectBody";
    const LootView loot{First, {{9, LootKind::ground, 0, mesh, sample(First).pose, {}, 0, TestPickupReach}}};
    net.seed_loot_owner(4000);
    host.update_loot(loot);
    net.flush();
    require(net.sessions.at(B).submit_loot_claim(9), "the blocked guest starts with a valid claim");
    net.flush();
    require(host.take_loot_claims().size() == 1, "host received the pending claim");
    require(!host.overflowed() && host.heal_peer(B), "remaining guests continue after removal");

    // A blocked guest can reach the hard queue cap before its timeout expires.
    require(host.drain_packets(5000, 256, [](const SessionPacket&) { return false; }).empty(),
            "a new guest starts its own stall timer");
    for (int i = 0; i < 3000 && host.heal_peer(B); ++i) {}
    require(!host.send_loot_grant({B, First, 9, {{3915, 1, -1}}}) && !host.heal_peer(B),
            "an overloaded peer cannot be reported as receiving a grant or action after eviction");
    auto updated = sample(First, 20);
    updated.health = PlayerHealth{50, 100};
    host.update(updated, 5100);
    require(!host.overflowed() && host.drain_packets(5100, 256, slow_a) == std::set<PeerId>{B},
            "exhausting reliable capacity retires the blocked guest only");
    require(health_of(net.sessions.at(C), Host) == updated.health,
            "the healthy viewer still receives the new reliable state");
    require(net.sessions.at(C).visible_loot().items.size() == 1,
            "refused grant does not produce a false pickup removal for healthy viewers");
}

// The outbox stays bounded when reliable messages cannot make progress.
void bounded_outbox() {
    Session guest;
    Session host;
    host.reset(SessionRole::host, Host);
    host.on_peer_joined(A);
    guest.reset(SessionRole::guest, A);
    guest.on_peer_joined(Host);
    deliver(guest, Host, take(host));
    for (std::uint64_t index = 0; index < 1'000; ++index) {
        guest.update(sample(index % 2 == 0 ? First : Second), index);
    }
    require(guest.overflowed(), "reliable backpressure fails explicitly");
    std::size_t count{};
    while (guest.next_packet()) {
        guest.finish_packet();
        ++count;
    }
    require(count == 256, "outbox has a hard limit");
    guest.reset(SessionRole::idle, 0);
    require(!guest.overflowed() && !guest.next_packet(), "reset clears backpressure state");
}

// Validates whole batches before applying independently sequenced motion for each appearance.
void validates_player_motion_batches() {
    Network net{A, B};
    auto& host = net.sessions.at(Host);
    auto& sender = net.sessions.at(A);
    auto& observer = net.sessions.at(B);
    for (auto& entry : net.sessions) entry.second.update(sample(First), 0);
    net.flush();
    host.update(sample(First, 10), 20);
    sender.update(sample(First, 25), 20);
    deliver(host, A, take(sender));
    sender.update(sample(First, 35), 40);
    deliver(host, A, take(sender));
    take(host); // Update for A.
    const auto both = take(host);
    require(!host.next_packet() && both.peer == B && both.bytes.size() == 73,
            "newer motion replaces the matching unsent row without displacing a different subject");
    auto bad = both;
    bad.bytes.pop_back();
    deliver(observer, Host, bad);
    bad = both;
    std::copy_n(bad.bytes.begin() + 5, 4, bad.bytes.begin() + 39);
    deliver(observer, Host, bad);
    require(peer_pose(observer, Host).x == 0 && peer_pose(observer, A).x == 0,
            "a truncated or duplicate row cannot partly change the visible party");
    sender.update(sample(First, 45), 60);
    deliver(host, A, take(sender));
    deliver(observer, Host, take(host));
    deliver(observer, Host, both);
    require(peer_pose(observer, Host).x == 10 && peer_pose(observer, A).x == 45,
            "a late batch can fill an older subject without rolling back a newer one");
    sender.update(sample(First, 55), 80);
    deliver(host, A, take(sender));
    const auto retired = take(host);
    sender.update(sample(Second), 100);
    net.flush();
    sender.update(sample(First, 100), 120);
    net.flush();
    deliver(observer, Host, retired);
    require(peer_pose(observer, A).x == 100, "retired appearances cannot move a returning player");
}

// Verifies the room cap and latest-state coalescing during a burst.
void full_party() {
    constexpr PeerId Extra = MaxPlayers + 1;
    Network net{2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, Extra};
    for (auto& [peer, session] : net.sessions) {
        session.update(sample(First, static_cast<float>(peer)), 0);
    }
    net.flush();
    for (PeerId peer = Host; peer <= MaxPlayers; ++peer) {
        require(net.sessions[peer].visible_remotes().size() == MaxGuests, "all sixteen members see fifteen other peers");
    }
    require(net.sessions[Extra].visible_remotes().empty(), "seventeenth peer is outside the room cap");
    for (std::uint64_t tick = 1; tick <= 16; ++tick) {
        net.sessions[A].update(sample(First, static_cast<float>(10 * tick)), 70 * tick);
    }
    const auto latest = take(net.sessions[A]);
    require(!latest.reliable && !net.sessions[A].next_packet(), "backlog coalesces unsent snapshots");
    deliver(net.sessions[Host], A, latest);
    net.flush();
    const auto latest_remote = visible(net.sessions[B], A);
    require(latest_remote && latest_remote->pose.x == 160 && latest_remote->sequence == 16,
            "latest pose and sequence survive a backlog");

    auto& host = net.sessions[Host];
    for (PeerId peer = Host; peer <= MaxPlayers; ++peer) {
        auto& session = net.sessions[peer];
        session.update(sample(First, 200 + static_cast<float>(peer)), 1'200);
        if (peer != Host) deliver(host, peer, take(session));
    }
    std::size_t wave{};
    while (host.next_packet()) {
        const auto packet = take(host);
        require(!packet.reliable && packet.bytes.size() == 5 + 34 * MaxGuests,
                "one bounded motion batch describes all fifteen other players");
        deliver(net.sessions[packet.peer], Host, packet);
        ++wave;
    }
    require(wave == MaxGuests && !host.overflowed(), "one full party's motion uses one message per viewer");
    require(peer_pose(net.sessions[MaxPlayers], A).x == 202 && peer_pose(net.sessions[A], MaxPlayers).x == 216,
            "movement routes between the first and last admitted guests");

    host.on_peer_left(MaxPlayers);
    net.sessions[MaxPlayers].on_peer_left(Host);
    host.on_peer_joined(Extra);
    net.flush();
    require(!visible(host, MaxPlayers) && visible(host, Extra) && net.sessions[Extra].visible_remotes().size() == MaxGuests,
            "a departure makes room without dropping any existing remote");
}

// A busy native map can carry more than eight live enemies without splitting its reliable roster.
void large_enemy_roster() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();
    const std::string man_toyer = "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Meshes/SK_1180_Body.SK_1180_Body";
    const std::string vine_binder = "/Game/MadeInAbyss/Enemies/1400Tsurufurisou/Meshes/SK_1400_Body.SK_1400_Body";
    EnemyView view{First, {}};
    for (std::uint32_t id = 1; id <= MaxSharedEnemies; ++id) {
        view.enemies.push_back({id, id % 2 ? man_toyer : vine_binder, sample(First).pose, {50, 50}});
    }
    host.update_enemies(view, 0);
    const auto roster = take(host);
    require(roster.reliable && roster.bytes.size() > 2048 && roster.bytes.size() <= MaxSessionPayload &&
            !host.next_packet(), "a large roster is one bounded reliable update");
    deliver(guest, Host, roster);
    require(guest.visible_enemies().enemies.size() == MaxSharedEnemies &&
            guest.visible_enemies().enemies.back().mesh == vine_binder, "the guest receives the full mixed enemy roster");
    auto detail = std::make_shared<EnemyPresentation>();
    detail->scale_percent = 60;
    view.enemies.back().presentation = detail;
    view.enemies.back().pose.x = 844;
    view.enemies.back().health.current = 31;
    host.update_enemies(view, 20);
    net.flush();
    const auto& last = guest.visible_enemies().enemies.back();
    require(last.pose.x == 844 && last.health.current == 31 && last.presentation &&
            last.presentation->scale_percent == 60, "the last roster bit carries motion, HP and a scaled body");
    host.update_enemies(view, 40);
    while (const auto* pending = host.next_packet()) {
        require(!pending->reliable, "an unchanged scale must not resend a reliable appearance");
        host.finish_packet();
    }
    view.enemies.back().presentation = std::make_shared<EnemyPresentation>();
    host.update_enemies(view, 60);
    net.flush();
    require(last.presentation && last.presentation->scale_percent == 100, "the guest restores unit size");
}

/// Living health updates stay sparse and independent of motion, including through a delegated map.
void sparse_enemy_health(bool delegated) {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    const PeerId publisher = delegated ? A : Host;
    auto& owner = net.sessions[publisher];
    auto& viewer = net.sessions[B];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    auto away = here;
    away.map = Second;
    host.update(delegated ? away : here, 0);
    if (delegated) net.sessions[A].update(here, 0);
    net.flush();
    viewer.update(here, 0);
    net.flush();
    require(owner.local_enemy_owner(), "the correct simulator owns the health test roster");

    const std::string mesh = "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body";
    EnemyView world{First, {}};
    for (std::uint32_t id = 1; id <= MaxSharedEnemies; ++id) {
        world.enemies.push_back({id, mesh, here.pose, {100, 100}});
    }
    owner.update_enemies(world, 0);
    net.flush();
    const auto next_for_viewer = [&] {
        if (delegated) deliver(host, publisher, take(owner));
        auto sent = take(host);
        require(sent.peer == B && sent.reliable, "the health payload targets its same-map viewer reliably");
        return sent;
    };
    const auto& rows = viewer.visible_enemies().enemies;
    require(rows.size() == MaxSharedEnemies, "the full baseline arrived before the first health delta");
    world.enemies[5].health.current = 90;
    owner.update_enemies(world, 17);
    const auto older = next_for_viewer();
    const std::size_t envelope = delegated ? 5 : 0;
    require(older.bytes.size() == envelope + 30 && !host.next_packet() && !owner.next_packet(),
            "one living HP change in a full roster carries only its scope, ID, version and HP");
    auto invalid = older;
    invalid.reliable = false;
    deliver(viewer, Host, invalid);
    invalid = older;
    std::fill(invalid.bytes.end() - 4, invalid.bytes.end(), std::uint8_t{});
    deliver(viewer, Host, invalid);
    deliver(viewer, A, older);
    require(rows[5].health.current == 100, "unreliable, forged and zero-HP deltas cannot alter a live enemy");

    world.enemies[5].health.current = 80;
    owner.update_enemies(world, 34);
    world.enemies[2].health.current = 74;
    owner.update_enemies(world, 51);
    const auto packed = next_for_viewer();
    require(packed.bytes.size() == envelope + 42 && !host.next_packet() && !owner.next_packet(),
            "under pressure a reliable batch keeps changes for both IDs");
    invalid = packed;
    invalid.bytes.pop_back();
    deliver(viewer, Host, invalid);
    require(rows[2].health.current == 100, "a truncated final row cannot apply the earlier row");
    deliver(viewer, Host, packed);
    deliver(viewer, Host, older);
    deliver(viewer, Host, packed);
    require(rows[5].health.current == 80 && rows[2].health.current == 74 && rows[1].health.current == 100,
            "replayed and reordered health cannot undo a newer value or change an untouched row");

    world.enemies[2].health.current = 89;
    world.enemies[2].pose.x = 125;
    owner.update_enemies(world, 68);
    net.flush();
    require(rows[2].health.current == 89 && rows[2].pose.x == 125, "healing and concurrent movement both arrive");
    net.sessions[C].update(here, 75);
    net.flush();
    owner.update_enemies(world, 85);
    net.flush();
    const auto& joined = net.sessions[C].visible_enemies().enemies;
    require(joined.size() == rows.size() && joined[2].health == rows[2].health &&
            joined[5].health == rows[5].health, "late viewers receive current HP in their baseline");

    world.enemies[5].health.current = 42;
    owner.update_enemies(world, 102);
    world.enemies[5].health.current = 0;
    owner.update_enemies(world, 119);
    net.flush();
    deliver(viewer, Host, packed);
    require(rows[5].health.current == 0 && joined[5].health.current == 0,
            "a reliable death roster retires unsent and delayed HP batches");
}

// Exercises authoritative enemy metadata, compact poses, and both kinds of map change.
void shared_enemies() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& second = net.sessions[B];
    auto& other_map = net.sessions[C];
    host.update(sample(First), 0);
    first.update(sample(First), 0);
    second.update(sample(First), 0);
    other_map.update(sample(Second), 0);
    net.flush();

    const std::string mesh = "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body";
    EnemyView view{First, {}};
    view.enemies.push_back({7, mesh, sample(First, 30).pose, {70, 100}});
    view.enemies.push_back({8, "/Game/Custom/Fake.Fake", sample(First).pose, {70, 100}});
    view.enemies.push_back({9, mesh, sample(First).pose, {101, 100}});
    view.enemies.push_back({7, mesh, sample(First, 99).pose, {70, 100}});
    host.update_enemies(view, 0);
    const auto roster = take(host);
    const auto second_roster = take(host);
    require(roster.peer == A && second_roster.peer == B && roster.reliable && second_roster.reliable &&
            roster.bytes.size() < 2048 && !host.next_packet(), "only same-map guests receive a bounded reliable enemy roster");

    // Neither a guest's own samples nor its claims on the wire can create an enemy view.
    first.update_enemies(view, 0);
    deliver(host, A, roster);
    deliver(first, B, roster);
    auto malformed = roster;
    malformed.bytes.push_back(0);
    deliver(first, Host, malformed);
    require(!first.next_packet() && !host.next_packet() && !first.visible_enemies().map &&
            !host.visible_enemies().map && !other_map.visible_enemies().map, "forged and malformed enemy state is ignored");
    deliver(first, Host, roster);
    deliver(second, Host, second_roster);
    const auto& initial = first.visible_enemies();
    require(initial.map == First && initial.enemies.size() == 1 && initial.enemies[0].id == 7 &&
            initial.enemies[0].mesh == mesh && initial.enemies[0].pose.x == 30 &&
            initial.enemies[0].health == PlayerHealth{70, 100}, "host roster strips invalid entries and carries native health");

    view.enemies[0].pose = sample(First, 45, {60, 0, 0}).pose;
    host.update_enemies(view, 16);
    require(!host.next_packet(), "an enemy motion slot does not send twice");
    host.update_enemies(view, 17);
    const auto older = take(host);
    require(older.peer == A && !older.reliable && older.bytes.size() == 40,
            "one-row enemy motion carries only bounded location, heading and identity");
    deliver(second, Host, take(host));
    view.enemies[0].pose.x = 55;
    host.update(sample(First, 14), 200);
    host.update_enemies(view, 200);
    net.flush();
    deliver(first, Host, older);
    require(first.visible_enemies().enemies[0].pose.x == 55 && peer_pose(first, Host).x == 14,
            "stale enemy motion is ignored and the player motion stream remains independent");

    view.enemies[0].health.current = 0;
    host.update_enemies(view, 300);
    const auto health = take(host);
    require(health.reliable, "authoritative health changes use reliable metadata");
    deliver(first, Host, health);
    net.flush();
    deliver(first, Host, older);
    require(first.visible_enemies().enemies[0].pose.x == 55 &&
            first.visible_enemies().enemies[0].health == PlayerHealth{0, 100},
            "latest health and pose survive packets from older rosters");

    first.update(sample(First), 751);
    deliver(first, Host, older);
    require(!first.enemy_motion_fresh() && first.visible_enemies().map == First &&
            first.visible_enemies().enemies.size() == 1 && first.visible_enemies().enemies[0].id == 7 &&
            first.visible_enemies().enemies[0].pose.x == 55,
            "stalled enemy motion retains the reliable roster and last position");
    view.enemies[0].pose.x = 57;
    host.update_enemies(view, 800);
    net.flush();
    require(first.enemy_motion_fresh() && first.visible_enemies().enemies[0].id == 7 &&
            first.visible_enemies().enemies[0].pose.x == 55, "an empty heartbeat refreshes authority without moving a dead enemy");
    first.update(sample(Second), 900);
    deliver(first, Host, health);
    require(!first.visible_enemies().map, "guest travel clears the view and ignores its old epoch");
    net.flush();
    host.update(sample(Second), 900);
    net.flush();
    require(!second.visible_enemies().map && !other_map.visible_enemies().map, "host travel clears the departed map immediately");
    view.map = Second;
    other_map.update_enemies(view, 900);
    net.flush();
    host.update(sample(Second), 5899);
    net.flush();
    require(other_map.local_enemy_owner() && host.remote_enemy_owner() == C &&
            host.visible_enemies().enemies.size() == 1 && host.visible_enemies().enemies.front().health.current == 0,
            "a dead-only roster belongs to the active simulator until its five-second timeout");
    host.update(sample(Second), 5900);
    net.flush();
    require(host.local_enemy_owner() && !other_map.local_enemy_owner() && first.visible_enemies().map == Second &&
            host.enemy_restore_seed().map == Second && host.enemy_restore_seed().enemies.empty(),
            "a silent simulator yields an empty seed without resurrecting dead enemies");
    first.on_peer_left(Host);
    require(!first.visible_enemies().map, "disconnect clears authoritative enemy state");
}

// A living retirement is a display transition, not a death or loot grant.
void guest_swing_steering() {
    const auto pawn = sample(First).pose;
    const auto yaw = guest_swing_yaw(pawn, {50,112,-47});
    require(yaw && std::abs(*yaw - 63.435f) < .01f, "a nearby off-axis creature provides a ground turn");
    require(!guest_swing_yaw(pawn, {0,12,-47}) && !guest_swing_yaw(pawn, {0,-40,-47}) &&
            !guest_swing_yaw(pawn, {120,28,-47}) && !guest_swing_yaw(pawn, {0,163,-47}) &&
            !guest_swing_yaw(pawn, {0,75,55}), "overlap, rear, sideways, distant and high points cannot steer the swing");
    auto seam = pawn;
    seam.yaw = 179;
    require(guest_swing_yaw(seam, {-100,7,-47}).has_value(), "angles wrap across the signed yaw seam");
}

void shares_enemy_bursts(bool delegated) {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[delegated ? A : Host];
    auto& guest = net.sessions[B];
    host.update(sample(delegated ? Second : First), 0);
    if (delegated) net.sessions[A].update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();
    EnemyView view{First, {{7, std::string(ZariganiBody), sample(First, 30).pose, {831, 1200}},
                           {8, std::string(KameBody), sample(First, 60).pose, {55, 100}},
                           {9, std::string(KujakuBody), sample(First, 20).pose, {70, 100}}}};
    for (const auto& effect : StockBursts) {
        if (story_fight(effect.mesh) || std::ranges::find(view.enemies, effect.mesh, &EnemyVisual::mesh) != view.enemies.end()) continue;
        view.enemies.push_back({static_cast<std::uint32_t>(7 + view.enemies.size()), std::string(effect.mesh),
                                sample(First, 24).pose, {70,100}});
    }
    owner.update_enemies(view, 20);
    net.flush();
    SceneCue cue{SceneCueKind::enemy_burst, First, sample(First, 24).pose};
    cue.enemy = 7;
    cue.stage = 4;
    cue.pitch = -31;
    cue.roll = 9;
    require(!guest.publish_scene_cue(cue), "an observer cannot simulate an enemy attack");
    require(StockBursts[4].particle.ends_with("PS_Ene1020_Shock_Wave_Ring") &&
            StockBursts[4].scale == std::array<float,3>{1.5f,1.5f,2} && StockBursts[5].offset_z == -200.f,
            "double and single hand use their separate SDK transforms");
    for (std::size_t i = 0; i < std::size(StockBursts); ++i) {
        cue.stage = static_cast<std::uint8_t>(i);
        if (story_fight(StockBursts[i].mesh)) continue;
        cue.enemy = std::ranges::find(view.enemies, StockBursts[i].mesh, &EnemyVisual::mesh)->id;
        require(owner.publish_scene_cue(cue), "map simulator can report a validated stock emitter");
        net.flush();
        const auto received = guest.take_scene_cues();
        require(received.size() == 1 && received[0].stage == i && received[0].enemy == cue.enemy &&
                received[0].position == cue.position && received[0].pitch == -31 && received[0].roll == 9 &&
                owner.take_scene_cues().empty() && host.take_scene_cues().empty(),
                "exactly one cosmetic burst reaches the matching viewer without echo or cross-map leakage");
    }
    cue.stage = 4;
    cue.enemy = 8;
    require(!owner.publish_scene_cue(cue), "an attack cannot borrow a different family's particle");
    cue.enemy = 7;
    cue.stage = 255;
    require(!owner.publish_scene_cue(cue), "unknown burst IDs cannot request arbitrary assets");
    cue.stage = 4;
    cue.position.x += 10000;
    require(!owner.publish_scene_cue(cue), "an unrelated location cannot receive the attack");
}

void living_enemy_fades(bool delegated) {
    enemy_materials::LivingFade fade;
    require(fade.alpha(100, 100) == 0.f && std::abs(fade.alpha(100, 600) - .5f) < .001f &&
            fade.alpha(50, 1100) == 1.f, "an entrance advances between packets and never restarts on a late sample");
    require(std::abs(fade.alpha(-60, 1300) - .6f) < .001f && fade.leaving(1899) && !fade.leaving(1900) &&
            fade.alpha(-60, 1900) == 0.f && fade.alpha(0, 1910) == 1.f, "a departure finishes and resets independently of death");
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[delegated ? A : Host];
    auto& guest = net.sessions[B];
    host.update(sample(delegated ? Second : First), 0);
    if (delegated) net.sessions[A].update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();
    EnemyView view{First, {{7, std::string(StockMothMesh), sample(First, 30).pose, {55, 100}},
                           {8, "/Game/MadeInAbyss/Enemies/1210Hachidori/Meshes/SK_1210_Body.SK_1210_Body",
                            sample(First, 60).pose, {42, 80}}}};
    auto& moth = view.enemies.front();
    moth.fade = 85;
    owner.update_enemies(view, 20);
    net.flush();
    const auto& rows = guest.visible_enemies().enemies;
    require(rows.size() == 2 && rows[0].fade == 85 && !rows[1].fade,
            "baseline includes the current living appearance phase without changing other enemies");
    moth.fade = 0;
    view.enemies.back().fade = -72;
    owner.update_enemies(view, 240);
    const auto motion = take(owner);
    auto& receiver = delegated ? host : guest;
    const auto sender = delegated ? A : Host;
    auto malformed = motion;
    malformed.bytes.back() = 127;
    deliver(receiver, sender, malformed);
    malformed = motion;
    malformed.bytes.pop_back();
    deliver(receiver, sender, malformed);
    net.flush();
    require(rows[0].fade == 85 && !rows[1].fade, "invalid or truncated phases cannot partially clear the roster");
    deliver(receiver, sender, motion);
    net.flush();
    require(!rows[0].fade && rows[1].fade == -72 && rows[1].health.current == 42,
            "stationary fade changes arrive without health, movement or a fake corpse");
    view.enemies.back().fade = -40;
    owner.update_enemies(view, 540);
    net.flush();
    deliver(receiver, sender, motion);
    net.flush();
    require(rows[1].fade == -40 && rows[1].id == 8, "late phases cannot rewind an ongoing fade");
    view.enemies.back().fade = 64;
    owner.update_enemies(view, 780);
    net.flush();
    require(rows[1].fade == 64 && rows[1].health.current == 42, "a living reappearance reverses retirement");
    view.enemies.back().health.current = 0;
    owner.update_enemies(view, 880);
    net.flush();
    require(!rows[1].fade && !rows[1].health.current, "death takes priority over a stale living fade");
}

// Exercises loss repair and out-of-order sparse batches independently of the reliable roster.
void sparse_enemy_motion() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();
    const std::string mesh = "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body";
    EnemyView view{First, {{7, mesh, sample(First, 30).pose, {70, 100}},
                          {8, mesh, sample(First, 60).pose, {60, 100}}}};
    host.update_enemies(view, 0);
    net.flush();
    view.enemies[0].pose.x = 45;
    host.update_enemies(view, 17);
    const auto late = take(host);
    host.update_enemies(view, 34);
    take(host); // Model losing the first final-pose repeat.
    host.update_enemies(view, 50);
    const auto repaired = take(host);
    require(late.bytes.size() == 40 && repaired.bytes.size() == 40, "only the moving or settling row is transmitted");
    view.enemies[1].pose.x = 70;
    host.update_enemies(view, 67);
    const auto other = take(host);
    deliver(guest, Host, other);
    require(other.bytes.size() == 40 && guest.visible_enemies().enemies[0].pose.x == 30 &&
            guest.visible_enemies().enemies[1].pose.x == 70, "a different moving row does not resubmit a settled enemy");
    deliver(guest, Host, repaired);
    require(guest.visible_enemies().enemies[0].pose.x == 45 && guest.visible_enemies().enemies[1].pose.x == 70,
            "a late final-pose repeat repairs a lost row without disturbing newer rows");

    view.enemies[0].pose.x = 55;
    host.update_enemies(view, 84);
    net.flush();
    deliver(guest, Host, late);
    require(guest.visible_enemies().enemies[0].pose.x == 55, "an older delta cannot move an already newer row backward");
    host.update_enemies(view, 100);
    host.update_enemies(view, 117);
    net.flush();
    host.update_enemies(view, 134);
    require(!host.next_packet(), "settled live enemies stop sending transforms");
    host.update_enemies(view, 317);
    const auto heartbeat = take(host);
    require(!heartbeat.reliable && heartbeat.bytes.size() == 20,
            "an otherwise stationary roster sends only its small heartbeat header");
}

// Checks the compact aim fields alongside ordinary enemy rows and lost or reordered updates.
void vine_stopper_aim() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();
    const std::string other = "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body";
    EnemyView view{First, {{7, std::string(StockVineStopperMesh), sample(First, 30).pose, {70, 100}, {}, {-15, 17}},
                           {8, other, sample(First, 60).pose, {60, 100}}}};
    host.update_enemies(view, 0);
    const auto roster = take(host);
    constexpr std::size_t HeaderBytes = 20, RosterRowBytes = 41, MotionRowBytes = 20;
    require(roster.reliable && roster.bytes.size() ==
        HeaderBytes + 2 * RosterRowBytes + StockVineStopperMesh.size() + other.size() + 2,
        "only the Vine-stopper roster row contains aim");
    deliver(guest, Host, roster);
    const auto aim = [&] { return guest.visible_enemies().enemies[0].vine_aim; };
    require(aim() == std::array<std::int8_t, 2>{-15, 17} &&
            guest.visible_enemies().enemies[1].pose.x == 60, "signed roster aim does not change the following row");

    view.enemies[0].vine_aim = {90, -45};
    host.update_enemies(view, 17);
    const auto first = take(host); // Drop the first aim-only row.
    host.update_enemies(view, 34);
    take(host); // Lose the first settle repeat too.
    host.update_enemies(view, 50);
    const auto repair = take(host);
    require(!first.reliable && first.bytes.size() == HeaderBytes + MotionRowBytes + 2 &&
            repair.bytes.size() == first.bytes.size(), "an aim-only change and its settle use one compact row");
    view.enemies[1].pose.x = 70;
    host.update_enemies(view, 67);
    const auto later = take(host);
    require(later.bytes.size() == HeaderBytes + MotionRowBytes, "ordinary movement keeps its original size");
    deliver(guest, Host, later);
    deliver(guest, Host, repair);
    require(aim() == std::array<std::int8_t, 2>{90, -45} &&
            guest.visible_enemies().enemies[1].pose.x == 70, "a late aim repeat repairs only its own row");

    view.enemies[0].vine_aim = {-90, 45};
    host.update_enemies(view, 84);
    const auto updated = take(host);
    auto malformed = updated;
    malformed.bytes[HeaderBytes + MotionRowBytes + 1] = 46; // Pitch of the first row.
    deliver(guest, Host, malformed);
    require(aim() == std::array<std::int8_t, 2>{90, -45}, "an invalid pitch does not advance the validated aim");
    deliver(guest, Host, updated);
    deliver(guest, Host, first);
    require(aim() == std::array<std::int8_t, 2>{-90, 45}, "a stale aim row cannot rewind a newer aim");
}

void shared_swimmer_scale() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();
    EnemyView view{First, {{9, "/Game/MadeInAbyss/Fishes/2120Zarigani/Meshes/SK_2120_Body.SK_2120_Body",
                              sample(First, 30).pose, {1, 1}}}};
    view.enemies[0].swim_scale = 15;
    host.update_enemies(view, 0);
    const auto roster = take(host);
    require(roster.reliable && roster.bytes.back() == 15, "swimmer size is part of its reliable roster");
    for (std::uint8_t scale : std::array<std::uint8_t, 2>{0, 251}) {
        auto invalid = roster;
        invalid.bytes.back() = scale;
        deliver(guest, Host, invalid);
        require(guest.visible_enemies().enemies.empty(), "invalid swimmer sizes cannot seed the roster");
    }
    deliver(guest, Host, roster);
    require(guest.visible_enemies().enemies.size() == 1 && guest.visible_enemies().enemies[0].swim_scale == 15,
            "young Tachikanata retains its authored 15 percent size");
    view.enemies[0].pose.x += 25;
    host.update_enemies(view, 17);
    net.flush();
    require(guest.visible_enemies().enemies[0].swim_scale == 15, "motion keeps the same size");
    view.enemies[0].swim_scale = 8;
    host.update_enemies(view, 34);
    net.flush();
    require(guest.visible_enemies().enemies[0].swim_scale == 8, "same-mesh swimmers can change size");
}

// The stock moth variants share geometry and only need their material in a reliable roster.
void stock_moth_material_variant() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();
    EnemyView view{First, {{7, std::string(StockMothMesh), sample(First, 30).pose, {90, 100}}}};
    view.enemies[0].moth_variant = MothVariant::strength_sucker;
    host.update_enemies(view, 0);
    const auto roster = take(host);
    require(roster.reliable && roster.bytes.size() == 20 + 41 + StockMothMesh.size() + 1,
            "a moth roster row adds one stock material byte");
    auto invalid = roster;
    invalid.bytes.back() = 3;
    deliver(guest, Host, invalid);
    require(guest.visible_enemies().enemies.empty(), "unrecognized material selectors are rejected");
    deliver(guest, Host, roster);
    require(guest.visible_enemies().enemies[0].moth_variant == MothVariant::strength_sucker,
            "the guest can distinguish Strength-sucker from the shared base mesh");
    view.enemies[0].pose.x += 25;
    host.update_enemies(view, 17);
    const auto movement = take(host);
    require(!movement.reliable && movement.bytes.size() == 40, "moth movement carries no material data");
    deliver(guest, Host, movement);
    require(guest.visible_enemies().enemies[0].moth_variant == MothVariant::strength_sucker,
            "movement preserves the stock material");
    view.enemies[0].moth_variant = MothVariant::stock_1201;
    host.update_enemies(view, 34);
    const auto changed = take(host);
    require(changed.reliable, "changing the material alone replaces the reliable roster");
    deliver(guest, Host, changed);
    require(guest.visible_enemies().enemies[0].moth_variant == MothVariant::stock_1201,
            "a same-mesh roster refresh installs the new stock variant");

    view.enemies.push_back({13, std::string(StockMothMesh), sample(First, 40).pose, {40,40}});
    view.enemies[1].moth_variant=MothVariant::strength_sucker;
    view.enemies[1].flight_angles={4,250};
    host.update_enemies(view,51);
    net.flush();
    require(guest.visible_enemies().enemies.size()==2 &&
            guest.visible_enemies().enemies[1].flight_angles==view.enemies[1].flight_angles &&
            guest.visible_enemies().enemies[0].flight_angles==view.enemies[0].flight_angles,
            "the secondary moth's banking angle survives the roster");
    view.enemies[1].flight_angles={9,240};
    host.update_enemies(view,68);
    net.flush();
    require(guest.visible_enemies().enemies[1].flight_angles==view.enemies[1].flight_angles,
            "a bank-only change moves the wing collision pose without a new roster");
    view.enemies[1].flight_angles={};
    host.update_enemies(view,85);
    net.flush();
    require(guest.visible_enemies().enemies[1].flight_angles==view.enemies[1].flight_angles,
            "returning to level clears both axes");
}

// Provides a decoded stock normal melee state without accessing Unreal.
LocalPlayer melee_player(std::uint32_t instance, bool pickax = false) {
    auto player = sample(First);
    player.pose.yaw = 0;
    auto item = std::make_shared<HeldItemAppearance>();
    item->mesh = pickax ? "/Game/MadeInAbyss/Items/4396Pickel/S_4396Pickel.S_4396Pickel" :
                          "/Game/MadeInAbyss/Items/4403Machete/S_4403Machete.S_4403Machete";
    item->socket = "R_Weapon";
    player.held_item = std::move(item);
    auto action = std::make_shared<ActionAnimation>();
    action->asset = pickax ? "/Game/MadeInAbyss/Characters/Seeker/Animations/Pickel/A_Seeker_C_Pickel_Attack_1_Swing.A_Seeker_C_Pickel_Attack_1_Swing" :
                            "/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_C_Machete_Atk1_Swing.A_Seeker_C_Machete_Atk1_Swing";
    action->instance = instance;
    action->clip_end = 1;
    player.action_animation = std::move(action);
    return player;
}

// Only a player hit renews that player's threat, including a hit on a different supporter.
void times_party_threats() {
    const auto reach = [](const std::string& path) {
        return supporter_attack_reach("/Game/MadeInAbyss/Characters/" + path + "." + path.substr(path.rfind('/') + 1));
    };
    require(reach("Seeker/Animations/Machete/A_Seeker_C_Machete_Atk1_Swing") == 175 &&
            reach("Seeker/Animations/Pickel/A_Seeker_C_Pickel_Attack_1_Bkpk") == 175 &&
            reach("0025Reg/Animations/A_0025_Btl_Atk5_Swing") == 300 &&
            reach("Seeker/Animations/Bow/A_Seeker_C_Bow_Aim_Shot") == 1200,
            "the host recognizes released stock supporter attacks");
    require(!reach("Seeker/Animations/Machete/A_Seeker_C_Machete_Atk1_Move") &&
            !reach("Seeker/Animations/Pickel/A_Seeker_C_Pickel_Attack_9_Swing") &&
            !reach("Seeker/Animations/Bow/A_Seeker_C_Bow_Aim_Charge") &&
            !reach("Other/Animations/A_0025_Btl_Atk1_Swing"),
            "movement, winding up and foreign assets do not cause a counterattack");
    PvpThreats threats;
    const auto present = [](PeerId, std::uint32_t) { return true; };
    PvpStrike hit{{First, B, 3, 1, 1}, A, 2, {}, 25};
    threats.record(hit, 1000);
    hit.attacker = C;
    threats.record(hit, 1500);
    threats.expire(10999, present);
    require(threats.find(B,A) && threats.find(B,C) && !threats.find(A,B), "defense is directional and lasts ten seconds");
    hit.attacker = A;
    hit.contact.target_slot = 2;
    hit.contact.target_instance = 44;
    threats.record(hit, 10999);
    threats.expire(11500, present);
    require(threats.find(B,A) && !threats.find(B,C), "a supporter hit only extends the matching attacker's timer");
    hit.contact.source_slot = 1;
    hit.contact.source_instance = 12;
    threats.record(hit, 18000);
    threats.expire(20998, present);
    require(threats.find(B,A), "the second hit starts a fresh ten seconds");
    threats.expire(20999, present);
    require(threats.empty(), "a supporter counterattack cannot keep combat alive past the deadline");
    hit.contact.source_slot = 0;
    hit.contact.source_instance = 0;
    threats.record(hit, 22000);
    threats.expire(22001, [](PeerId peer, std::uint32_t visit) { return peer != A || visit == 4; });
    require(threats.empty(), "rejoining with a new appearance does not inherit a prior fight");
    threats.record(hit, 24000);
    threats.clear();
    require(threats.empty(), "turning PvP off immediately ends retaliation");
}

void routes_stock_pvp() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& victim = net.sessions[B];
    auto& other_map = net.sessions[C];
    auto here = sample(First, 120);
    here.health = PlayerHealth{100, 100};
    auto swinging = melee_player(1);
    swinging.health = here.health;
    auto elsewhere = here;
    elsewhere.map = Second;
    host.update(here, 100);
    guest.update(swinging, 100);
    victim.update(here, 100);
    other_map.update(elsewhere, 100);
    net.flush();
    const auto victim_view = visible(guest, B);
    const auto host_view = visible(guest, Host);
    require(victim_view && host_view && !guest.pvp_enabled() &&
            !guest.submit_pvp_contact({First, B, victim_view->appearance, 1, 0}), "PvP defaults off");

    host.set_pvp_enabled(true);
    net.flush();
    const auto rule = host.pvp_rule();
    guest.set_pvp_enabled(false);
    require(rule && guest.pvp_rule() == rule && victim.pvp_rule() == rule,
            "guests receive the host rule and cannot change it");
    require(!guest.submit_pvp_contact({First, B, victim_view->appearance + 100, 1, rule}) &&
            guest.submit_pvp_contact({First, B, victim_view->appearance, 1, rule}) &&
            !guest.submit_pvp_contact({First, Host, host_view->appearance, 1, rule}),
            "one stock swing reports only one target of its current appearance");
    deliver(host, A, take(guest)); // The one reliable position refresh.
    const auto intent = take(guest);
    require(intent.reliable && intent.bytes.size() == 25, "player-only contact retains its original wire size");
    auto forged = intent;
    forged.bytes.push_back(30);
    deliver(host, A, forged);
    deliver(host, C, intent);
    auto unreliable = intent;
    unreliable.reliable = false;
    deliver(host, A, unreliable);
    require(host.take_pvp_strikes().empty(), "malformed, cross-map and unreliable intents cannot deal damage");
    deliver(host, A, intent);
    deliver(host, A, intent);
    const auto approved = host.take_pvp_strikes();
    require(approved.size() == 1 && approved.front().attacker == A && approved.front().contact.target == B &&
            approved.front().damage == 25.0f, "the host derives offense and deduplicates the swing");
    net.flush(); // Finish forwarding the reliable pose before testing the separately approved hit.
    require(!victim.send_pvp_damage(approved.front()) && host.send_pvp_damage(approved.front()),
            "only the host can send a native damage confirmation");
    const auto damage = take(host);
    require(damage.peer == B && damage.reliable && damage.bytes.size() == 73,
            "player-only damage retains its original wire size and recipient");
    deliver(victim, A, damage);
    deliver(guest, Host, damage);
    deliver(other_map, Host, damage);
    require(victim.take_pvp_strikes().empty() && guest.take_pvp_strikes().empty() && other_map.take_pvp_strikes().empty(),
            "forged host damage and a receipt delivered to a different player are ignored");
    deliver(victim, Host, damage);
    deliver(victim, Host, damage);
    const auto received = victim.take_pvp_strikes();
    require(received.size() == 1 && received.front().damage == 25.0f && received.front().contact.target == B,
            "duplicate authenticated receipts apply only once");

    swinging = melee_player(2, true);
    swinging.health = here.health;
    guest.update(swinging, 500);
    host.update(here, 500);
    net.flush();
    require(guest.submit_pvp_contact({First, Host, host_view->appearance, 2, rule}), "guest can strike the host");
    net.flush();
    const auto host_strike = host.take_pvp_strikes();
    require(host_strike.size() == 1 && host_strike.front().contact.target == Host && host_strike.front().damage == 30.0f &&
            !host.send_pvp_damage(host_strike.front()), "a strike against the host stays on its native game thread");

    host.update(swinging, 900);
    const auto host_target = visible(host, B);
    require(host_target && host.submit_pvp_contact({First, B, host_target->appearance, 2, rule}),
            "a host's stock weapon can strike a guest");
    const auto host_swing = host.take_pvp_strikes();
    require(host_swing.size() == 1 && host_swing.front().attacker == Host, "hosted swings use the host's real identity");
    require(host.send_pvp_damage(host_swing.front()), "the host can deliver its approved swing");
    net.flush();
    const auto from_host = victim.take_pvp_strikes();
    require(from_host.size() == 1 && from_host.front().attacker == Host, "guest receives the host's strike once");
    host.set_pvp_enabled(false);
    require(!host.send_pvp_damage(host_swing.front()), "turning PvP off cancels an uncommitted approval");
    net.flush();
    require(!guest.pvp_enabled() && !victim.pvp_enabled(), "all guests receive the host's disable rule");
    host.set_pvp_enabled(true);
    net.flush();
    require(host.pvp_rule() != rule && !host.send_pvp_damage(host_swing.front()),
            "enabling PvP again keeps old approvals invalid");
}

// A charged player swing hits a nearby supporter even when the leader is out of reach.
void routes_party_pvp(PeerId attacker, PeerId defender, bool pickax) {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& sender = net.sessions[attacker];
    auto& victim = net.sessions[defender];
    auto swinging = melee_player(1, pickax);
    auto charge = std::make_shared<ActionAnimation>(*swinging.action_animation);
    charge->asset = pickax ?
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Pickel/A_Seeker_C_Pickel_ChargeAttack_1_Swing.A_Seeker_C_Pickel_ChargeAttack_1_Swing" :
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_C_Machete_Charge_Atk_Swing.A_Seeker_C_Machete_Charge_Atk_Swing";
    swinging.action_animation = charge;
    auto party = sample(First, 700);
    swinging.health = party.health = PlayerHealth{100, 100};
    const CompanionCapsule capsule{30, 60, {0, 0, 60}};
    party.companions[0] = companion(1, 32, 100);
    party.companions[0].capsule = capsule;
    swinging.companions[1] = companion(2, 17, 25);
    swinging.companions[1].capsule = capsule;
    for (auto& [id, endpoint] : net.sessions) endpoint.update(id == attacker ? swinging : party, 100);
    host.set_pvp_enabled(true);
    net.flush();
    const auto view = visible(sender, defender);
    require(view && view->companions[0].instance == 32, "the defending supporter is present");
    PvpContact hit{First, defender, view->appearance, 1, host.pvp_rule(), 1, 32};
    auto bad = hit;
    bad.target_instance++;
    require(!sender.submit_pvp_contact(bad), "stale supporter target rejected");
    bad = hit;
    bad.source_slot = 2;
    bad.source_instance = 17;
    require(!sender.submit_pvp_contact(bad), "player intent cannot originate companion attacks");
    require(sender.submit_pvp_contact(hit), "charge connects with a nearby companion");
    if (attacker != Host) {
        deliver(host, attacker, take(sender)); // Reliable swing position.
        const auto intent = take(sender);
        require(intent.reliable && intent.bytes.size() == 30, "one supporter adds five contact bytes");
        auto forged = intent;
        forged.bytes[25] = 0x20; // Fabricate a source instead of a target.
        deliver(host, attacker, forged);
        forged.bytes.resize(25);
        deliver(host, attacker, forged);
        require(host.take_pvp_strikes().empty(), "forged or truncated party intents cannot become player hits");
        deliver(host, attacker, intent);
    }
    const auto accepted = host.take_pvp_strikes();
    require(accepted.size() == 1 && accepted[0].attacker == attacker && accepted[0].contact.target_slot == 1 &&
            accepted[0].contact.target_instance == 32 && accepted[0].damage == (pickax ? 30 : 25),
            "the host validates the target and derives charge offense");
    if (defender == Host) return; // Host applies the strike locally.
    net.flush();
    auto strike = accepted.front();
    require(host.send_pvp_damage(strike), "host can deliver a confirmed supporter hit");
    const auto receipt = take(host);
    require(receipt.peer == defender && receipt.reliable && receipt.bytes.size() == 78, "supporter damage is private");
    auto truncated = receipt;
    truncated.bytes.resize(73);
    deliver(victim, Host, truncated);
    require(victim.take_pvp_strikes().empty(), "missing supporter identity never falls back to its owner");
    deliver(victim, Host, receipt);
    const auto received = victim.take_pvp_strikes();
    require(received.size() == 1 && received[0].contact.target_instance == 32, "damage retains the intended supporter");

    // Simulate the host's approval of both kinds of retaliation target.
    party.pose.x = 125;
    victim.update(party, 200);
    net.flush();
    strike.contact.source_slot = 2;
    strike.contact.source_instance = 18;
    require(!host.send_pvp_damage(strike), "stale retaliation source rejected");
    strike.contact.source_instance = 17;
    strike.origin = swinging.companions[1].pose;
    for (const bool supporter : {false, true}) {
        strike.contact.target_slot = supporter ? 1 : 0;
        strike.contact.target_instance = supporter ? 32 : 0;
        require(host.send_pvp_damage(strike), "current companion can retaliate");
        const auto reply = take(host);
        require(reply.bytes.size() == (supporter ? 82u : 78u), "only occupied supporter slots add IDs");
        deliver(victim, Host, reply);
        const auto hits = victim.take_pvp_strikes();
        require(hits.size() == 1 && hits[0].contact.source_slot == 2 && hits[0].contact.source_instance == 17 &&
                hits[0].contact.target_slot == strike.contact.target_slot, "reprisal preserves both participants");
    }
    require(host.send_pvp_damage(strike), "queue a hit before supporter replacement");
    const auto old = take(host);
    ++party.companions[0].instance;
    victim.update(party, 300);
    deliver(victim, Host, old);
    net.flush();
    require(victim.take_pvp_strikes().empty() && !host.send_pvp_damage(strike), "both endpoints reject a stale target");
    strike.contact.target_instance++;
    require(host.send_pvp_damage(strike), "queue a hit before a map visit changes");
    const auto previous_visit = take(host);
    victim.update(std::nullopt, 400);
    victim.update(party, 500);
    net.flush();
    deliver(victim, Host, previous_visit);
    require(victim.take_pvp_strikes().empty() && !host.send_pvp_damage(strike), "old visit cannot receive delayed damage");
    const auto new_view = visible(host, defender);
    require(new_view.has_value(), "new visit in view");
    strike.contact.appearance = new_view->appearance;
    require(host.send_pvp_damage(strike), "queue one last valid reprisal");
    host.set_pvp_enabled(false);
    net.flush();
    require(victim.take_pvp_strikes().empty() && !host.send_pvp_damage(strike), "PvP off discards queued party damage");
}

void story_encounter_scope() {
    for (const auto& fight : StoryFights) {
        require(story_fight(fight.id) == &fight && story_fight(fight.mesh) == &fight,
                "challenge mesh and stock id select the same authored encounter");
        for (auto allowed : {true, false}) {
            Network net{A, B};
            auto& host = net.sessions[Host];
            auto& viewer = net.sessions[A];
            LocalPlayer local{First, {}, allowed ? fight.level : 1u, Campaign::deep};
            host.update(local, 0);
            viewer.update(local, 0);
            net.sessions[B].update(LocalPlayer{Second, {}, fight.level, Campaign::deep}, 0);
            net.flush();
            EnemyView view{First, {{7, std::string(fight.mesh), {}, {500, 500}},
                                   {8, std::string(fight.mesh), {}, {0, 500}}}};
            host.update_enemies(view, 20);
            net.flush();
            const auto& roster = viewer.visible_enemies().enemies;
            require((allowed ? roster.size() == 1 && roster.front().id == 7 : roster.empty()) &&
                    net.sessions[B].visible_enemies().enemies.empty(),
                    "one battle per matching Deep map, never a second victory actor or wrong level");
        }
    }
}

void ozen_invitation() {
    std::array<std::int32_t, 64> flags{};
    flags[35] = -1;
    flags[36] = 1;
    require(starts_ozen_fight(flags) && !starts_ozen_fight(std::span(flags).first(42)),
            "the exact stock quest phase owns the initial arena warp");
    flags[42] = 1;
    require(!starts_ozen_fight(flags), "the Laffi prerequisite excludes the challenge");
    flags[42] = 0;
    flags[36] = 2;
    require(!starts_ozen_fight(flags), "a finished Ozen attempt does not own the next resume");
    require(in_ozen_arena({-304,-6913,3585}) && in_ozen_arena({-1110,-6150,3445}) &&
            !in_ozen_arena({3001,8970,521}) && !in_ozen_arena({-300,-6860,1420}),
            "arena players are distinct from visitors at the gate and below the ledge");
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& far = net.sessions[A];
    auto& nearby = net.sessions[B];
    auto owner = sample(First, 15);
    owner.campaign = Campaign::deep;
    owner.level = 19;
    auto elsewhere = owner;
    elsewhere.level = 11;
    elsewhere.map = Second;
    host.update(owner, 0);
    far.update(elsewhere, 0);
    nearby.update(owner, 0);
    net.flush();
    EnemyView fight{First, {{7, std::string(DeepOzenMesh), sample(First, 100).pose, {500, 500}}}};
    host.update_enemies(fight, 20);
    host.update(owner, 180);
    net.flush();
    const auto offer = far.fight_offer();
    for (std::size_t i = 0; i < std::size(StockBursts); ++i) if (StockBursts[i].mesh == DeepOzenMesh) {
        SceneCue burst{SceneCueKind::enemy_burst, First, fight.enemies[0].pose};
        burst.stage = static_cast<std::uint8_t>(i);
        burst.enemy = 7;
        require(host.publish_scene_cue(burst), "Ozen can send a confirmed rock impact");
        net.flush();
        require(nearby.take_scene_cues().size() == 1 && far.take_scene_cues().empty(),
                "Ozen's stone impact reaches only guests inside this map");
    }
    require(offer && !nearby.fight_offer() && !far.take_peer_restore() &&
            !far.join_fight(offer+1), "a real boss offers travel only to guests outside combat and never forces it");
    require(far.join_fight(offer), "guest accepts a specific current fight");
    net.flush();
    const auto warp = far.take_peer_restore();
    require(warp && warp->teleport && !warp->same_map_only && warp->checkpoint.map == First &&
            warp->checkpoint.level == 19 && !warp->checkpoint.stock && !warp->checkpoint.vitals,
            "acceptance travels to the live host without inheriting quest or inventory");
    fight.enemies[0].health.current = 0;
    host.update_enemies(fight, 230);
    host.update(owner, 390);
    net.flush();
    require(!far.fight_offer() && !far.join_fight(offer), "a finished encounter retires its invitation");

    Network late{A};
    auto& leader = late.sessions[Host];
    auto& visitor = late.sessions[A];
    leader.update(elsewhere, 0);
    visitor.update(owner, 0);
    late.flush();
    visitor.update_enemies({First, {{12, std::string(ZariganiBody), owner.pose, {831,1200}}}}, 20);
    late.flush();
    leader.update(owner, 40);
    late.flush();
    require(leader.remote_enemy_owner() == A, "a first visitor can keep simulating ordinary wildlife");
    owner.host_fight = 1660;
    leader.update(owner, 60);
    late.flush();
    require(leader.remote_enemy_owner() == A, "a different map's boss cannot trigger a transfer");
    owner.host_fight = 1650;
    leader.update(owner, 80);
    late.flush();
    require(leader.local_enemy_owner() && visitor.remote_enemy_owner() == Host &&
            leader.enemy_restore_seed().enemies.size() == 1 && leader.enemy_restore_seed().enemies[0].health.current == 831,
            "a real Deep Ozen can bring the guest's existing wildlife back under the host's combat simulation");
}

void interferer_late_binding() {
    InterfererVolley volley;
    require(!volley.clear(9.f, 0.f), "an active 1620 attack cannot start the quiet interval");
    for (int i = 0; i <= 5; ++i)
        require(!volley.clear(10.f + .5f * i, 6.f - .5f * i), "let all five delayed fireballs run first");
    require(!volley.clear(12.5f, 3.5f), "a paused frame cannot establish that the last fireball has spawned");
    require(volley.clear(12.75f, 3.25f), "an existing 1620 can bind during a later uninterrupted pivot");
    require(!volley.clear(13.f, 7.f), "a fresh attack timer discards the prior observation");
    require(!volley.clear(17.f, 3.f), "a gap in observation cannot skip the five delays");
    require(!volley.clear(17.1f, 0.f), "the start of combat resets the quiet interval");
}

void ozen_party_defeat() {
    require(!hold_arena_defeat(-15, false, false, 0) && !hold_arena_defeat(1, false, true, 0) &&
            hold_arena_defeat(0, false, true, 0) && hold_arena_defeat(-170, false, true, 740) &&
            !hold_arena_defeat(-170, false, true, 750) && hold_arena_defeat(0, true, false, 810),
            "only a current teammate prevents defeat, with existing downs protected through resolution");
    RemotePlayer ally{A, First, OzenArena, 4};
    ally.combat_maximum = 125;
    require(fighting_in_arena(ally, First) && !fighting_in_arena(ally, Second), "only this map's fighters count");
    ally.combat_alive = false;
    require(!fighting_in_arena(ally, First), "a downed teammate cannot keep the host alive");
    ally.combat_alive = true;
    ally.pose.x += 1400;
    require(!fighting_in_arena(ally, First), "a guest outside the boss field cannot hold the fight");
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto player = melee_player(1, true);
    player.campaign = Campaign::deep;
    player.level = 19;
    player.health = PlayerHealth{75, 100};
    host.update(player, 0);
    guest.update(player, 0);
    net.flush();
    EnemyView fight{First, {{7, std::string(DeepOzenMesh), sample(First, 100).pose, {700, 1000}}}};
    host.update_enemies(fight, 20);
    net.flush();
    player.health->current = 0;
    host.update(player, 50);
    net.flush();
    require(host.local_enemy_owner() && guest.remote_enemy_owner() == Host && visible(guest,Host) &&
            !visible(guest,Host)->combat_alive && guest.submit_enemy_hit({7, 1}),
            "a downed host still simulates Ozen while a living guest can hit her");
    net.flush();
    require(host.take_enemy_hits().size() == 1 && host.send_shared_hit_effect({First,7,{100,12,0},{},0,0,3},0),
            "a blocked contact can return the stock spark to the striker");
    net.flush();
    const auto effects = guest.take_shared_hit_effects();
    require(effects.size()==1 && effects[0].spark==3 && !effects[0].blood &&
            guest.take_confirmed_enemy_hits().empty(), "a guard never claims damage or blood");
    guest.update(player, 60);
    net.flush();
    require(!guest.submit_enemy_hit({7, 1}), "a downed guest cannot continue attacking");
}

void deep_ozen_challenge() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& second = net.sessions[B];
    auto& elsewhere = net.sessions[C];
    const auto participant = [](bool pickax) {
        auto player = melee_player(1, pickax);
        player.campaign = Campaign::deep;
        player.level = 19;
        return player;
    };
    auto owner = participant(false);
    host.update(owner, 0);
    first.update(participant(false), 0);
    second.update(participant(true), 0);
    auto outside = owner;
    outside.map = Second;
    elsewhere.update(outside, 0);
    net.flush();

    auto action = std::make_shared<ActionAnimation>();
    action->instance = 1;
    action->clip_end = 1;
    action->asset = "/Game/MadeInAbyss/Enemies/1650Ozen/Animations/A_1650_Attack1_Start.A_1650_Attack1_Start";
    EnemyView view{First, {{7, std::string(DeepOzenMesh), sample(First, 100).pose, {500, 500}, action}}};
    auto extra = view.enemies.front();
    extra.id = 8;
    view.enemies.push_back(extra);
    extra.id = 9;
    extra.mesh = "/Game/MadeInAbyss/Characters/0040Ozen/Meshes/SK_0040_Body.SK_0040_Body";
    view.enemies.push_back(extra);
    host.update_enemies(view, 20);
    net.flush();
    const auto& rows = first.visible_enemies().enemies;
    require(rows.size() == 1 && rows.front().mesh == DeepOzenMesh && rows.front().animation &&
            rows.front().animation->asset == action->asset && second.visible_enemies().enemies.size() == 1 &&
            elsewhere.visible_enemies().enemies.empty() && !stock_enemy_mesh(DeepOzenMesh) &&
            !stock_enemy_animation(DeepOzenMesh, "/Game/MadeInAbyss/Characters/0041Ozen/Animations/Fake.Fake"),
            "the Deep challenge has one host-owned actor and only accepts its own combat animation family");
    require(first.submit_enemy_hit({7, 1}) && second.submit_enemy_hit({7, 1}) && !elsewhere.submit_enemy_hit({7, 1}),
            "two nearby guests independently contact the same Deep Ozen");
    net.flush();
    const auto hits = host.take_enemy_hits();
    require(hits.size() == 2 && hits[0].peer == A && hits[1].peer == B && hits[0].damage == 25 && hits[1].damage == 30 &&
            host.send_enemy_damage({A, First, 7, 42, hits[0].appearance, 1650}),
            "Ozen receives each guest's verified stock damage and can hit the corresponding proxy");
    view.enemies.resize(1);
    view.enemies.front().health.current -= hits[0].damage + hits[1].damage;
    auto next_attack = std::make_shared<ActionAnimation>(*action);
    next_attack->asset = "/Game/MadeInAbyss/Enemies/1650Ozen/Animations/A_1650_Attack2_Shot.A_1650_Attack2_Shot";
    next_attack->instance = 2;
    view.enemies.front().animation = next_attack;
    view.enemies.front().pose.x = 174;
    host.update_enemies(view, 40);
    net.flush();
    const auto damage = first.take_enemy_damage();
    require(first.visible_enemies().enemies.front().health.current == 445 &&
            second.visible_enemies().enemies.front().health.current == 445 && damage.size() == 1 &&
            damage.front().stock_enemy_id == 1650 && second.take_enemy_damage().empty(),
            "both guests see the same health while only the struck guest receives damage");
    for (const auto* viewer : {&first, &second}) {
        const auto& boss = viewer->visible_enemies().enemies.front();
        require(boss.id == 7 && boss.pose.x == 174 && boss.animation && boss.animation->instance == 2 &&
                boss.animation->asset == next_attack->asset, "Ozen keeps her identity through a new move and attack on both guests");
    }
    view.enemies.front().health.current = 0;
    view.enemies.front().animation.reset();
    host.update_enemies(view, 60);
    net.flush();
    require(first.visible_enemies().enemies.front().health.current == 0 &&
            second.visible_enemies().enemies.front().health.current == 0, "confirmed victory reaches both participants");
    second.update(outside, 70);
    net.flush();
    view.map = Second;
    view.enemies.push_back({10, "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body",
                            sample(Second, 100).pose, {70, 100}});
    elsewhere.update_enemies(view, 80);
    net.flush();
    require(elsewhere.local_enemy_owner() && second.remote_enemy_owner() == C &&
            second.visible_enemies().enemies.size() == 1 && second.visible_enemies().enemies.front().id == 10,
            "a delegated simulator can send ordinary wildlife but cannot originate an Ozen victory");
    view.enemies.resize(1);
    for (auto test : {Campaign::hello, Campaign::deep}) {
        const auto tick = test == Campaign::hello ? 100u : 150u;
        owner.campaign = test;
        owner.level = test == Campaign::hello ? 19 : 16;
        host.update(owner, tick);
        first.update(owner, tick);
        net.flush();
        view.map = First;
        host.update_enemies(view, tick + 20);
        net.flush();
        require(first.visible_enemies().enemies.empty(), "Hello and the room cannot publish the Deep boss");
    }
}

// Damage admission uses the host's roster and the guest's authenticated action and pose.
// A long body can be in front of the attacker while its origin is well behind them.
void routes_large_body_contacts() {
    {
        Network net{A};
        auto& host = net.sessions[Host];
        auto& viewer = net.sessions[A];
        host.update(sample(First), 0);
        viewer.update(sample(First), 0);
        net.flush();
        EnemyView view{First, {{7, std::string(StockSplitjawMesh), sample(First).pose, {80, 100}}}};
        view.enemies[0].flight_angles = {254, 252};
        host.update_enemies(view, 0);
        net.flush();
        require(viewer.visible_enemies().enemies.at(0).flight_angles == view.enemies[0].flight_angles,
                "the Splitjaw keeps its original slope on arrival");
        view.enemies[0].flight_angles = {4, 5};
        host.update_enemies(view, 30);
        net.flush();
        require(viewer.visible_enemies().enemies.at(0).flight_angles == view.enemies[0].flight_angles,
                "an orientation-only update reaches the guest");
    }
    const auto relayed = [](std::string mesh, float distance, EnemyHit contact = {7, 1}) {
        Network net{A};
        auto& host = net.sessions[Host];
        auto& guest = net.sessions[A];
        host.update(sample(First), 0);
        guest.update(melee_player(1), 0);
        net.flush();
        host.update_enemies({First, {{7, std::move(mesh), sample(First, distance).pose, {80, 100}}}}, 0);
        net.flush();
        require(guest.submit_enemy_hit(contact), "guest submits one contact intent");
        net.flush();
        return !host.take_enemy_hits().empty();
    };
    require(relayed(std::string(StockSplitjawMesh), -1040), "Splitjaw tail can reach the native physics check");
    require(!relayed(std::string(StockSplitjawMesh), 1600), "reject impossible Splitjaw reach before physics");
    require(!relayed(std::string(StockCorpseWeeperMesh), 1040), "ordinary enemies retain the original limit");
    const EnemyHit wing{7, 1, std::array<std::int16_t,3>{15,47,61}, std::array<std::int16_t,3>{-16,32,61}};
    const EnemyHit rear{7, 1, std::array<std::int16_t,3>{-40,0,61}};
    require(relayed(std::string(StockMothMesh), -42, wing), "a forward sweep can reach a passing wing");
    require(!relayed(std::string(StockMothMesh), -42, rear) &&
            !relayed(std::string(StockMothMesh), -42) && !relayed(std::string(StockMothMesh), 376, wing),
            "no rear sample, unmeasured rear strike or extended reach");
}

// A swing sends its reliable origin before the contact, even for a stationary player.
SessionPacket take_fresh_hit(Session& host, Session& guest, PeerId peer) {
    const auto pose = take(guest);
    require(pose.peer == Host && pose.reliable && pose.bytes.size() == 35 && pose.bytes.front() == 2,
            "the host receives reliable movement before the melee intent");
    deliver(host, peer, pose);
    const auto hit = take(guest);
    require(hit.peer == Host && hit.reliable && !hit.bytes.empty() && hit.bytes.front() == 16,
            "the next packet is the reliable melee intent");
    return hit;
}

void animated_contact_frame() {
    using Point=ContactPose::Point;
    EnemyHit swing{1,1};
    require(sample_enemy_sweep(swing,{}, {120,0,20},{-40,0,20},.5f,false) &&
            swing.prior && swing.sample && (*swing.sample)[0]==40 && valid_enemy_sweep(swing),
            "the forward contact survives a slow swing ending behind the player");
    EnemyHit rear{1,1}, stale{1,1};
    require(!sample_enemy_sweep(rear,{}, {20,0,0},{-40,0,0},.75f,false) &&
            !sample_enemy_sweep(stale,{}, {250,0,10},{10,0,10},.25f,false),
            "reject rear-only contacts and discontinuous weapon motion");
    EnemyHit edge{1,1}, behind{1,1}, distant{1,1};
    require(sample_enemy_sweep(edge,{}, {-16,50,25},{-28,35,25},.5f,false,{10,42,25},40) &&
            !sample_enemy_sweep(behind,{}, {-16,50,25},{-28,35,25},.5f,false,{-4,42,25},40) &&
            !sample_enemy_sweep(distant,{}, {-16,50,25},{-28,35,25},.5f,false,{48,42,25},40),
            "a moving rear center requires a real forward edge within the weapon radius");
    EnemyHit initial{7,1}, tangent{7,1}, backward{7,1};
    require(sample_enemy_sweep(initial,{}, {-12,49,0},{-12,49,0},0,false,{13,46,0},40) &&
            !initial.prior && possible_pick_edge({},initial) &&
            !sample_enemy_sweep(tangent,{}, {-40,49,0},{-40,49,0},0,false,{.1f,49,0},40) &&
            !sample_enemy_sweep(backward,{}, {-12,49,0},{-12,49,0},0,false,{-3,49,0},40),
            "a stationary initial overlap must have a genuine forward contact inside the pick");
    for (int frame=0; frame<=20; ++frame) {
        EnemyHit fast{1,1};
        require(sample_enemy_sweep(fast,{}, {10,0,12},{230,0,12},frame/20.f,false) &&
                fast.prior && (*fast.prior)[0]<=10+frame*11 && (*fast.sample)[0]>=10+frame*11 &&
                valid_enemy_sweep(fast),"every clipped path contains the reported contact and stays bounded");
    }
    // Item 4396, Attack_1 from 0.200 to 0.250 seconds. A 10 cm body
    // touches the 40 cm pick capsule only between these two frames.
    const Point target{120,35,35}, start{68.34f,59.90f,81.31f}, finish{97.83f,-18.95f,-38.71f};
    const auto closest = [&](const auto& a,const auto& b) {
        float dot{},length{};
        for (int i=0;i<3;++i) {
            const float axis=static_cast<float>(b[i])-static_cast<float>(a[i]);
            dot+=(target[i]-a[i])*axis;
            length+=axis*axis;
        }
        return std::clamp(dot/length,0.f,1.f);
    };
    EnemyHit pick{1,1};
    require(ContactPose::distance(start,finish)>146.f && ContactPose::distance(start,target)>50.f &&
            ContactPose::distance(finish,target)>50.f &&
            sample_enemy_sweep(pick,{},start,finish,closest(start,finish),false) && pick.prior,
            "a fast stock pick arc can touch a small enemy between two misses");
    const auto t=closest(*pick.prior,*pick.sample);
    Point contact{};
    for (int i=0;i<3;++i) contact[i]=std::lerp(float((*pick.prior)[i]),float((*pick.sample)[i]),t);
    require(ContactPose::distance(contact,target)<50.f,"quantized sweep still touches at the original radius");
    const Point under{10,2,-6}, above{10,2,9};
    const auto open = [](const Point& p){ return p[2]>=0; };
    const auto entry = visible_sweep_start(under,above,open);
    require(entry[0]==10 && entry[1]==2 && entry[2]>=0 && entry[2]<1 &&
            visible_sweep_start(above,under,open)==above &&
            visible_sweep_start(under,{10,2,-2},open)==Point{10,2,-2},
            "keep only the measured section that emerges above a ledge");
    require(ContactPose::angular_limit(150)==35 && ContactPose::angular_limit(796)>83 &&
            ContactPose::angular_limit(1500)==90, "angular allowance grows only on long body parts");
    constexpr ContactPose old{{10,0,5},{},{.5f,.5f,.5f},1000};
    ContactPose current{{15,0,6},{0,0,.258819f,.965926f},{.5f,.5f,.5f},1065};
    require(old.matches(current), "translation and rotation of one scaled wing");
    const ContactPose::Point a{20,0,5}, b{24,8,11};
    const auto begin=old.in_frame(current,a), end=old.in_frame(current,b);
    require(ContactPose::distance(begin,{23.660254f,5,6})<.001f &&
            ContactPose::distance(current.in_frame(old,end),b)<.001f &&
            std::abs(ContactPose::distance(begin,end)-ContactPose::distance(a,b))<.001f,
            "moving the test into the limb frame preserves the sweep and its original impact");
    current.time=1151;
    require(!old.matches(current) && !current.matches(old), "expired and future samples never contribute");
    current.time=1080;
    current.scale[1]=1.f;
    require(!old.matches(current), "a scaled variant needs a new contact history");
    current.scale=old.scale;
    current.center[0]+=36;
    require(!old.matches(current), "a teleported part cannot be projected back");
    current.center=old.center;
    current.rotation={0,0,.707107f,.707107f};
    require(!old.matches(current), "rapidly flipped components require fresh scene contact");
    current.rotation={0,0,0,4};
    require(!old.matches(current), "malformed rotations cannot resize a sweep");
}

void charge_release_contacts() {
    for (bool pick : {true,false}) {
        Network net{A};
        auto& host=net.sessions[Host];
        auto& guest=net.sessions[A];
        auto attacker=melee_player(1,pick);
        auto release=std::make_shared<ActionAnimation>(*attacker.action_animation);
        const auto path=pick?PickChargeRelease:BladeChargeRelease;
        release->asset=std::string(path)+"."+std::string(path.substr(path.rfind('/')+1));
        attacker.action_animation=release;
        host.update(sample(First),0);
        guest.update(attacker,0);
        net.flush();
        host.update_enemies({First, {{7,std::string(StockMothMesh),sample(First,100).pose,{80,100}}}},0);
        net.flush();
        const auto ready=host.visible_remotes();
        require(ready.size()==1 && ready.front().preparing_melee && host.take_enemy_hits().empty(),
                "a live release can prewarm a guest seat without applying a hit");
        require(!guest.submit_enemy_hit({7,1}),"a release sequence alone cannot issue damage");
        EnemyHit claim{7,1,std::array<std::int16_t,3>{85,0,12}};
        claim.weapon_group=pick?1:0;
        require(!guest.submit_enemy_hit(claim),"a charged swing needs its own mask");
        claim.weapon_group=pick?0:1;
        require(guest.submit_enemy_hit(claim),"exact player release with a measured contact");
        net.flush();
        const auto hits=host.take_enemy_hits();
        require(hits.size()==1 && hits[0].charged && hits[0].machete!=pick,
                "the map owner receives the correct charge type once");
    }
}

void cable_registration() {
    const Pose start{2317,-914,523};
    for (const auto end : {Pose{2317,-914,-1977}, Pose{2317,-914,600}, Pose{2312,-914,523},
                           Pose{2690,-1167,89}, Pose{2356,-872,526}}) {
        const auto initial=rope_start(start,end);
        require(initial && initial->scale>0, "cable registration uses a positive span");
        const auto q=initial->rotation;
        const auto v=q*HeadRotation{100*initial->scale,0,0,0}*q.inverse();
        require(std::hypot(start.x+v.x-end.x,start.y+v.y-end.y,start.z+v.z-end.z)<.01f,
                "default cable endpoint begins at the hand or hanging tail");
    }
    require(rope_start(start,start)->scale>0 && !rope_start(start,{10,100,9000}),
            "avoid coincident Verlet particles and invalid remote spans");
}

void validates_melee_sample() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(melee_player(1, true), 0);
    net.flush();
    host.update_enemies({First, {{7, "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body",
                                  sample(First, 100).pose, {80, 100}}}}, 0);
    net.flush();
    EnemyHit request{7, 1};
    request.sample = std::array<std::int16_t, 3>{276, 0, 0};
    require(!guest.submit_enemy_hit(request), "reject an excessive contact offset before sending");
    request.sample = std::array<std::int16_t, 3>{95, -44, 10};
    require(guest.submit_enemy_hit(request), "an active swing can offer an offset for the native sweep");
    const auto packet = take_fresh_hit(host, guest, A);
    require(packet.bytes.size() == 23, "the optional sample costs six bytes per strike");
    auto truncated = packet, excessive = packet;
    truncated.bytes.pop_back();
    excessive.bytes.back() = 127;
    deliver(host, A, truncated);
    deliver(host, A, excessive);
    require(host.take_enemy_hits().empty(), "malformed offsets cannot consume the action");
    deliver(host, A, packet);
    deliver(host, A, packet);
    auto contacts = host.take_enemy_hits();
    require(contacts.size() == 1 && contacts.front().hit.sample == request.sample &&
            contacts.front().item == 4396 && contacts.front().damage == 30,
            "one admitted contact keeps the signed offset, with item and base power derived by the host");
    auto premature = packet;
    premature.bytes.push_back(0x80);
    deliver(host,A,premature);
    require(host.take_enemy_hits().empty(), "an attacker cannot authorize its own follow-through");
    const auto& swing=contacts.front();
    require(!host.confirm_enemy_hit({swing,1,0,1,{},true}) &&
            host.confirm_enemy_hit({swing,0,0,1,{},true}) && !host.confirm_enemy_hit({swing,0,0,1,{},true}),
            "only a geometry miss can request a single later sweep");
    const auto missed=take(host);
    auto bad=missed; bad.bytes.push_back(1);
    deliver(guest,Host,bad);
    deliver(guest,B,missed);
    require(!guest.submit_enemy_hit(request),"malformed and foreign requests cannot reopen a swing");
    deliver(guest,Host,missed);
    const auto follow=guest.take_confirmed_enemy_hits();
    require(follow.size()==1 && follow.front().scene_miss && !follow.front().contact,
            "empty sweep has no visual impact");
    deliver(host,A,packet);
    require(host.take_enemy_hits().empty(), "a delayed original packet cannot stand in for fresh contact");
    request.prior=request.sample;
    request.sample=std::array<std::int16_t,3>{100,-13,14};
    SwingContact buffered{7,1000};
    require(buffered.sample_next(1016) && !buffered.sample_next(1100) && !buffered.resolve(1,{},1032),
            "follow-through requires another actual weapon sample in the short capture window");
    buffered.next=request;
    buffered.origin={12.f,-8.f,4.f};
    const auto shifted=buffered.resolve(1,{17.f,-5.f,2.f},1109);
    require(!buffered.sample_next(1048) && shifted && shifted->sample==std::array<std::int16_t,3>{95,-16,16} &&
            shifted->prior==std::array<std::int16_t,3>{90,-47,12},
            "both world-space weapon centers survive player movement during an owner response");
    require(!buffered.resolve(1,{},1151) && !buffered.resolve(1,{68.f,0.f,0.f},1050) &&
            !buffered.resolve(2,{},1070), "no follow-through after a delay, displacement or new action");
    buffered.next.sample=std::array<std::int16_t,3>{275,0,0};
    buffered.next.prior.reset();
    require(!buffered.resolve(1,{},1050), "movement never grants extra weapon reach");
    require(guest.submit_enemy_hit(request) && !guest.submit_enemy_hit(request),"one later sweep for the same target");
    const auto fresh=take_fresh_hit(host,guest,A);
    deliver(host,A,fresh);
    deliver(host,A,fresh);
    const auto retry=host.take_enemy_hits();
    require(retry.size()==1 && retry[0].hit.follow_through && retry[0].hit.sample==request.sample &&
            !host.confirm_enemy_hit({retry[0],0,0,1,{},true}) && host.confirm_enemy_hit({retry[0],1,1,1}),
            "the second physical sample is terminal and can confirm at most one contact");
    deliver(guest,Host,missed);
    net.flush();
    const auto confirmed=guest.take_confirmed_enemy_hits();
    require(confirmed.size()==1 && !confirmed.front().scene_miss && !guest.submit_enemy_hit(request),
            "a stale empty response never swallows a real hit or arms a third attempt");
}

void splitjaw_party_contacts() {
    // Every attacker can legitimately have the same local swing number.
    Network net{A,B,C,5,6,7,8,9,10,11,12,13,14,15,16};
    auto& host=net.sessions[Host];
    for (auto& [peer,session] : net.sessions) {
        auto rider=melee_player(1,true);
        rider.health=PlayerHealth{100,100};
        rider.level=20;
        rider.campaign=Campaign::deep;
        session.update(rider,0);
        net.flush();
    }
    EnemyView fight{First,{{7,std::string(StockSplitjawMesh),sample(First,100).pose,{7200,7200}}}};
    host.update_enemies(fight,100);
    net.flush();
    EnemyHit touch{7,1,std::array<std::int16_t,3>{100,0,20}};
    for (auto& [peer,session] : net.sessions) if (peer!=Host)
        require(session.submit_enemy_hit(touch) && !session.submit_enemy_hit(touch),
                "each guest may send its own Splitjaw contact once");
    net.flush();
    const auto accepted=host.take_enemy_hits();
    require(accepted.size()==MaxGuests,"a full party can connect on the same simulation step");
    std::set<PeerId> attackers;
    for (const auto& hit:accepted) {
        require(hit.hit.enemy==7 && attackers.insert(hit.peer).second && hit.appearance &&
                host.confirm_enemy_hit({hit,1,1,1,StockContact{{100,0,0},{45,0,0},true}}),
                "host keeps the accepted weapon contact tied to its owner");
    }
    fight.enemies.front().health.current-=static_cast<float>(accepted.size());
    host.update_enemies(fight,140);
    net.flush();
    for (auto& [peer,session] : net.sessions) if (peer!=Host) {
        const auto hits=session.take_confirmed_enemy_hits();
        const auto& roster=session.visible_enemies().enemies;
        require(!session.overflowed() && hits.size()==1 && hits[0].hit.attack==1 &&
                roster.size()==1 && roster[0].health.current==fight.enemies.front().health.current,
                "every guest receives one personal hit receipt and the same final boss health");
    }
}

void group_swing_contacts() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    host.update(sample(First), 0);
    auto axe = melee_player(1, true);
    auto blade = melee_player(1);
    auto release = std::make_shared<ActionAnimation>(*blade.action_animation);
    release->asset = "/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/"
                     "A_Seeker_C_Machete_Charge_Atk2_Swing.A_Seeker_C_Machete_Charge_Atk2_Swing";
    blade.action_animation = release;
    net.sessions[A].update(axe,0);
    net.sessions[B].update(blade,0);
    net.flush();
    EnemyView view{First,{}};
    for (unsigned i=1; i<=3; ++i) view.enemies.push_back({i, std::string(StockSplitjawMesh), sample(First,100).pose, {90,100}});
    auto assets = std::make_shared<EnemyPresentation>();
    assets->movement = EnemyMovement{200,200,{0,108,210},true};
    view.enemies[0].presentation = assets;
    host.update_enemies(view,0);
    net.flush();
    const auto& current = net.sessions[A].visible_enemies();
    require(current.enemies.size()==3 && current.enemies.front().presentation &&
            current.enemies.front().presentation->movement == assets->movement, "owner movement capsule survives the wire");
    EnemyHit contact{1,1,std::array<std::int16_t,3>{100,0,0}};
    require(net.sessions[A].submit_enemy_hit(contact) && !net.sessions[A].submit_enemy_hit(contact),
            "one stock contact per target and attack");
    require(!net.sessions[B].submit_enemy_hit(contact), "charged machete requires its charge volume");
    contact.weapon_group = 1;
    require(net.sessions[B].submit_enemy_hit(contact), "two guests can hit the same creature");
    contact.enemy = 2;
    require(!net.sessions[A].submit_enemy_hit(contact), "a pick cannot borrow the machete radius");
    contact.weapon_group = 0;
    contact.prior = std::array<std::int16_t,3>{99,6,4};
    contact.pick_section = {43,0,0};
    require(!net.sessions[A].submit_enemy_hit(contact),"a second center must fit the stock pick");
    contact.pick_section = {-15,5,-2};
    require(!net.sessions[B].submit_enemy_hit(contact),"a blade cannot add a pick contact");
    contact.pick_prior=std::array<std::int8_t,3>{43,0,0};
    require(!valid_enemy_sweep(contact), "secondary start also fits the pick");
    contact.pick_section={};
    contact.pick_prior.reset();
    contact.include_section({2,1,std::array<std::int16_t,3>{85,5,-2},std::array<std::int16_t,3>{84,10,1}});
    require(contact.pick_prior && valid_enemy_sweep(contact), "retain both real pick trajectories");
    auto beyond=contact;
    beyond.prior.reset();
    require(!valid_enemy_sweep(beyond),"the second measured path needs a first path");
    beyond.pick_prior.reset();
    beyond.sample=std::array<std::int16_t,3>{-270,0,0};
    require(!valid_enemy_sweep(beyond),"a second center cannot extend weapon reach");
    require(net.sessions[A].submit_enemy_hit(contact), "one measured sweep may contact a second enemy");
    net.flush();
    const auto hits = host.take_enemy_hits();
    require(hits.size() == 3, "host keeps independent hit histories for each weapon");
    for (const auto& hit : hits) {
        if (hit.hit.enemy==2)
            require(hit.hit.pick_section==contact.pick_section && hit.hit.prior==contact.prior &&
                    hit.hit.section_start()==std::array<std::int16_t,3>{84,10,1} &&
                    hit.hit.section_center()==std::array<std::int16_t,3>{85,5,-2},
                    "the owner receives both measured centers in one pick contact");
        require(hit.charged == (hit.peer==B) && hit.hit.weapon_group == (hit.peer==B),
                "only the authenticated charged release uses group one");
        const StockContact surface{{100,8,-4},{7,80,0},true};
        require(host.confirm_enemy_hit({hit,1,1,1,surface}), "confirmed surface belongs to the actual strike");
    }
    net.flush();
    const auto echoes = net.sessions[A].take_confirmed_enemy_hits();
    const auto other = net.sessions[B].take_confirmed_enemy_hits();
    require(echoes.size()==2 && other.size()==1 && other[0].contact && other[0].contact->survived &&
            other[0].contact->point[1]==8 && other[0].contact->rotation[0]==7,
            "attacker receives the same host-space particle position and normal as observers");
    require(!EnemyMovement{5,4,{},true}.valid() && !EnemyMovement{100,100,{0,0,2000},true}.valid(),
            "invalid movement dimensions cannot be installed");
}

void traversal_enemy_contacts() {
    for (const auto* family : {"RopeAccess", "RopeAccess_Air", "WallClimb"}) {
        for (const bool axe : {true, false}) for (const auto* side : {"_Ct", "_Lt", "_Rt", ""}) {
            const bool wall = std::string_view(family) == "WallClimb";
            const bool air = std::string_view(family) == "RopeAccess_Air";
            const auto leaf = std::string("A_Seeker_C_") + family + (axe ? "_Pickel" : "_Machete") +
                (wall ? "_Atk" : "_Attack") + side;
            const auto path = std::string("/Game/MadeInAbyss/Characters/Seeker/Animations/") +
                (wall ? "WallClimb/" : "RopeAccess/") + leaf + "." + leaf;
            const bool authored = air || *side;
            require(traversal_melee_clip(path, axe) == authored && !traversal_melee_clip(path, !axe) &&
                    !traversal_melee_clip(path + "_Other", axe), "exact traversal weapon, family and side");
            if (!authored) continue;
            Network net{A};
            auto& host = net.sessions[Host];
            auto& guest = net.sessions[A];
            auto rider = melee_player(1, axe);
            auto swing = std::make_shared<ActionAnimation>(*rider.action_animation);
            swing->asset = path;
            rider.action_animation = swing;
            const EnemyHit hit{7, 1, std::array<std::int16_t,3>{-75, 0, 0}};
            host.update(sample(First), 0);
            guest.update(rider, 0);
            net.flush();
            EnemyView view{First, {{7, std::string(StockMothMesh), sample(First,-90).pose, {80,100}}}};
            host.update_enemies(view, 0);
            net.flush();
            require(!guest.submit_enemy_hit(hit), "no rear traversal hits from the ground");
            rider.raid_traversal = true;
            guest.update(rider, 17);
            net.flush();
            require(!guest.submit_enemy_hit({7,1}) && guest.submit_enemy_hit(hit) && !guest.submit_enemy_hit(hit),
                    "a traversal swing requires one measured weapon contact");
            net.flush();
            const auto hits = host.take_enemy_hits();
            require(hits.size() == 1 && hits.front().traversal && hits.front().machete != axe &&
                    hits.front().item == (axe ? 4396 : 4403), "owner validates the stock traversal attack against a moth");
        }
    }
}

void validates_enemy_hit_intents() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(melee_player(1), 0);
    net.flush();
    EnemyView view{First, {}};
    view.enemies.push_back({7, "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body",
                           sample(First, 100).pose, {80, 100}});
    host.update_enemies(view, 0);
    net.flush();

    require(guest.host_id() == Host && !host.submit_enemy_hit({7, 1}) && !guest.submit_enemy_hit({8, 1}) &&
            !guest.submit_enemy_hit({7, 2}) && guest.submit_enemy_hit({7, 1}) && !guest.submit_enemy_hit({7, 1}),
            "only an active guest can submit one intent for its current swing and living enemy");
    const auto hatchet = take_fresh_hit(host, guest, A);
    require(hatchet.peer == Host && hatchet.reliable && hatchet.bytes.size() == 17 && !guest.next_packet(),
            "the hit RPC carries identity and epochs without damage or a duplicate location");

    // Health changing in the same host world must not invalidate a pending legitimate swing.
    host.update(sample(First), 100);
    host.update_enemies(view, 100);
    view.enemies[0].health.current = 60;
    host.update(sample(First), 200);
    host.update_enemies(view, 200);
    net.flush();
    auto forged = hatchet;
    forged.bytes.insert(forged.bytes.end(), {0, 0, 0x7a, 0x44});
    deliver(host, A, forged);
    deliver(host, B, hatchet);
    auto unreliable = hatchet;
    unreliable.reliable = false;
    deliver(host, A, unreliable);
    require(host.take_enemy_hits().empty(), "forged senders, damage trailers and unreliable hit claims are ignored");
    deliver(host, A, hatchet);
    auto hits = host.take_enemy_hits();
    const auto peers = host.visible_remotes();
    require(hits.size() == 1 && hits[0].peer == A && hits[0].map == First && hits[0].hit.enemy == 7 &&
            hits[0].hit.attack == 1 && hits[0].damage == 25 && hits[0].attacker.x == 0 &&
            peers.size() == 1 && hits[0].appearance && hits[0].appearance == peers.front().appearance,
            "the host ties stock hatchet damage to the verified appearance across a roster change");
    deliver(host, A, hatchet);
    require(host.take_enemy_hits().empty(), "a reliable replay cannot apply a completed swing twice");
    require(hits[0].machete && !guest.confirm_enemy_hit({hits[0], 2}) &&
            !host.confirm_enemy_hit({hits[0], 9}) && !host.confirm_enemy_hit({hits[0], 2, 2}) &&
            !host.confirm_enemy_hit({hits[0], 2, 1, 0}) && !host.confirm_enemy_hit({hits[0], 2, 1, 3}) &&
            host.confirm_enemy_hit({hits[0], 2, 1, 2}), "only normal and critical sparks can confirm stock damage");
    const auto confirmation = take(host);
    auto forged_spark = confirmation;
    forged_spark.bytes[forged_spark.bytes.size() - 3] = 3;
    auto forged_cue = confirmation;
    forged_cue.bytes[forged_cue.bytes.size() - 2] = 9;
    auto forged_blood = confirmation;
    forged_blood.bytes.back() = 3;
    auto wrong_target = confirmation;
    wrong_target.bytes[1 + sizeof(std::uint32_t) + sizeof(MapId)] = 8;
    deliver(guest, Host, forged_spark);
    deliver(guest, Host, forged_cue);
    deliver(guest, Host, forged_blood);
    deliver(guest, Host, wrong_target);
    deliver(guest, B, confirmation);
    require(guest.take_confirmed_enemy_hits().empty(), "bad cues, mismatched targets and non-host senders are ignored");
    deliver(guest, Host, confirmation);
    deliver(guest, Host, confirmation);
    const auto heard = guest.take_confirmed_enemy_hits();
    require(confirmation.reliable && confirmation.peer == A && heard.size() == 1 && heard.front().hit.enemy == 7 &&
            heard.front().hit.attack == 1 && heard.front().cue == 2 && heard.front().blood == 1 && heard.front().spark == 2,
            "a confirmed native hit produces one reliable impact receipt for its attacker");

    host.update(sample(First), 500);
    auto upgraded = melee_player(2, true);
    auto upgraded_item = std::make_shared<HeldItemAppearance>(*upgraded.held_item);
    upgraded_item->mesh = "/Game/MadeInAbyss/Items/4398Pickel/S_4398Pickel.S_4398Pickel";
    upgraded.held_item = upgraded_item;
    guest.update(upgraded, 500);
    host.update_enemies(view, 500);
    net.flush();
    require(guest.submit_enemy_hit({7, 2}), "a distinct stock pickax swing can submit again");
    const auto pose = take(guest);
    const auto pickax = take(guest);
    require(pose.reliable && pose.bytes.size() == 35 && pickax.reliable && pickax.bytes.size() == 17,
            "an old stationary position is refreshed before the reliable intent");
    deliver(host, A, pickax);
    require(host.take_enemy_hits().empty(), "the host rejects an intent with stale attacker pose");
    deliver(host, A, pose);
    deliver(host, A, pickax);
    hits = host.take_enemy_hits();
    require(hits.size() == 1 && hits[0].hit.attack == 2 && hits[0].damage == 80,
            "the ordered pose refresh keeps the verified upgrade's authored stock offense");

    host.update(sample(First), 550);
    guest.update(melee_player(3, true), 550);
    net.flush();
    require(guest.submit_enemy_hit({7, 3}), "another instance can be expressed independently");
    const auto too_soon = take_fresh_hit(host, guest, A);
    deliver(host, A, too_soon);
    require(host.take_enemy_hits().empty(), "distinct action IDs cannot bypass the host cooldown");

    view.enemies[0].pose.x = 390;
    host.update(sample(First), 760);
    host.update_enemies(view, 760);
    net.flush();
    deliver(host, A, too_soon);
    require(host.take_enemy_hits().empty(), "a target outside melee reach cannot be hit");
    view.enemies[0].pose.x = -100;
    host.update(sample(First), 860);
    host.update_enemies(view, 860);
    net.flush();
    deliver(host, A, too_soon);
    require(host.take_enemy_hits().empty(), "a target behind the authenticated attacker cannot be hit");

    // Expire only the guest's motion cache; the host's contact window still admits a recent request.
    guest.update(melee_player(4, true), 1'700);
    require(guest.visible_enemies().map == First && !guest.enemy_motion_fresh() &&
            !guest.submit_enemy_hit({7, 4}), "a retained enemy visual with stale motion cannot submit a contact");

    host.update(sample(Second), 870);
    host.update(sample(First), 880);
    view.enemies[0].pose.x = 100;
    host.update_enemies(view, 880);
    net.flush();
    deliver(host, A, too_soon);
    require(guest.local_enemy_owner() && host.take_enemy_hits().empty(),
            "a request from the previous host world cannot cross travel back to a guest-owned map");
}

// Exercises one stable creature simulation owner per occupied campaign and map.
void shares_enemies_from_another_map() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto& other_campaign = net.sessions[C];
    auto first = sample(First);
    first.campaign = Campaign::deep;
    auto second = sample(Second);
    second.campaign = Campaign::deep;
    auto hello = second;
    hello.campaign = Campaign::hello;
    host.update(first, 0);
    owner.update(second, 0);
    viewer.update(first, 0);
    other_campaign.update(hello, 0);
    net.flush();
    require(host.local_enemy_owner() && owner.local_enemy_owner() && other_campaign.local_enemy_owner() &&
            !viewer.local_enemy_owner(),
            "host assigns one enemy owner for each occupied campaign and map");

    const std::string mesh = "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body";
    auto appearance = std::make_shared<EnemyPresentation>();
    appearance->max_draw_distance = 6400.0f;
    EnemyView view{Second, {{7, mesh, sample(Second, 455).pose, {70, 100}}}};
    view.enemies.front().presentation = appearance;
    owner.update_enemies(view, 20);
    require(owner.next_packet() && owner.next_packet()->peer == Host && owner.next_packet()->reliable,
            "sole map occupant publishes a reliable roster to the off-map host");
    net.flush();
    require(host.visible_enemies().enemies.empty() && viewer.visible_enemies().enemies.empty() &&
            other_campaign.visible_enemies().enemies.empty(), "remote roster stays out of other maps and campaigns");

    viewer.update(second, 40);
    net.flush();
    const auto sees_owner_enemy = [&](const Session& peer, float x) {
        const auto& enemies = peer.visible_enemies();
        if (peer.remote_enemy_owner() != A || enemies.map != Second || enemies.enemies.size() != 1) return false;
        const auto& enemy = enemies.enemies.front();
        return enemy.id == 7 && enemy.mesh == mesh && enemy.pose.x == x && enemy.health == PlayerHealth{70, 100} &&
               enemy.presentation && *enemy.presentation == *appearance;
    };
    require(owner.local_enemy_owner() && sees_owner_enemy(viewer, 455),
            "another guest sees the cached roster while the lobby host is on another map");

    host.update(second, 60);
    net.flush();
    require(owner.local_enemy_owner() && !host.local_enemy_owner() && sees_owner_enemy(host, 455),
            "the arriving host sees the existing creatures while waiting for their native restore data");
    view.enemies.front().pose.x = 470;
    owner.update_enemies(view, 61);
    const auto older_motion = take(owner);
    require(!older_motion.reliable, "moving guest-owned creatures use unreliable updates");
    deliver(host, A, older_motion);
    view.enemies.front().pose.x = 480;
    owner.update_enemies(view, 80);
    deliver(host, A, take(owner));
    deliver(host, A, older_motion);
    const auto coalesced = take(host);
    require(coalesced.peer == B && !coalesced.reliable && !host.next_packet(),
            "the relay coalesces pending motion per same-map viewer and rejects older samples");
    deliver(viewer, Host, coalesced);
    require(sees_owner_enemy(host, 480) && sees_owner_enemy(viewer, 480),
            "both viewers receive movement from the existing map owner");

    view.enemies.front().health.current = 20;
    viewer.update_enemies(view, 100);
    net.flush();
    require(sees_owner_enemy(host, 480) && sees_owner_enemy(viewer, 480),
            "a map viewer cannot publish its own creature simulation");

    owner.update_enemies(view, 120);
    std::vector<SessionPacket> delayed;
    while (owner.next_packet()) delayed.push_back(take(owner));
    require(!delayed.empty(), "owner has an in-flight enemy update to reject after it leaves");
    const auto old_generation = owner.enemy_owner_generation();
    owner.update(first, 140);
    net.flush();
    const bool host_replaced = host.local_enemy_owner();
    require(host_replaced != viewer.local_enemy_owner() &&
            (host_replaced ? viewer.remote_enemy_owner() != A : host.remote_enemy_owner() == B),
            "owner travel promotes exactly one peer which remains on the map");
    for (const auto& packet : delayed) deliver(host, A, packet);
    net.flush();
    require(host.visible_enemies().enemies.empty() && viewer.visible_enemies().enemies.empty(),
            "a former owner's packets cannot restore its retired roster");

    owner.update(hello, 160);
    net.flush();
    require(other_campaign.local_enemy_owner() && owner.remote_enemy_owner() == C,
            "another campaign's owner stays in place when its first viewer arrives");
    host.on_peer_left(C);
    other_campaign.on_peer_left(Host);
    net.flush();
    require(owner.local_enemy_owner() && (host_replaced ? host : viewer).local_enemy_owner(),
            "owner disconnect promotes a same-map viewer without disturbing other campaigns");

    host.update(first, 180);
    viewer.update(first, 180);
    net.flush();
    owner.update(second, 200);
    net.flush();
    viewer.update(second, 220);
    net.flush();
    view.enemies.front().health.current = 70;
    owner.update_enemies(view, 240);
    net.flush();
    require(owner.local_enemy_owner() && owner.enemy_owner_generation() != old_generation && sees_owner_enemy(viewer, 480),
            "returning to the same map assigns its old owner a fresh generation");
    for (const auto& packet : delayed) deliver(host, A, packet);
    net.flush();
    require(sees_owner_enemy(viewer, 480), "a current owner cannot replay packets from a previous map assignment");
}

// A host joins as a viewer, then takes over only when the guest dies or stops publishing.
void reclaims_guest_map_on_host_arrival(bool unsupported_row) {
    constexpr MapId Forest = 10;
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto& other = net.sessions[C];
    auto forest = sample(Forest);
    forest.campaign = Campaign::deep;
    forest.health = PlayerHealth{80, 100};
    auto away = forest;
    away.map = Second;
    auto other_campaign = forest;
    other_campaign.campaign = Campaign::hello;
    host.update(away, 0);
    owner.update(forest, 0);
    viewer.update(forest, 10);
    other.update(other_campaign, 10);
    net.flush();
    require(owner.local_enemy_owner() && other.local_enemy_owner() && !viewer.local_enemy_owner(),
            "the off-map host leaves one guest in charge of this campaign and map");

    const auto anchor = std::make_shared<EnemySpawnAnchor>(EnemySpawnAnchor{
        "/Game/MadeInAbyss/Maps/10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_B",
        "/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C",
        {50, 12, 128, 180}, {50, 12, -12, 90}});
    EnemyView view{Forest, {{37, std::string(StockCorpseWeeperMesh), sample(Forest, 125).pose, {41, 90}},
                           {40, std::string(StockCorpseWeeperMesh), sample(Forest, 380).pose, {50, 90}},
                           {42, std::string(StockCorpseWeeperMesh), sample(Forest, 450).pose, {0, 90}}}};
    view.enemies[0].spawn_anchor = anchor;
    view.enemies[0].carry = {B, 8};
    owner.update_enemies(view, 20);
    net.flush();
    const auto old_generation = owner.enemy_owner_generation();
    view.enemies[0].pose.x = 190;
    owner.update_enemies(view, 50);
    net.flush();
    view.enemies[0].pose.x = 230;
    owner.update_enemies(view, 70);
    const auto delayed = take(owner);
    view.enemies[0].pose.x = 190;

    auto dead_host = forest;
    dead_host.health = PlayerHealth{0, 100};
    host.update(dead_host, 95);
    net.flush();
    require(owner.local_enemy_owner() && !host.local_enemy_owner(),
            "a dead host presence does not take over a guest's world");
    host.update(forest, 100);
    net.flush();
    require(!host.local_enemy_owner() && host.remote_enemy_owner() == A && owner.local_enemy_owner() &&
            host.enemy_authority_map() == Forest && host.enemy_motion_fresh(),
            "reviving on the same map admits the host to the live guest's simulation");
    std::optional<SessionPacket> late_retry;
    if (!unsupported_row) {
        auto second_anchor = std::make_shared<EnemySpawnAnchor>(*anchor);
        second_anchor->placement.back() = 'A';
        view.enemies[1].spawn_anchor = std::move(second_anchor);
        owner.update_enemies(view, 120);
    } else {
        host.update(forest, 699);
        require(owner.local_enemy_owner() && !host.local_enemy_owner(),
                "missing placement details do not evict the live simulator");
        owner.update(std::nullopt, 699, false, true);
        late_retry = take(owner);
        host.update(forest, 700);
    }
    net.flush();
    if (late_retry) {
        require(visible(host, A).has_value(), "the relay has not learned that the retired owner died");
        deliver(host, A, *late_retry);
        net.flush();
        require(!visible(host, A) && host.local_enemy_owner(),
                "a delayed death retires the guest presence without reserving the superseded owner lease");
        owner.update(forest, 705);
        net.flush();
    }
    const auto takeover = unsupported_row ? 700u : 9900u;
    if (!unsupported_row) {
        host.update(forest, 4900);
        owner.update_enemies(view, 4900);
        net.flush();
        host.update(forest, takeover - 1);
        net.flush();
        require(owner.local_enemy_owner() && owner.enemy_owner_generation() == old_generation &&
                host.remote_enemy_owner() == A && viewer.remote_enemy_owner() == A &&
                host.visible_enemies().enemies.size() == 3 && !host.enemy_restore_seed().map,
                "a fresh heartbeat extends the guest lease despite a complete roster and a live host");
        host.update(forest, takeover);
        net.flush();
    }
    const auto& seed = host.enemy_restore_seed();
    require(host.local_enemy_owner() && !owner.local_enemy_owner() && owner.enemy_owner_generation() != old_generation &&
            viewer.remote_enemy_owner() == Host && other.local_enemy_owner(),
            "only the same-map host takes over, retiring the delegated assignment");
    require(seed.map == Forest && seed.enemies.size() == 2 && seed.enemies[0].id == 37 &&
            seed.enemies[0].pose.x == 190 && seed.enemies[0].health == PlayerHealth{41, 90} &&
            seed.enemies[0].spawn_anchor && *seed.enemies[0].spawn_anchor == *anchor && !seed.enemies[0].carry.victim &&
            seed.enemies[1].id == 40 && static_cast<bool>(seed.enemies[1].spawn_anchor) != unsupported_row,
            "the handoff carries wounded living enemies from the latest relay pose, releases their grips and drops corpses");
    require(owner.visible_enemies().enemies.size() == 2 && viewer.visible_enemies().enemies.size() == 2,
            "both guests see the frozen animals before the host's native census");
    deliver(host, A, delayed);
    host.update_enemies(EnemyView{Second}, takeover + 15);
    net.flush();
    require(!host.enemy_restore_seed().enemies.empty() && host.enemy_restore_seed().enemies.front().pose.x == 190,
            "the retired owner's motion and the host's previous map census cannot change the restore seed");

    view.enemies.pop_back();
    view.enemies[0].carry = {};
    view.enemies[0].pose.x = 275;
    view.enemies[0].health.current = 30;
    host.update_enemies(view, takeover + 30);
    net.flush();
    require(!host.enemy_restore_seed().map && viewer.visible_enemies().enemies.size() == 2 &&
            viewer.visible_enemies().enemies[0].pose.x == 275 &&
            viewer.visible_enemies().enemies[0].health.current == 30,
            "the restored host resumes updating the same native enemy IDs");
    owner.update(away, takeover + 100);
    net.flush();
    owner.update(forest, takeover + 120);
    net.flush();
    require(host.local_enemy_owner() && !owner.local_enemy_owner() && viewer.remote_enemy_owner() == Host,
            "the old guest's subsequent map visit does not take over the host's leases");
}

// A missing placement must not prevent a survivor from simulating the rest of the map.
void migrates_unanchored_enemies(PeerId owner_id) {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[owner_id];
    auto& viewer = net.sessions[B];
    auto& arrival = net.sessions[C];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    here.health = PlayerHealth{80, 100};
    auto away = here;
    away.map = Second;
    if (owner_id != Host) host.update(away, 0);
    owner.update(here, 0);
    net.flush();
    viewer.update(here, 10);
    arrival.update(away, 10);
    net.flush();

    EnemyView native{First, {{37, std::string(StockCorpseWeeperMesh), sample(First, 125).pose, {41, 90}}}};
    native.enemies.front().carry = {B, 8};
    owner.update_enemies(native, 20);
    net.flush();
    const auto sees = [&](const EnemyView& view, float x, float hp) {
        return view.map == First && view.enemies.size() == 1 && view.enemies.front().id == 37 &&
               view.enemies.front().mesh == StockCorpseWeeperMesh && view.enemies.front().pose.x == x &&
               view.enemies.front().health == PlayerHealth{hp, 90};
    };
    require(sees(viewer.visible_enemies(), 125, 41) && viewer.visible_enemies().enemies.front().carry.victim == B,
            "a wounded animal and its current grip are visible before the owner dies");

    owner.update(std::nullopt, 50, owner_id == Host, true);
    owner.update_enemies({}, 50); // The game bridge has no playable world to sample.
    net.flush();
    owner.update(std::nullopt, 1050, owner_id == Host, true);
    viewer.update(here, 1050);
    net.flush();
    require(viewer.local_enemy_owner() && !visible(viewer, owner_id) && sees(viewer.enemy_restore_seed(), 125, 41) &&
            !viewer.enemy_restore_seed().enemies.front().carry.victim && !viewer.enemy_restore_seed().enemies.front().spawn_anchor,
            "the survivor can simulate without inventing a placement or inheriting an old grip");

    arrival.update(here, 1100);
    net.flush();
    require(arrival.remote_enemy_owner() == B && sees(arrival.visible_enemies(), 125, 41),
            "a late viewer receives the survivor seed while the new simulator restores the map");
    native.enemies.front().carry = {};
    native.enemies.front().pose.x = 150;
    native.enemies.front().health.current = 30;
    viewer.update_enemies(native, 1250);
    net.flush();
    require(sees(arrival.visible_enemies(), 150, 30), "motion and damage resume before the original owner respawns");
    host.on_peer_left(B);
    viewer.on_peer_left(Host);
    net.flush();
    require(arrival.local_enemy_owner() && sees(arrival.enemy_restore_seed(), 150, 30),
            "a second handoff during the original retry uses the latest survivor state");
    owner.update(here, 1400);
    net.flush();
    require(arrival.local_enemy_owner() && sees(owner.visible_enemies(), 150, 30),
            "the original owner sees the live map while unanchored placements are being resolved");
}

enum class SurvivorWait { health, restore, failed_restore, timeout };

// The last eligible survivor can become available without another map transition.
void elects_after_recovery(SurvivorWait wait) {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& survivor = net.sessions[B];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    here.level = 1;
    here.health = PlayerHealth{80, 100};
    owner.update(here, 0);
    net.flush();
    auto waiting = here;
    if (wait == SurvivorWait::health) waiting.health->current = 0;
    survivor.update(waiting, 10);
    auto other = here;
    other.campaign = Campaign::hello;
    net.sessions[C].update(other, 10);
    net.flush();
    if (wait != SurvivorWait::health) {
        require(host.restore_peer(B, {First, here.level, here.campaign, here.pose}), "queue the viewer's named restore");
        net.flush();
        if (wait != SurvivorWait::timeout) require(survivor.take_peer_restore().has_value(), "accept the restore");
    }
    owner.update(std::nullopt, 20, false, true); // Death before the very first enemy census.
    net.flush();
    require(!survivor.local_enemy_owner() && net.sessions[C].local_enemy_owner(),
            "a pending restore, dead player or different campaign cannot take the lease");
    if (wait == SurvivorWait::health) survivor.update(here, 30);
    else if (wait == SurvivorWait::restore) {
        survivor.complete_peer_restore(true);
        net.flush();
        survivor.update(here, 30); // A successful restore starts a fresh visit, even on the same map.
    } else if (wait == SurvivorWait::failed_restore) survivor.complete_peer_restore(false);
    else host.update(std::nullopt, 36000);
    net.flush();
    require(survivor.local_enemy_owner(), wait == SurvivorWait::health ? "revival triggers election" :
            wait == SurvivorWait::timeout ? "restore timeout triggers election" : "restore completion triggers election");
    require(survivor.enemy_restore_seed().map == First && survivor.enemy_restore_seed().enemies.empty(),
            "an empty map has a valid zero-anchor seed");
}

// The stock placement and current injured state survive either direction of a same-map handoff.
void migrates_enemies_on_owner_death(PeerId owner_id, PeerId successor_id, bool slow_reload = false) {
    constexpr MapId Forest = 10;
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[owner_id];
    auto& successor = net.sessions[successor_id];
    auto& viewer = net.sessions[B];
    auto& other = net.sessions[C];
    auto here = sample(Forest);
    here.campaign = Campaign::deep;
    here.health = PlayerHealth{80, 100};
    auto away = here;
    away.map = Second;
    if (owner_id != Host) host.update(away, 0);
    owner.update(here, 0);
    net.flush();
    if (successor_id != Host) {
        successor.update(here, 10);
        if (successor_id != B) viewer.update(here, 10);
    }
    other.update(away, 10);
    net.flush();
    require(owner.local_enemy_owner(), "the original owner remains in charge until death");
    const auto generation = owner.enemy_owner_generation();

    const auto anchor = std::make_shared<EnemySpawnAnchor>(EnemySpawnAnchor{
        "/Game/MadeInAbyss/Maps/10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_B",
        "/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C",
        {50, 12, 128, 180}, {50, 12, -12, 90}});
    EnemyView native{Forest, {{37, std::string(StockCorpseWeeperMesh), sample(Forest, 125).pose, {41, 90}}}};
    native.enemies.front().spawn_anchor = anchor;
    native.enemies.front().carry = {B, 8};
    owner.update_enemies(native, 20);
    net.flush();
    native.enemies.front().pose.x = 190;
    owner.update_enemies(native, 50);
    net.flush();
    native.enemies.front().pose.x = 240;
    owner.update_enemies(native, 70);
    std::vector<SessionPacket> late;
    while (owner.next_packet()) late.push_back(take(owner));

    owner.update(std::nullopt, 80, owner_id == Host, true);
    net.flush();
    if (successor_id == Host) {
        require(owner.local_enemy_owner(), "the isolated guest retains its map after death until the host arrives");
        host.update(here, 85);
        viewer.update(here, 86);
        net.flush();
    }
    const auto& seed = successor.enemy_restore_seed();
    require(successor.local_enemy_owner() && seed.map == Forest && seed.enemies.size() == 1,
            "a living same-map peer takes over with the complete survivor seed");
    const auto& saved = seed.enemies.front();
    // The lobby host already knows its local update, while a guest's held packet has never reached the relay.
    const float last_authoritative_x = owner_id == Host ? 240.0f : 190.0f;
    require(saved.id == 37 && saved.health == PlayerHealth{41, 90} && saved.pose.x == last_authoritative_x &&
            saved.spawn_anchor && *saved.spawn_anchor == *anchor && !saved.carry.victim,
            "handoff keeps the same enemy, preserves latest pose and HP, and releases the old grip");
    require(other.visible_enemies().enemies.empty(), "the handoff remains scoped to the occupied map");
    if (successor_id != B) {
        require(viewer.visible_enemies().enemies.size() == 1 &&
                viewer.visible_enemies().enemies.front().pose.x == last_authoritative_x &&
                viewer.remote_enemy_owner() == successor_id, "the passive viewer keeps the frozen survivor during handoff");
    }
    for (const auto& packet : late) deliver(net.sessions[packet.peer], owner_id, packet);
    net.flush();
    require(successor.enemy_restore_seed().enemies.front().pose.x == last_authoritative_x,
            "a late movement packet from the old owner cannot change the handoff snapshot");

    if (slow_reload) {
        // The Forest bird can still be waiting on a stock placement after the five-second warning.
        const std::vector<EnemyRetryRecord> waiting{{saved, {}, L"Spawn_Nakikabane_B", L"BP_1100Nakikabane_C"}};
        EnemyView pending;
        for (auto now : {200u, 5600u, 7800u}) {
            EnemyView census{Forest};
            retain_pending_enemies(census, pending, waiting, 0);
            if (now >= 5600) {
                auto vine = std::make_shared<EnemySpawnAnchor>(EnemySpawnAnchor{
                    "/Game/MadeInAbyss/Maps/10/Enemies/M10_Enemies.M10_Enemies:PersistentLevel.Spawn_Tsurufuri_B",
                    "/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/AI/BP_1370HoudaiShokubutsu.BP_1370HoudaiShokubutsu_C"});
                census.enemies.push_back({38, std::string(StockVineStopperMesh), sample(Forest, 80).pose, {70, 90}});
                census.enemies.back().spawn_anchor = vine;
            }
            successor.update(here, now);
            successor.update_enemies(census, now);
            net.flush();
            const auto& seen = viewer.visible_enemies().enemies;
            require(pending.enemies.size() == 1 && seen.size() == census.enemies.size() &&
                    seen.front().id == 37 && seen.front().health.current == 41 && seen.front().pose.x == last_authoritative_x,
                    "a delayed native spawn survives a new roster and the five-second warning");
        }
    }
    const auto respawn_at = slow_reload ? 8000u : 100u;
    owner.update(here, respawn_at);
    net.flush();
    require(!owner.local_enemy_owner() && owner.remote_enemy_owner() == successor_id && successor.local_enemy_owner(),
            "a respawned player rejoins the surviving simulator without changing authority");
    if (owner_id == Host) {
        const auto& returned = owner.visible_enemies().enemies;
        require(!owner.enemy_restore_seed().map && !returned.empty() && returned.front().pose.x == last_authoritative_x,
                "the returning lobby host sees the survivor's latest pose without recreating the world");
        if (slow_reload) {
            require(returned.size() == 2 && returned.front().id == 37 && returned.front().health.current == 41 &&
                    returned.front().spawn_anchor && *returned.front().spawn_anchor == *anchor && !returned.front().carry.victim,
                    "host sees the original wounded bird without replaying its grab");
        }
    }
    require(owner_id == Host || successor_id == Host || successor.enemy_owner_generation() != generation,
            "guest-to-guest handoff advances the generation");
    native.enemies.front().carry = {};
    native.enemies.front().pose.x = 275;
    native.enemies.front().health.current = 30;
    successor.update_enemies(native, respawn_at + 20);
    net.flush();
    const auto& resumed = owner.visible_enemies();
    require(resumed.enemies.size() == 1 && resumed.enemies.front().id == 37 &&
            resumed.enemies.front().pose.x == 275 && resumed.enemies.front().health.current == 30,
            "the restored owner resumes movement and damage on the same enemy");
    if (owner_id == Host) {
        const auto& observed = viewer.visible_enemies().enemies;
        require(observed.size() == 1 && observed.front().id == 37 && observed.front().pose.x == 275 &&
                observed.front().health.current == 30, "the original viewer still receives the same movement and damage");
    }
}

// A guest can remain on the same map through several deaths of the lobby host.
void keeps_enemy_identity_on_reclaim(bool prior_census) {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& heir = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto here = sample(20);
    here.level = 20;
    here.campaign = Campaign::deep;
    for (auto& peer : net.sessions) peer.second.update(here, 0);
    net.flush();

    const auto pose = sample(20, 125).pose;
    EnemyView view{20, {{4, "/Game/MadeInAbyss/Enemies/1190Frog/Meshes/SK_1190_Body.SK_1190_Body", pose, {1550, 1700}}}};
    auto& frog = view.enemies.front();
    auto green = std::make_shared<EnemyPresentation>();
    green->material_id = 1191;
    green->gauge_id = 1191;
    green->gauge_z = 170;
    frog.presentation = green;
    frog.spawn_anchor = std::make_shared<EnemySpawnAnchor>(EnemySpawnAnchor{
        "/Game/MadeInAbyss/Maps/20/Enemies/M20_Enemies.M20_Enemies:PersistentLevel.Spawn_Frog_D",
        "/Game/MadeInAbyss/Enemies/1190Frog/AI/BP_1191GreenFrog.BP_1191GreenFrog_C", pose, pose});
    if (prior_census) host.update_enemies(EnemyView{20}, 20);
    host.update_enemies(view, 40);
    net.flush();
    const auto matching = [&](const EnemyView& rows) {
        if (rows.map != here.map || rows.enemies.size() != 1) return false;
        const auto& row = rows.enemies.front();
        return row.id == frog.id && row.mesh == frog.mesh && row.health == frog.health &&
               row.presentation && *row.presentation == *green;
    };
    std::vector<SessionPacket> delayed;
    for (auto now : {100u, 5300u}) {
        frog.pose.x += 10;
        host.update_enemies(view, now);
        const auto before = delayed.size();
        while (host.next_packet()) {
            auto packet = take(host);
            require(!packet.reliable, "only host motion is withheld");
            delayed.push_back(std::move(packet));
        }
        require(delayed.size() == before + 2, "both staying guests have delayed motion");
        host.update(std::nullopt, now + 20, true, true);
        while (host.next_packet()) {
            const auto packet = take(host);
            deliver(net.sessions[packet.peer], Host, packet);
            require(matching(viewer.visible_enemies()), "the observer never loses the body between reliable packets");
            require(matching(heir.local_enemy_owner() ? heir.enemy_restore_seed() : heir.visible_enemies()),
                    "the next owner keeps the visual until the full native seed is ready");
        }
        require(heir.local_enemy_owner() && heir.enemy_restore_seed().enemies.front().spawn_anchor,
                "the temporary owner has the original placement");
        frog.pose.x += 50;
        heir.update_enemies(view, now + 40);
        net.flush();
        host.update(here, now + 60);
        net.flush();
        require(host.remote_enemy_owner() == A && heir.local_enemy_owner() &&
                matching(host.visible_enemies()) && matching(viewer.visible_enemies()),
                "a host return keeps the living Croaker with its current simulator");
        host.update(here, now + 5060);
        net.flush();
        require(host.local_enemy_owner() && matching(host.enemy_restore_seed()), "host reclaims the living Croaker");
        for (bool resumed : {false, true}) {
            if (resumed) {
                host.update_enemies(view, now + 5080);
                net.flush();
            }
            for (const auto& packet : delayed) {
                auto& receiver = net.sessions[packet.peer];
                deliver(receiver, Host, packet);
                const auto& seen = receiver.visible_enemies();
                require(matching(seen) && seen.enemies.front().pose.x == frog.pose.x,
                        "pre-death motion cannot rewind the seed or the restored roster");
            }
        }
    }
}

// A death snapshot stays on its own map and the bird never confuses it with the replacement pawn or supporter.
void carries_a_death_snapshot(PeerId owner_id, bool supporter) {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[owner_id];
    auto& victim = net.sessions[B];
    auto& arrival = net.sessions[C];
    auto here = sample(First, 110);
    here.campaign = Campaign::deep;
    auto away = here;
    away.map = Second;
    host.update(owner_id == Host ? here : away, 0);
    net.sessions[A].update(here, 0);
    auto source = here;
    source.companions[0] = companion(1, 72, 135);
    source.appearance_assets = source.companions[0].assets;
    source.health = PlayerHealth{100, 100};
    victim.update(source, 0);
    arrival.update(away, 0);
    net.flush();
    const std::uint8_t slot = supporter ? 1 : 0;
    const std::uint32_t instance = supporter ? 72 : 0;
    BirdBody report{B, 17, slot, instance, First, Campaign::deep, 0, here.pose, {}, false};
    require(!victim.report_bird_body(report), "corpse collection defaults off");
    host.set_carry_dead(true);
    net.flush();
    require(victim.carry_dead_enabled(), "the lobby enables carrying dead targets");
    if (supporter) {
        require(victim.report_bird_body(report), "the local party can report a verified supporter death");
        const auto event = take(victim);
        deliver(host, A, event);
        require(owner.bird_bodies().empty(), "a different Steam identity cannot report that supporter's corpse");
        deliver(host, B, event);
    } else {
        require(!victim.report_bird_body(report) && owner.bird_bodies().empty(),
                "a guest cannot claim a player body while alive, even when carrying is enabled");
        source.health->current = 0;
        victim.update(source, 10);
    }
    net.flush();
    const auto bodies = owner.bird_bodies();
    require(bodies.size() == 1 && bodies.front().visit && bodies.front().assets && *bodies.front().assets == *source.appearance_assets &&
            bodies.front().companion_instance == instance && arrival.bird_bodies().empty(), "corpse appearance and native slot are map scoped");
    require(!victim.report_bird_body(report), "replayed death serial is rejected");
    if (supporter) {
        victim.update(away, 20);
        victim.update(here, 40);
    }
    arrival.update(here, 40);
    net.flush();
    require(arrival.bird_bodies().size() == 1 && victim.bird_bodies().size() == (supporter ? 1u : 0u),
            "the late viewer sees the body and the victim never duplicates its own player body");
    EnemyView animal{First, {{9, std::string(StockCorpseWeeperMesh), sample(First, 135).pose, {50, 100}}}};
    const BirdCarry grip{B, 99, slot, instance, bodies.front().death_serial};
    animal.enemies.front().carry = grip;
    owner.update_enemies(animal, 50);
    net.flush();
    require(arrival.visible_enemies().enemies.front().carry == grip && !victim.abort_bird_carry(9, grip),
            "the dead target remains a separate body even after respawn or companion dismissal");
    animal.enemies.front().pose.z += 300;
    owner.update_enemies(animal, 75);
    net.flush();
    animal.enemies.front().carry = {};
    owner.update_enemies(animal, 100);
    net.flush();
    const auto dropped = arrival.bird_bodies();
    require(dropped.size() == 1 && dropped.front().spent && dropped.front().pose.z == animal.enemies.front().pose.z,
            "release records the bird's last position for the local falling cosmetic and late viewers");
    animal.enemies.front().carry = {B, 100, slot, instance, grip.death_serial};
    owner.update_enemies(animal, 125);
    net.flush();
    require(!arrival.visible_enemies().enemies.front().carry.victim, "a released corpse cannot be grabbed again");
    arrival.update(here, 61000);
    require(arrival.bird_bodies().size() == (supporter ? 0u : 1u),
            "supporter bodies expire, but player bodies remain until respawn");
    host.set_carry_dead(false);
    net.flush();
    require(!victim.carry_dead_enabled() && owner.bird_bodies().size() == (supporter ? 0u : 1u),
            "turning off carrying clears only cosmetic supporter bodies");
    if (!supporter) {
        source.health->current = 100;
        victim.update(source, 61010);
        net.flush();
        require(owner.bird_bodies().empty() && arrival.bird_bodies().empty(),
                "positive health on respawn clears the player body for everyone");
    }
}

// The stock 80 cm talons attack sphere can touch a capsule's sides and rounded ends.
void checks_corpse_weeper_talon_contact() {
    const Pose center{100, 200, 300};
    constexpr float radius = 30, half_height = 90;
    constexpr float contact_squared = (radius + 80) * (radius + 80);
    const auto touches = [&](float x, float z) {
        const Pose talon{center.x + x, center.y, center.z + z};
        return bird_talon_gap_squared(talon, center, radius, half_height) <= contact_squared;
    };
    require(touches(109, 0) && touches(110, 0) && !touches(111, 0), "talon contact uses the capsule's side radius");
    require(touches(0, 170) && !touches(0, 171), "a talon passing above the rounded capsule end misses");
    require(!touches(80, 140), "a diagonal pass outside the rounded end cannot grab the player");
}

// Runs the same grab, late arrival, ranged rescue, and teardown through both ownership paths.
void shares_corpse_weeper_carry(PeerId owner_id, bool bow = false) {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[owner_id];
    auto& captive = net.sessions[B];
    auto& rescuer = net.sessions[C];
    auto here = sample(First, 60);
    here.campaign = Campaign::deep;
    here.health = PlayerHealth{100, 100};
    auto away = here;
    away.map = Second;
    host.update(owner_id == Host ? here : away, 0);
    net.sessions[A].update(here, 0);
    captive.update(here, 0);
    rescuer.update(away, 0);
    net.flush();

    const BirdCarry grip{B, 5};
    EnemyView view{First, {{7, std::string(StockCorpseWeeperMesh), sample(First, 120).pose, {65, 80}}}};
    view.enemies.front().carry = grip;
    view.enemies.front().flight_angles = {240, 8}; // Downward pitch and a shallow bank.
    auto other_bird = view;
    other_bird.enemies.front().mesh = "/Game/MadeInAbyss/Enemies/1050Tuchibashi/Meshes/SK_1050_Body.SK_1050_Body";
    owner.update_enemies(other_bird, 1);
    net.flush();
    const auto& unrelated = captive.visible_enemies().enemies;
    require(unrelated.empty() || !unrelated.front().carry.victim, "a Hammerbeak cannot claim a Corpse-Weeper carry");
    owner.update_enemies(view, 20);
    net.flush();
    const auto sees = [](const Session& participant, BirdCarry expected) {
        const auto& rows = participant.visible_enemies().enemies;
        return rows.size() == 1 && rows.front().id == 7 && rows.front().carry == expected;
    };
    require(sees(captive, grip) && rescuer.visible_enemies().enemies.empty(),
            "a carry names the correct victim on the bird's map");
    require(captive.visible_enemies().enemies.front().flight_angles == view.enemies.front().flight_angles,
            "the initial bird mesh carries its actual approach pitch and roll");
    view.enemies.front().flight_angles = {18, 250};
    owner.update_enemies(view, 40);
    net.flush();
    require(captive.visible_enemies().enemies.front().flight_angles == view.enemies.front().flight_angles,
            "a turn in place updates the bird's pitch and roll through either map owner");
    auto shooter = melee_player(1);
    shooter.campaign = here.campaign;
    shooter.health = here.health;
    rescuer.update(shooter, 40);
    net.flush();
    owner.update_enemies(view, 60);
    net.flush();
    require(sees(rescuer, grip), "a late viewer receives the bird's current captive");
    rescuer.report_bird_shot(7, grip, 1);
    net.flush();
    require(owner.take_bird_shots().empty(), "a melee weapon cannot release the captive as a firearm hit");

    auto weapon = std::make_shared<HeldItemAppearance>();
    weapon->mesh = bow ? "/Game/MadeInAbyss/Items/4389Bow/SK_4389Bow.SK_4389Bow"
                       : "/Game/MadeInAbyss/Items/3021Handgun/SK_3021Handgun.SK_3021Handgun";
    weapon->socket = bow ? "WeaponSocketL" : "R_Weapon";
    weapon->skeletal = true;
    shooter.held_item = weapon;
    auto shot = std::make_shared<ActionAnimation>();
    shot->asset = bow ? "/Game/MadeInAbyss/Characters/Seeker/Animations/Bow/A_Seeker_C_Bow_Aim_Shot.A_Seeker_C_Bow_Aim_Shot"
                      : "/Game/MadeInAbyss/Characters/Seeker/Animations/Gun/A_Seeker_C_Gun_Aim_Shot.A_Seeker_C_Gun_Aim_Shot";
    shot->instance = 2;
    shot->clip_end = 1;
    shooter.action_animation = shot;
    rescuer.update(shooter, 80);
    net.flush();
    require(!rescuer.report_bird_shot(8, grip, 2) && !rescuer.report_bird_shot(7, {A, grip.serial}, 2),
            "a firearm hit must identify the carrying bird and its current captive");
    require(rescuer.report_bird_shot(7, grip, 2), "a same-map gun contact can reach the simulation owner");
    const auto contact = take(rescuer);
    require(contact.reliable && contact.peer == Host, "the shooter reports one reliable contact to the host");
    deliver(host, B, contact);
    auto unreliable = contact;
    unreliable.reliable = false;
    deliver(host, C, unreliable);
    net.flush();
    require(owner.take_bird_shots().empty(), "the relay checks the transport sender and reliable delivery");
    deliver(host, C, contact);
    net.flush();
    const auto impacts = owner.take_bird_shots();
    require(impacts.size() == 1 && impacts.front().enemy == 7 && impacts.front().carry == grip &&
            impacts.front().shooter == C, "only the owner receives the gun contact for the active grab");
    deliver(host, C, contact);
    net.flush();
    require(owner.take_bird_shots().empty(), "a repeated projectile cannot produce a second rescue");
    view.enemies.front().carry = {};
    owner.update_enemies(view, 100);
    net.flush();
    require(sees(captive, {}) && sees(rescuer, {}), "the owner releases the same captive for every viewer");

    view.enemies.front().carry = {B, 6};
    owner.update_enemies(view, 120);
    net.flush();
    require(sees(captive, {B, 6}), "a later swoop gets its own grab identity");
    require(!rescuer.report_bird_shot(7, grip, 3), "an old grab cannot release a later swoop on the same player");
    require(!rescuer.abort_bird_carry(7, {B, 6}) && captive.abort_bird_carry(7, {B, 6}),
            "only the captive can report that its local carry movement failed");
    net.flush();
    const auto stopped = owner.take_bird_shots();
    require(stopped.size() == 1 && stopped.front().attack == 0 && stopped.front().shooter == B &&
            stopped.front().carry == BirdCarry{B, 6}, "a failed physical carry is addressed to the map owner");
    captive.update(away, 140);
    net.flush();
    require(captive.visible_enemies().enemies.empty(), "travel releases the former map's captive locally");
    captive.update(here, 160);
    net.flush();
    owner.update_enemies(view, 160); // The game thread still holds the preceding visit's capture.
    net.flush();
    require(sees(captive, {}), "a rejoining player cannot be recaptured by the preceding visit's grab");
    view.enemies.front().carry = {owner_id, 7};
    owner.update_enemies(view, 180);
    net.flush();
    require(sees(rescuer, {owner_id, 7}), "the map owner's own player can also be the captive");
    if (owner_id != Host) {
        host.on_peer_left(owner_id);
        owner.on_peer_left(Host);
        net.flush();
        require(rescuer.visible_enemies().enemies.empty(), "an owner disconnect clears its old carry roster");
    }
}

// Exercises the same carrier against a remote party slot on host- and guest-simulated maps.
void keeps_reg_flight_moving(PeerId owner_id) {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[owner_id];
    auto& guest = net.sessions[B];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    host.update(owner_id == Host ? here : sample(Second), 0);
    net.sessions[A].update(here, 0);
    here.companions[0] = companion(2, 17, 80);
    guest.update(here, 0);
    net.flush();
    const BirdCarry grip{B, 4, 1, 17};
    const std::string path = "/Game/MadeInAbyss/Enemies/1100Nakikabane/Animations/A_1100_Move_Fwd_Neck.A_1100_Move_Fwd_Neck";
    EnemyView flight{First, {{13, std::string(StockCorpseWeeperMesh), here.pose, {3800, 3800}}}};
    auto& bird = flight.enemies.front();
    bird.carry = grip;
    bird.animation = std::make_shared<ActionAnimation>(ActionAnimation{path, 1, 0, 1, 0, 1, 0.1f, true});
    owner.update_enemies(flight, 20);
    net.flush();
    const auto& rows = guest.visible_enemies().enemies;
    require(rows.size() == 1 && rows.front().animation && rows.front().animation->looping,
            "the viewer receives a repeating Corpse-Weeper flight clip");
    const auto initial = rows.front().animation;
    for (unsigned step = 1; step <= 180; ++step) {
        bird.pose.z += 8;
        owner.update_enemies(flight, 20 + step * 20);
        while (const auto* next = owner.next_packet()) {
            require(!next->reliable, "flapping through a loop should not restart the animation over the network");
            const auto packet = take(owner);
            if (step % 11 != 0) deliver(net.sessions[packet.peer], owner_id, packet);
        }
        net.flush();
        require(rows.size() == 1 && rows.front().carry == grip && rows.front().animation == initial &&
                (step % 11 == 0 || rows.front().pose.z == bird.pose.z),
                "Reg stays on the same bird through movement loss and repeated animation loops");
    }
    bird.carry = {};
    owner.update_enemies(flight, 3700);
    net.flush();
    require(rows.size() == 1 && !rows.front().carry.victim && rows.front().animation == initial,
            "a reliable release preserves the still-running flight clip");
}

void shares_companion_carry(PeerId owner_id) {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& simulator = net.sessions[owner_id];
    auto& party = net.sessions[B];
    auto& rescuer = net.sessions[C];
    auto here = sample(First, 60);
    here.campaign = Campaign::deep;
    auto away = here;
    away.map = Second;
    auto with_reg = here;
    with_reg.companions[1] = companion(2, 17, 80);
    host.update(owner_id == Host ? here : away, 0);
    net.sessions[A].update(here, 0);
    party.update(with_reg, 0);
    rescuer.update(away, 0);
    net.flush();

    const BirdCarry reg{B, 8, 2, 17};
    EnemyView view{First, {{7, std::string(StockCorpseWeeperMesh), here.pose, {65, 80}}}};
    const auto publish = [&](BirdCarry target, std::uint64_t now) {
        view.enemies.front().carry = target;
        simulator.update_enemies(view, now);
        net.flush();
    };
    const auto sees = [](const Session& peer, BirdCarry target) {
        const auto& rows = peer.visible_enemies().enemies;
        return rows.size() == 1 && rows.front().carry == target;
    };
    publish({B, 5, 1, 17}, 20);
    require(sees(party, {}), "a companion instance must occupy the exact requested party slot");
    publish({B, 6, 2, 999}, 40);
    require(sees(party, {}), "an unknown instance cannot be grabbed");
    publish({B, 7, 0, 17}, 60);
    require(sees(party, {}), "a companion cannot be addressed as the player");

    // Deliver an otherwise authentic roster whose companion was substituted after encoding.
    auto tampered = net;
    auto& sender = tampered.sessions[owner_id];
    view.enemies.front().carry = reg;
    auto banked = view;
    banked.enemies.front().flight_angles = {3,251};
    sender.update_enemies(banked, 80);
    bool replaced_instance = false;
    while (sender.next_packet()) {
        auto packet = take(sender);
        if (packet.peer == (owner_id == Host ? B : Host)) {
            constexpr auto tail = 2 * sizeof(std::uint32_t) + sizeof(EnemyVisual::flight_angles);
            require(packet.reliable && packet.bytes.size() >= tail && packet.bytes[packet.bytes.size() - tail] == 17,
                    "active bird roster includes the companion instance before the visit and flight angles");
            packet.bytes[packet.bytes.size() - tail] = 18;
            replaced_instance = true;
        }
        deliver(tampered.sessions[packet.peer], owner_id, packet);
    }
    tampered.flush();
    require(replaced_instance && sees(tampered.sessions[B], {}), "the receiver validates the transmitted companion against its party");
    publish(reg, 80);
    require(sees(party, reg), "the party owner receives the companion's identity instead of being held");
    auto gun = std::make_shared<HeldItemAppearance>();
    gun->mesh = "/Game/MadeInAbyss/Items/3021Handgun/SK_3021Handgun.SK_3021Handgun";
    gun->socket = "R_Weapon";
    gun->skeletal = true;
    auto shooter = here;
    shooter.held_item = gun;
    rescuer.update(shooter, 100);
    net.flush();
    publish(reg, 120);
    require(sees(rescuer, reg), "a late arrival receives the carried party slot and its original occupant");
    require(!rescuer.report_bird_shot(7, {B, 8}, 1) && !rescuer.abort_bird_carry(7, reg) &&
            !party.abort_bird_carry(7, {B, 8, 1, 17}), "rescues and victim aborts require the same companion");
    require(rescuer.report_bird_shot(7, reg, 1), "a third player's gun can release a carried companion");
    net.flush();
    const auto contacts = simulator.take_bird_shots();
    require(contacts.size() == 1 && contacts.front().carry == reg, "rescue receipt preserves the companion identity");
    publish({}, 140);
    require(sees(party, {}) && sees(rescuer, {}), "companion release clears the grip for every viewer");
    const BirdCarry next{B, 9, 2, 17};
    publish(next, 160);
    auto replacement = with_reg;
    replacement.companions[1] = companion(2, 18, 80);
    party.update(replacement, 180);
    net.flush();
    require(sees(party, {}) && sees(rescuer, {}), "replacing a companion releases it on viewers before the next enemy census");
    publish(next, 200);
    require(sees(party, {}) && !party.abort_bird_carry(7, next), "old grip cannot remove or claim the replacement");
    publish({B, 10, 2, 18}, 220);
    require(sees(party, {B, 10, 2, 18}), "a subsequent attack can catch the new companion");
}

// Checks sparse stock presentation independently of enemy roster and motion.
void replicates_enemy_presentation() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.sessions[B].update(sample(Second), 0);
    net.flush();

    const std::string mesh = "/Game/MadeInAbyss/Enemies/1050Tuchibashi/Meshes/SK_1050_Body.SK_1050_Body";
    auto assets = std::make_shared<EnemyPresentation>();
    assets->sound_bank = "/Game/MadeInAbyss/Sounds/Cue/A_1160Onitsuchibashi_Cue.A_1160Onitsuchibashi_Cue";
    assets->impacts[1] = "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageMeatMachete_Cue.A_DamageMeatMachete_Cue";
    assets->blood = "/Game/MadeInAbyss/Effects/Common/Blood/PS_Hit_Blood.PS_Hit_Blood";
    assets->death = "/Game/MadeInAbyss/Enemies/1160Onituchibashi/Animations/A_1160_Die_End.A_1160_Die_End";
    assets->death_position = 0.8f;
    assets->max_draw_distance = 7600.0f;
    EnemyView view{First, {{7, mesh, sample(First).pose, {50, 50}}}};
    view.enemies.front().presentation = assets;
    host.update_enemies(view, 0);
    const auto roster = take(host);
    const auto prior = take(host);
    require(roster.bytes.size() == 20 + 41 + mesh.size() && prior.peer == A && prior.reliable && !host.next_packet(),
            "stock asset details stay outside the existing enemy roster and are scoped to the same map");
    deliver(guest, Host, prior);
    deliver(guest, Host, roster);
    deliver(guest, B, prior);
    auto malformed = prior;
    malformed.bytes[22] = 'x'; // Break the canonical stock sound path.
    deliver(guest, Host, malformed);
    auto unreliable = prior;
    unreliable.reliable = false;
    deliver(guest, Host, unreliable);
    require(!guest.visible_enemies().enemies.front().presentation,
            "untrusted, malformed and out-of-order asset records do not change presentation");
    deliver(guest, Host, prior);
    const auto presentation = [&]() { return guest.visible_enemies().enemies.front().presentation; };
    require(presentation() && *presentation() == *assets && presentation()->max_draw_distance == 7600.0f,
            "authored enemy assets and stock draw distance arrive intact");

    // Replace only the last binary32 field while keeping the authenticated roster identity.
    const auto with_distance = [&](float distance) {
        auto packet = prior;
        std::uint32_t bits{};
        std::memcpy(&bits, &distance, sizeof(bits));
        for (unsigned byte = 0; byte < 4; ++byte) {
            packet.bytes[packet.bytes.size() - 4 + byte] = static_cast<std::uint8_t>(bits >> (byte * 8));
        }
        return packet;
    };
    deliver(guest, Host, with_distance(MaxEnemyDrawDistance));
    require(presentation() && presentation()->max_draw_distance == MaxEnemyDrawDistance,
            "the upper bound is accepted in the final presentation field");
    for (const float invalid_distance : {-1.0f, MaxEnemyDrawDistance + 1.0f, std::numeric_limits<float>::infinity(),
                                         std::numeric_limits<float>::quiet_NaN()}) {
        deliver(guest, Host, with_distance(invalid_distance));
        require(presentation() && presentation()->max_draw_distance == MaxEnemyDrawDistance,
                "invalid received draw distance leaves the accepted presentation intact");
    }
    deliver(guest, Host, prior);

    view.enemies.front().presentation = std::make_shared<EnemyPresentation>(*assets);
    host.update_enemies(view, 20);
    require(!host.next_packet(), "unchanged asset content sends nothing");
    auto updated = std::make_shared<EnemyPresentation>(*assets);
    updated->death_position = 1.0f;
    view.enemies.front().presentation = updated;
    host.update_enemies(view, 40);
    view.enemies.front().health.maximum += 10; // Force a structural revision while presentation data is queued.
    host.update_enemies(view, 60);
    deliver(guest, Host, take(host));
    deliver(guest, Host, take(host));
    deliver(guest, Host, prior);
    require(!host.next_packet() && *guest.visible_enemies().enemies.front().presentation == *updated,
            "a queued change follows the updated roster and ignores prior roster details");

    guest.update(sample(Second), 80);
    net.flush();
    guest.update(sample(First), 100);
    net.flush();
    host.update_enemies(view, 100);
    net.flush();
    require(*guest.visible_enemies().enemies.front().presentation == *updated,
            "a late or returning viewer receives the current stock assets again");

    auto farther = std::make_shared<EnemyPresentation>(*updated);
    farther->max_draw_distance = 12800.0f;
    view.enemies.front().presentation = farther;
    host.update_enemies(view, 120);
    const auto change = take(host);
    require(change.peer == A && change.reliable && !host.next_packet(),
            "a draw-distance-only change sends one reliable same-map presentation message");
    deliver(guest, Host, change);
    require(presentation() && *presentation() == *farther && presentation()->max_draw_distance == 12800.0f,
            "the guest updates stock draw distance without an enemy roster change");

    view.enemies.front().pose.x += 50.0f;
    host.update_enemies(view, 140);
    const auto motion = take(host);
    require(motion.peer == A && !motion.reliable && motion.bytes.size() == 40 && !host.next_packet(),
            "unchanged draw distance stays out of the existing enemy motion row");
    deliver(guest, Host, motion);

    auto unlimited = std::make_shared<EnemyPresentation>(*farther);
    unlimited->max_draw_distance = 0.0f;
    view.enemies.front().presentation = unlimited;
    host.update_enemies(view, 160);
    net.flush();
    require(presentation() && *presentation() == *unlimited && presentation()->max_draw_distance == 0.0f,
            "zero clears the stock draw-distance cap while keeping the other presentation fields");

    auto invalid_distance = std::make_shared<EnemyPresentation>(*unlimited);
    invalid_distance->max_draw_distance = MaxEnemyDrawDistance + 1.0f;
    view.enemies.front().presentation = invalid_distance;
    host.update_enemies(view, 180);
    net.flush();
    require(!presentation(), "host filters invalid draw distance before sending presentation");
}

// A visible stock nameplate changes only the reliable detail, including on a delegated map.
void replicates_enemy_gauge(PeerId owner) {
    Network net{A, B};
    auto& source = net.sessions[owner];
    auto& viewer = net.sessions[B];
    if (owner != Host) net.sessions[Host].update(sample(Second), 0);
    source.update(sample(First), 0);
    viewer.update(sample(First), 0);
    net.flush();
    EnemyView view{First, {{7, "/Game/MadeInAbyss/Enemies/1190Frog/Meshes/SK_1190_Body.SK_1190_Body",
                             sample(First).pose, {600, 1700}}}};
    auto skin = std::make_shared<EnemyPresentation>();
    skin->material_id = 1191;
    view.enemies.front().presentation = skin;
    source.update_enemies(view, 0);
    net.flush();
    const auto received = [&]() { return viewer.visible_enemies().enemies.front().presentation; };
    require(received() && !received()->gauge_id, "a hidden plate does not need a marker");
    auto shown = std::make_shared<EnemyPresentation>(*skin);
    shown->gauge_id = 1191;
    shown->gauge_z = 218;
    shown->gauge_site = 0xf23322ccddeeff11ull;
    view.enemies.front().presentation = shown;
    source.update_enemies(view, 20);
    const auto packet = take(source);
    require(packet.reliable && !source.next_packet(), "showing a gauge sends a single reliable presentation");
    if (owner == Host) {
        auto bad = packet;
        bad.bytes[bad.bytes.size() - 9] = 127;
        deliver(viewer, Host, bad);
        bad = packet;
        bad.bytes[bad.bytes.size() - 11] = 255;
        deliver(viewer, Host, bad);
        bad = packet;
        bad.bytes.pop_back();
        deliver(viewer, Host, bad);
        bad = packet;
        bad.bytes.push_back(4); // Splitjaw battle marker on a Croaker.
        deliver(viewer, Host, bad);
        require(received() && *received() == *skin, "invalid ID, height and truncation leave the gauge hidden");
    }
    deliver(net.sessions[packet.peer], owner, packet);
    net.flush();
    require(received() && *received() == *shown, "stock name ID and height follow the exact Croaker variant");
    view.enemies.front().presentation = std::make_shared<EnemyPresentation>(*shown);
    source.update_enemies(view, 40);
    require(!source.next_packet(), "unchanged gauge details do not stream");
    view.enemies.front().presentation = skin;
    source.update_enemies(view, 60);
    const auto hidden = take(source);
    require(hidden.reliable && hidden.bytes.size() + 13 == packet.bytes.size() && !source.next_packet(),
            "an eligible gauge sends its site once without changing movement packets");
    deliver(net.sessions[hidden.peer], owner, hidden);
    net.flush();
    require(received() && *received() == *skin, "hiding the gauge keeps the same body and material");

    // The reliable placement key can arrive before the native gauge is
    // initialized. A normal viewer never receives the migration anchor.
    auto ice = std::make_shared<EnemyPresentation>();
    ice->gauge_site = 0x9b7fbafbdbf245f5ull;
    view.enemies.front().presentation = ice;
    source.update_enemies(view, 80);
    net.flush();
    require(!received(), "a Croaker cannot advertise a hidden ice site");
    view.enemies = {{8, std::string(enemy_materials::Mesh1150), sample(First).pose, {120, 120}}};
    view.enemies.front().presentation = ice;
    source.update_enemies(view, 100);
    net.flush();
    require(received() && *received() == *ice, "an emerging Stingerhead can identify its cap without a gauge");
    source.update_enemies(view, 120);
    require(!source.next_packet(), "unchanged cap locations do not stream");
}

// Encounter changes ride reliable presentation updates. No track number or asset path is accepted.
void replicates_splitjaw_battle(PeerId owner) {
    Network net{A, B};
    auto& source = net.sessions[owner];
    auto& viewer = net.sessions[B];
    if (owner != Host) net.sessions[Host].update(sample(Second), 0);
    source.update(sample(First), 0);
    viewer.update(sample(First), 0);
    net.flush();
    EnemyView view{First, {{7, std::string(StockSplitjawMesh), sample(First).pose, {7200, 7200}}}};
    auto idle = std::make_shared<EnemyPresentation>();
    idle->gauge_id = 1110;
    idle->gauge_z = 230;
    view.enemies.front().presentation = idle;
    source.update_enemies(view, 0);
    net.flush();
    const auto received = [&]() { return viewer.visible_enemies().enemies.front().presentation; };
    require(received() && *received() == *idle, "a stock gauge alone does not start battle music");
    auto fight = std::make_shared<EnemyPresentation>(*idle);
    fight->splitjaw_battle = true;
    view.enemies.front().presentation = fight;
    source.update_enemies(view, 20);
    const auto start = take(source);
    require(start.reliable && !source.next_packet(), "one reliable Splitjaw transition");
    if (owner == Host) {
        auto bad = start;
        bad.bytes.push_back(start.bytes.back());
        deliver(viewer, Host, bad);
        require(*received() == *idle, "duplicate battle markers are invalid");
    }
    deliver(net.sessions[start.peer], owner, start);
    net.flush();
    require(*received() == *fight, "direct and delegated viewers enter the same fight");
    view.enemies.front().presentation = std::make_shared<EnemyPresentation>(*fight);
    source.update_enemies(view, 40);
    require(!source.next_packet(), "no music heartbeat while the fight continues");
    view.enemies.front().presentation = idle;
    source.update_enemies(view, 60);
    const auto stop = take(source);
    require(stop.reliable && stop.bytes.size() + 1 == start.bytes.size() && !source.next_packet(),
            "one byte extends the stock presentation only while fighting");
    deliver(net.sessions[stop.peer], owner, stop);
    net.flush();
    require(*received() == *idle, "leaving clears the flag and preserves the stock gauge");
}

// Checks both stock colors, exact shader parameters, relay, and the reliable clear.
void replicates_enemy_poison(PeerId owner) {
    Network net{A, B};
    auto& source = net.sessions[owner];
    auto& viewer = net.sessions[B];
    if (owner != Host) net.sessions[Host].update(sample(Second), 0);
    source.update(sample(First), 0);
    viewer.update(sample(First), 0);
    net.flush();
    const std::string mesh = "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body";
    EnemyView view{First, {{7, mesh, sample(First).pose, {50, 50}}}};
    source.update_enemies(view, 0);
    net.flush();
    const auto received = [&]() { return viewer.visible_enemies().enemies.front().presentation; };

    auto blue = std::make_shared<EnemyPresentation>();
    EnemyPoisonEffect effect{};
    effect.color = EnemyPoisonColor::blue;
    effect.socket = "base-Spine1";
    effect.scale = {1.0f, 0.8f, 1.2f};
    effect.clouds[0] = {{75.0f, 20.0f, 0.0f}, {-4.0f, 0.0f, 10.0f}, {0.0f, 0.0f, 20.0f}, 30.0f};
    effect.clouds[1] = {{15.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, 20.0f}, 25.0f};
    effect.ring_size = {30.0f, 31.0f, 0.0f};
    blue->poison = effect;
    blue->scale_percent = 80;
    blue->material_id = 1041;
    blue->gauge_id = 1041;
    blue->gauge_z = 165;
    view.enemies.front().presentation = blue;
    source.update_enemies(view, 20);
    const auto packet = take(source);
    require(packet.reliable && packet.peer == (owner == Host ? B : Host) && !source.next_packet(),
            "activating blue poison sends one reliable detail without a motion or roster change");
    if (owner == Host) {
        auto invalid = packet;
        invalid.bytes[invalid.bytes.size() - 26 * sizeof(float) - effect.socket.size() - 2] = 255;
        deliver(viewer, Host, invalid);
        invalid = packet;
        invalid.bytes.pop_back();
        deliver(viewer, Host, invalid);
        invalid = packet;
        invalid.reliable = false;
        deliver(viewer, Host, invalid);
        require(!received(), "bad color, truncated parameters, and unreliable poison are rejected");
    }
    deliver(net.sessions[packet.peer], owner, packet);
    net.flush();
    require(received() && received()->poison && *received()->poison == effect &&
            received()->material_id == 1041 && received()->scale_percent == 80 &&
            received()->gauge_id == 1041 && received()->gauge_z == 165,
            "the owner and relay keep variant, scale and poison together");

    auto red = std::make_shared<EnemyPresentation>(*blue);
    red->poison->color = EnemyPoisonColor::red;
    view.enemies.front().presentation = red;
    source.update_enemies(view, 40);
    net.flush();
    require(received() && received()->poison == red->poison, "changing to red replaces the same enemy's poison");
    view.enemies.front().presentation = std::make_shared<EnemyPresentation>(*red);
    source.update_enemies(view, 60);
    require(!source.next_packet(), "unchanged poison is not sent again");

    auto clear = std::make_shared<EnemyPresentation>(*red);
    clear->poison.reset();
    view.enemies.front().presentation = clear;
    source.update_enemies(view, 80);
    net.flush();
    require(received() && !received()->poison, "the native stop clears poison through the reliable presentation");
}

// A returning lobby host receives the surviving simulator's feed on the occupied map.
void visiting_host_expires_one_shots() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    host.update(sample(Second), 0);
    owner.update(sample(First), 0);
    net.flush();
    auto action = std::make_shared<ActionAnimation>();
    action->asset = "/Game/MadeInAbyss/Enemies/1040Oryx/Animations/A_1040_Idle.A_1040_Idle";
    action->instance = 31;
    action->clip_end = 1;
    EnemyView view{First, {{7, "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body",
                            sample(First, 30).pose, {70, 100}, action}}};
    owner.update_enemies(view, 1);
    net.flush();
    host.update(sample(First), 20);
    net.flush();
    owner.update_enemies(view, 40);
    net.flush();
    require(host.remote_enemy_owner() == A && host.visible_enemies().enemies.size() == 1 &&
            host.visible_enemies().enemies.front().animation, "host receives an action from the resident owner");
    host.update(sample(First), 800);
    require(!host.enemy_motion_fresh() && host.visible_enemies().enemies.size() == 1 &&
            !host.visible_enemies().enemies.front().animation, "stale guest feed expires only the host's one-shot");
    owner.update_enemies(view, 810);
    net.flush();
    require(host.enemy_motion_fresh() && host.visible_enemies().enemies.size() == 1 &&
            !host.visible_enemies().enemies.front().animation, "heartbeat must not replay a stale attack");
}

// Checks enemy action lifetime without changing roster or movement packet sizes.
void replicates_enemy_actions() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.sessions[B].update(sample(Second), 0);
    net.flush();
    const std::string mesh = "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body";
    const std::string hammerbeak = "/Game/MadeInAbyss/Enemies/1050Tuchibashi/Meshes/SK_1050_Body.SK_1050_Body";
    auto action = std::make_shared<ActionAnimation>();
    action->asset = "/Game/MadeInAbyss/Enemies/1040Oryx/Animations/A_1040_Idle.A_1040_Idle";
    action->instance = 31;
    action->clip_end = 1;
    auto other_action = std::make_shared<ActionAnimation>(*action);
    other_action->asset = "/Game/MadeInAbyss/Enemies/1160Onituchibashi/Animations/A_1160_Attack_Beak_Attack.A_1160_Attack_Beak_Attack";
    other_action->instance = 32;
    EnemyView view{First, {}};
    view.enemies.push_back({7, mesh, sample(First, 30).pose, {70, 100}, action});
    view.enemies.push_back({8, hammerbeak, sample(First, 60).pose, {60, 100}, other_action});
    host.update_enemies(view, 0);
    const auto roster = take(host);
    const auto first = take(host);
    const auto second = take(host);
    require(roster.reliable && roster.peer == A && roster.bytes.size() == 20 + 2 * 41 + mesh.size() + hammerbeak.size() &&
            first.reliable && first.peer == A && second.reliable && second.peer == A && !host.next_packet(),
            "first roster sends each enemy's action separately to its same-map viewer");
    deliver(guest, Host, first);
    deliver(guest, Host, roster);
    deliver(guest, B, first);
    auto foreign = first;
    const std::string folder = "1040Oryx";
    const auto path = std::search(foreign.bytes.begin(), foreign.bytes.end(), folder.begin(), folder.end());
    require(path != foreign.bytes.end(), "animation wire includes the checked stock folder");
    *path = '9';
    deliver(guest, Host, foreign);
    auto wrong_map = first;
    wrong_map.bytes[9] = static_cast<std::uint8_t>(Second);
    deliver(guest, Host, wrong_map);
    require(!guest.visible_enemies().enemies[0].animation,
            "pre-roster, non-host, cross-folder and wrong-map actions are ignored");
    auto wrong_species = first; // Keep an authentic Oryx action but target the Hammerbeak roster row.
    wrong_species.bytes[17] = 8; // Opcode, viewer epoch, roster revision, and map precede the enemy ID.
    deliver(guest, Host, wrong_species);
    require(!guest.visible_enemies().enemies[1].animation, "an unrelated stock enemy action cannot animate the Hammerbeak");
    deliver(guest, Host, first);
    deliver(guest, Host, second);
    require(guest.visible_enemies().enemies[0].animation && guest.visible_enemies().enemies[0].animation->instance == 31 &&
            guest.visible_enemies().enemies[1].animation && guest.visible_enemies().enemies[1].animation->instance == 32 &&
            guest.visible_enemies().enemies[1].animation->asset == other_action->asset,
            "coalescing preserves the Oryx action and the Hammerbeak's inherited 1160 action");

    auto phase = std::make_shared<ActionAnimation>(*action);
    phase->position = 0.2f;
    view.enemies[0].animation = phase;
    host.update_enemies(view, 100);
    require(!host.next_packet(), "phase-only changes do not send a packet for stationary enemies");

    auto rate = std::make_shared<ActionAnimation>(*phase);
    rate->play_rate = 1.5f;
    view.enemies[0].animation = rate;
    host.update_enemies(view, 200); // Leave the reliable rate change queued behind motion.
    view.enemies[0].health.maximum += 10; // A changed maximum still requires a complete roster.
    host.update_enemies(view, 300); // Supersede that motion and carry the pending action to the new revision.
    deliver(guest, Host, take(host));
    const auto new_rate = take(host);
    require(new_rate.reliable && !host.next_packet(), "a roster revision rebinds only its unsent action");
    deliver(guest, Host, new_rate);
    deliver(guest, Host, first);
    require(guest.visible_enemies().enemies[0].animation->play_rate == 1.5f &&
            guest.visible_enemies().enemies[1].animation->instance == 32,
            "new roster preserves unrelated actions and rejects stale revision updates");

    view.enemies[0].animation.reset();
    host.update_enemies(view, 400);
    view.enemies[0].health.maximum += 10;
    host.update_enemies(view, 500);
    deliver(guest, Host, take(host));
    const auto cleared = take(host);
    require(cleared.reliable && cleared.bytes.size() == 21 && !host.next_packet(),
            "an empty reliable action clears an enemy and survives an intervening health revision");
    deliver(guest, Host, cleared);
    require(!guest.visible_enemies().enemies[0].animation, "expired stock action is cleared");

    guest.update(sample(First), 751);
    require(!guest.enemy_motion_fresh() && guest.visible_enemies().map == First &&
            !guest.visible_enemies().enemies[1].animation, "a motion gap clears a one-shot action without retiring the enemy");
    require(guest.enemy_authority_map() == First, "a motion gap must not re-enable guest spawns");
    host.update_enemies(view, 800);
    net.flush();
    require(guest.visible_enemies().map == First && !guest.visible_enemies().enemies[1].animation,
            "a resumed pose heartbeat does not replay a stale one-shot animation");
    guest.on_peer_left(Host);
    require(!guest.enemy_authority_map(), "actual host departure releases the map's spawn authority");
}

// Exercises the stock paths and shared animation families found by the retail animal audit.
void replicates_audited_enemy_assets() {
    struct StockPaths {
        const char* mesh;
        const char* animation;
    };
    const StockPaths paths[] = {
        {"/Game/MadeInAbyss/Enemies/1250Fuchiitachi/Meshes/SK_1250_body.SK_1250_Body",
         "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Animations/A_1180_Damage_Btm.A_1180_Damage_Btm"},
        {"/Game/MadeInAbyss/Enemies/1430Kurage/Meshes/SK_1430_Body.SK_1430_Body",
         "/Game/MadeInAbyss/Enemies/1450Kurage/Animations/A_1450_Attack5.A_1450_Attack5"},
        {"/Game/MadeInAbyss/Enemies/1440Kurage/Meshes/SK_1440_Body.SK_1440_Body",
         "/Game/MadeInAbyss/Enemies/1450Kurage/Animations/A_1450_Paralyze.A_1450_Paralyze"},
        {"/Game/MadeInAbyss/Enemies/1450Kurage/Meshes/SK_1450_Body.SK_1450_Body",
         "/Game/MadeInAbyss/Enemies/1450Kurage/Animations/A_1450_IDle.A_1450_Idle"},
        {"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Meshes/SK_1110_Body.SK_1110_Body",
         "/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Animations/Evnet/1_002_10/A_1110_1_002_10_Approach_c05-c07.A_1110_1_002_10_Approach_c05-c07"},
        {"/Game/MadeInAbyss/Enemies/1150KasshoGashira/Meshes/1150_Body.1150_Body",
         "/Game/MadeInAbyss/Enemies/1150KasshoGashira/Animations/Lose/A_1150_Lose_c03-04.A_1150_Lose_c03-04"},
    };
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.sessions[B].update(sample(Second), 0);
    net.flush();

    EnemyView view{First, {}};
    std::uint32_t id = 1;
    for (const auto& stock : paths) {
        auto animation = std::make_shared<ActionAnimation>();
        animation->asset = stock.animation;
        animation->instance = id;
        animation->clip_end = 1;
        view.enemies.push_back({id, stock.mesh, sample(First, 30).pose, {70, 100}, std::move(animation)});
        ++id;
    }
    auto presentation = std::make_shared<EnemyPresentation>();
    presentation->death = "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Animations/A_1180_Die.A_1180_Die";
    presentation->death_position = 1;
    view.enemies.front().presentation = presentation;
    host.update_enemies(view, 0);

    const auto& rare_asset = view.enemies.front().animation->asset;
    std::optional<SessionPacket> rare_action;
    while (host.next_packet()) {
        auto packet = take(host);
        require(packet.peer == A && packet.reliable, "stock asset references only reach same-map viewers reliably");
        if (std::search(packet.bytes.begin(), packet.bytes.end(), rare_asset.begin(), rare_asset.end()) != packet.bytes.end()) {
            rare_action = packet;
        }
        deliver(guest, Host, packet);
    }
    const auto& received = guest.visible_enemies().enemies;
    require(received.size() == view.enemies.size() && !net.sessions[B].visible_enemies().map,
            "all audited stock bodies reach the proper guest");
    for (std::size_t index = 0; index < received.size(); ++index) {
        const auto& actual = received[index];
        const auto& expected = view.enemies[index];
        require(actual.id == expected.id && actual.mesh == expected.mesh && actual.animation &&
                *actual.animation == *expected.animation, "audited stock mesh and action round trip intact");
    }
    require(rare_action && received.front().presentation && *received.front().presentation == *presentation,
            "rare Man-toyer retains the inherited stock death reference");

    const std::string_view invalid[] = {
        "/Game/MadeInAbyss/Enemies/1040Oryx/Animations/A_1040_Idle.A_1040_Idle",
        "/Game/MadeInAbyss/Enemies/1180FuchiitachiExtra/Animations/A_1180_Damage_Btm.A_1180_Damage_Btm",
        "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Animations/A_1180_Damage_Btm.A_1180_Damage_Fwd",
        "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Animations/A_1180_Damage_Btm.A_1180_Damage_Btm/Extra",
        "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Animations/../A_1180_Damage_Btm.A_1180_Damage_Btm",
    };
    const auto begin = std::search(rare_action->bytes.cbegin(), rare_action->bytes.cend(), rare_asset.begin(), rare_asset.end());
    const auto offset = begin - rare_action->bytes.cbegin();
    require(offset > 0 && rare_action->bytes[static_cast<std::size_t>(offset - 1)] == rare_asset.size(),
            "stock action carries a bounded length-prefixed reference");
    for (const auto path : invalid) {
        auto malformed = *rare_action;
        malformed.bytes[static_cast<std::size_t>(offset - 1)] = static_cast<std::uint8_t>(path.size());
        const auto position = malformed.bytes.begin() + offset;
        malformed.bytes.erase(position, position + static_cast<std::ptrdiff_t>(rare_asset.size()));
        malformed.bytes.insert(malformed.bytes.begin() + offset, path.begin(), path.end());
        deliver(guest, Host, malformed);
        const auto& animation = guest.visible_enemies().enemies.front().animation;
        require(animation && animation->asset == rare_asset, "guest refuses an unsafe or unrelated stock action path");
    }

    std::uint64_t now = 100;
    for (const auto path : invalid) {
        auto animation = std::make_shared<ActionAnimation>(*view.enemies.front().animation);
        animation->asset = path;
        view.enemies.front().animation = std::move(animation);
        host.update_enemies(view, now);
        while (host.next_packet()) {
            const auto packet = take(host);
            require(std::search(packet.bytes.begin(), packet.bytes.end(), path.begin(), path.end()) == packet.bytes.end(),
                    "host never sends an invalid stock action reference");
            deliver(net.sessions[packet.peer], Host, packet);
        }
        require(!guest.visible_enemies().enemies.front().animation, "host filters invalid stock action paths");
        now += 100;
    }
}

// Starts a stock death clip on the same actor ID and keeps it until reliable removal.
void replicates_enemy_death() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();

    auto attack = std::make_shared<ActionAnimation>();
    attack->asset = "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Animations/A_1180_Charge_Attack.A_1180_Charge_Attack";
    attack->instance = 1;
    attack->clip_end = 1;
    EnemyView view{First, {{7, "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Meshes/SK_1180_Body.SK_1180_Body",
                            sample(First).pose, {15, 50}, attack}}};
    host.update_enemies(view, 0);
    net.flush();

    auto death = std::make_shared<ActionAnimation>(*attack);
    death->asset = "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Animations/A_1180_Die.A_1180_Die";
    death->instance = 2;
    death->clip_end = 2.1666667f;
    view.enemies[0].health.current = 0;
    view.enemies[0].animation = death;
    host.update_enemies(view, 100);
    const auto roster = take(host);
    const auto action = take(host);
    require(roster.reliable && action.reliable, "zero health and the death action travel reliably");
    deliver(guest, Host, roster);
    require(guest.visible_enemies().enemies.size() == 1 && guest.visible_enemies().enemies[0].id == 7 &&
            guest.visible_enemies().enemies[0].health.current == 0 && !guest.visible_enemies().enemies[0].animation,
            "the corpse keeps its identity and drops the preceding attack before the death clip arrives");
    deliver(guest, Host, action);
    guest.update(sample(First), 900);
    require(!guest.enemy_motion_fresh() && guest.visible_enemies().enemies[0].animation &&
            guest.visible_enemies().enemies[0].animation->asset == death->asset,
            "a pose update gap keeps the reliably received stock death clip");
    host.update_enemies({First, {}}, 2800);
    net.flush();
    require(guest.visible_enemies().enemies.empty(), "reliable roster removal retires the corpse");
}

// Inherited Hammerbeak falls stay mobile while an unrelated corpse remains stationary.
void replicates_airborne_enemy_death() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();
    const std::string bird = "/Game/MadeInAbyss/Enemies/1050Tuchibashi/Meshes/SK_1050_Body.SK_1050_Body";
    const std::string family = "/Game/MadeInAbyss/Enemies/1160Onituchibashi/Animations/";
    auto die = std::make_shared<ActionAnimation>();
    die->asset = family + "A_1160_Die_Start.A_1160_Die_Start";
    die->instance = 1;
    die->clip_end = 1;
    EnemyView view{First, {{1, bird, sample(First).pose, {0, 10}, die},
        {2, "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Meshes/SK_1180_Body.SK_1180_Body", sample(First).pose, {0, 10}}}};
    host.update_enemies(view, 0);
    net.flush();

    view.enemies[0].pose.z = -70;
    view.enemies[1].pose.z = -300;
    host.update_enemies(view, 50);
    require(host.next_packet() && !host.next_packet()->reliable, "airborne zero-HP movement uses existing unreliable motion");
    net.flush();
    require(guest.visible_enemies().enemies[0].pose.z == -70 && guest.visible_enemies().enemies[1].pose.z == -47,
            "falling Hammerbeak moves while an unrelated corpse stays settled");

    auto falling = std::make_shared<ActionAnimation>(*die);
    falling->asset = family + "A_1160_Die_Loop.A_1160_Die_Loop";
    falling->instance = 2;
    falling->looping = true;
    view.enemies[0].animation = falling;
    host.update_enemies(view, 100);
    net.flush();
    view.enemies[0].pose.z = -110;
    host.update_enemies(view, 150);
    net.flush();
    require(guest.visible_enemies().enemies[0].pose.z == -110, "the exact stock death loop remains airborne");
    view.enemies[0].pose.z = -125;
    host.update_enemies(view, 175);
    const auto late_fall = take(host);

    auto ending = std::make_shared<ActionAnimation>(*die);
    ending->asset = family + "A_1160_Die_End.A_1160_Die_End";
    ending->instance = 3;
    view.enemies[0].animation = ending;
    view.enemies[0].pose.z = -140;
    host.update_enemies(view, 200);
    net.flush();
    deliver(guest, Host, late_fall);
    require(guest.visible_enemies().enemies[0].pose.z == -110 &&
            guest.visible_enemies().enemies[0].animation->asset == ending->asset,
            "stock touchdown and delayed airborne packets do not move the settled corpse");
}

// A Stinger's landing animation can start before physical contact with the ground.
void stinger_landing_orders_motion_and_actions() {
    for (bool reliable_first : {false, true}) {
        Network net{A};
        auto& host = net.sessions[Host];
        auto& guest = net.sessions[A];
        host.update(sample(First), 0);
        guest.update(sample(First), 0);
        net.flush();
        auto loop = std::make_shared<ActionAnimation>();
        loop->asset = "/Game/MadeInAbyss/Enemies/1210Hachidori/Animations/A_1210_Die_Loop.A_1210_Die_Loop";
        loop->instance = 1;
        loop->clip_end = 1;
        loop->looping = true;
        EnemyView view{First, {{1, "/Game/MadeInAbyss/Enemies/1210Hachidori/Meshes/SK_1210_Body.SK_1210_Body",
                                {10, 0, 500, 0}, {0, 90}, loop}}};
        auto& bird = view.enemies.front();
        host.update_enemies(view, 0);
        net.flush();
        bird.pose.z = 400;
        host.update_enemies(view, 50);
        const auto older = take(host);
        auto end = std::make_shared<ActionAnimation>(*loop);
        end->asset = "/Game/MadeInAbyss/Enemies/1210Hachidori/Animations/A_1210_Die_End.A_1210_Die_End";
        end->instance = 2;
        end->looping = false;
        bird.animation = end;
        bird.pose.z = 300;
        bird.settling = true;
        host.update_enemies(view, 100);
        auto phase = take(host);
        auto motion = take(host);
        if (!phase.reliable) std::swap(phase, motion);
        require(phase.reliable && !motion.reliable, "landing enters on a reliable action with ordinary motion");
        const auto height = [&] { return guest.visible_enemies().enemies.at(0).pose.z; };
        if (reliable_first) {
            deliver(guest, Host, phase); // Same-frame motion is lost.
            deliver(guest, Host, older);
            require(height() == 300, "late descent cannot rewind a settling Stinger");
        }
        bird.pose.z = 200;
        host.update_enemies(view, 150);
        const auto later = take(host);
        deliver(guest, Host, later);
        if (!reliable_first) deliver(guest, Host, phase);
        require(height() == 200, "a delayed action cannot overwrite newer motion");
        bird.pose.z = 75;
        bird.settling = false;
        bird.landed = true;
        host.update_enemies(view, 200);
        require(host.next_packet() && host.next_packet()->reliable, "the last transform survives unreliable loss");
        net.flush();
        deliver(guest, Host, motion);
        deliver(guest, Host, phase);
        require(height() == 75 && guest.visible_enemies().enemies.at(0).landed, "touchdown is final");
    }
}

// A guest who missed the death still gets the correct skin on a shared body.
void late_carcass_keeps_stock_variant() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();
    LootVisual corpse{2, LootKind::corpse, 9,
        "/Game/MadeInAbyss/Enemies/1190Frog/Meshes/SK_1190_Body.SK_1190_Body", sample(First).pose};
    corpse.corpse_skin = 1192;
    host.update_loot({First, {corpse}});
    net.flush();
    const auto skin = [&] { return guest.visible_loot().items.at(0).corpse_skin; };
    require(skin() == 1192, "Yellow Frog skin survives late arrival");
    corpse.pose.z += 40;
    host.update_loot({First, {corpse}});
    net.flush();
    require(skin() == 1192, "motion-only update keeps the original variant");
    corpse.corpse_skin = 1191;
    host.update_loot({First, {corpse}});
    net.flush();
    require(skin() == 1191, "same body can carry a new validated skin");
    corpse.corpse_skin = 1212;
    host.update_loot({First, {corpse}});
    net.flush();
    require(guest.visible_loot().items.empty(), "a Stinger skin cannot be attached to a Croaker");
}

// Captures the game-side receipt identity from the host's current visible guest.
HostEnemyDamage stock_damage(const Session& host, PeerId peer, MapId map, std::uint32_t enemy, float amount) {
    const auto target = visible(host, peer);
    return {peer, map, enemy, amount, target ? target->appearance : 0};
}

// An off-map guest takes over combat while the original simulator is in its death sequence.
void continues_guest_combat_after_owner_death() {
    constexpr PeerId D = 5;
    Network net{A, B, C, D};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& successor = net.sessions[B];
    auto& fighter = net.sessions[C];
    auto& observer = net.sessions[D];
    auto home = sample(First);
    home.campaign = Campaign::deep;
    home.health = PlayerHealth{80, 100};
    auto away = home;
    away.map = Second;
    host.update(home, 0);
    observer.update(home, 0);
    owner.update(away, 0);
    net.flush();
    successor.update(away, 10);
    fighter.update(away, 10);
    net.flush();
    EnemyView local{First, {{7, std::string(StockVineStopperMesh), sample(First, 100).pose, {90, 100}}}};
    auto remote = local; // Reuse an ID across maps to catch misrouted contacts.
    remote.map = Second;
    remote.enemies.front().health.current = 80;
    host.update_enemies(local, 20);
    owner.update_enemies(remote, 20);
    net.flush();
    require(owner.send_enemy_damage(stock_damage(owner, C, Second, 7, 17)), "the current guest owner can report damage");
    const auto stale = take(owner);
    require(stale.peer == Host && stale.reliable, "guest damage travels through the authenticated lobby host");
    owner.update(std::nullopt, 30, false, true);
    net.flush();
    require(successor.local_enemy_owner() && fighter.remote_enemy_owner() == B &&
            successor.enemy_restore_seed().enemies.size() == 1, "the remaining guests share one simulator");
    successor.update_enemies(remote, 50);
    auto swing = melee_player(1);
    swing.map = Second;
    swing.campaign = away.campaign;
    swing.health = away.health;
    fighter.update(swing, 50);
    net.flush();
    require(fighter.submit_enemy_hit({7, 1}), "the survivor can hit an enemy before the old owner returns");
    net.flush();
    const auto hits = successor.take_enemy_hits();
    require(hits.size() == 1 && hits.front().peer == C && hits.front().map == Second &&
            hits.front().hit.enemy == 7 && hits.front().damage == 25 && host.take_enemy_hits().empty(),
            "only the new simulator receives the authenticated guest strike");
    require(successor.confirm_enemy_hit({hits.front(), 2, 1, 2}) &&
            successor.send_enemy_damage(stock_damage(successor, C, Second, 7, 12)),
            "the successor can confirm the swing and deal native damage back");
    remote.enemies.front().health.current -= hits.front().damage;
    successor.update_enemies(remote, 70);
    StockProjectileSpawn launch{1, StockProjectileKind::vine_seed, sample(Second, 90, {600, 0, 0}).pose, 3000};
    require(successor.publish_projectile_spawn(Second, launch) &&
            successor.publish_projectile_stop(Second, {1, StockProjectileEnd::impact, {40, 12, -47}}),
            "the successor can launch and retire a stock projectile");
    net.flush();
    const auto damage = fighter.take_enemy_damage();
    const auto events = fighter.take_projectile_events();
    const auto& seen = fighter.visible_enemies().enemies;
    const auto receipts = fighter.take_confirmed_enemy_hits();
    require(receipts.size() == 1 && receipts[0].spark == 2 && damage.size() == 1 && damage.front().amount == 12 &&
            seen.size() == 1 && seen.front().health.current == 55, "guest combat and enemy HP continue during retry");
    require(events.size() == 2 && events.front().map == Second && events.back().map == Second &&
            std::holds_alternative<StockProjectileSpawn>(events.front().event) &&
            std::holds_alternative<StockProjectileStop>(events.back().event), "the nearby guest sees the projectile lifecycle");
    owner.update(away, 100);
    net.flush();
    deliver(host, A, stale);
    net.flush();
    require(owner.remote_enemy_owner() == B && fighter.take_enemy_damage().empty(),
            "rejoining as a viewer cannot authorize a delayed hit under the retired lease");
    const auto& unaffected = observer.visible_enemies().enemies;
    require(host.local_enemy_owner() && unaffected.size() == 1 && unaffected.front().health.current == 90 &&
            observer.take_enemy_damage().empty() && observer.take_projectile_events().empty(),
            "the host's unrelated map keeps its own enemy and receives no remote combat");
}

void resolves_enemy_resistance() {
    // Mons_1270 and its M37 override Mons_1274 share attack 2.
    std::array<float,7> resistance{};
    const auto wolf = [&](int leg, int poison) {
        unsigned draws{};
        const auto kind = stock_attack_kind(2, 30.f, 2, 100.f, resistance, [&] { return draws++ ? poison : leg; });
        require(draws == 2, "leg and poison each consume one independent stock roll");
        return kind;
    };
    require(wolf(29,99) == 8 && wolf(30,99) == 6, "unprotected Kudara hit rolls red poison plus 30 percent leg injury");
    resistance[2] = 12; // DT_AccessoryEffect AccEff_4615
    resistance[6] = 9;  // AccEff_4631
    require(wolf(20,88) == 2 && wolf(21,87) == 6 && wolf(21,88) == 0, "each equipped resistance protects its own effect");
    resistance[6] = 35; // AccEff_4624.Effect2
    require(wolf(0,88) == 0, "the second accessory effect can fully protect the leg");
    resistance[2] = resistance[6] = 100;
    require(wolf(0,1) == 0 && wolf(0,0) == 6, "only abnormal states retain a one percent floor");
    resistance[3] = 100;
    require(stock_attack_kind(0, 0, 3, 100, resistance, [] { return 99; }) == 9 &&
            stock_attack_kind(0, 0, 4, 100, resistance, [] { return 99; }) == 0,
            "numbness resistance does not block Tama poison");
}

// Delivers every native damage event once, within its authenticated map visit.
void routes_guest_attack_slot(PeerId authority) {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[authority];
    auto& guest = net.sessions[B];
    auto local = sample(First);
    local.campaign = Campaign::deep;
    local.health = PlayerHealth{80,100};
    host.update(local, 0);
    if (authority != Host) {
        local.map = Second;
        owner.update(local, 0);
    }
    net.flush();
    guest.update(local, 10);
    net.flush();
    EnemyView view{local.map, {{7, "/Game/MadeInAbyss/Enemies/1270Wolf/Meshes/SK_1270_Body.SK_1270_Body",
        local.pose, {100,100}}}};
    owner.update_enemies(view, 20);
    net.flush();
    auto hit = stock_damage(owner, B, local.map, 7, 18);
    hit.stock_enemy_id = 1270;
    hit.impact = {0, {}, 2, 1274};
    auto invalid = hit;
    invalid.impact.kind = 6;
    require(!owner.send_enemy_damage(invalid), "resolved poison cannot also request a second resistance roll");
    invalid = hit;
    invalid.impact.attack = 9;
    require(!owner.send_enemy_damage(invalid), "an out-of-range attack is rejected");
    invalid = hit;
    invalid.impact.monster = 1190;
    require(!owner.send_enemy_damage(invalid), "a wolf cannot supply a croaker's attack row");
    require(owner.send_enemy_damage(hit), "the owner can identify Kudara attack 2 and its stock status override");
    const auto packet = take(owner);
    require(packet.bytes.size() >= 7, "the stock selector receipt contains a complete attack descriptor");
    auto forged = packet;
    forged.bytes[forged.bytes.size()-7] = 6;
    deliver(authority == Host ? guest : host, authority, forged);
    forged = packet;
    forged.bytes.pop_back();
    deliver(authority == Host ? guest : host, authority, forged);
    net.flush();
    require(guest.take_enemy_damage().empty(), "a mixed class and attack packet never consumes the valid serial");
    deliver(authority == Host ? guest : host, authority, packet);
    deliver(authority == Host ? guest : host, authority, packet);
    net.flush();
    const auto damage = guest.take_enemy_damage();
    require(damage.size() == 1 && damage[0].amount == 18 && damage[0].stock_enemy_id == 1270 &&
            damage[0].impact.attack == 2 && damage[0].impact.monster == 1274 && !damage[0].impact.kind,
            "one authenticated damage receipt can drive at most one local stock status selection");
}

void replicates_enemy_damage() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto local = sample(First);
    local.campaign = Campaign::deep;
    host.update(local, 0);
    guest.update(local, 0);
    auto elsewhere = local;
    elsewhere.map = Second;
    net.sessions[B].update(elsewhere, 0);
    auto other_campaign = local;
    other_campaign.campaign = Campaign::hello;
    net.sessions[C].update(other_campaign, 0);
    net.flush();

    EnemyView enemies{First, {}};
    enemies.enemies.push_back({7, "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Meshes/SK_1180_Body.SK_1180_Body",
                              sample(First).pose, {50, 50}});
    const auto original = stock_damage(host, A, First, 7, 12);
    require(!host.send_enemy_damage(original), "damage waits for a known host enemy roster");
    host.update_enemies(enemies, 0);
    require(!host.send_enemy_damage({B, First, 7, 12, original.appearance}) &&
            !host.send_enemy_damage(stock_damage(host, C, First, 7, 12)) && !guest.send_enemy_damage(original) &&
            !host.send_enemy_damage(stock_damage(host, A, First, 8, 12)) && !host.send_enemy_damage({A, First, 7, 12, 0}),
            "enemy damage can go only from the host to an eligible same-map and campaign guest with a known source");
    require(!host.send_enemy_damage(stock_damage(host, A, First, 7, 0)) &&
            !host.send_enemy_damage(stock_damage(host, A, First, 7, 1001)) &&
            !host.send_enemy_damage(stock_damage(host, A, First, 7, std::numeric_limits<float>::quiet_NaN())),
            "host refuses invalid damage amounts");
    auto attributed = stock_damage(host, A, First, 7, 12.5f);
    attributed.stock_enemy_id = 2000;
    require(!host.send_enemy_damage(attributed), "host refuses species IDs outside the retail enemy range");
    attributed.stock_enemy_id = 1180;
    require(host.send_enemy_damage(attributed) && host.send_enemy_damage(stock_damage(host, A, First, 7, 6)),
            "attributed and generic stock hits remain separate events");

    // A changed host roster may replace an earlier unsent one, but it still precedes damage.
    enemies.enemies[0].health.current = 0;
    host.update_enemies(enemies, 100);
    deliver(guest, Host, take(host));
    require(guest.enemy_authority_map() == First, "replacement roster still grants authority first");
    const auto first = take(host);
    const auto second = take(host);
    require(first.peer == A && second.peer == A && first.reliable && second.reliable &&
            first.bytes.size() == 27 && second.bytes.size() == 25 && !host.next_packet(),
            "damage wire stays reliable and adds only the optional stock species ID");

    auto invalid = first;
    invalid.bytes.push_back(0);
    deliver(guest, Host, invalid);
    invalid = first;
    invalid.reliable = false;
    deliver(guest, Host, invalid);
    invalid = first;
    invalid.bytes[5] = static_cast<std::uint8_t>(Second);
    deliver(guest, Host, invalid);
    invalid = first;
    const std::uint8_t ieee_nan[]{0x00, 0x00, 0xc0, 0x7f};
    std::copy_n(ieee_nan, 4, invalid.bytes.end() - 6);
    deliver(guest, Host, invalid);
    invalid = first;
    invalid.bytes.pop_back();
    deliver(guest, Host, invalid);
    invalid = first;
    invalid.bytes[invalid.bytes.size() - 2] = 0xD0;
    invalid.bytes.back() = 0x07; // 2000 is outside the stock range.
    deliver(guest, Host, invalid);
    deliver(guest, B, first);
    deliver(host, A, first);
    require(guest.take_enemy_damage().empty() && host.take_enemy_damage().empty(),
            "malformed, untrusted, nonreliable and wrong-map damage is ignored");

    guest.update(local, 751); // Motion has expired, but the reliable host lease remains.
    require(!guest.enemy_motion_fresh() && guest.visible_enemies().map == First && guest.enemy_authority_map() == First,
            "motion freshness is separate from enemy lifetime and host authority");
    deliver(guest, Host, first);
    deliver(guest, Host, second);
    deliver(guest, Host, first);
    deliver(guest, Host, second);
    const auto received = guest.take_enemy_damage();
    require(received.size() == 2 && received[0].serial == 1 && received[0].enemy == 7 && received[0].amount == 12.5f &&
            received[0].stock_enemy_id == 1180 && received[1].serial == 2 && received[1].enemy == 7 &&
            received[1].amount == 6 && !received[1].stock_enemy_id,
            "valid native events apply once, in serial order, even if the source visual is stale or dead");

    require(host.send_enemy_damage(stock_damage(host, A, First, 7, 8)) &&
            host.send_enemy_damage(stock_damage(host, A, First, 7, 9)),
            "another native receipt can follow previous damage");
    deliver(guest, Host, take(host));
    const auto old_map = take(host);
    guest.update(elsewhere, 800);
    net.flush();
    require(guest.take_enemy_damage().empty(), "guest travel clears undrained damage");
    guest.update(local, 900);
    net.flush();
    host.update_enemies(enemies, 900);
    net.flush();
    deliver(guest, Host, old_map);
    require(guest.take_enemy_damage().empty(), "a delayed hit from a previous visit cannot cross the viewer epoch");

    const auto current = stock_damage(host, A, First, 7, 7);
    require(original.appearance != current.appearance && !host.send_enemy_damage(original),
            "a game-thread receipt from the previous visit cannot be stamped with the new viewer epoch");
    require(host.send_enemy_damage(current), "host can send on the new map visit");
    deliver(guest, Host, take(host));
    require(host.send_enemy_damage(current), "pending outgoing damage is tracked separately");
    host.update(elsewhere, 1'000);
    while (host.next_packet()) {
        const auto packet = take(host);
        require(packet.bytes.front() != first.bytes.front(), "host travel cancels queued damage");
        deliver(net.sessions[packet.peer], Host, packet);
    }
    require(guest.take_enemy_damage().empty(), "host leaving the map clears damage that has not been applied");
}

// Limits reliable damage bursts without tripping the whole session's backpressure guard.
void bounds_enemy_damage_backlog() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(sample(First), 0);
    guest.update(sample(First), 0);
    net.flush();
    EnemyView enemies{First, {}};
    enemies.enemies.push_back({7, "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Meshes/SK_1180_Body.SK_1180_Body",
                              sample(First).pose, {50, 50}});
    host.update_enemies(enemies, 0);
    net.flush();
    const auto hit = stock_damage(host, A, First, 7, 3);
    for (int index = 0; index < 16; ++index) {
        require(host.send_enemy_damage(hit), "bounded damage event queued");
    }
    require(!host.send_enemy_damage(hit) && !host.overflowed(), "outgoing damage backlog stops at sixteen per guest");
    net.flush();
    require(host.send_enemy_damage(hit), "a later burst can enter the drained transport queue");
    const auto excess = take(host);
    deliver(guest, Host, excess);
    require(guest.take_enemy_damage().size() == 16, "incoming damage backlog stops at sixteen");
    deliver(guest, Host, excess);
    require(guest.take_enemy_damage().empty(), "a discarded excess event is still deduplicated later");
    require(host.send_enemy_damage(hit), "fresh damage resumes after the guest consumes older events");
    net.flush();
    guest.on_peer_left(Host);
    require(guest.take_enemy_damage().empty(), "disconnect clears the pending guest inbox");
}

// Drives a full roster and concurrent native combat receipts through all fifteen guest sessions.
void full_party_combat() {
    Network net{2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    auto& host = net.sessions[Host];
    host.update(sample(First), 0);
    for (PeerId peer = A; peer <= MaxPlayers; ++peer) {
        net.sessions[peer].update(melee_player(1, peer % 2 == 0), 0);
    }
    net.flush();

    auto attack = std::make_shared<ActionAnimation>();
    attack->asset = "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Animations/A_1180_Charge_Attack.A_1180_Charge_Attack";
    attack->instance = 1;
    attack->clip_end = 1;
    EnemyView enemies{First, {}};
    for (std::uint32_t enemy = 1; enemy <= MaxSharedEnemies; ++enemy) {
        enemies.enemies.push_back({enemy, "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Meshes/SK_1180_Body.SK_1180_Body",
                                   sample(First, 100).pose, {50, 50}, attack});
    }
    host.update_enemies(enemies, 0);
    require(!host.overflowed(), "a full authoritative enemy roster and all clips fit one full-party burst");
    net.flush();

    for (PeerId peer = A; peer <= MaxPlayers; ++peer) {
        auto& guest = net.sessions[peer];
        const auto enemy = static_cast<std::uint32_t>(peer);
        const auto& visible_enemies = guest.visible_enemies().enemies;
        require(visible_enemies.size() == MaxSharedEnemies && visible_enemies.back().animation,
                "every guest receives every row and its current animation");
        require(guest.submit_enemy_hit({enemy, 1}), "each guest can submit its own simultaneous strike");
        deliver(host, peer, take_fresh_hit(host, guest, peer));
    }
    const auto hits = host.take_enemy_hits();
    require(hits.size() == MaxGuests, "matching action IDs from fifteen guests are independently accepted");
    for (const auto& hit : hits) {
        require(hit.hit.enemy == hit.peer && hit.appearance != 0 && host.confirm_enemy_hit({hit, 0, 0}),
                "each confirmed contact remains associated with its authenticated striker");
    }

    const auto busy_guest = stock_damage(host, A, First, 2, 15);
    for (int index = 0; index < 16; ++index) {
        require(host.send_enemy_damage(busy_guest), "one guest can fill only its own native damage queue");
    }
    require(!host.send_enemy_damage(busy_guest), "one saturated guest remains bounded");
    for (PeerId peer = B; peer <= MaxPlayers; ++peer) {
        require(host.send_enemy_damage(stock_damage(host, peer, First, static_cast<std::uint32_t>(peer), static_cast<float>(peer))),
                "another guest's saturated damage queue does not block an independent receipt");
    }
    require(!host.overflowed(), "simultaneous confirmed contact and native damage stay within the host limit");
    net.flush();

    require(host.take_enemy_damage().empty(), "host does not receive its own outgoing native damage");
    for (PeerId peer = A; peer <= MaxPlayers; ++peer) {
        auto& guest = net.sessions[peer];
        const auto damage = guest.take_enemy_damage();
        const auto confirmed = guest.take_confirmed_enemy_hits();
        const std::size_t count = peer == A ? 16 : 1;
        require(damage.size() == count && damage.front().enemy == peer && damage.front().serial == 1 &&
                damage.back().serial == count && damage.front().amount == (peer == A ? 15.0f : static_cast<float>(peer)),
                "native damage serials and amounts stay private to each victim");
        require(confirmed.size() == 1 && confirmed.front().hit.enemy == peer && confirmed.front().hit.attack == 1 && confirmed.front().spark == 1,
                "each guest receives exactly its own contact confirmation");
    }
}

// Carries one stock survey completion only with its verified claimant inventory grant.
void shares_gather_survey_receipt() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& observer = net.sessions[B];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    host.update(here, 0);
    guest.update(here, 0);
    observer.update(here, 0);
    net.flush();
    const LootView view{First, {{9, LootKind::gather, 0,
        "/Game/MadeInAbyss/Maps/Gimmicks/051/S_Gm051_katakukisou01.S_Gm051_katakukisou01",
        sample(First).pose, {}, 0, TestPickupReach}}};
    net.seed_loot_owner();
    host.update_loot(view);
    net.flush();
    require(guest.submit_loot_claim(9), "guest can claim an authored stock resource");
    net.flush();
    require(host.take_loot_claims().size() == 1 && !host.send_loot_grant({A, First, 9, {}, true}) &&
            host.send_loot_grant({A, First, 9, {{3201, 1, -1}}, true}),
            "one stock survey completion requires a committed inventory item");
    const auto receipt = take(host);
    require(receipt.peer == A && receipt.reliable && receipt.bytes.size() == 31, "survey uses only one extra receipt byte");
    auto invalid = receipt;
    invalid.bytes.back() = 2; // Only the known completion flag is valid.
    deliver(guest, Host, invalid);
    require(guest.take_loot_grants().empty(), "a malformed survey flag cannot consume the pending claim");
    deliver(guest, Host, receipt);
    deliver(guest, Host, receipt);
    net.flush();
    const auto grants = guest.take_loot_grants();
    require(grants.size() == 1 && grants.front().survey && grants.front().campaign == here.campaign &&
            grants.front().items.front().item == 3201 &&
            observer.take_loot_grants().empty(), "only the claimant receives the survey once");
}

// Routes the exact native Silkfang bind and release only to its victim's current visit.
void routes_silkfang_trap() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& victim = net.sessions[A];
    auto& observer = net.sessions[B];
    host.update(sample(First), 0);
    victim.update(sample(First), 0);
    observer.update(sample(First), 0);
    net.flush();
    const EnemyView world{First};
    host.update_enemies(world, 0);
    net.flush();
    const auto visits = host.visible_remotes();
    const auto appearance = std::find_if(visits.begin(), visits.end(), [](const auto& row) {
        return row.peer == A;
    })->appearance;
    const HostSilkfangTrap bind{A, appearance, {First, 1, 2500}};
    require(!victim.send_silkfang_trap(bind) && host.send_silkfang_trap(bind), "only the host can send a stock web bind");
    const auto start = take(host);
    require(start.reliable && start.peer == A && start.bytes.size() == 19 && !host.next_packet(),
            "Silkfang bind is a compact one-shot for its victim");
    deliver(victim, B, start);
    require(victim.take_silkfang_traps().empty() && observer.take_silkfang_traps().empty(),
            "other peers cannot spoof or receive the victim's bind");
    deliver(victim, Host, start);
    deliver(victim, Host, start);
    const auto began = victim.take_silkfang_traps();
    require(began.size() == 1 && began[0].map == First && began[0].id == 1 && began[0].duration_ms == 2500,
            "a confirmed bind retains the exact native duration and rejects replay");
    require(host.send_silkfang_trap({A, appearance, {First, 2, 0}}), "a mismatched release can be delivered for validation");
    deliver(victim, Host, take(host));
    require(victim.take_silkfang_traps().empty(), "a release cannot clear a different bind");
    require(host.send_silkfang_trap({A, appearance, {First, 1, 0}}), "host can release the exact bind");
    deliver(victim, Host, take(host));
    const auto ended = victim.take_silkfang_traps();
    require(ended.size() == 1 && ended[0].id == 1 && !ended[0].duration_ms, "only the matching bind is released");
    require(host.send_silkfang_trap({A, appearance, {First, 3, 2500}}), "host can send a later bind");
    const auto old = take(host);
    deliver(victim, Host, old);
    victim.update(sample(Second), 17);
    require(victim.take_silkfang_traps().empty(), "travel clears the previous bind inbox");
    net.flush();
    victim.update(sample(First), 34);
    net.flush();
    host.update_enemies(world, 34);
    net.flush();
    require(!host.send_silkfang_trap(bind), "the host cannot send a bind from the victim's previous appearance");
    deliver(victim, Host, old);
    require(victim.take_silkfang_traps().empty(), "a delayed stock bind cannot cross the viewer epoch");
}

// Routes verified cosmetic impacts without echoing the strike or applying damage on observers.
void shares_hit_effects_with_observers() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& striker = net.sessions[A];
    auto& observer = net.sessions[B];
    auto& away = net.sessions[C];
    host.update(sample(First), 0);
    striker.update(sample(First), 0);
    observer.update(sample(First), 0);
    away.update(sample(Second), 0);
    net.flush();
    const EnemyView enemies{First, {{7,
        "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Meshes/SK_1180_Body.SK_1180_Body", sample(First).pose, {50, 50}}}};
    host.update_enemies(enemies, 0);
    net.flush();

    const SharedHitEffect impact{First, 7, {-30, 40, 150}, {-20, 10, 0}, 2, 1, 3};
    require(!striker.send_shared_hit_effect(impact) && host.send_shared_hit_effect(impact, A),
            "only the host can share a cosmetic effect");
    const auto packet = take(host);
    require(packet.reliable && packet.peer == B && packet.bytes.size() == 48 && !host.next_packet(),
            "one small one-shot goes only to the same-map observer");
    deliver(away, Host, packet);
    deliver(observer, A, packet);
    deliver(host, B, packet);
    auto unreliable = packet;
    unreliable.reliable = false;
    deliver(observer, Host, unreliable);
    require(away.take_shared_hit_effects().empty() && observer.take_shared_hit_effects().empty() &&
            striker.take_shared_hit_effects().empty() && host.take_shared_hit_effects().empty(),
            "off-map, untrusted, wrong-direction and unreliable impacts are ignored");

    auto invalid = packet;
    invalid.bytes[23] = 4; // Unrecognized spark index.
    deliver(observer, Host, invalid);
    require(observer.take_shared_hit_effects().empty(), "invalid variants do not advance the receiver serial");
    deliver(observer, Host, packet);
    deliver(observer, Host, packet);
    const auto received = observer.take_shared_hit_effects();
    require(received.size() == 1 && received[0].map == impact.map && received[0].enemy == impact.enemy &&
            received[0].point == impact.point && received[0].rotation == impact.rotation &&
            received[0].cue == impact.cue && received[0].blood == impact.blood && received[0].spark == impact.spark &&
            observer.take_enemy_damage().empty(), "reliable hit feedback is deduplicated and never modifies damage");

    auto critical = impact;
    critical.spark = 2;
    require(host.send_shared_hit_effect(critical, A), "one critical flash goes to observers without replaying the striker's receipt");
    net.flush();
    const auto flashes = observer.take_shared_hit_effects();
    require(flashes.size() == 1 && flashes.front().spark == 2 && striker.take_shared_hit_effects().empty() &&
            observer.take_enemy_damage().empty(), "a critical flash cannot cause damage");
    require(host.send_shared_hit_effect(impact, A), "a second stock impact may follow the same enemy");
    const auto previous_visit = take(host);
    deliver(observer, Host, previous_visit);
    observer.update(sample(Second), 17);
    require(observer.take_shared_hit_effects().empty(), "travel clears queued effects for the prior visit");
    net.flush();
    observer.update(sample(First), 34);
    net.flush();
    host.update(sample(First), 34);
    host.update_enemies(enemies, 34);
    net.flush();
    deliver(observer, Host, previous_visit);
    require(observer.take_shared_hit_effects().empty(), "a delayed effect cannot cross a map revisit");

    auto nonfinite = impact;
    nonfinite.point[0] = std::numeric_limits<float>::infinity();
    require(!host.send_shared_hit_effect(nonfinite), "an invalid point cannot be sent by the host");
    for (int index = 0; index < 8; ++index) {
        require(host.send_shared_hit_effect(impact, A), "bounded one-shot fits the network slot");
    }
    require(!host.send_shared_hit_effect(impact, A) && !host.overflowed(), "cosmetic effects cannot flood the reliable queue");
}

// Exercises the expanded host-only loot payload without increasing the guest's pickup backlog.
void large_loot_window() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& second = net.sessions[B];
    const auto here = sample(First);
    host.update(here, 0);
    first.update(here, 0);
    second.update(sample(Second), 0);
    net.flush();

    const std::string mesh = "/Game/MadeInAbyss/Items/3915InsectBody/S_3915InsectBody.S_3915InsectBody";
    LootView view{First, {}};
    for (std::uint32_t id = 1; id <= MaxSharedLoot + 1; ++id) {
        view.items.push_back({id, LootKind::ground, 0, mesh, here.pose, {}, 0, TestPickupReach});
    }
    const LootBodyTransform fish_pose{{12.0f, 20.0f, 3.0f}, {0.0f, 90.0f, 5.0f}};
    view.items.front() = {1, LootKind::fish, 0,
        "/Game/MadeInAbyss/Fishes/2010Gankimasu/Meshes/SK_2010Gankimasu.SK_2010Gankimasu",
        here.pose, fish_pose, 0, TestPickupReach};
    net.seed_loot_owner();
    host.update_loot(view);
    const auto baseline = take(host);
    require(baseline.reliable && baseline.peer == A && baseline.bytes.size() > MaxSessionPayload &&
            baseline.bytes.size() <= MaxHostLootPayload && !host.next_packet(),
            "the expanded window is one bounded reliable host message");
    auto unreliable = baseline;
    unreliable.reliable = false;
    deliver(first, Host, unreliable);
    deliver(first, B, baseline);
    deliver(host, A, baseline);
    require(first.visible_loot().items.empty() && host.take_loot_claims().empty(),
            "oversized loot is not accepted from a guest or over an unreliable channel");
    deliver(first, Host, baseline);
    require(first.visible_loot().items.size() == MaxSharedLoot && first.visible_loot().items.front() == view.items.front() &&
            first.visible_loot().items.back().id == MaxSharedLoot,
            "the guest receives all nearby sources through the cap");
    host.update_loot(view);
    require(!host.next_packet(), "repeating the large static native window sends no delta");

    view.items.pop_back();
    for (auto& item : view.items) item.id += static_cast<std::uint32_t>(MaxSharedLoot);
    host.update_loot(view);
    const auto replacement = take(host);
    require(replacement.reliable && replacement.bytes.size() > MaxSessionPayload &&
            replacement.bytes.size() <= MaxHostLootPayload && !host.next_packet(),
            "a full replacement can describe more than 16 removals and additions in one delta");
    deliver(first, Host, replacement);
    require(first.visible_loot().items == view.items, "the replacement preserves all new stock placements");
    second.update(here, 100);
    net.flush();
    require(second.visible_loot().items == view.items, "entering the map receives the expanded baseline");

    for (std::size_t index = 0; index < MaxPendingLootPerPeer; ++index) {
        require(first.submit_loot_claim(view.items[index].id), "an ordinary nearby claim is accepted");
    }
    require(!first.submit_loot_claim(view.items[MaxPendingLootPerPeer].id),
            "the larger display window does not expand pending claims");
    net.flush();
    require(host.take_loot_claims().size() == MaxPendingLootPerPeer, "the host receives only the bounded requests");
}

// Two guests in busy areas each get the items they can reach, even when the combined world exceeds one view.
void each_guest_gets_nearby_loot() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& second = net.sessions[B];
    const auto here = sample(First);
    const auto there = sample(First, 8000);
    host.update(here, 0);
    first.update(here, 0);
    second.update(there, 0);
    net.flush();

    const std::string mesh = "/Game/MadeInAbyss/Items/3915InsectBody/S_3915InsectBody.S_3915InsectBody";
    LootView world{First, {}};
    constexpr auto second_pickup = static_cast<std::uint32_t>(MaxSharedLoot + 2);
    for (std::uint32_t id = 1; id < second_pickup + MaxSharedLoot + 1; ++id) {
        const auto& pose = id < second_pickup ? here.pose : there.pose;
        world.items.push_back({id, LootKind::ground, 0, mesh, pose, {}, 0, TestPickupReach});
    }
    net.seed_loot_owner();
    host.update_loot(world);
    net.flush();
    require(first.visible_loot().items.size() == MaxSharedLoot && first.visible_loot().items.front().id == 1 &&
            first.visible_loot().items.back().id == MaxSharedLoot &&
            second.visible_loot().items.size() == MaxSharedLoot && second.visible_loot().items.front().id == second_pickup &&
            second.visible_loot().items.back().id == second_pickup + MaxSharedLoot - 1,
            "each busy group keeps its nearest pickups and resolves ties by the smallest source ID");
    host.update_loot(world);
    require(!host.next_packet(), "unchanged guest windows send no loot packets");

    require(second.submit_loot_claim(second_pickup), "a guest can claim a nearby source outside the first guest's window");
    net.flush();
    require(host.take_loot_claims().size() == 1 && host.send_loot_grant({B, First, second_pickup, {{3915, 1, -1}}}),
            "the host commits the pickup from the wider world catalogue");
    net.flush();
    require(second.take_loot_grants().size() == 1 && first.visible_loot().items.front().id == 1 &&
            std::none_of(second.visible_loot().items.begin(), second.visible_loot().items.end(),
                [&](const auto& item) { return item.id == second_pickup; }),
            "a pickup retires once from its viewer windows");

    second.update(here, 100);
    net.flush();
    host.update_loot(world);
    net.flush();
    require(second.visible_loot().items == first.visible_loot().items,
            "walking into a different area reconciles the guest window without a map reload");
}

/// A temporary pick must reach the host before contact even if the fruit is already back on the next tick.
void mines_while_holding_fruit() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto player = melee_player(1, true);
    player.action_animation.reset();
    const auto pick = player.held_item;
    auto fruit = std::make_shared<HeldItemAppearance>();
    fruit->mesh = StockAppleMesh;
    fruit->skeletal = true;
    fruit->socket = "R_Weapon";
    player.held_item = fruit;
    auto bag = std::make_shared<PlayerStockCheckpoint>();
    bag->selected_item = 3901;
    bag->bags[0] = {{3901, 3, -1}, {4396, 1, 8}};
    player.stock = bag;
    for (auto peer : {Host, A, B}) net.sessions[peer].update(player, 0);
    net.flush();
    const LootVisual ore{91, LootKind::ore, 0, "/Game/MadeInAbyss/Maps/Gimmicks/005/S_Gm005_A.S_Gm005_A",
                         player.pose, LootBodyTransform{{1, 12, -22}, {10, 60, 0}}, 0, TestPickupReach};
    net.seed_loot_owner();
    host.update_loot({First, {ore}});
    net.flush();
    require(!guest.submit_loot_claim(ore.id), "fruit alone cannot break the ore");
    player.held_item = pick;
    guest.update(player, 100);
    require(guest.submit_loot_claim(ore.id) && !guest.submit_loot_claim(ore.id), "one claim at temporary pick contact");
    player.held_item = fruit;
    guest.update(player, 200);
    net.flush();
    const auto claims = host.take_loot_claims();
    require(claims.size() == 1 && claims.front().id == ore.id && claims.front().peer == A,
            "the host sees the temporary tool before the claim and restoration");
    for (auto peer : {Host, B}) {
        const auto remote = visible(net.sessions[peer], A);
        require(remote && remote->held_item && *remote->held_item == *fruit, "viewers see the original fruit again");
    }
    require(host.send_loot_grant({A, First, ore.id, {{4701, 1, -1}}}), "the host commits Hard Stone");
    net.flush();
    require(guest.take_loot_grants().size() == 1 && guest.visible_loot().items.empty() &&
            net.sessions[B].visible_loot().items.empty(), "one award and shared rock removal");
}

// A host wall ore uses the reliable loot roster and can pay only one equipped guest.
void shares_host_ore() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& second = net.sessions[B];
    auto& unarmed = net.sessions[C];
    auto equipped = melee_player(1, true);
    equipped.level = 1;
    equipped.campaign = Campaign::deep;
    auto stowed = equipped;
    stowed.held_item.reset();
    auto pickel = std::make_shared<PlayerStockCheckpoint>();
    pickel->selected_item = 4396;
    pickel->bags[0] = {{4396, 1, 8}};
    stowed.stock = pickel;
    auto no_tool = stowed;
    no_tool.stock.reset();
    net.flush(); // The stowed tool's stock details follow the accepted reliable map visit.
    host.update(equipped, 0);
    first.update(equipped, 0);
    second.update(stowed, 0);
    unarmed.update(no_tool, 0);
    net.flush();

    const std::string leaf = "S_Gm005_A.S_Gm005_A";
    const LootVisual ore{91, LootKind::ore, 0,
        "/Game/MadeInAbyss/Maps/Gimmicks/005/" + leaf, equipped.pose,
        LootBodyTransform{{1, 12, -22}, {10, 60, 0}}, 0, TestPickupReach,
        GatherSparkle{2, {4, 5, 6}, {0, 60, 0}, {1, 2, 1}}};
    auto other_asset = ore;
    other_asset.id = 92;
    other_asset.mesh = "/Game/MadeInAbyss/Items/3915InsectBody/S_3915InsectBody.S_3915InsectBody";
    LootView world{First, {ore, other_asset}};
    net.seed_loot_owner();
    host.update_loot(world);
    const auto baseline = take(host);
    require(baseline.reliable && baseline.peer == A, "the host publishes ore on the reliable loot roster");
    auto wrong_mesh = baseline;
    const auto found = std::search(wrong_mesh.bytes.begin(), wrong_mesh.bytes.end(), leaf.begin(), leaf.end());
    require(found != wrong_mesh.bytes.end(), "the host ore encodes a canonical asset");
    *found = 'B';
    deliver(first, Host, wrong_mesh);
    auto wrong_sparkle = baseline;
    const auto selector = std::distance(wrong_mesh.bytes.begin(), found) + leaf.size() + 5 * sizeof(float);
    require(selector < wrong_sparkle.bytes.size() && wrong_sparkle.bytes[selector] == 2,
            "the ore roster carries the stock rare sparkle selector");
    wrong_sparkle.bytes[selector] = 3;
    deliver(first, Host, wrong_sparkle);
    require(first.visible_loot().items.empty(), "noncanonical ore visuals and unknown emitters cannot change the guest roster");
    deliver(first, Host, baseline);
    net.flush();
    require(first.visible_loot().items == std::vector<LootVisual>{ore} &&
            second.visible_loot().items == first.visible_loot().items &&
            unarmed.visible_loot().items == first.visible_loot().items,
            "the host's ore, exact mesh transform and rare sparkle reach every viewer");
    host.update_loot(world);
    require(!host.next_packet(), "unchanged ore needs no reliable delta");
    require(!unarmed.submit_loot_claim(ore.id), "empty hands with no selected backpack tool cannot mine");
    auto wrong_tool = std::make_shared<PlayerStockCheckpoint>(*pickel);
    wrong_tool->selected_item = 4403;
    no_tool.stock = wrong_tool;
    unarmed.update(no_tool, 1);
    net.flush();
    require(!unarmed.submit_loot_claim(ore.id) && first.submit_loot_claim(ore.id),
            "an ore request requires a stock Pickel on the guest");
    const auto pose = take(first);
    const auto claim = take(first);
    deliver(host, C, claim);
    require(host.take_loot_claims().empty(), "a backpack Pickel cannot substitute for the wrong selected item");
    deliver(host, A, pose);
    deliver(host, A, claim);
    require(second.submit_loot_claim(ore.id), "a selected backpack Pickel can contest the ore while its mesh is stowed");
    net.flush();
    const auto requests = host.take_loot_claims();
    require(requests.size() == 2 && requests[0].peer == A && requests[1].peer == B,
            "both authenticated equipped players reach the native host");

    const LootGrant award{A, First, ore.id, {{3011, 1, -1}}};
    require(host.send_loot_grant(award) && !host.send_loot_grant(award) &&
            !host.send_loot_grant({B, First, ore.id, award.items}) &&
            host.send_loot_grant({B, First, ore.id, {}}), "one host ore receipt wins and the other request is declined");
    host.update_loot(world); // A stale native sample cannot recreate the already-paid ore.
    net.flush();
    const auto earned = first.take_loot_grants();
    require(earned.size() == 1 && earned.front().items.size() == 1 &&
            earned.front().items.front().item == award.items.front().item &&
            second.take_loot_grants().empty() && unarmed.take_loot_grants().empty() &&
            first.visible_loot().items.empty() && second.visible_loot().items.empty(),
            "the ore disappears for all viewers and only the winning guest earns the host award");
}

// Verifies exact loot deltas, ordered delivery, and a fresh baseline after entering the world.
void replicates_loot_deltas() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& second = net.sessions[B];
    const auto here = sample(First);
    host.update(here, 0);
    first.update(here, 0);
    second.update(sample(Second), 0);
    net.flush();

    const std::string mesh = "/Game/MadeInAbyss/Items/3915InsectBody/S_3915InsectBody.S_3915InsectBody";
    const std::string other = "/Game/MadeInAbyss/Items/3903SoftMeat/S_3903SoftMeat.S_3903SoftMeat";
    LootView view{First, {{9, LootKind::ground, 0, mesh, here.pose, {}, 0, TestPickupReach},
                          {10, LootKind::ground, 0, other, sample(First, 70).pose, {}, 0, TestPickupReach}}, {14}};
    net.seed_loot_owner();
    host.update_loot(view);
    const auto baseline = take(host);
    require(baseline.reliable && baseline.peer == A && !host.next_packet(), "loot begins with one same-map baseline");
    deliver(first, Host, baseline);

    view.items[0].pose.x = 22;
    host.update_loot(view); // Keep this delta queued while the next native change arrives.
    view.depleted_mines.push_back(19);
    host.update_loot(view);
    const auto move = take(host);
    const auto mines = take(host);
    require(move.reliable && move.bytes.size() == 48 && mines.reliable && mines.bytes.size() == 32 && !host.next_packet(),
            "a changed pose sends only its ID and pose, and mining sends no loot rows");
    deliver(first, Host, mines);
    require(first.visible_loot().items[0].pose.x == 0 && first.visible_loot().depleted_mines.size() == 1,
            "a delta cannot apply ahead of its reliable base revision");
    deliver(first, Host, move);
    deliver(first, Host, mines);
    deliver(first, Host, baseline);
    require(first.visible_loot().items[0].pose.x == 22 && first.visible_loot().items[1].mesh == other &&
            first.visible_loot().depleted_mines == view.depleted_mines, "ordered deltas preserve unchanged assets and reject replay");

    view.items[1] = {11, LootKind::ground, 0, other, sample(First, 50).pose, {}, 0, TestPickupReach};
    host.update_loot(view);
    deliver(first, Host, take(host));
    require(first.visible_loot().items.size() == 2 && first.visible_loot().items[1].id == 11,
            "one delta can add a source and remove another");
    second.update(here, 100);
    net.flush();
    require(second.visible_loot().items.size() == 2 && second.visible_loot().items[0].pose.x == 22 &&
            second.visible_loot().depleted_mines == view.depleted_mines, "a new map visit receives the latest complete baseline");

    require(first.submit_loot_claim(9), "guest can claim a source previously moved by delta");
    net.flush();
    require(host.take_loot_claims().size() == 1 && host.send_loot_grant({A, First, 9, {{3915, 1, -1}}}),
            "the host commits the native pickup");
    deliver(first, Host, take(host)); // Grant precedes the reliable removal in this case.
    require(first.take_loot_grants().size() == 1 && first.visible_loot().items.size() == 1,
            "a grant hides a source immediately while retaining the authoritative delta base");
    deliver(first, Host, take(host));
    deliver(second, Host, take(host));
    view.items[1].pose.x = 77;
    host.update_loot(view);
    net.flush();
    require(first.visible_loot().items[0].pose.x == 77 && second.visible_loot().items.size() == 1 &&
            second.visible_loot().items[0].pose.x == 77, "both viewers remain synchronized after grant-before-removal");
}

// Keeps the native collected appearance separate from the claimable loot roster.
void replicates_collected_plants() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& active = net.sessions[A];
    auto& newcomer = net.sessions[B];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    auto other_campaign = here;
    other_campaign.campaign = Campaign::hello;
    host.update(here, 0);
    active.update(here, 0);
    newcomer.update(other_campaign, 0);
    net.flush();

    const auto old_plant = gather_placement_key(3, 4201);
    const auto ouba = gather_placement_key(7, 4205);
    LootView view{First, {{9, LootKind::gather_pluck, 0,
        "/Game/MadeInAbyss/Maps/Gimmicks/056/S_Gm056_Ooba01.S_Gm056_Ooba01", here.pose, {}, 0, TestPickupReach}},
        {}, {old_plant}};
    host.update_loot(view);
    const auto prior = take(host);
    require(prior.peer == A && prior.reliable && !host.next_packet(), "plants are scoped to the same campaign");
    deliver(active, Host, prior);
    require(active.visible_loot().depleted_gathers == view.depleted_gathers && active.visible_loot().items.size() == 1,
            "the full view shows existing spent plants and one available plant separately");

    view.items.clear();
    view.depleted_gathers = {ouba, 0, old_plant, ouba};
    host.update_loot(view);
    const auto harvested = take(host);
    require(harvested.reliable && harvested.bytes.size() == 40 && !host.next_packet(),
            "a harvest removes one loot source and sends only the newly spent placement");
    auto malformed = harvested;
    std::fill(malformed.bytes.end() - 2 - sizeof(ouba), malformed.bytes.end() - 2, std::uint8_t{});
    deliver(active, Host, malformed);
    deliver(active, B, harvested);
    require(active.visible_loot().items.size() == 1 && active.visible_loot().depleted_gathers.size() == 1,
            "malformed and non-host updates leave earlier loot and plant state intact");
    deliver(active, Host, harvested);
    deliver(active, Host, prior);
    require(active.visible_loot().items.empty() && active.take_loot_grants().empty() && !active.submit_loot_claim(9) &&
            active.visible_loot().depleted_gathers == std::vector<std::uint64_t>({old_plant, ouba}),
            "the stock spent appearance survives stale packets and cannot be claimed again");
    host.update_loot(view);
    require(!host.next_packet(), "unchanged spent plants are silent");

    newcomer.update(here, 100);
    net.flush();
    require(newcomer.visible_loot().depleted_gathers == active.visible_loot().depleted_gathers,
            "late viewers receive settled collected plants in their first full state");

    const HarvestHistory inherited{active.visible_loot().map, active.visible_loot().depleted_gathers};
    require(inherited.contains(ouba) && !inherited.contains(gather_placement_key(7, 4206)),
            "a handoff retains the exact plant and item, not a reused index");
    const auto fresh = gather_placement_key(11, 4201);
    LootView successor{First, {}, {}, {ouba, fresh}};
    inherited.include_in(successor);
    require(successor.depleted_gathers == std::vector<std::uint64_t>({old_plant, ouba, fresh}) &&
            successor.items.empty() && successor.harvested_plants.empty(),
            "a successor preserves streamed-out harvests and merges local records without duplicating a claim");
    LootView elsewhere{Second, {}};
    inherited.include_in(elsewhere);
    require(elsewhere.depleted_gathers.empty(), "a harvest cannot transfer between maps");

    view.depleted_gathers = {old_plant};
    host.update_loot(view);
    net.flush();
    require(active.visible_loot().depleted_gathers == view.depleted_gathers &&
            newcomer.visible_loot().depleted_gathers == view.depleted_gathers,
            "a native reset removes the old spent appearance on both viewers");
}

// Publishes the stock gathering emitter only with an authenticated mesh description.
void replicates_stock_gather_sparkles() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& viewer = net.sessions[A];
    auto& late = net.sessions[B];
    const auto here = sample(First);
    host.update(here, 0);
    viewer.update(here, 0);
    late.update(sample(Second), 0);
    net.flush();

    const GatherSparkle sparkle{56, {12.5f, -10.0f, 8.0f}, {0.0f, 45.0f, -10.0f}, {1.2f, 0.8f, 1.0f}};
    const LootVisual ouba{9, LootKind::gather_pluck, 0,
        "/Game/MadeInAbyss/Maps/Gimmicks/056/S_Gm056_Ooba01.S_Gm056_Ooba01", here.pose, {}, 0, TestPickupReach, sparkle};
    const LootVisual bait{10, LootKind::gather_marker, 0, std::string(StockBaitMarker), here.pose, LootBodyTransform{}, 0, TestPickupReach};
    auto marker_with_duplicate = bait;
    marker_with_duplicate.id = 11;
    marker_with_duplicate.sparkle = sparkle;
    auto ground_with_sparkle = ouba;
    ground_with_sparkle.id = 12;
    ground_with_sparkle.kind = LootKind::ground;
    ground_with_sparkle.mesh = "/Game/MadeInAbyss/Items/3903SoftMeat/S_3903SoftMeat.S_3903SoftMeat";
    auto invalid = ouba;
    invalid.id = 13;
    invalid.sparkle->blueprint = 0;
    require(valid_gather_sparkle(sparkle) && !valid_gather_sparkle(*invalid.sparkle), "only a bounded nonzero stock Blueprint can carry a sparkle");

    LootView view{First, {ouba, bait, marker_with_duplicate, ground_with_sparkle, invalid}};
    host.update_loot(view);
    const auto baseline = take(host);
    require(baseline.peer == A && baseline.reliable && !host.next_packet(), "the gathering baseline reaches only the viewer of its map");
    deliver(viewer, B, baseline);
    auto unreliable = baseline;
    unreliable.reliable = false;
    deliver(viewer, Host, unreliable);
    require(viewer.visible_loot().items.empty(), "an unreliable or guest-authored roster cannot create stock emitters");
    deliver(viewer, Host, baseline);
    require(viewer.visible_loot().items == std::vector<LootVisual>({ouba, bait}),
            "the mesh sparkle round-trips and marker-only, loose item and malformed extras are filtered");
    host.update_loot(view);
    require(!host.next_packet(), "a stable gathering sparkle is silent");

    view.items[0].sparkle->location[2] = 10.75f;
    host.update_loot(view);
    const auto changed = take(host);
    constexpr std::size_t DescriptionPrefix = 53; // Header, row ID and flag, kind, link, mesh length and reach.
    const auto blueprint = DescriptionPrefix + ouba.mesh.size();
    require(changed.reliable && changed.bytes.size() > blueprint + 37 &&
            changed.bytes[blueprint] == sparkle.blueprint && changed.bytes[blueprint + 1] == 0 && !host.next_packet(),
            "a sparkle-only change sends one reliable stock description");
    const auto rejected = [&](const auto& mutate) {
        auto malformed = changed;
        mutate(malformed.bytes);
        deliver(viewer, Host, malformed);
        require(viewer.visible_loot().items.front() == ouba, "bad sparkle metadata leaves the trusted stock description intact");
    };
    rejected([blueprint](auto& bytes) { bytes[blueprint] = 0xe8; bytes[blueprint + 1] = 0x03; }); // Blueprint 1000.
    rejected([blueprint](auto& bytes) { // NaN location component.
        constexpr std::array<std::uint8_t, 4> Nan{0, 0, 0xc0, 0x7f};
        std::copy(Nan.begin(), Nan.end(), bytes.begin() + blueprint + 2);
    });
    rejected([blueprint](auto& bytes) { std::fill_n(bytes.begin() + blueprint + 2 + 6 * sizeof(float), 4, std::uint8_t{0}); });
    deliver(viewer, Host, changed);
    deliver(viewer, Host, baseline);
    require(viewer.visible_loot().items.front() == view.items[0], "a stale baseline cannot undo an accepted emitter change");

    view.items[0].pose.x += 10.0f;
    host.update_loot(view);
    const auto move = take(host);
    require(move.bytes.size() == 49 && !host.next_packet(), "a gathered pose-only delta carries no emitter information");
    deliver(viewer, Host, move);
    require(viewer.visible_loot().items.front() == view.items[0], "the pose delta preserves its existing stock emitter");

    late.update(here, 100);
    net.flush();
    require(late.visible_loot().items.front() == view.items[0], "a late viewer gets the current stock emitter and transform");
    view.items[0].sparkle.reset();
    host.update_loot(view);
    net.flush();
    deliver(viewer, Host, changed);
    require(!viewer.visible_loot().items.front().sparkle && !late.visible_loot().items.front().sparkle,
            "a clear is reliable and replay cannot restore a retired emitter");
}

// Replays the host's actual gray body for a missing guest plant, without claiming or awarding a second item.
void replicates_harvested_plant_fallbacks() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& newcomer = net.sessions[B];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    auto another_campaign = here;
    another_campaign.campaign = Campaign::hello;
    host.update(here, 0);
    guest.update(here, 0);
    newcomer.update(another_campaign, 0);
    net.flush();
    const auto eternal = gather_placement_key(8, 4207);
    const auto ouba = gather_placement_key(21, 4205);
    const auto wrong_material = gather_placement_key(31, 4207);
    const HarvestedPlant gray{eternal, "/Game/MadeInAbyss/Maps/Gimmicks/058/S_Gm057_Tokoshie02.S_Gm057_Tokoshie02",
        "/Game/MadeInAbyss/Maps/Gimmicks/058/MI_Gm058After.MI_Gm058After", {{12, 22, 32}, {12, -45, 67}}};
    const HarvestedPlant plain{ouba, "/Game/MadeInAbyss/Maps/Gimmicks/056/S_Gm056_Ooba02.S_Gm056_Ooba02", {}, {}};
    auto invalid = gray;
    invalid.placement = wrong_material;
    invalid.material = "/Game/MadeInAbyss/Maps/Gimmicks/056/MI_Gm056_OobaAfter.MI_Gm056_OobaAfter";
    auto unconfirmed = gray;
    unconfirmed.placement = gather_placement_key(91, 4207);
    LootView view{First, {}, {}, {eternal, ouba, wrong_material}, {plain, gray, invalid, unconfirmed}};
    host.update_loot(view);
    const auto baseline = take(host);
    require(baseline.peer == A && baseline.reliable && !host.next_packet(), "fallback baselines go only to the authorized campaign");
    deliver(guest, B, baseline);
    auto unreliable = baseline;
    unreliable.reliable = false;
    deliver(guest, Host, unreliable);
    require(guest.visible_loot().harvested_plants.empty(), "non-host or unreliable packets cannot place harvested props");
    deliver(guest, Host, baseline);
    require(guest.visible_loot().harvested_plants == std::vector<HarvestedPlant>({gray, plain}) &&
            guest.visible_loot().items.empty() && !guest.submit_loot_claim(8) && guest.take_loot_grants().empty(),
            "exact stock after-poses are display only and malformed or unspent rows are filtered");
    host.update_loot(view);
    require(!host.next_packet(), "unchanged harvested plants send no messages");

    view.harvested_plants[1].body.rotation[2] += 5;
    host.update_loot(view);
    const auto delta = take(host);
    require(delta.bytes.size() == 62 + gray.mesh.size() + gray.material.size() && !host.next_packet(),
            "one changed gray pose sends only its own row");
    auto malformed = delta;
    const auto material = std::search(malformed.bytes.begin(), malformed.bytes.end(), gray.material.begin(), gray.material.end());
    require(material != malformed.bytes.end(), "find the new row's cooked material path");
    material[std::string_view("/Game/MadeInAbyss/Maps/Gimmicks/").size()] = '9';
    deliver(guest, Host, malformed);
    require(guest.visible_loot().harvested_plants.front() == gray, "a cross-directory material cannot mutate the existing reliable view");
    deliver(guest, Host, delta);
    deliver(guest, Host, baseline);
    require(guest.visible_loot().harvested_plants.front() == view.harvested_plants[1], "a stale baseline cannot overwrite a confirmed gray prop");
    newcomer.update(here, 100);
    net.flush();
    require(newcomer.visible_loot().harvested_plants == guest.visible_loot().harvested_plants,
            "a later authorized viewer gets the settled fallback without any pickup receipt");

    view.depleted_gathers.erase(view.depleted_gathers.begin());
    host.update_loot(view);
    net.flush();
    require(guest.visible_loot().harvested_plants == std::vector<HarvestedPlant>({plain}) &&
            newcomer.visible_loot().harvested_plants == guest.visible_loot().harvested_plants,
            "removing a spent key retires the corresponding gray prop even if the native mesh is still cached");
    newcomer.update(sample(Second), 150);
    net.flush();
    require(newcomer.visible_loot().harvested_plants.empty(), "map travel retires every old plant fallback");
}

// Publishes the two authored Eternal Fortunes fade tracks without streaming material opacity.
void replicates_stock_harvest_fade_timing() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& viewer = net.sessions[A];
    auto& late = net.sessions[B];
    const auto here = sample(First);
    host.update(here, 0);
    viewer.update(here, 0);
    late.update(sample(Second), 0);
    net.flush();

    constexpr std::uint32_t Source = 44;
    const auto eternal = gather_placement_key(8, 4207);
    LootView view{First, {{Source, LootKind::gather_pluck, 0,
        "/Game/MadeInAbyss/Maps/Gimmicks/058/S_Gm057_Tokoshie01.S_Gm057_Tokoshie01", here.pose, {}, 0, TestPickupReach}}};
    host.update_loot(view);
    net.flush();
    require(viewer.visible_loot().items.size() == 1 && viewer.visible_loot().items.front().id == Source,
            "the viewer first sees the actual active Eternal Fortunes source");

    const HarvestedPlant transition{eternal, "/Game/MadeInAbyss/Maps/Gimmicks/058/S_Gm057_Tokoshie02.S_Gm057_Tokoshie02",
        "/Game/MadeInAbyss/Maps/Gimmicks/058/MI_Gm058After.MI_Gm058After", {{12, 22, 32}, {12, -45, 67}},
        Source, "MI_Gm058", 250, 1000};
    require(harvest_material_path(transition.mesh, transition.before_material) ==
                "/Game/MadeInAbyss/Maps/Gimmicks/058/MI_Gm058.MI_Gm058" &&
            harvest_material_path(transition.mesh, "../MI_Gm058").empty() &&
            !valid_harvest_material_leaf("MI_Gm058.MI_Gm058") &&
            !valid_harvest_material_leaf(std::string(MaxHarvestMaterialLeaf + 1, 'a')),
            "a bounded native material leaf resolves only inside the stock plant's directory");
    view.items.clear();
    view.depleted_gathers = {eternal};
    view.harvested_plants = {transition};
    host.update_loot(view);
    const auto fade = take(host);
    require(fade.peer == A && fade.reliable && !host.next_packet(), "one reliable transition reaches the current viewer");

    require(fade.bytes.size() > transition.before_material.size() + 10, "the changed row carries the before material leaf");
    const auto leaf_at = fade.bytes.size() - 1 - transition.before_material.size(); // The row is followed by the zero removal count.
    require(std::equal(transition.before_material.begin(), transition.before_material.end(), fade.bytes.begin() + leaf_at),
            "corruption cases target the appended before material leaf");
    const auto flag = leaf_at - 10; // Flag, source, two durations, and text length.
    const auto rejected = [&](const auto& mutate) {
        auto malformed = fade;
        mutate(malformed.bytes);
        deliver(viewer, Host, malformed);
        require(viewer.visible_loot().items.size() == 1 && viewer.visible_loot().harvested_plants.empty(),
                "malformed transition metadata cannot partially retire the active plant");
    };
    rejected([flag](auto& bytes) { bytes[flag] = 2; });
    rejected([flag](auto& bytes) { std::fill_n(bytes.begin() + flag + 1, 4, std::uint8_t{0}); });
    rejected([flag](auto& bytes) { std::fill_n(bytes.begin() + flag + 5, 2, std::uint8_t{0}); });
    rejected([flag](auto& bytes) {
        bytes[flag + 7] = static_cast<std::uint8_t>((MaxHarvestFadeMs + 1) & 0xff);
        bytes[flag + 8] = static_cast<std::uint8_t>((MaxHarvestFadeMs + 1) >> 8);
    });
    rejected([flag](auto& bytes) { bytes[flag + 9] = static_cast<std::uint8_t>(MaxHarvestMaterialLeaf + 1); });
    rejected([flag](auto& bytes) { bytes[flag + 10] = '/'; });
    deliver(viewer, Host, fade);
    require(viewer.visible_loot().items.empty() && !viewer.submit_loot_claim(Source) &&
            viewer.visible_loot().harvested_plants == std::vector<HarvestedPlant>{transition},
            "a validated transition retires the pickup and preserves both distinct stock durations");

    view.harvested_plants[0].before_ms = 300;
    host.update_loot(view);
    net.flush();
    deliver(viewer, Host, fade);
    require(viewer.visible_loot().harvested_plants == view.harvested_plants && viewer.take_loot_grants().empty(),
            "a replay cannot restart or overwrite a newer fade row or mint a grant");
    host.update_loot(view);
    require(!host.next_packet(), "settled timings send no frame updates");
    late.update(here, 100);
    net.flush();
    require(late.visible_loot().items.empty() && late.visible_loot().harvested_plants == view.harvested_plants,
            "late viewers receive the gray descriptor without an active source to replay");
}

// Gives distant viewers independent fallback bounds without taking an active pickup's slot.
void harvested_fallbacks_keep_nearest_rows() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& distant = net.sessions[B];
    const auto here = sample(First);
    constexpr std::uint32_t Rows = static_cast<std::uint32_t>(MaxHarvestedPlants) + 12;
    host.update(here, 0);
    first.update(here, 0);
    distant.update(sample(First, static_cast<float>(Rows) * 100.0f), 0);
    net.flush();
    LootView view{First, {}};
    for (std::uint32_t id = 1; id <= MaxSharedLoot; ++id) {
        view.items.push_back({id, LootKind::ground, 0, "/Game/MadeInAbyss/Items/I/S_I.S_I", here.pose, {}, 0, TestPickupReach});
    }
    for (std::uint32_t id = 1; id <= Rows; ++id) {
        const auto key = gather_placement_key(static_cast<std::int32_t>(id), 4207);
        view.depleted_gathers.push_back(key);
        view.harvested_plants.push_back({key, "/Game/MadeInAbyss/Maps/Gimmicks/058/S_Gm057_Tokoshie02.S_Gm057_Tokoshie02", {},
                                       {{static_cast<float>(id) * 100.0f, 12.0f, -47.0f}, {}}});
    }
    host.update_loot(view);
    net.flush();
    require(first.visible_loot().items.size() == MaxSharedLoot && distant.visible_loot().items.size() == MaxSharedLoot &&
            first.visible_loot().harvested_plants.size() == MaxHarvestedPlants &&
            distant.visible_loot().harvested_plants.size() == MaxHarvestedPlants,
            "both capped fallback windows leave the active pickup quota intact");
    require(first.visible_loot().harvested_plants.front() == view.harvested_plants.front() &&
            distant.visible_loot().harvested_plants.back() == view.harvested_plants.back() &&
            distant.visible_loot().harvested_plants.front() == view.harvested_plants[Rows - MaxHarvestedPlants],
            "each viewer receives its own nearest stock gray poses");
    first.update(sample(First, static_cast<float>(Rows) * 100.0f), 100);
    net.flush();
    host.update_loot(view);
    net.flush();
    require(first.visible_loot().harvested_plants == distant.visible_loot().harvested_plants,
            "moving into a different area replaces only the no-longer-visible fallback rows");
}

// Exercises the reliable loot view, claims racing for one source, and a single idempotent grant.
// A delegated simulator can finish harvesting after the claimant's seat has already gone.
void delegated_pickup_after_departure() {
    Network net{A, B, C};
    auto& host = net.sessions.at(Host);
    auto& owner = net.sessions.at(A);
    auto& guest = net.sessions.at(B);
    auto& observer = net.sessions.at(C);
    auto here = sample(First, 30);
    here.campaign = Campaign::deep;
    here.level = 1;
    net.flush();
    host.update(sample(Second), 0);
    for (auto id : {A, B, C}) net.sessions[id].update(here, 0);
    net.flush();
    require(owner.local_enemy_owner(), "a guest simulates the pickup");
    owner.update_enemies({First, {}}, 1);
    owner.update_loot({First, {{9, LootKind::ground, 0,
        "/Game/MadeInAbyss/Items/3915InsectBody/S_3915InsectBody.S_3915InsectBody", here.pose, {}, 0, TestPickupReach}}});
    net.flush();
    require(guest.submit_loot_claim(9), "guest claims the item through the host");
    net.flush();
    const auto claims = owner.take_loot_claims();
    require(claims.size() == 1 && observer.visible_loot().items.size() == 1, "the source is still visible");
    host.on_peer_left(B);
    guest.on_peer_left(Host);
    net.flush();
    LootGrant grant{B, First, 9, {{3915, 1, -1}}};
    grant.claimant = claims.front().appearance;
    grant.campaign = here.campaign;
    require(owner.send_loot_grant(grant) && !owner.send_loot_grant(grant), "one late native award");
    net.flush();
    require(observer.visible_loot().items.empty() && observer.take_loot_grants().empty(),
            "remove the spent item immediately even without a connected claimant");
    guest.on_peer_joined(Host);
    host.on_peer_joined(B);
    net.flush();
    guest.update(here, 500);
    net.flush();
    host.update(sample(Second), 500);
    net.flush();
    const auto result = guest.take_loot_grants();
    require(result.size() == 1 && result.front().id == 9 && result.front().items.size() == 1 &&
            result.front().items.front().item == 3915, "only the rejoining claimant collects the outstanding award");
}

void reconciles_interrupted_loot() {
    for (int step : {0,1,2,3}) {
        Network net{A, B};
        auto& host = net.sessions[Host];
        auto& guest = net.sessions[A];
        auto here = sample(First);
        here.campaign = Campaign::deep;
        here.level = 1;
        auto initial = std::make_shared<PlayerStockCheckpoint>();
        initial->bags[0] = {{3915, 3, -1}, {3915, 2, -1}};
        here.stock = initial;
        net.flush(); // Complete admission before the baseline backpack report.
        for (auto& [id, endpoint] : net.sessions) endpoint.update(here, 0);
        net.flush();
        net.seed_loot_owner();
        host.update_loot({First, {{9, LootKind::ground, 0,
            "/Game/MadeInAbyss/Items/3915InsectBody/S_3915InsectBody.S_3915InsectBody", here.pose, {}, 0, TestPickupReach}}});
        net.flush();
        require(guest.submit_loot_claim(9), "interrupted pickup starts with an accepted source");
        net.flush();
        const auto claims = host.take_loot_claims();
        require(claims.size()==1, "one native claim");
        LootGrant grant{A, First, 9, {{3915, 2, -1}, {3915, 2, -1}}};
        grant.claimant = claims.front().appearance;
        if (step) require(host.send_loot_grant(grant), "owner committed the item");
        if (step >= 2) {
            net.flush();
            auto received = guest.take_loot_grants();
            require(received.size()==1, "one delivery before disconnect");
            if (step == 3) guest.confirm_loot_grant(received.front());
            auto updated = std::make_shared<PlayerStockCheckpoint>(*initial);
            updated->bags[0][0].count += step == 2 ? 3 : 4;
            here.stock = updated;
            guest.update(here, 2000);
            net.flush();
        }
        host.on_peer_left(A);
        guest.on_peer_left(Host);
        if (!step) require(host.send_loot_grant(grant), "a late native commit is retained");
        net.flush();
        guest.reset(SessionRole::guest, A);
        guest.on_peer_joined(Host);
        host.on_peer_joined(A);
        guest.update(here, 3000);
        net.flush();
        host.update(here, 3010);
        net.flush();
        const auto recovered = guest.take_loot_grants();
        if (step == 3) require(recovered.empty(), "a confirmed award cannot pay twice");
        else {
            require(recovered.size()==1 && recovered.front().id==9, "one deferred award on rejoin");
            unsigned count{};
            for (const auto& item : recovered.front().items) count += item.amount;
            require(count == (step == 2 ? 1u : 4u), "recovery gives only the outstanding split-stack quantity");
        }
        require(net.sessions[B].take_loot_grants().empty() && net.sessions[B].visible_loot().items.empty(),
                "the observer neither receives nor sees a consumed source");
    }
}

void shares_loot_with_one_winner() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& second = net.sessions[B];
    auto& other = net.sessions[C];
    auto position = sample(First);
    position.campaign = Campaign::deep;
    host.update(position, 0);
    first.update(position, 0);
    second.update(position, 0);
    auto other_campaign = position;
    other_campaign.campaign = Campaign::hello;
    other.update(other_campaign, 0);
    net.flush();

    const std::string mesh = "/Game/MadeInAbyss/Items/3915InsectBody/S_3915InsectBody.S_3915InsectBody";
    const LootBodyTransform body{{70.0f, 25.0f, 12.0f}, {-12.0f, 92.0f, 7.0f}};
    LootView view{First, {{9, LootKind::ground, 0, mesh, position.pose, {}, 0, TestPickupReach},
                          {10, LootKind::corpse, 7, {}, position.pose, body, 0, TestPickupReach},
                          {11, LootKind::ground, 0, "/Game/Other/Bad.Bad", position.pose},
                          {12, LootKind::ground, 0, mesh, sample(First, 400).pose, {}, 0, TestPickupReach},
                          {13, LootKind::ground, 0, mesh, position.pose, body}}};
    view.depleted_mines = {21, 10, 21, 0};
    view.items.push_back({14, LootKind::gather, 0, "/Game/MadeInAbyss/Maps/Gimmicks/053/S_053.S_053", position.pose});
    net.seed_loot_owner();
    host.update_loot(view);
    const auto first_roster = take(host);
    const auto second_roster = take(host);
    require(first_roster.peer == A && first_roster.reliable && second_roster.peer == B && second_roster.reliable &&
            !host.next_packet(), "a reliable loot roster reaches only the current map and campaign");
    deliver(first, B, first_roster);
    require(first.visible_loot().items.empty(), "a guest cannot publish loot");
    auto malformed_mines = first_roster;
    malformed_mines.bytes.resize(malformed_mines.bytes.size() - 1);
    deliver(first, Host, malformed_mines);
    require(first.visible_loot().items.empty(), "a partial mining record cannot update any loot in the view");
    deliver(first, Host, first_roster);
    deliver(second, Host, second_roster);
    require(first.visible_loot().items.size() == 4 && other.visible_loot().items.empty(),
            "loot filters untrusted assets and supports a corpse linked to a known visual");
    require(first.visible_loot().items[1].body == body && first.visible_loot().items[1].pose.x == position.pose.x,
            "the corpse's full pose is delivered independently of the interaction anchor");
    require(first.visible_loot().items.back().kind == LootKind::gather &&
            first.visible_loot().depleted_mines == std::vector<std::uint16_t>({10, 21}),
            "authored gathering and canonical mining completion reach the same map in the reliable roster");
    host.update_loot(view);
    require(!host.next_packet(), "unchanged loot sends no per-tick traffic");
    require(!first.submit_loot_claim(12) && !other.submit_loot_claim(9), "far or unauthorised guests cannot claim loot");

    require(!host.send_loot_grant({A, First, 9, {}}) && first.submit_loot_claim(9),
            "the host can only decline an existing request");
    net.flush();
    require(host.take_loot_claims().size() == 1 && host.send_loot_grant({A, First, 9, {}}) &&
            !host.send_loot_grant({A, First, 9, {}}), "a decline consumes exactly one pending request");
    const auto decline = take(host);
    deliver(first, B, decline);
    require(!first.submit_loot_claim(9), "a forged decline cannot reset a pending request");
    deliver(first, Host, decline);
    require(first.take_loot_grants().empty() && first.visible_loot().items.size() == 4,
            "an authenticated decline grants nothing and leaves the source available");

    require(first.submit_loot_claim(9) && second.submit_loot_claim(9) && !first.submit_loot_claim(9),
            "two guests may race but each sends one intent per source");
    deliver(host, A, take(first)); // A reliable current pose precedes the intent.
    const auto claim = take(first);
    auto malformed = claim;
    malformed.bytes.push_back(1);
    deliver(host, A, malformed);
    require(host.take_loot_claims().empty(), "claim cannot smuggle guest-selected item data");
    deliver(host, A, claim);
    deliver(host, A, claim);
    net.flush();
    const auto contenders = host.take_loot_claims();
    require(contenders.size() == 2 && contenders[0].peer == A && contenders[1].peer == B &&
            contenders.front().id == 9 && contenders.front().appearance != 0,
            "the host game thread receives each authenticated contender once");

    require(!host.send_loot_grant({A, First, 9, {{3915, 1, -2}}}), "malformed stack work is rejected");
    require(host.send_loot_grant({A, First, 9, {{3915, 2, -1}, {4001, 1, 53}}}) &&
            !host.send_loot_grant({B, First, 9, {{3915, 1, -1}}}), "only one contender can win the source");
    const auto grant = take(host); // Hold the inventory packet to exercise removal arriving first.
    deliver(first, Host, take(host));
    deliver(second, Host, take(host));
    require(first.visible_loot().items.size() == 3 && second.visible_loot().items.size() == 3 && !host.next_packet(),
            "committing loot removes it for the winner and losing claimant without waiting for another native view");
    host.update_loot(view);
    require(!host.next_packet(), "a stale native view cannot republish a committed source");
    deliver(first, B, grant);
    deliver(other, Host, grant);
    require(first.take_loot_grants().empty() && other.take_loot_grants().empty(), "forged or unsolicited grants are ignored");
    deliver(first, Host, grant);
    deliver(first, Host, grant);
    deliver(first, Host, first_roster); // A replayed roster cannot bring back consumed loot.
    const auto received = first.take_loot_grants();
    require(received.size() == 1 && received.front().peer == A && received.front().id == 9 &&
            received.front().items.size() == 2 && received.front().items[0].work == -1 &&
            received.front().items[1].work == 53 && first.visible_loot().items.size() == 3 &&
            second.take_loot_grants().empty(), "the winner independently deduplicates an exact native item grant");

    first.update(sample(Second), 1000);
    net.flush();
    deliver(first, Host, grant);
    require(first.visible_loot().items.empty() && first.take_loot_grants().empty(), "travel clears loot and rejects an old grant");
    other.update(position, 1100);
    net.flush();
    require(other.visible_loot().items.size() == 3 && other.visible_loot().depleted_mines.size() == 2,
            "a guest gets the current loot and mining state upon entering its campaign");
    host.update(sample(Second), 1200);
    net.flush();
    require(other.visible_loot().items.empty() && second.visible_loot().items.empty(), "host travel releases old loot authority");
}

// The same cooked-volume model governs guest prompts and authenticated host claims.
void pickup_reach_matches_host() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    const Pose anchor{2680.0f, -160.0f, 1320.0f};
    const LootReach reaches{{20.0f, -10.0f, 40.0f}, 55.0f, 90.0f}; // An upright source capsule, off the mesh origin.
    auto standing = sample(First);
    standing.pose = {anchor.x - 80.0f, anchor.y - 10.0f, anchor.z + 20.0f}; // Exactly touching the capsule side.
    host.update(sample(First), 0);
    guest.update(standing, 0);
    net.flush();
    LootView view{First, {{16, LootKind::gather, 0,
        "/Game/MadeInAbyss/Maps/Gimmicks/052/S_Gm052_RedPG01.S_Gm052_RedPG01", anchor, {}, 0, reaches}}};
    auto display_only = view.items.front();
    display_only.id = 17;
    display_only.reach = {};
    view.items.push_back(display_only);
    auto malformed = view.items.front();
    malformed.id = 18;
    malformed.reach.half_height = 54.0f;
    view.items.push_back(malformed);
    net.seed_loot_owner();
    host.update_loot(view);
    net.flush();
    require(guest.visible_loot().items.size() == 2 && guest.visible_loot().items[0].reach == reaches &&
            !guest.submit_loot_claim(17), "the reliable row preserves stock reach and rejects malformed or absent claim geometry");
    const auto no_body = [](const LootVisual&) { return false; };
    const auto selected = nearest_loot(guest.visible_loot(), First, standing.pose, no_body);
    require(selected == 16 && guest.submit_loot_claim(selected),
            "the guest can select and claim a touching stock volume");
    net.flush();
    require(host.take_loot_claims().size() == 1, "the host accepts the same pickup reach");

    auto separated = standing.pose;
    separated.x -= 1.0f;
    auto turned = standing.pose;
    turned.yaw = 180.0f;
    const Pose high{anchor.x + 5.0f, anchor.y - 10.0f, anchor.z + 190.0f};
    const Pose too_high{high.x, high.y, high.z + 1.0f};
    require(!nearest_loot(view, First, separated, no_body) && !nearest_loot(view, First, turned, no_body) &&
            nearest_loot(view, First, high, no_body) == 16 && !nearest_loot(view, First, too_high, no_body) &&
            !nearest_loot(view, Second, standing.pose, no_body), "stock pickup honors forward offset, height and map boundaries");

    const LootVisual body{1, LootKind::corpse, 9, {}, {0.0f, 115.0f, -35.0f}, {}, 0, {{}, 25.0f, 25.0f}};
    require(close_to_loot({0.0f, 0.0f, 0.0f, 90.0f}, body) && !close_to_loot({}, body),
            "a carcass uses the oriented forward demolition box");

    require(host.send_loot_grant({A, First, 16, {}}), "the first native claim can be declined");
    net.flush();
    require(guest.submit_loot_claim(16), "the guest can send a claim from its last received shape");
    view.items[0].reach.offset[0] += 15.0f;
    host.update_loot(view);
    net.flush();
    require(guest.visible_loot().items[0].reach == view.items[0].reach &&
            !nearest_loot(guest.visible_loot(), First, standing.pose, no_body), "a reach-only delta changes the guest preview");
    require(host.take_loot_claims().empty(), "the host declines a claim outside its newer stock shape");
    host.update_loot(view);
    require(!host.next_packet(), "static reach metadata is only sent when changed");
    view.items[0].reach = reaches;
    host.update_loot(view);
    net.flush();
    require(guest.submit_loot_claim(16), "a stale-volume denial lets the player retry when the source is in reach");
}

// A stock skeletal pickup shares its visual transform and uses the ordinary one-winner claim path.
void shares_stock_pickup_assets() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& second = net.sessions[B];
    const auto here = sample(First);
    host.update(here, 0);
    first.update(here, 0);
    second.update(here, 0);
    net.flush();

    const LootBodyTransform fruit_pose{{10, 12, 125}, {15, 25, 35}};
    const LootVisual fruit{1, LootKind::fruit, 0, std::string(StockAppleMesh), here.pose, fruit_pose, 0, TestPickupReach};
    const LootView view{First, {fruit}};
    net.seed_loot_owner();
    host.update_loot(view);
    net.flush();
    require(first.visible_loot().items == view.items && second.visible_loot().items == view.items &&
            !carve_loot(first.visible_loot().items[0].kind), "both guests get the stock apple mesh and Pick up anchor");
    host.update_loot(view);
    require(!host.next_packet(), "an unchanged fruit sends no movement updates");
    auto moved = view;
    moved.items[0].pose.x += 20;
    moved.items[0].body->position[0] += 20;
    moved.items[0].body->rotation[0] += 5;
    host.update_loot(moved);
    net.flush();
    require(first.visible_loot().items == moved.items && second.visible_loot().items == moved.items,
            "an actual move updates the same pickup and its separate stock mesh pose");
    require(first.submit_loot_claim(1) && second.submit_loot_claim(1), "both viewers can attempt the same pickup");
    net.flush();
    require(host.take_loot_claims().size() == 2 && host.send_loot_grant({A, First, 1, {{3901, 1, -1}}}) &&
            !host.send_loot_grant({B, First, 1, {{3901, 1, -1}}}), "one stock apple produces one grant");
    net.flush();
    require(first.take_loot_grants().size() == 1 && second.take_loot_grants().empty() &&
            first.visible_loot().items.empty() && second.visible_loot().items.empty(), "collection removes the apple for everyone");

    auto unsupported = fruit;
    unsupported.id = 2;
    unsupported.mesh = "/Game/MadeInAbyss/Items/AnyMesh.AnyMesh";
    host.update_loot({First, {unsupported}});
    net.flush();
    require(first.visible_loot().items.empty(), "skeletal pickup must use the verified stock apple asset");

    const LootVisual bait{3, LootKind::gather_marker, 0, std::string(StockBaitMarker), here.pose, fruit_pose, 0, TestPickupReach};
    const LootVisual detached{4, LootKind::ground_skeletal, 0, std::string(StockAppleMesh), here.pose, fruit_pose, 0, TestPickupReach};
    const LootVisual lure{5, LootKind::ground_lure, 0,
        "/Game/MadeInAbyss/Items/3903SoftMeat/S_3903SoftMeat.S_3903SoftMeat", here.pose, {}, 0, TestPickupReach};
    const LootVisual pluck{6, LootKind::gather_pluck, 0,
        "/Game/MadeInAbyss/Maps/Gimmicks/056/S_Gm056.S_Gm056", here.pose, {}, 0, TestPickupReach};
    // Netherworld Gate placement 11 has a tilted mesh offset from the actual interaction anchor.
    const LootVisual take_out{7, LootKind::gather_take_out, 0,
        "/Game/MadeInAbyss/Items/4372BrokenInformShip/S_4372BrokenInformShip.S_4372BrokenInformShip", here.pose,
        LootBodyTransform{{here.pose.x - 30.6511f, here.pose.y + 9.6289f, here.pose.z + 5.4046f},
                          {-10.f, 0.f, 0.f}}, 0, TestPickupReach};
    const LootVisual bait_mesh{8, LootKind::gather_bait, 0,
        "/Game/MadeInAbyss/Maps/Gimmicks/047/S_Gm047.S_Gm047", here.pose, {}, 0, TestPickupReach};
    const LootVisual fecal{9, LootKind::ground_take_out, 0, std::string(StockFecalMesh), here.pose, {}, 0, TestPickupReach};
    auto invalid_lure = lure;
    invalid_lure.id = 10;
    invalid_lure.body = fruit_pose;
    auto invalid_fecal = fecal;
    invalid_fecal.id = 11;
    invalid_fecal.mesh = lure.mesh;
    const std::vector<LootVisual> presentations{bait, detached, lure, pluck, take_out, bait_mesh, fecal};
    auto available = presentations;
    available.push_back(invalid_lure);
    available.push_back(invalid_fecal);
    host.update_loot({First, available});
    net.flush();
    require(first.visible_loot().items == presentations && second.visible_loot().items == presentations,
            "stock pickup and gather presentations round-trip without adding a separate animation payload");
    require(first.submit_loot_claim(3) && gather_loot(pluck.kind) && gather_loot(take_out.kind) && gather_loot(bait_mesh.kind),
            "stock bait marker retains its gathering anchor and static variants keep the Gather interaction");
    require(first.submit_loot_claim(7), "the grounded stock mail balloon remains a claimable gathering pickup");
    net.flush();
    require(host.take_loot_claims().size() == 2 && host.send_loot_grant({A, First, 7, {{4373, 1, -1}}}),
            "the host grants the broken mail balloon to its claimant");
    net.flush();
    require(first.take_loot_grants().size() == 1 && second.take_loot_grants().empty() &&
            std::none_of(second.visible_loot().items.begin(), second.visible_loot().items.end(),
                [](const auto& row) { return row.id == 7; }), "the broken balloon disappears for the other guest");
}

// An authored explorer backpack grants its entire stock roll to one claimant.
void shares_explorer_backpack_rewards() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& first = net.sessions[A];
    auto& second = net.sessions[B];
    const auto here = sample(First);
    host.update(here, 0);
    first.update(here, 0);
    second.update(here, 0);
    net.flush();
    const LootVisual pack{1, LootKind::explorer_pack, 0, std::string(StockExplorerPackMesh), here.pose, {}, 0, TestPickupReach};
    const LootVisual light{2, LootKind::ground, 0, "/Game/MadeInAbyss/Items/3005Shpere/S_3005Shpere.S_3005Shpere",
                           here.pose, {}, 0, TestPickupReach};
    auto wrong_mesh = pack;
    wrong_mesh.id = 3;
    wrong_mesh.mesh = light.mesh;
    net.seed_loot_owner();
    host.update_loot({First, {pack, light, wrong_mesh}});
    net.flush();
    require(first.visible_loot().items == std::vector<LootVisual>{pack, light} && second.visible_loot().items.size() == 2,
            "stock backpacks and unlit Light Balls are shared, and an unrelated backpack mesh is rejected");
    require(first.submit_loot_claim(1) && second.submit_loot_claim(1), "both guests can request the explorer pack");
    net.flush();
    require(host.take_loot_claims().size() == 2 &&
            host.send_loot_grant({A, First, 1, {{3915, 1, -1}, {3901, 2, -1}}}) &&
            !host.send_loot_grant({B, First, 1, {{3915, 1, -1}}}), "only one guest wins the backpack reward");
    net.flush();
    const auto won = first.take_loot_grants();
    require(won.size() == 1 && won.front().items.size() == 2 && second.take_loot_grants().empty() &&
            first.visible_loot().items == std::vector<LootVisual>{light} && second.visible_loot().items == first.visible_loot().items,
            "the host sends every reward stack to the winner and removes only the claimed source");
}

/// Model a long body crossing the box and a closer mesh that misses it.
void dismantles_at_the_visible_body() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto player = sample(First);
    player.pose = {};
    host.update(player, 0);
    guest.update(player, 0);
    net.flush();
    const std::string mesh = "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Meshes/SK_1180_Body.SK_1180_Body";
    LootVisual tail{2, LootKind::corpse, 9, mesh, {-5, 80, -70}, {}, 0, {{65, 0, 0}, 95, 95}};
    auto narrow = tail;
    narrow.reach.radius = narrow.reach.half_height = 12;
    require(!close_to_loot(player.pose, narrow), "an inscribed sphere misses the end of a flat body");
    LootVisual other{1, LootKind::corpse, 8, mesh, {0, 15, -70}, {}, 0, {{}, 95, 95}};
    LootView view{First, {other, tail}};
    net.seed_loot_owner();
    host.update_loot(view);
    net.flush();
    unsigned checks{};
    const auto touches = [&](const LootVisual& row) { ++checks; return row.enemy == 9; };
    const auto id = nearest_loot(guest.visible_loot(), First, player.pose, touches);
    require(checks == 2 && id == 2 && guest.submit_loot_claim(id), "only the overlapping body offers Dismantle");
    net.flush();
    const auto claims = host.take_loot_claims();
    require(claims.size() == 1 && claims.front().id == 2 && claims.front().claimant.yaw == player.pose.yaw,
            "the host receives the selected body and the original heading for the native overlap check");
    host.update_loot(view);
    require(!host.next_packet(), "stationary carcasses need no additional roster traffic");
    view.items[0].fade_ms = 600;
    view.items[1].pose.x += 500;
    checks = 0;
    require(!nearest_loot(view, First, player.pose, touches) && !checks,
            "fading and distant bodies never enter the native query");
}

// A native corpse remains visible during its one-shot host fade but cannot be claimed.
void replicates_corpse_fade() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& claimant = net.sessions[A];
    auto& observer = net.sessions[B];
    const auto here = sample(First);
    host.update(here, 0);
    claimant.update(here, 0);
    observer.update(here, 0);
    net.flush();
    const std::string mesh = "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Meshes/SK_1180_Body.SK_1180_Body";
    LootView corpse{First, {{1, LootKind::corpse, 9, mesh, here.pose, {}, 0, TestPickupReach}}};
    corpse.items[0].body = LootBodyTransform{{0,12,-47},{0,90,0}};
    corpse.items[0].surface = {true,false,75};
    net.seed_loot_owner();
    host.update_loot(corpse);
    net.flush();
    require(observer.visible_loot().items.size() == 1 &&
            observer.visible_loot().items[0].surface == CorpseSurface{true,false,75},
            "the guest gets the corpse mesh scale and stock player blocking response");
    corpse.items[0].surface.companions = true;
    host.update_loot(corpse);
    net.flush();
    require(observer.visible_loot().items[0].surface == CorpseSurface{true,true,75},
            "settled corpse collision updates independently of the death pose");
    require(claimant.submit_loot_claim(1), "an authenticated live carcass is initially claimable");
    net.flush();
    require(host.take_loot_claims().size() == 1, "remote dismantle creates one native claim");

    require(host.send_loot_grant({A, First, 1, {{3915, 1, -1}}}), "a verified native carve still grants its inventory");
    net.flush(); // The grant can reach the session pump before native publishes its fade.
    require(claimant.take_loot_grants().size() == 1 && claimant.visible_loot().items.size() == 1,
            "inventory receipt does not prematurely remove the carcass visual");
    host.update_loot(corpse); // An older active row can still be in the game-thread mailbox.
    net.flush();
    require(observer.visible_loot().items.size() == 1,
            "an observer keeps the body until its authoritative fade starts");
    corpse.items[0].fade_ms = 875;
    corpse.items[0].surface = {false,false,75};
    host.update_loot(corpse);
    net.flush();
    require(claimant.visible_loot().items[0].fade_ms == 875 && !observer.visible_loot().items[0].surface.players &&
            observer.visible_loot().items[0].fade_ms == 875 && !observer.submit_loot_claim(1),
            "claimant and observer retain the same authoritative noninteractive fading body");
    corpse.items[0].fade_ms = 625;
    host.update_loot(corpse);
    require(!host.next_packet(), "the host does not stream a fading corpse's timer");
    host.update_loot({First, {}});
    net.flush();
    require(claimant.visible_loot().items.empty() && observer.visible_loot().items.empty(),
            "authoritative fade completion removes the carcass from every viewer");

    corpse.items[0].id = 2;
    corpse.items[0].fade_ms = 0;
    host.update_loot(corpse);
    net.flush();
    corpse.items[0].fade_ms = 750;
    host.update_loot(corpse); // The same native transition is used when the host carves it locally.
    net.flush();
    require(observer.visible_loot().items.size() == 1 && observer.visible_loot().items[0].fade_ms == 750 &&
            !observer.submit_loot_claim(2), "host-local pickup starts the same reliable fade without an inventory event");

    corpse.items[0].id = 3; // An enemy can fade without ever publishing a dismantleable source.
    host.update_loot(corpse);
    net.flush();
    require(observer.visible_loot().items.size() == 1 && observer.visible_loot().items[0].id == 3 &&
            observer.visible_loot().items[0].fade_ms == 750 && !observer.submit_loot_claim(3),
            "an observed stock fade can arrive without an earlier claimable corpse");

    LootView fish{First, {{4, LootKind::fish, 0,
        "/Game/MadeInAbyss/Fishes/2010Gankimasu/Meshes/SK_2010Gankimasu.SK_2010Gankimasu",
        here.pose, LootBodyTransform{}, 0, TestPickupReach}}};
    host.update_loot(fish);
    net.flush();
    require(claimant.submit_loot_claim(4), "a stock fish can be filleted");
    net.flush();
    require(host.take_loot_claims().size() == 1 && host.send_loot_grant({A, First, 4, {{3915, 1, -1}}}),
            "one stock fish grant commits");
    net.flush();
    require(claimant.take_loot_grants().size() == 1 && claimant.visible_loot().items.size() == 1,
            "the fillet grant keeps the claimant's fish until its fade");
    fish.items[0].fade_ms = MaxFishFadeMs;
    host.update_loot(fish);
    net.flush();
    require(observer.visible_loot().items[0].fade_ms == MaxFishFadeMs && !observer.submit_loot_claim(4),
            "the observer sees the stock fish fade and cannot claim it");
    host.update_loot({First, {}});
    net.flush();
    require(claimant.visible_loot().items.empty() && observer.visible_loot().items.empty(),
            "both clients remove the fish after its native retirement");
}

// Stock excavations send a bounded completion to the host without carrying rewards.
void reports_stock_excavation() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& observer = net.sessions[B];
    const auto here = sample(First, 30);
    host.update(here, 0);
    guest.update(here, 0);
    observer.update(here, 0);
    net.flush();
    net.seed_loot_owner();
    host.update_loot({First, {}});
    net.flush();
    require(!guest.submit_mining_completion({Second, 12, 3}) &&
            !guest.submit_mining_completion({First, GlassRockIndexBit | 92, 3}) &&
            !guest.submit_mining_completion({First, 12, 9}),
            "stock mining reports reject other maps, glass IDs, and unsupported strike counts");
    require(guest.submit_mining_completion({First, 12, 3}), "guest reports a finished excavation");
    deliver(host, A, take(guest)); // Fresh current pose precedes the reliable completion.
    const auto completion = take(guest);
    auto unreliable = completion;
    unreliable.reliable = false;
    deliver(host, A, unreliable);
    require(host.take_mining_completions().empty(), "an unreliable excavation report is ignored");
    deliver(host, A, completion);
    deliver(host, A, completion);
    const auto pending = host.take_mining_completions();
    require(pending.size() == 1 && pending.front().peer == A && pending.front().appearance != 0 &&
            pending.front().node.index == 12 && pending.front().node.hits == 3 &&
            pending.front().claimant.x == here.pose.x,
            "host validates one report with the authenticated same-map pose and native rock stage");
    host.update_loot({First, {}, {12, GlassRockIndexBit | 92}});
    net.flush();
    require(observer.visible_loot().depleted_mines == std::vector<std::uint16_t>{12, GlassRockIndexBit | 92} &&
            !guest.submit_mining_completion({First, 12, 3}) && observer.take_loot_grants().empty(),
            "host rock removals reach all viewers without a network inventory grant");
    guest.update(sample(Second), 100);
    net.flush();
    deliver(host, A, completion);
    require(host.take_mining_completions().empty(), "leaving the map invalidates the previous excavation");

    LootView crystal_map{First, {}};
    for (std::uint16_t index = 1; index <= 130; ++index) crystal_map.depleted_mines.push_back(index);
    host.update_loot(crystal_map);
    net.flush();
    require(observer.visible_loot().depleted_mines == crystal_map.depleted_mines,
            "the reliable snapshot covers every mineral index in the audited 130-point map");
}

// A verified shot uses the existing throw channel without creating an inventory item.
void replicates_ranged_flights() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& shooter = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto local = sample(First);
    host.update(local, 0);
    viewer.update(local, 0);
    shooter.update(local, 0);
    net.flush();
    PlayerThrowEvent shot{};
    shot.map = First;
    shot.pose = local.pose;
    for (const unsigned ammo : {3101,3102,3103,3104,3105,3106,3201,3202,3203,3204,3205,3206,4803}) {
        const bool bow = ammo >= 3201;
        const auto time = ++shot.id * 200;
        auto weapon = std::make_shared<HeldItemAppearance>();
        weapon->mesh = bow ? "/Game/MadeInAbyss/Items/4389Bow/SK_4389Bow.SK_4389Bow"
                           : "/Game/MadeInAbyss/Items/3021Handgun/SK_3021Handgun.SK_3021Handgun";
        weapon->socket = bow ? "WeaponSocketL" : "WeaponSocketR";
        weapon->skeletal = true;
        local.held_item = weapon;
        host.update(sample(First), time);
        shooter.update(local, time);
        viewer.update(sample(First), time);
        net.flush();
        require(host.take_throws().empty(), "equipping a ranged weapon never fires");
        shot.item = ammo;
        const auto model = ammo == 3105 || ammo == 3106 ? 3101u : ammo;
        const auto folder = std::to_string(model) + (bow ? "Arrow" : "Bullet");
        const auto name = "S_" + folder + (bow ? "" : "0" + std::to_string(model - 3100));
        shot.mesh = "/Game/MadeInAbyss/Items/" + folder + "/" + name + "." + name;
        shot.pose.velocity.x = bow ? 3000.f : 10000.f;
        shot.gravity = bow ? -980.f : 0.f;
        auto bad = shot;
        bad.item = bow ? 3101 : 3201;
        bad.mesh = bow ? "/Game/MadeInAbyss/Items/3101Bullet/S_3101Bullet01.S_3101Bullet01"
                       : "/Game/MadeInAbyss/Items/3201Arrow/S_3201Arrow.S_3201Arrow";
        bad.pose.velocity.x = 3000;
        require(!shooter.publish_throw(bad), "reject ammunition from the wrong weapon family");
        bad = shot;
        bad.mesh += "X";
        require(!shooter.publish_throw(bad), "reject mismatched projectile mesh");
        bad = shot;
        bad.pose.velocity.x = 11000.f;
        require(!shooter.publish_throw(bad), "bound shot speed");
        require(shooter.publish_throw(shot) && !shooter.publish_throw(shot), "one launch per projectile");
        auto stop = shot;
        stop.mesh.clear();
        stop.landed = true;
        require(!shooter.publish_throw(stop), "a shot cannot register a dropped item");
        stop.landed = false;
        require(shooter.publish_throw(stop) && !shooter.publish_throw(stop), "one stop per flight");
        net.flush();
        for (auto* endpoint : {&host, &viewer}) {
            const auto events = endpoint->take_throws();
            require(events.size() == 2 && events.front().item == ammo && events.front().mesh == shot.mesh &&
                    events.front().peer == A && events.back().mesh.empty() && !events.back().landed &&
                    events.front().id == events.back().id, "same-frame launch and stop reach the host and viewer");
        }
        require(shooter.take_throws().empty(), "no flight echo to the shooter");
    }
}

// The nine native pellets share one trigger pull, even if a wall stops only part of the spread.
void replicates_shotgun_spread() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& shooter = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto player = sample(First);
    auto gun = std::make_shared<HeldItemAppearance>();
    gun->mesh = "/Game/MadeInAbyss/Items/3021Handgun/SK_3021Handgun.SK_3021Handgun";
    gun->socket = "WeaponSocketR";
    gun->skeletal = true;
    player.held_item = gun;
    host.update(player, 0);
    shooter.update(player, 0);
    viewer.update(sample(First), 0);
    net.flush();

    PlayerThrowEvent shot{};
    shot.id = 1;
    shot.map = First;
    shot.item = 3102;
    shot.mesh = "/Game/MadeInAbyss/Items/3102Bullet/S_3102Bullet02.S_3102Bullet02";
    shot.pose = player.pose;
    shot.pose.velocity.x = 5000;
    for (int i = 1; i < 9; ++i) shot.spread.push_back({4900.f, 40.f * i, -10.f * i});
    auto bad = shot;
    bad.spread.push_back({5000, 0, 0});
    require(!shooter.publish_throw(bad), "a tenth pellet cannot ride the same shot");
    bad = shot;
    bad.spread.back().x = std::numeric_limits<float>::quiet_NaN();
    require(!shooter.publish_throw(bad), "reject nonfinite pellet velocity");
    bad.spread.back() = {4000, 4000, 0};
    require(!shooter.publish_throw(bad), "bound resultant pellet speed");
    bad = shot;
    bad.item = 3101;
    bad.mesh = "/Game/MadeInAbyss/Items/3101Bullet/S_3101Bullet01.S_3101Bullet01";
    require(!shooter.publish_throw(bad), "ordinary bullets cannot carry spread");

    require(shooter.publish_throw(shot), "one guest launch carries all nine pellets");
    const auto packet = take(shooter);
    require(!shooter.next_packet(), "a volley uses only one launch packet");
    auto truncated = packet;
    truncated.bytes.pop_back();
    deliver(host, A, truncated);
    require(host.take_throws().empty(), "reject incomplete spread before accepting a launch id");
    deliver(host, A, packet);
    deliver(host, A, packet);
    net.flush();
    PlayerThrowEvent stop{};
    stop.id = shot.id;
    stop.map = shot.map;
    stop.flying = 0x200;
    require(!shooter.publish_throw(stop), "no stops outside the observed pellet set");
    stop.flying = 0x1fc;
    require(shooter.publish_throw(stop) && !shooter.publish_throw(stop), "one partial stop per change");
    stop.flying = 0x1fd;
    require(!shooter.publish_throw(stop), "a stopped pellet cannot reappear");
    stop.flying = 0;
    require(shooter.publish_throw(stop) && !shooter.publish_throw(stop), "one terminal stop");
    net.flush();
    for (auto* peer : {&host, &viewer}) {
        const auto events = peer->take_throws();
        require(events.size() == 3 && events[0].peer == A && events[0].spread == shot.spread &&
                events[0].pose.velocity == shot.pose.velocity && events[1].flying == 0x1fc &&
                events[2].mesh.empty() && !events[2].flying, "host and observer agree on spread and stops");
    }
    require(shooter.take_throws().empty(), "the firing player receives no second volley");

    shot.spread.resize(2);
    require(host.publish_throw(shot), "host may publish a partial observed spread");
    net.flush();
    const auto seen = viewer.take_throws();
    require(seen.size() == 1 && seen[0].peer == Host && seen[0].spread == shot.spread,
            "a partial observation never fabricates the missing pellets");
}

// Deferred projectile creation can straddle the reliable empty-hand update.
void ranged_unequip_ordering() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& shooter = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto bow = std::make_shared<HeldItemAppearance>();
    bow->mesh = "/Game/MadeInAbyss/Items/4389Bow/SK_4389Bow.SK_4389Bow";
    bow->socket = "WeaponSocketL";
    bow->skeletal = true;
    const auto equip = [&](std::uint64_t now, auto item, MapId map = First) {
        auto player = sample(map);
        player.held_item = item;
        shooter.update(player, now);
        host.update(sample(First), now);
        viewer.update(sample(First), now);
        net.flush();
    };
    PlayerThrowEvent shot{};
    shot.id = 1;
    shot.map = First;
    shot.item = 3201;
    shot.mesh = "/Game/MadeInAbyss/Items/3201Arrow/S_3201Arrow.S_3201Arrow";
    shot.pose = sample(First).pose;
    shot.pose.velocity.x = 3000;
    equip(0, bow);
    equip(100, nullptr);
    equip(250, nullptr);
    require(shooter.publish_throw(shot), "a bow launch can follow the transient unequip clear");
    net.flush();
    require(host.take_throws().size() == 1 && viewer.take_throws().size() == 1 &&
            visible(viewer, A) && !visible(viewer, A)->held_item, "one shot without re-equipping a replica");
    ++shot.id;
    require(!shooter.publish_throw(shot), "a stale weapon cannot supply another shot");
    equip(300, bow);
    equip(400, nullptr);
    equip(550, nullptr);
    equip(600, nullptr);
    require(!shooter.publish_throw(shot), "empty frames do not extend the launch window");
    equip(700, bow);
    equip(750, nullptr);
    auto gun = std::make_shared<HeldItemAppearance>(*bow);
    gun->mesh = "/Game/MadeInAbyss/Items/3021Handgun/SK_3021Handgun.SK_3021Handgun";
    equip(775, gun);
    require(!shooter.publish_throw(shot), "a different equipped weapon cancels the old launch");
    equip(800, nullptr);
    require(!shooter.publish_throw(shot), "detaching a gun cannot authorize arrows");
    equip(900, bow);
    equip(950, nullptr);
    equip(960, nullptr, Second);
    equip(970, nullptr);
    require(!shooter.publish_throw(shot), "a return visit cannot inherit launch eligibility");
}

// Queue a whole party's throws without changing the enemy owner or granting items.
void replicates_player_throws() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& sender = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto& other = net.sessions[C];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    here.level = 20;
    auto away = here;
    away.map = Second;
    auto different = here;
    different.campaign = Campaign::hello;
    for (auto& [id, endpoint] : net.sessions) endpoint.update(id == C ? different : here, 0);
    net.flush();

    PlayerThrowEvent flight{};
    flight.id = 1;
    flight.map = First;
    flight.mesh = "/Game/MadeInAbyss/Items/3915InsectBody/S_3915InsectBody.S_3915InsectBody";
    flight.pose = {12, 31, 50, -45, {340, 100, 230}};
    flight.gravity = -980;
    flight.spin[1] = 180;
    flight.item = 3915;
    auto stop = flight;
    stop.mesh.clear();
    auto bad = flight;
    bad.mesh = "/Game/MadeInAbyss/Maps/Title/Title.Title";
    require(!host.publish_throw(bad) && !host.publish_throw(stop), "reject non-item assets and orphan removal");
    bad = flight;
    bad.scale = std::nanf("");
    require(!sender.publish_throw(bad), "reject invalid throw scales");
    require(sender.publish_throw(flight) && !sender.publish_throw(flight) && sender.publish_throw(stop),
            "one guest launch and landing");
    const auto launch = take(sender), end = take(sender);
    require(launch.reliable && end.reliable && end.bytes.size() == 17 && launch.peer == Host && !sender.next_packet(),
            "guest sends only a reliable launch and ID stop to the host");
    deliver(host, A, end);
    deliver(host, 99, launch);
    deliver(viewer, A, launch);
    auto broken = launch;
    broken.reliable = false;
    deliver(host, A, broken);
    broken = launch;
    broken.bytes.push_back(2);
    deliver(host, A, broken);
    broken = launch;
    broken.bytes.pop_back();
    deliver(host, A, broken);
    broken = launch;
    broken.bytes[1] ^= 1;
    deliver(host, A, broken);
    broken = launch;
    broken.bytes[5] ^= 1;
    deliver(host, A, broken);
    require(host.take_throws().empty() && viewer.take_throws().empty() && !host.next_packet(),
            "reject unauthenticated, truncated, stale and malformed item events");
    deliver(host, A, launch);
    deliver(host, A, launch);
    deliver(host, A, end);
    deliver(host, A, end);
    auto relayed = take(host);
    require(relayed.peer == B && relayed.reliable && relayed.bytes.size() == launch.bytes.size() + 12,
            "host stamps the sender and appearance, excluding sender and other campaign");
    deliver(viewer, Host, relayed);
    net.flush();
    for (auto* endpoint : {&host, &viewer}) {
        const auto events = endpoint->take_throws();
        require(events.size() == 2 && events[0].peer == A && events[0].appearance && events[0].mesh == flight.mesh &&
                events[0].pose == flight.pose && events[0].spin == flight.spin && events[1].mesh.empty() &&
                events[0].id == events[1].id && endpoint->take_loot_grants().empty(),
                "authenticated guest throw reaches host and other guest exactly once without a loot award");
    }
    require(sender.take_throws().empty() && other.take_throws().empty(), "no local echo or cross-campaign delivery");
    auto landing = stop;
    landing.landed = true;
    landing.pose.x += 340;
    landing.pitch = 66;
    landing.roll = -45;
    sender.update(here, 150);
    host.update(here, 150);
    landing.id = flight.id = 2;
    require(sender.publish_throw(flight), "guest launches a registered native item");
    auto invalid = landing;
    invalid.item = 3902;
    require(!sender.publish_throw(invalid), "landing cannot substitute a different item");
    invalid = landing;
    invalid.pose.y += 70000.f;
    require(!sender.publish_throw(invalid) && sender.publish_throw(landing) && !sender.publish_throw(landing),
            "one matching landing with bounded displacement");
    net.flush();
    for (auto* endpoint : {&host, &viewer}) {
        const auto arrivals = endpoint->take_throws();
        require(arrivals.size() == 2 && arrivals[0].item == 3915 && arrivals[1].item == arrivals[0].item &&
                arrivals[1].landed && arrivals[1].mesh.empty() && arrivals[1].pose.x == landing.pose.x &&
                arrivals[1].pitch == landing.pitch && arrivals[1].roll == landing.roll,
                "item, authored position and orientation survive the relay");
    }
    require(sender.take_throws().empty(), "the throwing guest receives no duplicate native landing");
    flight.id = 1;
    flight.item = 3901;
    flight.mesh = "/Game/MadeInAbyss/Items/3901Apple/SK_3901Apple.SK_3901Apple";
    flight.skeletal = true;
    require(host.publish_throw(flight) && host.publish_throw(stop), "host skeletal item flight");
    net.flush();
    require(viewer.take_throws().size() == 2 && sender.take_throws().at(0).skeletal && host.take_throws().empty(),
            "host item reaches both guests only");
    flight.id = stop.id = 2;
    auto bounce = stop;
    bounce.bounce = 1;
    bounce.pose.velocity.z = 35;
    require(!host.publish_throw(bounce) && host.publish_throw(flight) && host.publish_throw(bounce) &&
            !host.publish_throw(bounce), "bounce needs a matching active flight and cannot repeat");
    bounce.bounce = MaxThrowBounces + 1;
    require(!host.publish_throw(bounce) && host.publish_throw(stop), "stock bounce count is bounded");
    net.flush();
    auto bounced = viewer.take_throws();
    require(bounced.size() == 3 && bounced[1].bounce == 1 && bounced[1].pose.velocity.z == 35 &&
            bounced[1].mesh.empty() && !bounced.back().bounce, "one compact velocity correction then retirement");
    sender.take_throws();
    host.update(away, 260);
    net.flush();
    flight.id = stop.id = 3;
    require(sender.publish_throw(flight) && sender.publish_throw(stop), "throws still work when host travels");
    net.flush();
    require(host.take_throws().empty() && viewer.take_throws().size() == 2, "host relays between matching guests only");
    sender.update(away, 300);
    net.flush();
    sender.update(here, 400);
    net.flush();
    deliver(host, A, launch);
    deliver(viewer, Host, relayed);
    require(host.take_throws().empty() && viewer.take_throws().empty(), "old guest visit cannot be replayed after travel");

    require(same_stock_name("S_3908fishmeat", "S_3908Fishmeat") &&
            !same_stock_name("S_3908fishmeat", "S_3908Fishmeat2"), "stock mesh identity follows UE4 case rules");
    flight.mesh = "/Game/MadeInAbyss/Items/4364Torch/S_4364Torch.S_4364Torch";
    flight.id = stop.id = 4;
    flight.item = 4364;
    flight.skeletal = false;
    landing.item = flight.item;
    landing.id = flight.id;
    require(sender.publish_throw(flight), "timed stock launch");
    for (const float invalid_seconds : {-1.f, 751.f, std::nanf("")}) {
        landing.remaining = invalid_seconds;
        require(!sender.publish_throw(landing), "invalid device time is rejected without consuming the landing");
    }
    landing.remaining = 23.25f;
    for (const float invalid_duration : {0.f, -1.f, 15.f, 23.25f, 751.f, std::nanf("")}) {
        landing.duration = invalid_duration;
        require(!sender.publish_throw(landing), "expired, unused and mismatched timer pairs cannot start a device");
    }
    landing.duration = 120.f;
    require(sender.publish_throw(landing), "active timer accompanies its matching drop");
    net.flush();
    auto timed = viewer.take_throws();
    require(timed.size() == 2 && timed[1].remaining == landing.remaining &&
            timed[1].duration == landing.duration && timed[1].item == 4364,
            "original duration and remaining time survive the full guest relay");

    Network full{2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    for (auto& pair : full.sessions) pair.second.update(here, 0);
    full.flush();
    auto& relay = full.sessions.at(Host);
    for (auto& [peer, client] : full.sessions) {
        require(client.publish_throw(flight), "all 16 players can launch concurrently");
        if (peer != Host) deliver(relay, peer, take(client));
    }
    for (auto& [peer, client] : full.sessions) {
        require(client.publish_throw(stop), "all 16 players can stop under load");
        if (peer != Host) deliver(relay, peer, take(client));
    }
    ++flight.id;
    ++stop.id;
    require(!relay.publish_throw(flight), "unflushed party burst reserves space for other reliable traffic");
    full.flush();
    for (auto& [peer, client] : full.sessions) {
        const auto events = client.take_throws();
        require(events.size() == MaxGuests * 2, "full party has one launch and one stop from each other player");
        for (const auto& event : events) require(event.peer != peer, "no local echo in party burst");
    }
    require(relay.publish_throw(flight) && relay.publish_throw(stop), "pressure refusal does not consume launch ID");
    full.flush();
    require(full.sessions.at(A).take_throws().size() == 2, "retried flight retires normally");
}

// Projectile visuals use small reliable events and stay within one authenticated world appearance.
void replicates_stock_projectiles() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& viewer = net.sessions[A];
    auto& late = net.sessions[B];
    auto& campaign = net.sessions[C];
    auto here = sample(First, 15, {600, 0, 0});
    here.campaign = Campaign::deep;
    auto away = sample(Second);
    away.campaign = Campaign::deep;
    auto different = here;
    different.campaign = Campaign::hello;
    host.update(here, 0);
    viewer.update(here, 0);
    late.update(away, 0);
    campaign.update(different, 0);
    net.flush();

    StockProjectileSpawn spawn{1, StockProjectileKind::vine_seed, here.pose, 3000};
    StockProjectileStop stop{1, StockProjectileEnd::impact, {40, 12, -47}};
    require(!host.publish_projectile_spawn(First, spawn), "projectiles await the reliable host world baseline");
    host.update_enemies({First, {}}, 0);
    net.flush();
    auto invalid = spawn;
    invalid.lifetime_ms = 3001;
    require(!host.publish_projectile_spawn(First, invalid) && !viewer.publish_projectile_spawn(First, spawn) &&
            !host.publish_projectile_stop(First, stop), "invalid lifetime, guest origin and orphan stop are refused");
    require(host.publish_projectile_spawn(First, spawn) && !host.publish_projectile_spawn(First, spawn) &&
            host.publish_projectile_stop(First, stop) && !host.publish_projectile_stop(First, stop),
            "host queues each phase once for its current viewers");
    const auto start_packet = take(host);
    const auto end_packet = take(host);
    require(start_packet.peer == A && start_packet.reliable && start_packet.bytes.size() == 52 &&
            end_packet.peer == A && end_packet.reliable && end_packet.bytes.size() == 34 && !host.next_packet(),
            "compact reliable start and stop go only to the viewer in the same map and campaign");

    deliver(host, A, start_packet);
    deliver(host, A, end_packet);
    deliver(viewer, B, start_packet);
    deliver(viewer, Host, end_packet);
    deliver(campaign, Host, start_packet);
    for (const std::size_t offset : {1u, 5u, 9u, 21u}) {
        auto malformed = start_packet;
        malformed.bytes[offset] ^= 0x80;
        deliver(viewer, Host, malformed);
    }
    auto malformed = start_packet;
    malformed.reliable = false;
    deliver(viewer, Host, malformed);
    malformed = start_packet;
    malformed.bytes.push_back(0);
    deliver(viewer, Host, malformed);
    require(host.take_projectile_events().empty() && viewer.take_projectile_events().empty() &&
            campaign.take_projectile_events().empty(), "stale epochs, unauthenticated launches and malformed data are ignored");

    deliver(viewer, Host, start_packet);
    deliver(viewer, Host, start_packet);
    deliver(viewer, Host, end_packet);
    deliver(viewer, Host, end_packet);
    deliver(viewer, Host, start_packet);
    auto events = viewer.take_projectile_events();
    const auto* actual_start = events.size() == 2 ? std::get_if<StockProjectileSpawn>(&events[0].event) : nullptr;
    const auto* actual_stop = events.size() == 2 ? std::get_if<StockProjectileStop>(&events[1].event) : nullptr;
    require(actual_start && actual_stop && events[0].map == First && actual_start->id == 1 &&
            actual_start->pose.velocity.x == 600 && actual_start->lifetime_ms == 3000 &&
            actual_stop->kind == StockProjectileEnd::impact && actual_stop->position == stop.position,
            "spawn and impact arrive in order once with the host's measured trajectory and end point");

    spawn.id = stop.id = 2;
    stop.kind = StockProjectileEnd::vanish;
    require(host.publish_projectile_spawn(First, spawn), "a new launch starts independently");
    net.flush();
    late.update(here, 100);
    net.flush(); // Register the new same-map viewer before the host samples its view.
    host.update_enemies({First, {}}, 100);
    net.flush();
    require(host.publish_projectile_stop(First, stop), "a live viewer receives the stock vanish");
    net.flush();
    events = viewer.take_projectile_events();
    require(events.size() == 2 && std::get<StockProjectileStop>(events[1].event).kind == StockProjectileEnd::vanish &&
            late.take_projectile_events().empty(), "joining mid-flight does not create an orphan effect or stop");

    for (std::uint32_t id = 3; id < 3 + MaxStockProjectiles; ++id) {
        spawn.id = id;
        require(host.publish_projectile_spawn(First, spawn), "host admits each launch up to the active limit");
    }
    spawn.id = 60;
    require(!host.publish_projectile_spawn(First, spawn), "host rejects excess active launches without overflowing");
    for (std::uint32_t id = 3; id < 3 + MaxStockProjectiles; ++id) {
        stop.id = id;
        stop.kind = StockProjectileEnd::remove;
        require(host.publish_projectile_stop(First, stop), "queued visuals have room for all quiet removals");
    }
    net.flush();
    events = viewer.take_projectile_events();
    require(events.size() == MaxStockProjectiles * 2 && late.take_projectile_events().size() == events.size() &&
            std::get<StockProjectileStop>(events.back().event).kind == StockProjectileEnd::remove && !host.overflowed(),
            "the party can drain two events per active effect without consuming general session capacity");

    require(host.publish_projectile_spawn(First, spawn), "travel test starts a fresh effect");
    const auto old_world_packet = take(host);
    deliver(viewer, Host, old_world_packet);
    net.flush();
    host.update(away, 200);
    net.flush();
    require(viewer.take_projectile_events().empty(), "host travel clears unconsumed events and active effects");
    viewer.update(std::nullopt, 220);
    late.update(std::nullopt, 220);
    net.flush();
    host.update(here, 280); // The host reopens the empty Deep map before its viewers return.
    viewer.update(here, 290);
    late.update(here, 290);
    net.flush();
    host.update_enemies({First, {}}, 300);
    net.flush();
    deliver(viewer, Host, old_world_packet);
    spawn.id = 1;
    require(host.publish_projectile_spawn(First, spawn), "new host appearance restarts the projectile ID stream");
    net.flush();
    events = viewer.take_projectile_events();
    require(events.size() == 1 && std::get<StockProjectileSpawn>(events[0].event).id == 1,
            "same-map reentry rejects old projectile packets while accepting new ones");

    StockProjectileSpawn strand{2, StockProjectileKind::silkfang_strand, sample(First).pose, 30000, -12.5f};
    auto bad_strand = strand;
    bad_strand.lifetime_ms = 30001;
    require(!host.publish_projectile_spawn(First, bad_strand) && host.publish_projectile_spawn(First, strand),
            "only the Silkfang strand may use the bounded stock 30-second lifetime");
    const auto strand_packet = take(host);
    require(strand_packet.reliable && strand_packet.bytes.size() == 44, "a fixed strand sends its anchor without velocity");
    deliver(viewer, Host, strand_packet);
    net.flush();
    const auto starts = viewer.take_projectile_events();
    const auto* native_strand = starts.size() == 1 ? std::get_if<StockProjectileSpawn>(&starts.front().event) : nullptr;
    require(native_strand && native_strand->kind == StockProjectileKind::silkfang_strand &&
            native_strand->strand_pitch == -12.5f && native_strand->lifetime_ms == 30000,
            "the guest receives the exact fixed strand kind, pitch and lifetime");

    host.update(here, 5000);
    viewer.update(here, 5000);
    require(host.publish_projectile_stop(First, {strand.id, StockProjectileEnd::remove, {0, 12, -47}}),
            "a stock strand can be removed before its deadline and after a seed would expire");
    net.flush();
    const auto stops = viewer.take_projectile_events();
    require(stops.size() == 1 && std::get<StockProjectileStop>(stops.front().event).id == strand.id &&
            std::get<StockProjectileStop>(stops.front().event).kind == StockProjectileEnd::remove,
            "native strand teardown removes only the previously launched effect");

    StockProjectileSpawn bubble{3, StockProjectileKind::croaker_bubble, sample(First, 20, {800, 0, 0}).pose, 1000};
    auto bad_bubble = bubble;
    bad_bubble.lifetime_ms = 1001;
    require(!host.publish_projectile_spawn(First, bad_bubble), "Croaker flight ends before the delayed actor cleanup");
    bad_bubble = bubble;
    bad_bubble.pose.velocity = {};
    require(!host.publish_projectile_spawn(First, bad_bubble), "reject a stopped Croaker bubble");
    bad_bubble.pose.velocity.x = 1001;
    require(!host.publish_projectile_spawn(First, bad_bubble), "reject speeds above ProjectileMovement.MaxSpeed");
    require(host.publish_projectile_spawn(First, bubble) &&
            host.publish_projectile_stop(First, {3, StockProjectileEnd::impact, {12, 24, 48}}),
            "the map owner reports Croaker launch and contact");
    net.flush();
    const auto flight = viewer.take_projectile_events();
    require(flight.size() == 2 &&
            std::get<StockProjectileSpawn>(flight.front().event).kind == StockProjectileKind::croaker_bubble &&
            std::get<StockProjectileStop>(flight.back().event).kind == StockProjectileEnd::impact,
            "Croaker bubble keeps its kind and terminal effect in order");

    std::uint32_t seed_id = 4;
    for (const auto kind : {StockProjectileKind::akatsutsuso_seed, StockProjectileKind::aotsutsuso_seed}) {
        StockProjectileSpawn seed{seed_id, kind, sample(First, 20, {600, 0, 0}).pose, 2667};
        const auto outcome = seed_id == 4 ? StockProjectileEnd::impact : StockProjectileEnd::vanish;
        require(host.publish_projectile_spawn(First, seed) &&
                host.publish_projectile_stop(First, {seed_id, outcome, {15, 24, 32}}),
                "the owner can forward the stock plant's seed and terminal phase");
        net.flush();
        const auto seed_events = viewer.take_projectile_events();
        require(seed_events.size() == 2 && std::get<StockProjectileSpawn>(seed_events.front().event).kind == kind &&
                std::get<StockProjectileStop>(seed_events.back().event).id == seed_id &&
                std::get<StockProjectileStop>(seed_events.back().event).kind == outcome,
                "the guest uses the correct variant for both flight and impact or expiry");
        ++seed_id;
    }

    StockProjectileSpawn arc{seed_id, StockProjectileKind::inbyo_throw, sample(First, 20, {400, 0, 250}).pose, 2700};
    require(!host.publish_projectile_spawn(First, arc), "Inbyo requires stock gravity");
    arc.gravity_z = -980.f;
    require(host.publish_projectile_spawn(First, arc), "Inbyo can throw along a measured ballistic arc");
    const auto arc_packet = take(host);
    require(arc_packet.reliable && arc_packet.bytes.size() == 56, "only curved launches need a gravity field");
    auto truncated = arc_packet;
    truncated.bytes.resize(52);
    deliver(viewer, Host, truncated);
    require(viewer.take_projectile_events().empty(), "a truncated throw cannot consume a valid sequence number");
    deliver(viewer, Host, arc_packet);
    const auto arc_events = viewer.take_projectile_events();
    require(arc_events.size() == 1, "the complete throw reaches its viewer once");
    const auto& arrived = std::get<StockProjectileSpawn>(arc_events.front().event);
    auto point = arrived.pose;
    advance_inbyo_throw(point, arrived.gravity_z, 0.5f);
    require(arrived.kind == arc.kind && std::abs(point.x - arc.pose.x - 200.f) < 0.01f &&
            std::abs(point.z - arc.pose.z - 2.5f) < 0.01f, "stock gravity bends the flight before the native stop");
}

// A natural guest detection is a bounded same-world request carrying only a placement key.
void requests_stock_spawns() {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& off_map = net.sessions[B];
    auto& other_campaign = net.sessions[C];
    auto here = sample(First, 37);
    here.campaign = Campaign::deep;
    auto away = sample(Second);
    away.campaign = Campaign::deep;
    auto different = here;
    different.campaign = Campaign::hello;
    constexpr std::uint64_t Placement = 0x123456789abcdef0ULL;
    host.update(here, 0);
    guest.update(here, 0);
    off_map.update(away, 0);
    other_campaign.update(different, 0);
    net.flush();
    require(!guest.submit_spawn_request(Placement), "spawns require the authenticated host world baseline");
    host.update_enemies({First, {}}, 0);
    net.flush();
    require(!host.submit_spawn_request(Placement) && !guest.submit_spawn_request(0) &&
            !off_map.submit_spawn_request(Placement) && !other_campaign.submit_spawn_request(Placement),
            "only an authorized same-world guest can request a nonzero stock placement");

    require(guest.submit_spawn_request(Placement) && !guest.submit_spawn_request(Placement),
            "repeat guest detections coalesce within the rate window");
    const auto pose = take(guest);
    const auto detection = take(guest);
    require(pose.peer == Host && pose.reliable && detection.peer == Host && detection.reliable &&
            detection.bytes.size() == 25 && !guest.next_packet(),
            "one compact reliable detection follows the authenticated position sample");
    host.update(here, 501);
    deliver(host, A, detection);
    require(host.take_spawn_requests().empty(), "the host rejects requests based on a stale position");
    deliver(host, A, pose);
    auto malformed = detection;
    malformed.reliable = false;
    deliver(host, A, malformed);
    for (const std::size_t offset : {1u, 5u, 9u}) {
        malformed = detection;
        malformed.bytes[offset] ^= 0x80;
        deliver(host, A, malformed);
    }
    malformed = detection;
    malformed.bytes.push_back(1);
    deliver(host, A, malformed);
    deliver(host, B, detection);
    deliver(host, C, detection);
    deliver(host, 99, detection);
    deliver(guest, Host, detection);
    require(host.take_spawn_requests().empty() && guest.take_spawn_requests().empty(),
            "wrong direction, world, lifetime or transport cannot submit a spawn");

    deliver(host, A, detection);
    deliver(host, A, detection);
    const auto received = host.take_spawn_requests();
    require(received.size() == 1 && received.front().peer == A && received.front().map == First &&
            received.front().placement == Placement && received.front().appearance && received.front().claimant.x == 37,
            "the host delivers one exact placement and reconstructs requester identity and position");
    deliver(host, A, detection);
    require(host.take_spawn_requests().empty(), "draining detections does not permit immediate replay");

    for (std::uint64_t index = 1; index <= 4; ++index) {
        auto request = detection;
        request.bytes[17] = static_cast<std::uint8_t>(Placement + index);
        deliver(host, A, request);
    }
    require(host.take_spawn_requests().size() == 3, "host accepts at most four distinct placements per guest per window");
    require(guest.submit_spawn_request(Placement + 1) && guest.submit_spawn_request(Placement + 2) &&
            guest.submit_spawn_request(Placement + 3) && !guest.submit_spawn_request(Placement + 4),
            "the guest also bounds outgoing detections");
    net.flush();

    host.update(here, 1600);
    guest.update(here, 1600);
    require(guest.submit_spawn_request(Placement), "a later stock detection can be retried");
    net.flush();
    host.update(here, 2101);
    require(host.take_spawn_requests().empty(), "queued spawns expire before native dispatch");

    guest.update(here, 2700);
    host.update(here, 2700);
    require(guest.submit_spawn_request(Placement + 1), "a fresh detection can be queued before travel");
    net.flush();
    guest.update(away, 2701);
    net.flush();
    require(host.take_spawn_requests().empty(), "guest travel cancels an already-queued spawn");
}

// Host death pauses claims but leaves the same map's authoritative stock loot visible.
// Repeat the same interactions with the lobby owner and a remote map owner in the death scene.
void continues_interactions_after_death(bool away) {
    Network net{A, B, C};
    auto& host = net.sessions[Host];
    auto& prior = net.sessions[away ? A : Host];
    auto& owner = net.sessions[away ? B : A];
    auto& viewer = net.sessions[C];
    auto here = sample(First, 30);
    here.level = 1;
    here.campaign = Campaign::deep;
    host.update(away ? sample(Second, 55) : here, 0);
    for (auto id : {A, B, C}) net.sessions[id].update(here, 0);
    net.flush();
    const std::string mesh = "/Game/MadeInAbyss/Items/3903SoftMeat/S_3903SoftMeat.S_3903SoftMeat";
    const LootView stock{First, {{41, LootKind::ground, 0, mesh, here.pose, {}, 0, TestPickupReach}}, {5},
                         {gather_placement_key(7, 4205)}};
    prior.update_enemies({First, {}}, 1);
    prior.update_loot(stock);
    net.flush();
    require(viewer.visible_loot().items == stock.items, "loot is shared before the owner dies");
    prior.update(std::nullopt, 50, !away, true);
    if (!away) {
        // Stop immediately after the assignment, before the roster and handoff-ready messages.
        while (host.next_packet() && !owner.enemy_owner_generation()) {
            const auto outgoing = take(host);
            deliver(net.sessions.at(outgoing.peer), Host, outgoing);
        }
        require(owner.enemy_owner_generation() && !owner.local_enemy_owner() &&
                owner.visible_loot().depleted_gathers == stock.depleted_gathers,
                "the incoming owner still sees depleted plants while awaiting its stock roster");
    }
    net.flush();
    require(owner.local_enemy_owner() && viewer.visible_loot().items == stock.items,
            "the last pickup view stays visible during handoff");
    owner.update_enemies({First, {}}, 70);
    owner.update_loot(stock);
    net.flush();
    require(viewer.submit_spawn_request(9834) && viewer.submit_mining_completion({First, 6, 2}) &&
            viewer.submit_loot_claim(41), "stock interactions remain available while the owner retries");
    net.flush();
    const auto claims = owner.take_loot_claims();
    const auto mines = owner.take_mining_completions();
    const auto requests = owner.take_spawn_requests();
    require(requests.size() == 1 && requests.front().peer == C && requests.front().placement == 9834 &&
            mines.size() == 1 && mines.front().peer == C && mines.front().node.index == 6 &&
            claims.size() == 1 && claims.front().peer == C && claims.front().id == 41 &&
            host.take_loot_claims().empty() && host.take_spawn_requests().empty() && host.take_mining_completions().empty(),
            "only the new map owner receives native interaction requests");
    const LootGrant grant{C, First, 41, {{3903, 1, -1}}};
    require(owner.send_loot_grant(grant) && !owner.send_loot_grant(grant), "one owner commits one award");
    owner.update_loot({First, stock.items, {5, 6}});
    net.flush();
    require(viewer.take_loot_grants().size() == 1 && viewer.visible_loot().items.empty() &&
            viewer.visible_loot().depleted_mines.size() == 2 && prior.take_loot_grants().empty(),
            "the claimant gets the award and the successor publishes mining changes");

    if (away) {
        auto extra = stock;
        extra.items.front().id = 42;
        owner.update_loot(extra);
        net.flush();
        require(viewer.submit_loot_claim(42), "a viewer can interact again on the successor's map");
        net.flush();
        require(owner.take_loot_claims().size() == 1 && owner.send_loot_grant({C, First, 42, {{3903, 1, -1}}}),
                "the owner queues one native award just before a second death");
        owner.update(std::nullopt, 90, false, true);
        net.flush();
        const auto grants = viewer.take_loot_grants();
        require(viewer.local_enemy_owner() && grants.size() == 1 && grants.front().id == 42 &&
                viewer.take_loot_grants().empty(), "an earned award survives promotion exactly once");
    }
}

void retains_shared_loot_during_host_death() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& observer = net.sessions[B];
    auto here = sample(First);
    here.level = 1;
    here.campaign = Campaign::deep;
    host.update(here, 0);
    guest.update(here, 0);
    observer.update(here, 0);
    net.flush();

    const std::string mesh = "/Game/MadeInAbyss/Items/3903SoftMeat/S_3903SoftMeat.S_3903SoftMeat";
    const LootVisual earned{41, LootKind::ground, 0, mesh, here.pose, {}, 0, TestPickupReach};
    const LootVisual aborted{42, LootKind::ground, 0, mesh, here.pose, {}, 0, TestPickupReach};
    const LootView stock{First, {earned, aborted}, {5}};
    net.seed_loot_owner();
    host.update_loot(stock);
    net.flush();
    require(guest.submit_loot_claim(41) && guest.submit_loot_claim(42), "both original claims reach the host before death");
    net.flush();
    require(host.take_loot_claims().size() == 2, "only one of the two pending claims committed in the native world");

    host.update(std::nullopt, 1, true);
    host.update_loot({});
    net.flush();
    require(host.host_loot_suspended() && !visible(guest, Host) && guest.visible_loot().items == stock.items &&
            observer.visible_loot().depleted_mines == stock.depleted_mines,
            "verified host death hides the pawn and retains the loot and excavated rocks");
    require(!observer.submit_loot_claim(42) && !observer.submit_mining_completion({First, 6, 3}),
            "guests cannot send new interactions while the host pawn is gone");
    const LootGrant receipt{A, First, 41, {{3903, 1, -1}}};
    require(host.send_loot_grant(receipt) && !host.send_loot_grant(receipt),
            "a native award earned before death can still be queued once");
    net.flush();
    require(guest.take_loot_grants().size() == 1 && observer.take_loot_grants().empty() &&
            guest.visible_loot().items == std::vector<LootVisual>{aborted} &&
            observer.visible_loot().items == std::vector<LootVisual>{aborted},
            "the award survives host absence and removes the source for all viewers");

    host.update(here, 2);
    net.seed_loot_owner(2);
    host.update_loot(stock); // A stale stock snapshot cannot resurrect a committed source.
    net.flush();
    require(!host.host_loot_suspended() && visible(guest, Host) &&
            guest.visible_loot().items == std::vector<LootVisual>{aborted} && guest.submit_loot_claim(42),
            "same-map return retains commits and releases an abandoned request for retry");
    net.flush();
    require(host.take_loot_claims().size() == 1, "the retried claim reaches native authority again");

    host.update(std::nullopt, 3, true);
    require(host.send_loot_grant({A, First, 42, {{3903, 1, -1}}}), "the retiring world can finish an already-earned grant");
    auto away = here;
    away.map = Second;
    away.level = 2;
    host.update(away, 4, true);
    net.flush();
    require(!host.host_loot_suspended() && !guest.visible_loot().map && guest.take_loot_grants().size() == 1,
            "real travel clears the held view after delivering its earned award");

    host.update(here, 5);
    host.update_loot(stock);
    net.flush();
    host.update(std::nullopt, 6, true);
    host.update(std::nullopt, 7);
    net.flush();
    require(!host.host_loot_suspended() && !guest.visible_loot().map, "an ended death hold clears the old map view");
}

} // namespace

// Exercises an optional mod channel without replacing the stock Steam session protocol.
void mod_channel_transport() {
    Network net{A, B, C};
    auto table_map = sample(First, 55);
    table_map.level = 6;
    table_map.campaign = Campaign::deep;
    auto different_campaign = table_map;
    different_campaign.campaign = Campaign::hello;
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& legacy = net.sessions[B];
    auto& other = net.sessions[C];
    host.update(table_map, 1);
    guest.update(table_map, 1);
    legacy.update(table_map, 1);
    other.update(different_campaign, 1);
    net.flush();
    host.set_mod_channels({TableChannel});
    require(host.mod_channel_status(TableChannel).ready, "host can open a table before other players join it");
    guest.set_mod_channels({TableChannel});
    other.set_mod_channels({TableChannel});
    require(!guest.mod_channel_status(TableChannel).ready, "guest cannot act before authenticated host acknowledgement");
    net.flush();

    const auto admitted = host.take_mod_channel_events(TableChannel);
    require(admitted.size() == 1 && admitted.front().kind == ModChannelEventKind::ready && admitted.front().peer == A &&
            admitted.front().appearance != 0, "only bridge-enabled same-campaign guest negotiates an appearance");
    require(guest.mod_channel_status(TableChannel).ready && guest.take_mod_channel_events(TableChannel).size() == 1 &&
            !legacy.mod_channel_status(TableChannel).ready && !other.mod_channel_status(TableChannel).ready,
            "same-campaign acknowledgement enables the mod channel without changing the stock lobby");
    require(peer_pose(legacy, A).x == 55, "stock movement remains available to a legacy endpoint");
    const auto host_appearance = guest.mod_channel_status(TableChannel).host_appearance;
    require(host.send_mod_channel(TableChannel, B, admitted.front().appearance, ModChannelEventKind::snapshot, "testing") ==
                ModChannelSendResult::discard &&
            guest.send_mod_channel(TableChannel, Host, host_appearance, ModChannelEventKind::snapshot, "testing") ==
                ModChannelSendResult::discard &&
            guest.send_mod_channel(TableChannel, Host, host_appearance, ModChannelEventKind::intent, "bad\npayload") ==
                ModChannelSendResult::discard &&
            guest.send_mod_channel(TableChannel, Host, host_appearance, ModChannelEventKind::intent, std::string_view{"x\0y", 3}) ==
                ModChannelSendResult::discard &&
            guest.send_mod_channel(TableChannel, Host, host_appearance, ModChannelEventKind::intent,
                                   std::string(MaxModChannelPayload + 1, 'x')) == ModChannelSendResult::discard,
            "directions, eligibility and payload are bounded");

    host.update(table_map, 1000);
    guest.update(table_map, 1000);
    require(guest.send_mod_channel(TableChannel, Host, host_appearance, ModChannelEventKind::intent, "sit") == ModChannelSendResult::queued,
            "guest intent queues behind fresh stationary pose");
    const auto pose = take(guest);
    const auto intent = take(guest);
    deliver(host, B, intent);
    deliver(host, A, intent);
    auto unreliable = intent;
    unreliable.reliable = false;
    deliver(host, A, pose);
    deliver(host, A, unreliable);
    require(host.take_mod_channel_events(TableChannel).empty(), "stale pose, unnegotiated or unreliable intents are rejected");
    deliver(host, A, intent);
    const auto intents = host.take_mod_channel_events(TableChannel);
    require(intents.size() == 1 && intents.front().peer == A && intents.front().appearance == admitted.front().appearance &&
            intents.front().pose.x == 55 && intents.front().payload == "sit", "host attaches authenticated sender and measured pose");
    require(!host.next_packet(), "a stationary contact does not forward another pose to observers");
    for (const auto* command : {"again", "stay"}) {
        require(guest.send_mod_channel(TableChannel, Host, host_appearance, ModChannelEventKind::intent, command) ==
                    ModChannelSendResult::queued, "two valid intents share one position");
    }
    require(take(guest).bytes.size() == 35, "one fresh position starts the interaction batch");
    require(take(guest).bytes.size() > 35 && take(guest).bytes.size() > 35 && !guest.next_packet(),
            "a batch of two intents has exactly one pose");

    const std::string table_snapshot(MaxModChannelPayload, 'x');
    require(host.send_mod_channel(TableChannel, A, admitted.front().appearance, ModChannelEventKind::snapshot,
                                  table_snapshot) == ModChannelSendResult::queued,
            "snapshot queues for its negotiated guest");
    net.flush();
    const auto snapshots = guest.take_mod_channel_events(TableChannel);
    require(snapshots.size() == 1 && snapshots.front().kind == ModChannelEventKind::snapshot && snapshots.front().peer == Host &&
            snapshots.front().payload == table_snapshot && legacy.take_mod_channel_events(TableChannel).empty(),
            "only targeted guest consumes table state from its host");

    auto different_level = table_map;
    ++different_level.level;
    other.update(different_level, 1025);
    net.flush();
    other.set_mod_channels({TableChannel});
    net.flush();
    require(!other.mod_channel_status(TableChannel).ready && host.take_mod_channel_events(TableChannel).empty(),
            "matching map and campaign cannot bypass the stock level check");

    auto outside = table_map;
    outside.map = Second;
    outside.level = 61;
    guest.update(outside, 1050);
    guest.set_mod_channels({TableChannel});
    net.flush();
    host.set_mod_channels({TableChannel});
    deliver(host, A, intent);
    const auto departed = host.take_mod_channel_events(TableChannel);
    require(departed.size() == 1 && departed.front().kind == ModChannelEventKind::left &&
            departed.front().appearance == admitted.front().appearance && !guest.mod_channel_status(TableChannel).ready,
            "travel retires the previous seat and stale intents cannot reacquire it");

    guest.update(table_map, 1100);
    net.flush();
    guest.set_mod_channels({TableChannel});
    net.flush();
    const auto readmitted = host.take_mod_channel_events(TableChannel);
    require(readmitted.size() == 1 && readmitted.front().appearance != admitted.front().appearance,
            "returning to the table map requires a new lease");
    host.on_peer_left(A);
    host.set_mod_channels({TableChannel});
    const auto disconnected = host.take_mod_channel_events(TableChannel);
    require(disconnected.size() == 1 && disconnected.front().kind == ModChannelEventKind::left &&
            disconnected.front().appearance == readmitted.front().appearance,
            "disconnect retires the current appearance");

    guest.update(table_map, 7500);
    guest.set_mod_channels({TableChannel});
    require(!guest.mod_channel_status(TableChannel).ready, "a departed bridge loses its lease even before the next stock visibility update");
}

void mod_channel_mailbox_backpressure() {
    Network net{A};
    auto table_map = sample(First, 55);
    table_map.level = 6;
    table_map.campaign = Campaign::deep;
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    host.update(table_map, 1);
    guest.update(table_map, 1);
    net.flush();
    ModChannelMailbox mailbox;
    const auto channel = mailbox.open(TableChannel);
    require(channel, "host opens the table channel");
    mailbox.pump(host);
    guest.set_mod_channels({TableChannel});
    net.flush();
    mailbox.pump(host);
    const auto admitted = mailbox.poll(channel);
    require(admitted && admitted->kind == ModChannelEventKind::ready && guest.mod_channel_status(TableChannel).ready,
            "host mailbox tracks a negotiated appearance");
    guest.take_mod_channel_events(TableChannel);

    const auto fill_outbox = [&] {
        auto result = ModChannelSendResult::queued;
        for (std::size_t count = 0; count < 4000 && result == ModChannelSendResult::queued; ++count) {
            result = host.send_mod_channel(TableChannel, A, admitted->appearance, ModChannelEventKind::snapshot, "filler");
        }
        require(result == ModChannelSendResult::retry && !host.overflowed(), "a full stock outbox reports temporary capacity");
    };

    fill_outbox();
    require(mailbox.send(channel, A, ModChannelEventKind::snapshot, "retained"), "mailbox accepted one reliable snapshot");
    mailbox.pump(host);
    net.flush();
    guest.take_mod_channel_events(TableChannel);
    mailbox.pump(host);
    net.flush();
    const auto retained = guest.take_mod_channel_events(TableChannel);
    require(retained.size() == 1 && retained.front().payload == "retained", "mailbox retries a snapshot after stock capacity frees");

    fill_outbox();
    require(mailbox.send(channel, A, ModChannelEventKind::snapshot, "stale"), "mailbox accepted snapshot for active appearance");
    mailbox.pump(host);
    auto away = table_map;
    away.map = Second;
    guest.update(away, 2);
    guest.set_mod_channels({TableChannel});
    while (guest.next_packet()) deliver(host, A, take(guest));
    mailbox.pump(host);
    const auto left = mailbox.poll(channel);
    require(!host.overflowed() && left && left->kind == ModChannelEventKind::left &&
            !mailbox.send(channel, A, ModChannelEventKind::snapshot, "no seat"),
            "stock map changes remain available under mod-channel pressure and retire the departed lease");
    net.flush();

    guest.update(table_map, 3);
    net.flush();
    guest.set_mod_channels({TableChannel});
    net.flush();
    mailbox.pump(host);
    const auto returned = mailbox.poll(channel);
    require(returned && returned->kind == ModChannelEventKind::ready && returned->appearance != admitted->appearance,
            "returning guest negotiates a new appearance");
    guest.take_mod_channel_events(TableChannel);
    require(mailbox.send(channel, A, ModChannelEventKind::snapshot, "new visit"), "mailbox can use the new validated route");
    mailbox.pump(host);
    net.flush();
    const auto fresh = guest.take_mod_channel_events(TableChannel);
    require(fresh.size() == 1 && fresh.front().payload == "new visit", "stale backlog cannot cross into another appearance");
}

// Exercises independent mailboxes, exact version matching, and closing one channel.
void mod_channel_isolation() {
    Network net{A, B};
    auto player = sample(First, 55);
    player.level = 6;
    player.campaign = Campaign::deep;
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& incompatible = net.sessions[B];
    for (auto& [peer, session] : net.sessions) session.update(player, 1);
    net.flush();

    ModChannelMailbox host_mailbox;
    ModChannelMailbox guest_mailbox;
    const auto host_table = host_mailbox.open(TableChannel, 1);
    const auto host_chat = host_mailbox.open(ChatChannel, 2);
    const auto guest_table = guest_mailbox.open(TableChannel);
    const auto guest_chat = guest_mailbox.open(ChatChannel);
    require(host_table && host_chat && guest_table && guest_chat,
            "two installed mods can register on the same endpoints");
    const ModChannelKey other_table_version{TableChannel.name, 2};
    require(!host_mailbox.open(TableChannel, 2) && !host_mailbox.open(other_table_version, 2),
            "a different local mod cannot take over an occupied namespace");
    host_mailbox.pump(host);
    guest_mailbox.pump(guest);
    incompatible.set_mod_channels({other_table_version});
    net.flush();
    host_mailbox.pump(host);
    guest_mailbox.pump(guest);
    const auto table_ready = host_mailbox.poll(host_table);
    const auto chat_ready = host_mailbox.poll(host_chat);
    require(table_ready && table_ready->kind == ModChannelEventKind::ready && table_ready->peer == A &&
            chat_ready && chat_ready->kind == ModChannelEventKind::ready && chat_ready->peer == A &&
            !host_mailbox.poll(host_table) && !incompatible.mod_channel_status(other_table_version).ready,
            "a second channel negotiates independently and a different version gets no route");
    require(guest_mailbox.poll(guest_table).has_value() && guest_mailbox.poll(guest_chat).has_value(),
            "the guest receives capabilities only on its registered channels");

    require(guest_mailbox.send(guest_table, Host, ModChannelEventKind::intent, "sit"),
            "an intent enters the table channel");
    guest_mailbox.pump(guest);
    deliver(host, A, take(guest)); // Fresh stock pose.
    const auto previous_intent = take(guest);
    deliver(host, A, previous_intent);
    host_mailbox.pump(host);
    const auto intent = host_mailbox.poll(host_table);
    require(intent && intent->kind == ModChannelEventKind::intent && intent->payload == "sit" &&
            !host_mailbox.poll(host_chat), "the other mod cannot read a table intent");

    require(host_mailbox.send(host_table, A, ModChannelEventKind::snapshot, "queued table state"),
            "the table can queue a response");
    host_mailbox.close(host_table);
    require(!host_mailbox.send(host_table, A, ModChannelEventKind::snapshot, "closed table state") &&
            host_mailbox.send(host_chat, A, ModChannelEventKind::snapshot, "chat state"),
            "closing the table leaves the other channel ready");
    host_mailbox.pump(host);
    net.flush();
    guest_mailbox.pump(guest);
    const auto chat = guest_mailbox.poll(guest_chat);
    const auto table = guest_mailbox.poll(guest_table);
    require(chat && chat->kind == ModChannelEventKind::snapshot && chat->payload == "chat state" &&
            (!table || table->kind == ModChannelEventKind::left),
            "only the still-open channel sends its queued response");

    const auto reopened = host_mailbox.open(TableChannel, 1);
    require(reopened && reopened != host_table, "reopening a channel issues a fresh local handle");
    host_mailbox.pump(host);
    net.flush();
    host_mailbox.pump(host);
    guest_mailbox.pump(guest);
    const auto new_table = host_mailbox.poll(reopened);
    require(new_table && new_table->kind == ModChannelEventKind::ready &&
            new_table->appearance == table_ready->appearance,
            "a reopened channel negotiates within the same map appearance");
    deliver(host, A, previous_intent);
    require(guest_mailbox.send(guest_table, Host, ModChannelEventKind::intent, "new sit"),
            "the guest can act in the reopened channel");
    guest_mailbox.pump(guest);
    net.flush();
    host_mailbox.pump(host);
    const auto new_intent = host_mailbox.poll(reopened);
    require(new_intent && new_intent->kind == ModChannelEventKind::intent && new_intent->payload == "new sit" &&
            !host_mailbox.poll(reopened), "the reopened channel rejects traffic from its retired generation");
}

// Use a supported Deep map so the real checkpoint and enemy-ownership paths participate.
LocalPlayer guard_player(float x) {
    auto player = sample(First, x);
    player.campaign = Campaign::deep;
    player.level = 1;
    player.health = PlayerHealth{85.f, 100.f};
    player.vitals = PlayerVitals{player.health->current, 64.f, 77.f};
    return player;
}

std::optional<RemotePlayer> guarding(const Session& session, PeerId owner) {
    for (const auto& party : session.orphaned_parties()) if (party.peer == owner) return party;
    return {};
}

// The parent can survive a transfer. Its temporary copies never own a placement.
void pending_wolf_details_before_retry() {
    for (const auto delivered : {1, 2, 3}) {
        Network net{A, B};
        auto& host = net.sessions[Host];
        auto& owner = net.sessions[A];
        auto& survivor = net.sessions[B];
        auto away = guard_player(0);
        away.map = Second;
        auto here = guard_player(0);
        host.update(away, 0);
        owner.update(here, 0);
        net.flush();
        survivor.update(here, 10);
        net.flush();
        require(owner.local_enemy_owner(), "first guest simulates the separate map");

        const std::string mesh = "/Game/MadeInAbyss/Enemies/1270Wolf/Meshes/SK_1270_Body.SK_1270_Body";
        EnemyView view{First, {{1, mesh, here.pose, {99, 100}}, {2, mesh, here.pose, {100, 100}}}};
        view.enemies.front().spawn_anchor = std::make_shared<EnemySpawnAnchor>(EnemySpawnAnchor{
            "/Game/MadeInAbyss/Maps/37/Enemies/M37_Enemies_D.M37_Enemies_D:PersistentLevel.Spawn_Wolf_B",
            "/Game/MadeInAbyss/Enemies/1270Wolf/AI/BP_1270Wolf.BP_1270Wolf_C", here.pose, here.pose, 0, 0, 1274});
        auto skin = std::make_shared<EnemyPresentation>();
        skin->material_id = 1272;
        view.enemies.back().presentation = skin;
        owner.update_enemies(view, 50);
        // Withdraw after the roster, after its parent anchor, or after both details.
        for (int i = 0; i < delivered; ++i) {
            auto packet = take(owner);
            deliver(host, A, packet);
            if (i == 1) {
                packet.bytes.back() = 0xff; // A negative override cannot replace the valid anchor.
                deliver(host, A, packet);
                packet.bytes.pop_back();
                deliver(host, A, packet);
            }
        }
        owner.update(std::nullopt, 85, false, true, true);
        net.flush();
        const auto& seed = survivor.enemy_restore_seed().enemies;
        require(survivor.local_enemy_owner() && seed.size() == 1 && seed[0].id == 1 &&
                seed[0].spawn_anchor && seed[0].spawn_anchor->status_id == 1274 && seed[0].health.current == 99,
                "a pending description must never turn a wolf copy into a second survivor");
    }
}

// Companions use the same compact speed axis as players, including host-controlled guest seats.
void shares_native_supporter_stride() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto party = guard_player(10);
    auto& row = party.companions[0];
    row = companion(2, 9, 50);
    row.capsule = CompanionCapsule{35.f, 62.f, {0.f, 0.f, 62.f}};
    row.pose.velocity.z = 90.f;
    row.pose.stride.speed = 0.75f;
    host.update(guard_player(0), 0);
    owner.update(party, 0);
    viewer.update(guard_player(20), 0);
    net.flush();
    require(std::abs(visible(viewer, A)->companions[0].pose.stride.speed - 0.75f) < 0.003f,
            "a vertical-only supporter has its native blend on the initial reliable pose");
    row.pose.stride.speed = 0.f;
    owner.update(party, 50);
    net.flush();
    const auto stopped = visible(viewer, A)->companions[0].pose;
    require(stopped.stride.speed == 0 && stopped.velocity.z == 90.f,
            "a native zero scale reaches spectators even at unchanged nonzero velocity");

    host.update_enemies({First, {}}, 50);
    net.flush();
    require(owner.remote_enemy_owner() == Host, "the host is the confirmed map simulator");
    SupportMessage state{};
    state.peer = A;
    state.map = First;
    state.appearance = visible(host, A)->appearance;
    state.id = row.stock_id;
    state.instance = row.instance;
    state.token = 12;
    state.phase = SupportPhase::state;
    state.pose = row.pose;
    state.pose.stride.speed = 0.25f;
    state.hp = 80.f;
    require(host.send_support(state), "a living guest's host-owned native slot can send state");
    net.flush();
    const auto inbox = owner.take_support();
    require(inbox.size() == 1 && std::abs(inbox[0].pose.stride.speed - 0.25f) < 0.003f &&
            inbox[0].pose.velocity.z == 90.f, "live supporter state preserves host movement scale");
    state.hp = 0.f;
    state.hidden = true;
    require(host.send_support(state), "host confirms its active supporter's defeat");
    net.flush();
    owner.update(std::nullopt, 100, false, false, true);
    net.flush();
    require(host.orphaned_parties().empty() && viewer.orphaned_parties().empty(),
            "simultaneous owner death cannot reuse a parked original as a living guard");
}

void transfers_supporter_recovery() {
    Network net{A};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto party = guard_player(10);
    auto& row = party.companions[0];
    row = companion(2, 9, 50);
    row.capsule = CompanionCapsule{35.f, 62.f, {0.f, 0.f, 62.f}};
    host.update(guard_player(0), 0);
    owner.update(party, 0);
    net.flush();
    host.update_enemies({First, {}}, 50);
    net.flush();
    SupportMessage state{};
    state.peer = A;
    state.map = First;
    state.appearance = visible(host, A)->appearance;
    state.id = row.stock_id;
    state.instance = row.instance;
    state.token = 20;
    state.phase = SupportPhase::state;
    state.pose = row.pose;
    state.hidden = true;
    state.resurrection_timer = 12.75f;
    require(host.send_support(state), "host can hand back a defeated supporter's remaining wait");
    auto packet = take(host);
    auto truncated = packet;
    truncated.bytes.resize(truncated.bytes.size() - 2);
    deliver(owner, Host, truncated);
    require(owner.take_support().empty(), "an incomplete timer cannot arm a recovery or consume a serial");
    deliver(owner, Host, packet);
    auto inbox = owner.take_support();
    require(inbox.size() == 1 && inbox[0].hp == 0.f && inbox[0].hidden && inbox[0].resurrection_timer == 12.75f,
            "confirmed native recovery keeps the fractional remaining time");
    state.resurrection_timer = -1.f;
    require(!host.send_support(state), "a negative supporter recovery timer is invalid");
    state.resurrection_timer = 0.f;
    state.hp = 50.f;
    require(!host.send_support(state), "a living supporter cannot announce a recovery");
    state.hp = 0.f;
    require(host.send_support(state), "zero is a real timer when the stock reappearance is waiting for a safe location");
    net.flush();
    inbox = owner.take_support();
    require(inbox.size() == 1 && inbox[0].resurrection_timer == 0.f, "zero never restarts the full recovery wait");
    state.hidden = false;
    require(!host.send_support(state), "the visible death montage does not own the recovery timer");
    state.resurrection_timer.reset();
    state.hp = 80.f;
    require(host.send_support(state), "the recovered supporter returns to ordinary state frames");
    net.flush();
    inbox = owner.take_support();
    require(inbox.size() == 1 && inbox[0].hp == 80.f && !inbox[0].resurrection_timer,
            "a later living state clears the confirmed wait");
}

// Exercise both a lobby-host death and the death of a normal guest with two surviving players.
void companions_guard_survivors(PeerId fallen) {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& victim = net.sessions[fallen];
    auto& observer = net.sessions[B];
    auto owner = guard_player(5);
    owner.companions[0] = companion(2, 9, 20);
    owner.companions[2] = companion(1, 28, 40);
    for (auto& [peer, session] : net.sessions) session.update(peer == fallen ? owner : guard_player(0), 0);
    net.flush();
    const auto original = visible(observer, fallen);
    require(original && original->companions[0].stock_id == 2, "party exists before its owner dies");
    const bool owns = victim.local_enemy_owner();
    victim.update(std::nullopt, 200, false, owns, true);
    net.flush();
    for (auto& [peer, session] : net.sessions) {
        if (peer == fallen) continue;
        const auto hp = health_of(session, fallen);
        const auto party = guarding(session, fallen);
        require(hp && hp->current == 0 && hp->maximum == 100 && !visible(session, fallen),
                "final death zeros the owner's HUD before retiring the pawn");
        require(party && !party->combat_alive && party->appearance == original->appearance &&
                party->companions[0].instance == 9 && party->companions[2].instance == 28 &&
                !party->companions[1].stock_id, "the same sparse guard roster remains with both survivors");
    }
    require(victim.orphaned_parties().empty(), "owner never receives a guard copy of its own party");
    auto& simulator = fallen == Host ? net.sessions[A] : host;
    require(simulator.local_enemy_owner(), "a living map owner simulates the remaining companions");
    auto parties = simulator.orphaned_parties();
    require(parties.size() == 1, "one guard party per dead owner");
    auto& guard = parties.front().companions[0];
    guard.pose.x = 130;
    guard.pose.velocity.x = 150.f;
    guard.pose.stride.speed = 0.6f;
    auto action = std::make_shared<ActionAnimation>();
    action->asset = "/Game/MadeInAbyss/Characters/Test/Animations/A_Attack.A_Attack";
    action->instance = 7;
    action->clip_end = 1.f;
    guard.action_animation = action;
    simulator.update_guards(parties);
    net.flush();
    auto moving = guarding(observer, fallen);
    require(moving && std::abs(moving->companions[0].pose.stride.speed - 0.6f) < 0.003f &&
            moving->companions[0].pose.x == 130 && moving->companions[0].action_animation &&
            moving->companions[0].action_animation->instance == 7, "simulator motion and attack reach the other survivor");
    auto elsewhere = guard_player(0);
    elsewhere.map = Second;
    elsewhere.level = 2;
    observer.update(elsewhere, 300);
    net.flush();
    require(observer.orphaned_parties().empty(), "different maps never see a stale guard party");
    observer.update(guard_player(0), 400);
    net.flush();
    const auto rejoined = guarding(observer, fallen);
    require(rejoined && rejoined->companions[0].pose.x == 130 && rejoined->companions[2].instance == 28,
            "a rejoining observer receives the current party baseline");
    owner.health = PlayerHealth{100, 100};
    victim.update(owner, 500);
    net.flush();
    const auto returned = visible(observer, fallen);
    require(returned && returned->appearance != original->appearance && returned->companions[0].instance == 9 &&
            health_of(observer, fallen) == owner.health && observer.orphaned_parties().empty() &&
            simulator.orphaned_parties().empty(), "respawn returns companions to their owner without duplicates");
    simulator.update_guards(parties);
    net.flush();
    require(observer.orphaned_parties().empty() && visible(observer, fallen)->companions[0].pose.x == 20,
            "obsolete guard motion cannot replace the restored owner's party");
    victim.update(std::nullopt, 600, false, victim.local_enemy_owner(), true);
    net.flush();
    require(guarding(observer, fallen).has_value(), "a second death creates a fresh guard lease");
    if (fallen == Host) observer.on_peer_left(Host);
    else host.on_peer_left(fallen);
    net.flush();
    require(observer.orphaned_parties().empty(), "disconnect releases guards even before the owner respawns");
}

// Withdraw a party's owner before an observer's queued companion baseline has drained.
void guard_survives_pending_baseline(PeerId fallen, bool pending_at_sender = false) {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& victim = net.sessions[fallen];
    auto& observer = net.sessions[B];
    auto owner = guard_player(10);
    for (auto& [peer, session] : net.sessions) session.update(owner, 0);
    net.flush();
    owner.companions[1] = companion(2, 35, 40);
    victim.update(owner, 100);
    if (fallen != Host && !pending_at_sender) while (victim.next_packet()) deliver(host, fallen, take(victim));
    const auto before = visible(observer, fallen);
    require((pending_at_sender ? victim : host).next_packet() && before && !before->companions[1].stock_id,
            "the changed companion has not reached the observer yet");
    victim.update(std::nullopt, 200, false, victim.local_enemy_owner(), true);
    if (fallen != Host) while (victim.next_packet()) deliver(host, fallen, take(victim));
    net.flush();
    const auto party = guarding(observer, fallen);
    require(party && party->companions[1].instance == 35 && party->companions[1].assets &&
            party->companions[1].pose.x == 40 && !visible(observer, fallen),
            "retiring the owner cannot discard the queued guard baseline");
}

// Admission can finish while a host or guest is already at the stock defeat screen.
void admission_respects_death() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& guest = net.sessions[A];
    auto& observer = net.sessions[B];
    const auto checkpoint = [&](PeerId who) -> std::optional<PlayerCheckpoint> {
        for (const auto& [peer, point] : host.checkpoints()) if (peer == who) return point;
        return {};
    };
    host.update(guard_player(0), 0, false, false, true);
    guest.update(guard_player(40), 0, false, false, true);
    observer.update(guard_player(80), 0);
    net.flush();
    require(!checkpoint(Host) && !checkpoint(A) && checkpoint(B),
            "a dead host or guest cannot seed a checkpoint during admission");
    require(!visible(observer, Host) && !visible(observer, A) &&
            health_of(observer, Host) && health_of(observer, Host)->current == 0 &&
            health_of(observer, A) && health_of(observer, A)->current == 0,
            "late admission reports zero HP without publishing a dead pawn");
    guest.update(guard_player(125), 600, false, false, true);
    require(!guest.next_packet(), "a stale pawn cannot send movement during the stock death sequence");
    net.flush();
    require(!checkpoint(A), "a stale pawn cannot seed a position or vitals during admission");
    guest.update(guard_player(125), 800);
    host.update(guard_player(0), 800);
    net.flush();
    const auto recovered = checkpoint(A);
    require(checkpoint(Host) && recovered && recovered->pose.x == 125 && recovered->vitals &&
            recovered->vitals->health == 85, "stationary living players resume checkpointing after recovery");
    auto away = guard_player(950);
    away.health->current = 0;
    away.map = Second;
    away.level = 2;
    guest.update(away, 2000);
    net.flush();
    const auto retained = checkpoint(A);
    require(retained && retained->map == First && retained->pose.x == 125 && retained->vitals &&
            retained->vitals->health == 85, "a zero-HP second-map entry preserves the previous living checkpoint");
    away.health->current = 85;
    guest.update(away, 2050, false, guest.local_enemy_owner(), true);
    guest.update(away, 2080, false, false, true);
    net.flush();
    require(checkpoint(A) && checkpoint(A)->map == First && !visible(host, A) &&
            health_of(host, A) && health_of(host, A)->current == 0,
            "a stale positive pawn sample cannot republish a confirmed dead guest during retry");
}

// Runs the focused multiplayer protocol and routing checks.
void seasonal_hats() {
    using namespace abyss::festive;
    const auto brim = fit({20.4f,19,0}, true);
    require(brim.x == 20.4f && std::abs(brim.y-15.2f)<.001f && fit({20.4f,19,0},false).y == 19,
            "NPC hats narrow around the brim without shifting their seat or changing player hats");
    static_assert(!in_season(2024,11,27) && in_season(2024,11,28));
    static_assert(!in_season(2029,11,21) && in_season(2029,11,22));
    static_assert(in_season(2026,12,31) && in_season(2027,1,1) && !in_season(2027,1,2));
    Network net{A};
    auto& host=net.sessions[Host];
    auto& guest=net.sessions[A];
    net.flush();
    guest.set_festive_hats(true);
    require(!guest.festive_hats(), "guest cannot enable holiday effects");
    host.set_festive_hats(true);
    const auto on=take(host);
    deliver(guest,B,on);
    require(!guest.festive_hats(), "only the host publishes seasonal state");
    deliver(guest,Host,on);
    net.sessions[B].reset(SessionRole::guest,B);
    net.sessions[B].on_peer_joined(Host);
    host.on_peer_joined(B);
    net.flush();
    require(guest.festive_hats() && net.sessions[B].festive_hats(), "late arrivals match the host calendar");
    host.set_festive_hats(false);
    net.flush();
    deliver(guest,Host,on);
    require(!guest.festive_hats() && !net.sessions[B].festive_hats(), "old packets cannot bring hats back");

    constexpr Vec up{0,0,1}, forward{1,0,0}, right{0,1,0};
    for (unsigned i=0; i<MaxPlayers; ++i) {
        for (unsigned j=0; j<i; ++j) require(lean(i)!=lean(j),"unique lean for each visible player");
    }
    Drape hat;
    auto frame=[&](float x,int n) {
        return hat.step({x,0,0},up,forward,right,0,1000+16*n);
    };
    Fold rest;
    for(int i=0;i<=120;++i) rest=frame(0,i);
    require(std::abs(rest.tip.z)>12.f && rest.tip.x<rest.bend.x, "tip hangs to the side under gravity");
    Fold start, braking, stop;
    for (int i=121;i<=150;++i) {
        const auto f=frame((i-120)*5.f,i);
        if (i==125) start=f;
        if (i==150) braking=f;
    }
    for(int i=151;i<=240;++i) {
        const auto f=frame(150,i);
        if (i==155) stop=f;
    }
    require(start.tip.y<rest.tip.y-8 && stop.tip.y>braking.tip.y+3, "inertia on acceleration and braking");
    require(start.bend.y<rest.bend.y && start.bend.y>start.tip.y, "fabric follows with less lag than pom");
    const auto settled=frame(150,241);
    require(settled.change(rest)>100.f, "a loose fold stays where it landed instead of snapping back");
    for (int i=242;i<=300;++i) frame(150,i);
    const auto still=frame(150,301);
    require(still.change(settled)<.05f, "loose fabric settles without continuous drift");
    const auto turn=hat.step({150,0,0},up,right,forward*(-1),0,1000+16*302);
    require(turn.change(still)>5.f,"turning in place swings the hat");
    const auto warp=frame(700,303);
    require(hat.bendSpeed.dot(hat.bendSpeed)==0 && hat.tipSpeed.dot(hat.tipSpeed)==0 &&
            std::isfinite(warp.tip.dot(warp.tip)), "a teleport clears motion in both links");
    for (int part=0;part<3;++part) {
        int count=0;
        surface(part,start,[&](Vec point,Vec normal){
            ++count;
            require(std::isfinite(point.dot(point)) && std::abs(normal.dot(normal)-1)<.001f, "hat vertex is finite with unit normal");
        });
        require(count==Sides*(part==0 ? 15 : 11), "mesh buffer size matches fixed topology");
    }
}

static void player_gestures() {
    Network net{A, B};
    auto player = sample(First);
    net.sessions[Host].update(player, 0);
    net.sessions[B].update(sample(Second), 0);
    net.flush();
    unsigned number{};
    for (auto& gesture : PlayerGestures) {
        auto action = std::make_shared<ActionAnimation>();
        action->asset = gesture.asset;
        action->instance = ++number;
        action->play_rate = 1;
        action->clip_end = 3;
        player.action_animation = action;
        net.sessions[A].update(player, number * 100);
        net.flush();
        const auto mirror = visible(net.sessions[Host], A);
        require(mirror && mirror->action_animation && mirror->action_animation->asset == gesture.asset,
                "Authenticated player gesture reaches current map");
        require(!visible(net.sessions[B], A), "No gesture on another map");
    }
    for (bool loop : {true, false}) {
        auto bad = std::make_shared<ActionAnimation>(*player.action_animation);
        bad->instance = ++number;
        bad->looping = loop;
        if (!loop) bad->asset = "/Game/AbyssMultiplayer/Emotes/A_Unknown.A_Unknown";
        player.action_animation = bad;
        net.sessions[A].update(player, number * 100);
        net.flush();
        const auto mirror = visible(net.sessions[Host], A);
        require(mirror && (!mirror->action_animation || mirror->action_animation->instance != number),
                "Unknown and looping gestures are rejected");
    }
}

static void lobby_chat() {
    Network net{A, B};
    auto& host = net.sessions.at(Host);
    auto& a = net.sessions.at(A);
    auto& b = net.sessions.at(B);
    require(!a.send_chat(L"early"), "No chat before admission");
    net.flush();
    host.update(sample(First), 100);
    a.update(sample(Second), 100);
    b.update(sample(First), 100);
    net.flush();
    require(!host.send_chat(L"  ") && !a.send_chat(L"first\nsecond") &&
            !a.send_chat(L"hidden\u202e") && !b.send_chat(std::wstring(MaxChatUnits + 1, L'x')) &&
            !b.send_chat(std::wstring(1, static_cast<wchar_t>(0xd834))), "Invalid chat rejected");
    const auto words = L"Ready? \u6e96\u5099";
    require(a.send_chat(words) && !a.send_chat(L"burst") && a.take_chat().empty(), "Guest waits for echo");
    const auto request = take(a);
    require(request.reliable && request.peer == Host, "Chat goes to host");
    auto broken = request;
    broken.bytes.pop_back();
    deliver(host, A, broken);
    broken = request;
    broken.bytes[6] = '\n';
    deliver(host, A, broken);
    broken = request;
    broken.reliable = false;
    deliver(host, A, broken);
    deliver(host, C, request);
    deliver(b, A, request);
    require(host.take_chat().empty() && !host.next_packet() && b.take_chat().empty(), "Ignore forged chat");
    deliver(host, A, request);
    const auto one = take(host), two = take(host);
    const auto& receipt = one.peer == B ? one : two;
    deliver(b, A, receipt);
    deliver(host, A, receipt);
    require(b.take_chat().empty() && !host.next_packet(), "A guest cannot publish the host's receipt");
    deliver(a, Host, one.peer == A ? one : two);
    deliver(b, Host, receipt);
    deliver(b, Host, receipt);
    for (auto* endpoint : {&host, &a, &b}) {
        const auto lines = endpoint->take_chat();
        require(lines.size() == 1 && lines.front().author == A && lines.front().text == words,
                "Same authenticated line exactly once across maps");
    }
    host.update(sample(First), 900);
    net.flush();
    deliver(host, A, request);
    require(host.take_chat().empty(), "Stale request stays rejected after cooldown");
    require(host.send_chat(std::wstring(MaxChatUnits, L'w')), "Full-size host message");
    net.flush();
    require(b.take_chat().at(0).author == Host, "Host authorship");
    a.on_peer_left(Host);
    require(a.take_chat().empty() && !a.send_chat(L"stale"), "No prior-lobby echo after disconnect");
    host.reset(SessionRole::idle, 0);
    require(host.take_chat().empty() && !host.send_chat(L"offline"), "Offline cannot chat");
}

void shared_route_observers(bool delegated) {
    Network net{A,B};
    auto& host=net.sessions.at(Host);
    auto& first=net.sessions.at(A);
    auto& observer=net.sessions.at(B);
    auto local=guard_player(0), away=local;
    away.map=Second;
    away.level=6;
    host.update(delegated?away:local,0);
    first.update(local,0);
    observer.update(local,0);
    net.flush();
    auto& owner=delegated?first:host;
    require(owner.local_enemy_owner(),"first entrant simulates this map");
    owner.update_enemies({First,{}},20);
    net.flush();
    if (delegated) {
        host.update(local,50);
        net.flush();
        owner.update_enemies({First,{}},60);
        net.flush();
    }
    LootView loot{First};
    loot.routes = {{7, RouteKind::domino, 0}, {8, RouteKind::door, 0}, {15, RouteKind::rope, 1}};
    loot.routes.back().rope_span=RopeSpan{{0,12,300,0},{0,12,-1000,0}};
    owner.update_loot(loot);
    net.flush();
    auto upper=local;
    upper.rope_anchor=15;
    upper.raid_traversal=true;
    auto lower=upper;
    lower.pose.z=-297;
    const auto advance_party=[&](int from,int last,const LocalPlayer& h,const LocalPlayer& a) {
        for (auto i=from;i<=last;++i) {
            const auto now=static_cast<std::uint64_t>(i)*200;
            host.update(h,now);
            first.update(a,now);
            observer.update(local,now);
            owner.update_enemies({First,{}},now);
            owner.update_loot(loot);
            net.flush();
        }
    };
    const auto grip=[](Session& viewer,PeerId peer) {
        auto row=visible(viewer,peer);
        return row?row->rope_anchor:999;
    };
    advance_party(1,4,upper,local);
    require(grip(first,Host)==15 && grip(observer,Host)==15,"both observers see a lone host rider");
    advance_party(5,9,upper,lower);
    require(grip(first,Host)==15 && grip(host,A)==15 && grip(observer,Host)==15 && grip(observer,A)==15,
            "both riders use one anchor, including when a guest simulates the map");
    advance_party(10,12,local,lower);
    require(!grip(first,Host) && grip(host,A)==15 && !grip(observer,Host) && grip(observer,A)==15,
            "one dismount leaves the other grip intact");
    require(!observer.submit_route({First,7,0,3}) && observer.submit_route({First,7,0,1}),
            "observers can request a valid domino direction only");
    net.flush();
    const auto intents=owner.take_routes();
    require(intents.size()==1 && intents[0].peer==B && intents[0].kind==RouteKind::domino &&
            observer.visible_loot().routes.front().value==0,"a request alone does not authorize a transition");
    loot.routes.front().value=1;
    owner.update_loot(loot);
    net.flush();
    auto& viewer=delegated?host:first;
    require(viewer.visible_loot().routes.front().value==1 && observer.visible_loot().routes.front().value==1 &&
            !observer.submit_route({First,7,0,1}),"one committed bridge state reaches both spectators");
    for (std::uint8_t stage=1;stage<=4;++stage) {
        loot.routes[1].value=stage;
        owner.update_loot(loot);
        net.flush();
        require(viewer.visible_loot().routes.at(1).value==stage,"rock stages reach every viewer in order");
    }
    require(!observer.submit_route({First,8,4,3}),"door damage cannot roll back");
}

void named_checkpoint_during_join() {
    for (bool admission_succeeds : {false, true}) {
        Network net{};
        auto& host = net.sessions[Host];
        auto& guest = net.sessions[A];
        auto here = sample(First);
        here.campaign = Campaign::deep;
        here.level = 1;
        auto there = here;
        there.map = Second;
        there.level = 2;
        const PlayerCheckpoint old{First, 1, Campaign::deep, here.pose};
        auto stock = std::make_shared<PlayerStockCheckpoint>();
        stock->money = 800;
        PlayerCheckpoint chosen{Second, 2, Campaign::deep, there.pose, PlayerVitals{60, 30, 20},
                                stock, PlayerLiveCheckpoint{}};
        host.update(here, 0);
        guest.reset(SessionRole::guest, A);
        guest.on_peer_joined(Host);
        host.on_peer_joined(A, old);
        net.flush();
        require(guest.take_restore() && !host.request_party_action(PartyAction::bring, A),
                "admission is in progress and has no playable teleport target");
        require(host.restore_peer(A, old) && host.restore_peer(A, chosen, true),
                "the latest named checkpoint can replace a selection during admission");
        host.update(here, 45000);
        net.flush();
        require(!guest.take_peer_restore() && host.take_peer_restore_results().empty(),
                "the restore timeout does not run before the first visit");
        guest.complete_restore(admission_succeeds);
        guest.update(here, 45000);
        net.flush();
        const auto command = guest.take_peer_restore();
        require(command && command->reload_world && command->checkpoint.map == Second &&
                command->checkpoint.stock && command->checkpoint.stock->money == 800 &&
                host.take_peer_restore_results().empty(), "an older admission result cannot displace the selected slot");
        guest.complete_peer_restore(true);
        guest.update(there, 45100);
        net.flush();
        const auto results = host.take_peer_restore_results();
        require(results.size() == 1 && results.front().peer == A && results.front().restored &&
                !guest.take_peer_restore(), "the named restore releases protection exactly once");
        chosen.pose.x = 123;
        require(guest.publish_save({SaveReason::departure, chosen}), "a restored guest can save on leaving");
        net.flush();
        host.on_peer_left(A);
        const auto saved = host.take_saved_players();
        require(!guest.departure_pending() && saved.contains(A) && saved.at(A).pose.x == 123 &&
                saved.at(A).stock && saved.at(A).stock->money == 800, "the newer departure reaches the save queue");
    }
}

void delegated_traversal_contacts() {
    for (const std::string path : {"", "RopeAccess/A_Seeker_C_RopeAccess_Pickel_Attack_Ct",
                                  "WallClimb/A_Seeker_C_WallClimb_Pickel_Atk_Ct"}) {
        Network net{A, B};
        auto& host = net.sessions[Host];
        auto& owner = net.sessions[A];
        auto& rider = net.sessions[B];
        auto player = melee_player(1, true);
        if (!path.empty()) {
            auto swing = std::make_shared<ActionAnimation>(*player.action_animation);
            swing->asset = "/Game/MadeInAbyss/Characters/Seeker/Animations/" + path + "." + path.substr(path.rfind('/') + 1);
            player.action_animation = swing;
        }
        host.update(sample(Second), 0);
        owner.update(sample(First), 0);
        rider.update(player, 0);
        net.flush();
        owner.update_enemies({First, {{7, std::string(StockMothMesh), sample(First, 90).pose, {80,100}}}}, 0);
        net.flush();
        const EnemyHit hit{7, 1, std::array<std::int16_t,3>{75, 0, 0}};
        if (!path.empty()) {
            require(!rider.submit_enemy_hit(hit), "a traversal clip alone cannot authorize a climbing hit");
            player.raid_traversal = true;
            rider.update(player, 17);
            net.flush();
        }
        require(rider.submit_enemy_hit(hit), "the viewer submits a measured contact");
        net.flush();
        const auto hits = owner.take_enemy_hits();
        require(hits.size() == 1 && hits.front().peer == B && hits.front().traversal == player.raid_traversal &&
                host.take_enemy_hits().empty(), "only the delegated simulator receives the correct attack type");
    }
}

void host_raid_time_on_reentry() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& owner = net.sessions[A];
    auto& viewer = net.sessions[B];
    auto here = sample(First);
    here.campaign = Campaign::deep;
    here.level = 3;
    here.health = PlayerHealth{50, 100};
    auto away = here;
    away.map = Second;
    away.level = 4;
    const auto tick = [&](std::uint64_t now, const LocalPlayer& location, float clock) {
        auto sim = here;
        sim.raid_clock = clock;
        host.update(location, now);
        owner.update(sim, now);
        viewer.update(here, now);
        owner.update_enemies({First, {}}, now);
        net.flush();
    };
    tick(0, away, 0);
    tick(100, here, 0);
    for (unsigned second = 1; second <= 14; ++second)
        tick(100 + 1000 * second, here, static_cast<float>(second));
    tick(14900, here, 14.8f);
    const auto before = visible(owner, Host);
    require(before && before->raid_seconds == 14.8f, "the visiting host earns time on a guest-owned map");
    tick(15000, away, 14.8f);
    tick(16000, away, 15.8f);
    tick(17000, away, 16.8f);
    tick(17100, here, 16.8f);
    const auto after = visible(owner, Host);
    const auto other = visible(owner, B);
    require(after && after->raid_seconds == before->raid_seconds && other && other->raid_seconds == 16.8f &&
            owner.local_raid_seconds() == 16.8f, "the host keeps even the partial interval and earns nothing while away");
    tick(18100, here, 17.8f);
    tick(18200, away, 17.8f);
    owner.update(away, 18300);
    net.flush();
    host.update(here, 18400);
    net.flush();
    const auto transferred = visible(viewer, Host);
    require(viewer.local_enemy_owner() && transferred && transferred->raid_seconds == 15.f,
            "a new simulator receives the lobby's confirmed intervals for the returning host");
}

void stock_map_stamps() {
    Network net{A, B};
    auto& host = net.sessions[Host];
    auto& a = net.sessions[A];
    auto& b = net.sessions[B];
    host.update(sample(First), 0);
    a.update(sample(First), 0);
    b.update(sample(Second), 0);
    net.flush();
    const MapStamp safe{3, {1,2,3}, 3}, risk{8, {4,5,6}, 2}, treasure{8, {4,5,6}, 1};
    StampBoard stored{};
    stored[98] = safe;
    a.seed_stamps(stored);
    require(!a.stamps(), "guest save cannot seed the server atlas");
    host.seed_stamps(stored);
    host.update(sample(First), 1);
    net.flush();
    require(a.stamps() && b.stamps() && *a.stamps() == stored && *b.stamps() == stored,
            "server atlas preserves sparse indices across maps");
    require(a.edit_stamp({0,risk}) && b.edit_stamp({0,treasure}), "two users can choose a free index concurrently");
    net.flush();
    host.update(sample(First), 160);
    net.flush();
    require(a.stamps() && *a.stamps() == *b.stamps() && *a.stamps() == *host.stamps() &&
            (*a.stamps())[98] == safe && (*a.stamps())[0].type && (*a.stamps())[1].type &&
            (*a.stamps())[0] != (*a.stamps())[1], "simultaneous edits keep both symbols and earlier stamps");
    require(!a.edit_stamp({0,safe,true}) && !b.edit_stamp({99,risk}) &&
            !host.edit_stamp({3,{0,{1,2,3},1}}) && !host.edit_stamp({3,{3,{1,2,3},4}}) &&
            !a.edit_stamp({3,{3,{1,2,std::numeric_limits<float>::infinity()},3}}), "invalid atlas edits rejected");
    require(b.edit_stamp({98,safe,true}), "a player can remove the displayed marker");
    net.flush();
    host.update(sample(First), 320);
    net.flush();
    require(!(*a.stamps())[98].type && *a.stamps() == *b.stamps(), "removal is shared");
    host.seed_stamps(stored);
    require(!(*host.stamps())[98].type, "Retry cannot roll back a shared change");
    const MapStamp first{8, {1,2,3}, 1}, second{8, {3,2,1}, 2};
    require(a.edit_stamp({2,first}) && a.edit_stamp({3,second}), "one guest submits two edits before a host tick");
    net.flush();
    host.update(sample(First), 480);
    net.flush();
    require((*host.stamps())[2] == first && (*host.stamps())[3] == second && *a.stamps() == *host.stamps(),
            "the shared board acknowledges the last serial in a burst");
    require(host.edit_stamp({2,first,true}), "the host can remove a guest marker");
    host.update(sample(First), 640);
    net.flush();
    require(!(*a.stamps())[2].type && *a.stamps() == *host.stamps(), "later host edits still reach the submitting guest");
    for (std::uint8_t slot = 4; slot <= 12; ++slot) {
        require(a.edit_stamp({slot, {8, {static_cast<float>(slot),9,6}, 1}}), "the guest can queue a burst of distinct markers");
    }
    net.flush();
    host.update(sample(First), 800);
    net.flush();
    require((*a.stamps())[11].type && !(*a.stamps())[12].type && *a.stamps() == *host.stamps(),
            "even the refused ninth edit is acknowledged with the current atlas");
    a.on_peer_left(Host);
    require(!a.stamps(), "a server's markers cannot transfer to the next lobby");
}

int main() {
    named_checkpoint_during_join();
    delegated_traversal_contacts();
    host_raid_time_on_reentry();
    stock_map_stamps();
    shared_route_observers(false);
    shared_route_observers(true);
    player_gestures();
    lobby_chat();
    seasonal_hats();
    guard_survives_pending_baseline(Host);
    guard_survives_pending_baseline(A);
    guard_survives_pending_baseline(A, true);
    admission_respects_death();
    pending_wolf_details_before_retry();
    companions_guard_survivors(Host);
    companions_guard_survivors(A);
    mod_channel_transport();
    mod_channel_mailbox_backpressure();
    mod_channel_isolation();
    stationary_head_turns();
    shared_headlamps();
    simulator_camera_offsets();
    visibility_and_movement();
    shares_stock_companions();
    streams_stock_companion_motion();
    shares_native_supporter_stride();
    transfers_supporter_recovery();
    sparse_companion_motion();
    shares_stock_companion_tools();
    shares_companion_appearance();
    shares_stock_companion_capsules();
    sends_a_prompt_stop();
    replicates_player_stride();
    replicates_retained_crawl_height();
    shares_raid_traversal();
    sends_sixty_movement_updates_per_second();
    restores_last_playable_location();
    routes_party_teleports_and_slot_restores();
    checkpoint_replaces_delegated_world();
    checkpoint_during_defeat();
    guest_swing_steering();
    recover_interrupted_restores();
    routes_host_heals();
    guards_admin_requests();
    routes_admin_actions();
    restores_guest_vitals();
    personal_and_party_save_events();
    persists_player_checkpoint_details();
    replicates_outfit_once();
    replicates_held_items_and_actions();
    replicates_cosmetic_effects();
    routes_authored_swing_bursts_only_through_actions();
    mining_feedback_uses_action_only();
    shares_companion_combat_details();
    clears_carried_companion_effect();
    replicates_stock_root_socket();
    coalesces_cosmetic_backlog();
    replicates_session_health();
    combat_presence_follows_peer_health();
    staggered_party_respawn();
    continues_guest_combat_after_owner_death();
    coalesces_health_backlog();
    reconnect_and_departure();
    invalid_inputs();
    bounded_outbox();
    isolates_reliable_backpressure();
    full_party();
    validates_player_motion_batches();
    large_enemy_roster();
    sparse_enemy_health(false);
    sparse_enemy_health(true);
    shares_enemy_bursts(false);
    shares_enemy_bursts(true);
    living_enemy_fades(false);
    living_enemy_fades(true);
    sparse_enemy_motion();
    vine_stopper_aim();
    stock_moth_material_variant();
    shared_swimmer_scale();
    shared_enemies();
    shares_enemies_from_another_map();
    reclaims_guest_map_on_host_arrival(false);
    reclaims_guest_map_on_host_arrival(true);
    migrates_unanchored_enemies(Host);
    migrates_unanchored_enemies(A);
    elects_after_recovery(SurvivorWait::health);
    elects_after_recovery(SurvivorWait::restore);
    elects_after_recovery(SurvivorWait::failed_restore);
    elects_after_recovery(SurvivorWait::timeout);
    migrates_enemies_on_owner_death(Host, A);
    migrates_enemies_on_owner_death(Host, A, true);
    migrates_enemies_on_owner_death(A, B);
    migrates_enemies_on_owner_death(A, Host);
    keeps_enemy_identity_on_reclaim(false);
    keeps_enemy_identity_on_reclaim(true);
    carries_a_death_snapshot(Host, false);
    carries_a_death_snapshot(A, true);
    checks_corpse_weeper_talon_contact();
    shares_corpse_weeper_carry(Host);
    shares_corpse_weeper_carry(A);
    shares_corpse_weeper_carry(Host, true);
    shares_corpse_weeper_carry(A, true);
    keeps_reg_flight_moving(Host);
    keeps_reg_flight_moving(A);
    shares_companion_carry(Host);
    shares_companion_carry(A);
    validates_melee_sample();
    animated_contact_frame();
    charge_release_contacts();
    cable_registration();
    validates_enemy_hit_intents();
    traversal_enemy_contacts();
    group_swing_contacts();
    splitjaw_party_contacts();
    routes_large_body_contacts();
    ozen_invitation();
    interferer_late_binding();
    ozen_party_defeat();
    deep_ozen_challenge();
    story_encounter_scope();
    routes_stock_pvp();
    times_party_threats();
    routes_party_pvp(Host, A, true);
    routes_party_pvp(A, Host, false);
    routes_party_pvp(A, B, false);
    visiting_host_expires_one_shots();
    replicates_enemy_actions();
    replicates_audited_enemy_assets();
    replicates_enemy_presentation();
    replicates_enemy_gauge(Host);
    replicates_enemy_gauge(A);
    replicates_splitjaw_battle(Host);
    replicates_splitjaw_battle(A);
    replicates_enemy_poison(Host);
    replicates_enemy_poison(A);
    replicates_enemy_death();
    replicates_airborne_enemy_death();
    stinger_landing_orders_motion_and_actions();
    late_carcass_keeps_stock_variant();
    resolves_enemy_resistance();
    routes_guest_attack_slot(Host);
    routes_guest_attack_slot(A);
    replicates_enemy_damage();
    bounds_enemy_damage_backlog();
    full_party_combat();
    routes_silkfang_trap();
    shares_hit_effects_with_observers();
    shares_loot_with_one_winner();
    delegated_pickup_after_departure();
    reconciles_interrupted_loot();
    shares_gather_survey_receipt();
    large_loot_window();
    each_guest_gets_nearby_loot();
    shares_host_ore();
    mines_while_holding_fruit();
    replicates_loot_deltas();
    replicates_collected_plants();
    replicates_stock_gather_sparkles();
    replicates_harvested_plant_fallbacks();
    replicates_stock_harvest_fade_timing();
    harvested_fallbacks_keep_nearest_rows();
    shares_stock_pickup_assets();
    shares_explorer_backpack_rewards();
    pickup_reach_matches_host();
    dismantles_at_the_visible_body();
    replicates_corpse_fade();
    reports_stock_excavation();
    retains_shared_loot_during_host_death();
    continues_interactions_after_death(false);
    continues_interactions_after_death(true);
    replicates_ranged_flights();
    replicates_shotgun_spread();
    ranged_unequip_ordering();
    replicates_player_throws();
    replicates_stock_projectiles();
    requests_stock_spawns();
    std::puts("PASS: session protocol, routing, ordering, settlement and backpressure.");
}
