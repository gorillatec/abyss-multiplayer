#pragma once

#include <memory>
#include <optional>
#include <vector>

#include "types.hpp"
#include "chat.hpp"
#include "multiplayer_menu.hpp"
#include "server_save_game.hpp"

namespace abyss {
class Session;

/// Hands plain snapshots between networking and the live Unreal game thread.
class GameBridge {
public:
    /// Receives short bridge diagnostics on the calling thread.
    using Log = void (*)(const char*);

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
    /// Exchange scene cues and temporarily unaccompanied supporters.
    void exchange_party(Session& session);
    /// Reads the pawn and its retry hold from the same game-thread snapshot.
    std::optional<LocalPlayer> local_player(RetryHold* retry = nullptr) const;
    /// Queues an authoritative checkpoint to apply to the local pawn on the game thread.
    void request_restore(PlayerCheckpoint checkpoint, bool same_map_only = false, bool joining = false,
                         bool reload_world = false, bool guest_character = false);
    /// Queues an authenticated host heal or the host's own heal in its current map.
    void request_heal(MapId map, bool self = false);
    /// Queues F6, an explicit close, or Escape for the locally owned widget.
    void request_menu(bool toggle, bool close, bool escape = false);
    /// Shares a changed menu snapshot without any native calls from the networking thread.
    void publish_menu(MenuView view);
    /// Title-only text, independent of Steam menu snapshots and saved games.
    void publish_title_version(std::wstring text);
    /// Only the local input owner can compose a line. The session supplies the confirmed echo.
    SocialInput social_input() const;
    void request_chat(ChatKey key);
    void publish_chat(ChatLine line);
    std::wstring take_chat_entry();
    void reset_chat();
    /// Reports whether the game thread has taken input for the menu.
    bool menu_open() const;
    /// True only while the standalone F6 browser page is visible.
    bool public_browser_visible() const;
    /// The stock title screen can launch multiplayer without a single-player pawn.
    bool title_menu_ready() const;
    /// Reads native button commands on the session owner thread.
    std::vector<MenuCommand> take_menu_commands();
    void cover_guest_join(bool waiting);
    void request_checkpoint_retry();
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
    void set_spawn_role(SessionRole role);
    /// Enemy simulation assignment for the currently playable world.
    struct EnemyAuthority {
        MapId map{}; ///< Associates the lease with this map's native pawn.
        PeerId remote{}; ///< Remote simulator, or zero for local or unassigned simulation.
        std::uint32_t generation{}; ///< A new lease invalidates any prior replicas on the map.
        bool capture{}; ///< Collects the local simulator's native enemy view.
        bool operator==(const EnemyAuthority&) const = default;
    };
    /// Queues this map's authority, viewer snapshot and optional native handoff data.
    void publish_enemies(bool connected, EnemyAuthority authority, PeerId host, MapId host_map,
                         const EnemyView& view, const EnemyView& restore_seed = {}, RopeSeed ropes = {},
                         float raid_seconds = 0.f);
    /// Exchanges real local bullet hits and victim interruptions with the current enemy simulator.
    std::optional<BirdShot> exchange_bird_shots(MapId map, std::uint32_t generation, std::vector<BirdShot> accepted);
    /// Drains genuine local player and Party deaths before the network pump changes their map presence.
    std::vector<BirdBody> take_bird_bodies();
    void publish_festive_hats(bool active);
    /// Supplies only bodies accepted by the lobby host for this client's current map.
    void publish_bird_bodies(bool enabled, std::vector<BirdBody> bodies);
    /// Forward projectile events and natural spawn requests for this map.
    void exchange_encounters(Session& session, MapId map);
    /// Drains the local guest's newly observed weapon contacts.
    std::vector<EnemyHit> take_local_enemy_hits(EnemyAuthority* source = nullptr);
    /// Exchange authenticated contacts and feedback without holding the mailbox during session calls.
    void exchange_combat(Session& session);
    /// Transfers the authenticated PvP rule and strikes to the game thread.
    void publish_pvp(std::uint32_t rule, PeerId local_id, bool hosting, std::vector<PvpStrike> strikes);
    std::optional<PvpContact> take_pvp_contact();
    /// Mark a sampled swing consumed only after the network session accepts it.
    void accept_pvp_contact(const PvpContact& contact);
    std::vector<PvpStrike> take_approved_pvp_strikes();
    /// Swaps remote flight events for throws observed on the locally controlled pawn.
    std::vector<PlayerThrowEvent> exchange_throws(std::vector<PlayerThrowEvent> incoming);
    /// Send already committed awards before death or travel can invalidate their claims.
    void send_loot_grants(Session& session);
    /// Exchange pickups, mining completions and awards in claim order.
    void exchange_loot(Session& session);
    /// Replaces the host loot view shown by the local game thread.
    void publish_loot(const LootView& view);
    /// Publishes the current interaction edge for guest loot claims.
    void request_loot(bool interaction_key);
    GameBridge(const GameBridge&) = delete;
    GameBridge& operator=(const GameBridge&) = delete;

private:
    /// Retained by UE4SS callbacks until the game closes.
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace abyss
