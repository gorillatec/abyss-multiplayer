#pragma once

#include <memory>
#include <optional>
#include <vector>

#include "types.hpp"
#include "multiplayer_menu.hpp"
#include "server_save_game.hpp"

namespace abyss {
class Session;

/// Hands plain snapshots between networking and the live Unreal game thread.
class GameBridge {
public:
    /// Receives short bridge diagnostics on the calling thread.
    using Log = void (*)(const char*);

    /// One natural stock spawn observed on the guest's current map.
    struct SpawnNotice {
        MapId map{};
        std::uint64_t placement{}; // Identity of a cooked stock spawner.
    };

    /// Creates a bridge without touching Unreal before UE4SS initialization.
    explicit GameBridge(Log log = nullptr);
    /// Ends sampling and queues game-thread cleanup.
    ~GameBridge();

    /// Attaches the pinned UE4SS world and actor callbacks once.
    void start();
    /// Stops publication and schedules retirement of the bridge's visual actors.
    void stop();
    /// Authority retained while the stock game replaces its dead player pawn.
    struct RetryHold {
        bool host_loot{}; ///< Keeps the lobby host's existing loot on a retry.
        MapId enemy_map{}; ///< A confirmed death of the local enemy simulator on this map.
        bool dead{}; ///< Confirmed local death including a guest who did not own the map.
    };
    /// Exchange teammate rescue actions and temporarily unaccompanied supporters.
    void exchange_party(Session& session);
    /// Reads the pawn and its retry hold from the same game-thread snapshot.
    std::optional<LocalPlayer> local_player(RetryHold* retry = nullptr) const;
    /// Queues an authoritative checkpoint to apply to the local pawn on the game thread.
    void request_restore(PlayerCheckpoint checkpoint, bool same_map_only = false);
    /// Queues an authenticated host heal or the host's own heal in its current map.
    void request_heal(MapId map, bool self = false);
    /// Queues F6, an explicit close, or Escape for the locally owned widget.
    void request_menu(bool toggle, bool close, bool escape = false);
    /// Shares a changed menu snapshot without any native calls from the networking thread.
    void publish_menu(MenuView view);
    /// Reports whether the game thread has taken input for the menu.
    bool menu_open() const;
    /// True only while the standalone F6 browser page is visible.
    bool public_browser_visible() const;
    /// The stock title screen can launch multiplayer without a single-player pawn.
    bool title_menu_ready() const;
    /// Reads native button commands on the session owner thread.
    std::vector<MenuCommand> take_menu_commands();
    /// Queues an operation on a dedicated native server save.
    bool request_server_save(ServerSaveCommand command);
    /// Drops a queued world transition if the player leaves before it starts.
    void cancel_server_launch(std::uint64_t request);
    /// Takes one completed native save request on the session owner thread.
    std::optional<ServerSaveResult> take_server_save_result();
    /// Retains save isolation until the player has returned to stock title.
    bool server_save_active() const;
    /// Discards queued work and any result from the previous connection.
    void cancel_restore();
    /// Consumes a finished or timed-out restore result once.
    std::optional<bool> take_restore_result();
    /// Publishes the visible party and its host's one-shot world effects together.
    void publish_remotes(std::vector<RemotePlayer> players, std::vector<PeerHealth> health,
                         std::vector<StockProjectileEvent> projectiles, std::vector<SharedHitEffect> hits,
                         std::vector<SilkfangTrap> traps);
    /// Copies the local owner's roster. A missed game sample is distinct from a cleared world.
    std::shared_ptr<const EnemyView> local_enemies(std::uint32_t generation) const;
    /// Tracks this player's lobby role independently of per-map enemy authority.
    void set_spawn_role(bool hosting, bool guest);
    /// Enemy simulation assignment for the currently playable world.
    struct EnemyAuthority {
        MapId map{}; ///< Associates the lease with this map's native pawn.
        PeerId remote{}; ///< Remote simulator, or zero for local or unassigned simulation.
        std::uint32_t generation{}; ///< A new lease invalidates any prior replicas on the map.
        bool capture{}; ///< Collects the local simulator's native enemy view.
        bool operator==(const EnemyAuthority&) const = default;
    };
    /// Queues an authenticated owner assignment and view while retaining legacy host combat routing.
    void publish_enemies(bool connected, EnemyAuthority authority, PeerId host, MapId host_map,
                         const EnemyView& view, const EnemyView& restore_seed = {});
    /// Exchanges real local bullet hits and victim interruptions with the current enemy simulator.
    std::optional<BirdShot> exchange_bird_shots(MapId map, std::uint32_t generation, std::vector<BirdShot> accepted);
    /// Drains genuine local player and Party deaths before the network pump changes their map presence.
    std::vector<BirdBody> take_bird_bodies();
    /// Supplies only bodies accepted by the lobby host for this client's current map.
    void publish_bird_bodies(bool enabled, std::vector<BirdBody> bodies);
    /// Moves guest stock spawn requests to the session pump.
    std::vector<SpawnNotice> take_spawn_notices();
    /// Hands authenticated guest requests to the host's stock spawner owner.
    void queue_spawn_requests(std::vector<GuestSpawnRequest> requests);
    /// Drains the local guest's newly observed weapon contacts.
    std::vector<EnemyHit> take_local_enemy_hits();
    /// Queues the host's validated hit requests for the game thread.
    void queue_guest_enemy_hits(std::vector<GuestEnemyHit> hits);
    /// Transfers the authenticated PvP rule and strikes to the game thread.
    void publish_pvp(std::uint32_t rule, PeerId local_id, bool hosting, std::vector<PvpStrike> strikes);
    std::optional<PvpContact> take_pvp_contact();
    /// Mark a sampled swing consumed only after the network session accepts it.
    void accept_pvp_contact(const PvpContact& contact);
    std::vector<PvpStrike> take_approved_pvp_strikes();
    /// Moves confirmed melee feedback between the native damage call and the attacking guest.
    std::vector<HostEnemyHitConfirmation> take_host_hit_confirmations();
    /// A stock hit and the player who already sees it through local combat.
    struct WitnessedHit {
        SharedHitEffect effect;
        PeerId exclude{};
    };
    /// Drains stock hit visuals observed on the authoritative game thread.
    std::vector<WitnessedHit> take_witnessed_hits();
    /// Swaps remote flight events for throws observed on the locally controlled pawn.
    std::vector<PlayerThrowEvent> exchange_throws(std::vector<PlayerThrowEvent> incoming);
    /// Drains real stock projectile launches and stops observed on the host.
    std::vector<StockProjectileEvent> take_host_projectiles();
    /// Queues confirmed stock impact effects for local presentation.
    void queue_enemy_hit_confirmations(MapId map, std::vector<EnemyHitConfirmation> impacts);
    /// Drains the native enemy hits observed against a host-owned guest target.
    std::vector<HostEnemyDamage> take_host_enemy_damage();
    /// Drains verified stock binds or releases addressed to their victim.
    std::vector<HostSilkfangTrap> take_host_silkfang_traps();
    /// Schedules authenticated incoming enemy damage on the local game thread.
    void queue_enemy_damage(MapId map, std::vector<EnemyDamage> damage);
    /// Moves stock loot through the game thread and reliable session independently of combat motion.
    std::optional<LootView> take_local_loot();
    /// Replaces the host loot view shown by the local game thread.
    void publish_loot(const LootView& view);
    /// Publishes the current interaction edge for guest loot claims.
    void request_loot(bool interaction_key);
    /// Consumes the next requested authoritative loot source ID.
    std::uint32_t take_local_loot_request();
    /// Queues authenticated loot claims for host-side native processing.
    void queue_loot_claims(std::vector<GuestLootClaim> claims);
    /// Queues native excavation reports for the host game thread.
    void queue_mining_completions(std::vector<GuestMiningCompletion> completions);
    /// Returns excavations completed through the local player's stock mining interaction.
    std::vector<MiningCompletion> take_mining_completions();
    /// Retrieves inventory grants produced by completed host claims.
    std::vector<LootGrant> take_host_loot_grants();
    /// Queues confirmed host inventory grants for the local game thread.
    void queue_loot_grants(std::vector<LootGrant> grants);

    GameBridge(const GameBridge&) = delete;
    GameBridge& operator=(const GameBridge&) = delete;

private:
    /// Retained by UE4SS callbacks until the game closes.
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace abyss
