#pragma once

#include <memory>
#include <optional>
#include <vector>

#include "types.hpp"

namespace abyss {

// Hands plain snapshots between networking and the live Unreal game thread.
class GameBridge {
public:
    // Receives short bridge diagnostics on the calling thread.
    using Log = void (*)(const char*);

    // Creates a bridge without touching Unreal before UE4SS initialization.
    explicit GameBridge(Log log = nullptr);
    // Ends sampling and queues game-thread cleanup.
    ~GameBridge();

    // Attaches the pinned UE4SS world and actor callbacks once.
    void start();
    // Stops publication and schedules retirement of the bridge's visual actors.
    void stop();
    // Returns the latest playable map and pose while the snapshot is fresh.
    std::optional<LocalPlayer> local_player() const;
    // Queues an authoritative checkpoint to apply to the local pawn on the game thread.
    void request_restore(PlayerCheckpoint checkpoint);
    // Discards queued work and any result from the previous connection.
    void cancel_restore();
    // Consumes a finished or timed-out restore result once.
    std::optional<bool> take_restore_result();
    // Replaces the session's visible actors and connected health-bar entries together.
    void publish_remotes(std::vector<RemotePlayer> players, std::vector<PeerHealth> health);
    // Copies the host roster. A missed game sample is distinct from a cleared world.
    std::optional<EnemyView> local_enemies() const;
    // Arms native spawn admission before an authenticated connection can request map travel.
    void set_spawn_role(bool hosting, bool guest);
    // Sets enemy sharing and queues any view supplied by the authenticated host.
    void publish_enemies(bool connected, bool capture, PeerId host, MapId authority_map,
                         const EnemyView& view);
    // Drains the local guest's newly observed weapon contacts.
    std::vector<EnemyHit> take_local_enemy_hits();
    // Queues the host's validated hit requests for the game thread.
    void queue_guest_enemy_hits(std::vector<GuestEnemyHit> hits);
    // Moves confirmed melee feedback between the native damage call and the attacking guest.
    std::vector<HostEnemyHitSound> take_host_hit_sounds();
    void queue_enemy_hit_sounds(MapId map, std::vector<EnemyHitSound> sounds);
    // Drains the native enemy hits observed against a host-owned guest target.
    std::vector<HostEnemyDamage> take_host_enemy_damage();
    // Schedules authenticated incoming enemy damage on the local game thread.
    void queue_enemy_damage(MapId map, std::vector<EnemyDamage> damage);
    // Moves stock loot through the game thread and reliable session independently of combat motion.
    std::optional<LootView> local_loot() const;
    void publish_loot(const LootView& view);
    void request_loot(bool interaction_key);
    std::uint32_t take_local_loot_request();
    void queue_loot_claims(std::vector<GuestLootClaim> claims);
    std::vector<LootGrant> take_host_loot_grants();
    void queue_loot_grants(std::vector<LootGrant> grants);

    GameBridge(const GameBridge&) = delete;
    GameBridge& operator=(const GameBridge&) = delete;

private:
    // Retained by UE4SS callbacks until the game closes.
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace abyss
