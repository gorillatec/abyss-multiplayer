#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <share.h>
#include <utility>

#include <Mod/CppUserModBase.hpp>

#include "game_bridge.hpp"
#include "position_store.hpp"
#include "session.hpp"
#include "steam_transport.hpp"

/// The MSVC linker supplies the module base for locating the log beside the DLL.
extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace abyss {
namespace {

/// Bounds the number of queued messages pumped during one loader update.
constexpr int BatchLimit = 256; // Fits one 16-player movement update with room for control messages.
/// Poll transport faster than the 60 Hz movement send target.
constexpr std::uint64_t PumpIntervalMs = 8;
constexpr std::uint64_t CheckpointIntervalMs = 5000; // Avoid writing during each movement update.

/// Synchronizes writes from the loader and game threads.
std::mutex log_mutex;
/// Opened in the mod directory for each run.
std::FILE* log_file{};

/// Writes a complete line that can also be read while the game is running.
void write_log(const char* line) {
    const std::lock_guard lock(log_mutex);
    if (log_file) {
        std::fprintf(log_file, "%s\n", line);
        std::fflush(log_file);
    }
}

/// Maps the active Steam connection role into the transport-independent session.
SessionRole session_role(TransportRole role) {
    switch (role) {
    case TransportRole::host: return SessionRole::host;
    case TransportRole::guest: return SessionRole::guest;
    default: return SessionRole::idle;
    }
}

/// Detects one keystroke only while the game process has keyboard focus.
bool pressed(int key, bool& previous) {
    const bool down = (GetAsyncKeyState(key) & 0x8000) != 0;
    const bool edge = down && !previous;
    previous = down;
    if (!edge) {
        return false;
    }
    DWORD owner = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &owner);
    return owner == GetCurrentProcessId();
}

/// Owns the session and routes state between Steam and the game-thread bridge.
class MultiplayerMod final : public RC::CppUserModBase {
public:
    /// Registers the standalone UE4SS mod and opens its diagnostic log.
    MultiplayerMod() : game_(write_log), transport_(write_log) {
        ModName = STR("AbyssMultiplayer");
        ModVersion = STR("0.1.71");
        ModDescription = STR("Same-map player movement over Steam Networking Sockets");
        /// Windows accepts paths longer than MAX_PATH for the loaded module.
        wchar_t filename[32768];
        const auto length = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase),
                                               filename, _countof(filename));
        if (length > 0 && length < _countof(filename)) {
            const auto path = std::filesystem::path(filename).parent_path().parent_path() / L"multiplayer.log";
            log_file = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
        }
        write_log("Abyss Multiplayer loaded. F6 hosts or invites. F8 leaves.");
    }

    /// Stops transport and game callbacks before destroying their owners.
    ~MultiplayerMod() override {
        save_locations();
        transport_.leave();
        game_.stop();
        const std::lock_guard lock(log_mutex);
        if (log_file) {
            std::fclose(log_file);
            log_file = nullptr;
        }
    }

    /// Installs runtime observations after Unreal is initialized.
    void on_unreal_init() override {
        game_.start();
    }

    /// Processes transport events and publishes the current presentation state.
    void on_update() override {
        /// Use a monotonic clock fine enough to distinguish consecutive send slots.
        const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        if (now < next_update_) {
            return;
        }
        next_update_ = now + PumpIntervalMs;

        const bool host = pressed(VK_F6, host_down_);
        const bool loot = pressed(VK_F7, loot_down_);
        const bool interact = pressed('E', interact_down_);
        const bool leave = pressed(VK_F8, leave_down_);
        if (!steam_ready_ && (host || now >= next_steam_attempt_)) {
            next_steam_attempt_ = now + 5000;
            steam_ready_ = transport_.initialize();
        }
        if (steam_ready_) {
            if (leave) {
                transport_.leave();
            } else if (host) {
                transport_.host_or_invite();
            }
            transport_.tick();
            sync_role();
            receive_events();
        }
        if (role_ == SessionRole::guest) {
            if (loot) game_.request_loot(false);
            if (interact) game_.request_loot(true);
        }

        const auto guest_contacts = game_.take_local_enemy_hits(); // Read contacts before the actor snapshot that produced them.
        bool retain_host_loot{}; // The pawn and its death hold come from one game-thread snapshot.
        auto local = game_.local_player(&retain_host_loot);
        if (role_ == SessionRole::host && !host_world_ready_ && local) {
            open_host_world(local->campaign);
        }
        if (auto checkpoint = session_.take_restore()) {
            begin_restore(*checkpoint);
        }
        if (restoring_) {
            if (const auto result = game_.take_restore_result()) {
                restoring_ = false;
                session_.complete_restore(*result);
                local = game_.local_player(&retain_host_loot);
                write_log(*result ? "Saved player checkpoint restored." : "Saved player checkpoint could not be fully restored.");
            } else {
                local.reset();
            }
        }
        observe_map(local ? local->map : 0);
        const auto send_loot_grants = [&] {
            for (const auto& grant : game_.take_host_loot_grants()) {
                if (session_.send_loot_grant(grant) && !grant.items.empty()) write_log("Host sent shared loot to its claimant.");
            }
        };
        if (session_.host_loot_suspended()) send_loot_grants(); // Settle prior receipts before exposing the replacement pawn.
        session_.update(local, now, retain_host_loot);
        if (const auto enemies = game_.local_enemies()) {
            session_.update_enemies(*enemies, now);
        }
        for (const auto& row : game_.take_host_projectiles()) {
            if (const auto* launch = std::get_if<StockProjectileSpawn>(&row.event)) {
                session_.publish_projectile_spawn(row.map, *launch);
            } else if (const auto* stop = std::get_if<StockProjectileStop>(&row.event)) {
                session_.publish_projectile_stop(row.map, *stop);
            }
        }
        for (const auto& notice : game_.take_spawn_notices()) {
            if (local && notice.map == local->map && session_.submit_spawn_request(notice.placement)) {
                write_log("Guest requested a stock encounter spawn on the host.");
            }
        }
        game_.queue_spawn_requests(session_.take_spawn_requests());
        for (const auto hit : guest_contacts) {
            if (session_.submit_enemy_hit(hit)) {
                write_log("Guest melee contact sent to host.");
            }
        }
        auto enemy_hits = session_.take_enemy_hits();
        if (!enemy_hits.empty()) {
            write_log("Host accepted a guest melee contact.");
            game_.queue_guest_enemy_hits(std::move(enemy_hits));
        }
        for (const auto& impact : game_.take_host_hit_confirmations()) session_.confirm_enemy_hit(impact);
        for (const auto& hit : game_.take_witnessed_hits()) session_.send_shared_hit_effect(hit.effect, hit.exclude);
        game_.queue_enemy_hit_confirmations(session_.enemy_authority_map(), session_.take_confirmed_enemy_hits());
        for (const auto& hit : game_.take_host_enemy_damage()) {
            if (session_.send_enemy_damage(hit)) {
                write_log("Host sent confirmed native enemy damage to the guest.");
            }
        }
        game_.queue_enemy_damage(session_.enemy_authority_map(), session_.take_enemy_damage());
        for (const auto& trap : game_.take_host_silkfang_traps()) session_.send_silkfang_trap(trap);
        if (const auto stock = game_.take_local_loot()) session_.update_loot(*stock);
        if (const auto claim = game_.take_local_loot_request()) {
            write_log(session_.submit_loot_claim(claim) ? "Guest asked the host to pick up shared loot." :
                                                         "Guest shared pickup is already pending or no longer available.");
        }
        game_.queue_loot_claims(session_.take_loot_claims());
        for (const auto& mine : game_.take_mining_completions()) session_.submit_mining_completion(mine);
        game_.queue_mining_completions(session_.take_mining_completions());
        send_loot_grants();
        game_.queue_loot_grants(session_.take_loot_grants());
        if (positions_ && now >= next_checkpoint_) {
            next_checkpoint_ = now + CheckpointIntervalMs;
            save_locations();
        }
        if (session_.overflowed()) {
            write_log("Leaving because the reliable session queue exhausted its capacity.");
            transport_.leave();
            sync_role();
        }
        send_packets(now);

        auto remotes = session_.visible_remotes();
        game_.publish_enemies(role_ != SessionRole::idle, role_ == SessionRole::host && !remotes.empty(),
                              session_.host_id(), session_.enemy_authority_map(), session_.visible_enemies());
        game_.publish_loot(session_.visible_loot());
        if (remotes.size() != visible_count_) {
            visible_count_ = remotes.size();
            char line[96];
            std::snprintf(line, sizeof(line), "Same-map peers: %zu", visible_count_);
            write_log(line);
        }
        auto health = session_.peer_health(); // Decorate the display snapshot with locally resolved Steam names.
        for (auto& peer : health) {
            peer.display_name = transport_.display_name(peer.peer);
        }
        game_.publish_remotes(std::move(remotes), std::move(health), session_.take_projectile_events(),
                              session_.take_shared_hit_effects(), session_.take_silkfang_traps());
    }

private:
    /// Opens the host account's checkpoint store for the active campaign.
    void open_host_world(Campaign campaign) {
        host_world_ready_ = true;
        campaign_ = campaign;
        if (campaign != Campaign::unknown) {
            positions_.emplace(position_store_root(transport_.local_id(), campaign));
            if (const auto checkpoint = positions_->load(transport_.local_id());
                checkpoint && checkpoint->campaign == campaign_) {
                begin_restore(*checkpoint);
            }
        }
        for (const auto peer : pending_joins_) {
            admit_peer(peer);
        }
        pending_joins_.clear();
    }

    /// Sends one reliable checkpoint or a first-join message to an authenticated peer.
    void admit_peer(PeerId peer) {
        auto checkpoint = positions_ ? positions_->load(peer) : std::nullopt;
        if (checkpoint && checkpoint->campaign != campaign_) {
            checkpoint.reset();
        }
        session_.on_peer_joined(peer, checkpoint);
        write_log(checkpoint ? "Peer joined with a saved location." : "Peer joined without a saved location.");
    }

    /// Pauses published poses until the game thread finishes applying the checkpoint.
    void begin_restore(const PlayerCheckpoint& checkpoint) {
        restoring_ = true;
        game_.request_restore(checkpoint);
        write_log("Restoring saved player location.");
    }

    /// Flushes changed, verified locations on the pump and before discarding a peer.
    void save_locations() noexcept {
        if (!positions_) {
            return;
        }
        try {
            for (const auto& [peer, point] : session_.checkpoints()) {
                if (point.campaign != campaign_) {
                    continue;
                }
                const auto saved = committed_.find(peer);
                if (saved != committed_.end()) {
                    const auto& prev = saved->second;
                    if (prev.map == point.map && prev.level == point.level && prev.pose.x == point.pose.x &&
                        prev.pose.y == point.pose.y && prev.pose.z == point.pose.z && prev.pose.yaw == point.pose.yaw &&
                        prev.vitals == point.vitals) {
                        continue;
                    }
                }
                if (positions_->save(peer, point)) {
                    if (saved == committed_.end()) write_log("Saved player location checkpoint.");
                    committed_.insert_or_assign(peer, point);
                } else if (!checkpoint_error_) {
                    checkpoint_error_ = true;
                    write_log("Could not save a player location checkpoint.");
                }
            }
        } catch (...) {
            write_log("Player location checkpoint failed.");
        }
    }

    /// Starts a fresh gameplay roster when a new Steam role takes effect.
    void sync_role() {
        const auto role = session_role(transport_.role());
        if (role != role_) {
            /// A host can hold spawns in an empty lobby. Guests wait for the authenticated socket.
            game_.set_spawn_role(role == SessionRole::host, false);
            save_locations();
            game_.cancel_restore();
            restoring_ = false;
            host_world_ready_ = false;
            positions_.reset();
            pending_joins_.clear();
            committed_.clear();
            checkpoint_error_ = false;
            next_checkpoint_ = 0;
            role_ = role;
            session_.reset(role_, transport_.local_id());
            blocked_peer_ = 0;
        }
    }

    /// Delivers authenticated events in the order supplied by the transport.
    void receive_events() {
        TransportEvent event;
        for (int index = 0; index < BatchLimit && transport_.next_event(event); ++index) {
            switch (event.kind) {
            case TransportEventKind::peer_joined:
                if (role_ == SessionRole::host) {
                    if (host_world_ready_) {
                        admit_peer(event.peer);
                    } else if (std::find(pending_joins_.begin(), pending_joins_.end(), event.peer) == pending_joins_.end()) {
                        pending_joins_.push_back(event.peer);
                    }
                } else {
                    session_.on_peer_joined(event.peer);
                    if (role_ == SessionRole::guest && session_.host_id() == event.peer) {
                        game_.set_spawn_role(false, true);
                    }
                }
                break;
            case TransportEventKind::peer_left:
                save_locations();
                pending_joins_.erase(std::remove(pending_joins_.begin(), pending_joins_.end(), event.peer), pending_joins_.end());
                if (role_ == SessionRole::guest) {
                    game_.set_spawn_role(false, false);
                    game_.cancel_restore();
                    restoring_ = false;
                }
                session_.on_peer_left(event.peer);
                if (blocked_peer_ == event.peer) {
                    blocked_peer_ = 0;
                }
                break;
            case TransportEventKind::message:
                session_.on_message(event.peer, event.bytes.data(), event.bytes.size(), event.reliable);
                break;
            case TransportEventKind::session_ended:
                game_.set_spawn_role(role_ == SessionRole::host, false);
                save_locations();
                game_.cancel_restore();
                restoring_ = false;
                session_.reset(role_, transport_.local_id());
                blocked_peer_ = 0;
                break;
            }
        }
    }

    /// Discards skipped motion and gives failed reliable sends a bounded retry.
    void send_packets(std::uint64_t now) {
        for (int index = 0; index < BatchLimit; ++index) {
            const auto* packet = session_.next_packet();
            if (!packet) {
                break;
            }
            if (transport_.send(packet->peer, packet->bytes.data(), packet->bytes.size(), packet->reliable) ||
                !packet->reliable) {
                session_.finish_packet();
                blocked_peer_ = 0;
                continue;
            }
            if (blocked_peer_ != packet->peer) {
                blocked_peer_ = packet->peer;
                blocked_since_ = now;
            }
            if (now - blocked_since_ >= 2000) {
                write_log("Disconnecting a peer after its reliable send queue stayed blocked.");
                transport_.disconnect(blocked_peer_);
                save_locations();
                session_.on_peer_left(blocked_peer_);
                blocked_peer_ = 0;
            }
            break;
        }
    }

    /// Logs the local map only when gameplay entry or travel changes it.
    void observe_map(MapId map) {
        if (map == last_map_) {
            return;
        }
        last_map_ = map;
        if (map == 0) {
            write_log("Local map unavailable during travel or outside gameplay.");
        } else {
            char line[96];
            std::snprintf(line, sizeof(line), "Local map key: %llu",
                          static_cast<unsigned long long>(map));
            write_log(line);
        }
    }

    GameBridge game_; // Samples the local pawn and owns in-world remote visuals.
    SteamTransport transport_; // Owns Steam lobby and peer connection handles.
    Session session_; // Owns replication rules and the message queue.
    std::optional<PositionStore> positions_; // Active host campaign's local checkpoint directory.
    std::map<PeerId, PlayerCheckpoint> committed_; // Avoid rewriting unchanged records.
    std::vector<PeerId> pending_joins_; // Guests connected before the host loaded a campaign.
    Campaign campaign_{}; // Campaign selected when the host enters gameplay.
    std::uint64_t next_checkpoint_{}; // Next periodic checkpoint write time.
    bool host_world_ready_{}; // The host has entered gameplay.
    bool restoring_{}; // The game thread is applying a saved location.
    bool checkpoint_error_{}; // Avoid repeating messages on a failing disk.
    SessionRole role_{SessionRole::idle}; // Current gameplay session role.
    MapId last_map_{}; // Last logged map key.
    std::size_t visible_count_{}; // Last logged number of same-map peers.
    PeerId blocked_peer_{}; // Peer at the front of a blocked reliable queue.
    std::uint64_t blocked_since_{}; // Time the current reliable retry began.
    std::uint64_t next_update_{}; // Earliest next network pump in milliseconds.
    std::uint64_t next_steam_attempt_{}; // Earliest automatic retry after a startup failure.
    bool steam_ready_{}; // Steam initialization completed.
    bool host_down_{}; // Previous state of the host key.
    bool loot_down_{}; // Previous state of the guest pickup key.
    bool interact_down_{}; // Keyboard interaction edge while the guest window has focus.
    bool leave_down_{}; // Previous state of the leave key.
};

} // namespace
} // namespace abyss

/// Creates a mod instance for the UE4SS loader.
extern "C" __declspec(dllexport) RC::CppUserModBase* start_mod() {
    return new abyss::MultiplayerMod();
}

/// Releases the instance during UE4SS shutdown or unload.
extern "C" __declspec(dllexport) void uninstall_mod(RC::CppUserModBase* mod) {
    delete mod;
}
