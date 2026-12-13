#include <windows.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <mutex>
#include <set>
#include <share.h>
#include <utility>

#include <LuaMadeSimple/LuaMadeSimple.hpp>
#include <Mod/CppUserModBase.hpp>

#include "game_bridge.hpp"
#include "mod_channel_mailbox.hpp"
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
constexpr std::uint64_t PublicSearchIntervalMs = 8000; // Refresh the visible browser without polling Steam every tick.
constexpr std::uint64_t NativeSaveIntervalMs = 30000; // Native saves are larger than reconnection checkpoints.

/// Timestamps for sorting server saves are independent of the movement clock.
std::uint64_t unix_seconds() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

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

/// Converts user-visible names between Unreal's strings and the persisted UTF-8 format.
std::wstring wide_name(std::string_view name) {
    wchar_t buffer[129]{};
    if (name.empty() || name.size() > 128) return {};
    const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                                          static_cast<int>(name.size()), buffer, 128);
    return {buffer, static_cast<std::size_t>(count)};
}

/// Bounds native menu names before saving them locally or advertising them on Steam.
std::string utf8_name(std::wstring_view name) {
    char buffer[129]{};
    if (name.empty() || name.size() > 32) return {};
    const auto count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(),
                                          static_cast<int>(name.size()), buffer, 128, nullptr, nullptr);
    return {buffer, static_cast<std::size_t>(count)};
}

#include "mod_channel_lua.inc"

/// Owns the session and routes state between Steam and the game-thread bridge.
class MultiplayerMod final : public RC::CppUserModBase {
public:
    /// Registers the standalone UE4SS mod and opens its diagnostic log.
    MultiplayerMod() : game_(write_log), transport_(write_log) {
        ModName = STR("AbyssMultiplayer");
        ModVersion = STR("0.1.139");
        ModDescription = STR("Made in Abyss co-op over Steam Networking Sockets");
        /// Windows accepts paths longer than MAX_PATH for the loaded module.
        wchar_t filename[32768];
        const auto length = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase),
                                               filename, _countof(filename));
        if (length > 0 && length < _countof(filename)) {
            const auto path = std::filesystem::path(filename).parent_path().parent_path() / L"multiplayer.log";
            log_file = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
        }
        write_log("Abyss Multiplayer loaded. F6 opens the multiplayer menu. F8 leaves.");
    }

    /// Stops transport and game callbacks before destroying their owners.
    ~MultiplayerMod() override {
        for (const auto& [state, owner] : mod_channel_owners) mod_channels.close_owner(owner);
        mod_channel_owners.clear();
        save_hosted_runtime(next_update_);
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

    /// Gives each Lua mod the same opt-in channel API.
    void on_lua_start(RC::StringViewType, RC::LuaMadeSimple::Lua& lua,
                      RC::LuaMadeSimple::Lua&, RC::LuaMadeSimple::Lua&,
                      std::vector<RC::LuaMadeSimple::Lua*>&) override {
        register_mod_channel_lua(lua);
    }

    /// Closes only the channels from the Lua state UE4SS is stopping.
    void on_lua_stop(RC::StringViewType, RC::LuaMadeSimple::Lua& lua,
                     RC::LuaMadeSimple::Lua&, RC::LuaMadeSimple::Lua&,
                     std::vector<RC::LuaMadeSimple::Lua*>&) override {
        unregister_mod_channel_lua(lua);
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

        const bool menu = pressed(VK_F6, menu_down_);
        const bool escape = pressed(VK_ESCAPE, escape_down_);
        const bool loot = pressed(VK_F7, loot_down_);
        const bool interact = pressed('E', interact_down_);
        const bool leave = pressed(VK_F8, leave_down_);
        if (!steam_ready_ && (menu || now >= next_steam_attempt_)) {
            next_steam_attempt_ = now + 5000;
            steam_ready_ = transport_.initialize();
            if (steam_ready_) {
                server_store_.emplace(transport_.local_id());
                refresh_hosted_servers();
            }
        }
        if (steam_ready_) {
            if (leave) leave_session();
            transport_.tick();
            sync_role();
            receive_events();
            if (joining_public_ && !transport_.lobby_pending()) {
                if (role_ == SessionRole::guest && transport_.peer_connected(session_.host_id())) {
                    joining_public_ = false;
                } else if (role_ == SessionRole::idle) {
                    joining_public_ = false;
                    public_join_failed_ = true;
                    write_log("Could not connect to the selected public lobby.");
                }
            }
        }
        if (role_ != SessionRole::idle && !game_.menu_open() && !menu) {
            if (loot && role_ == SessionRole::guest) game_.request_loot(false);
            if (interact) game_.request_loot(true);
        }

        const auto guest_contacts = game_.take_local_enemy_hits(); // Read contacts before the actor snapshot that produced them.
        const auto pvp_contact = session_.pvp_enabled() ? game_.take_pvp_contact() : std::nullopt;
        GameBridge::RetryHold retry;
        auto local = game_.local_player(&retry);
        service_server_saves();
        if (transport_.lobby_server_id() && game_.title_menu_ready() && !game_.server_save_active() &&
            (role_ == SessionRole::host || guest_save_ready_)) {
            transport_.leave();
            sync_role();
        }
        if (role_ == SessionRole::guest && !guest_save_ready_) local.reset();
        if (role_ == SessionRole::host && !host_world_ready_ && local) {
            open_host_world(local->campaign);
        }
        if (role_ != SessionRole::guest || guest_save_ready_) {
            if (auto checkpoint = session_.take_restore()) begin_restore(*checkpoint, false, true);
        }
        for (const auto& result : session_.take_peer_restore_results()) {
            if (result.restored || result.interrupted) protected_checkpoints_.erase(result.peer);
            else write_log("A guest could not apply their checkpoint. Their saved slot is still available.");
        }
        for (const auto& command : game_.take_menu_commands()) {
            apply_menu(command, local, now);
        }
        // Apply both host and delegated actions on the same pump, after any role revocations.
        while (const auto request = session_.take_moderation()) {
            if (role_ != SessionRole::host || !transport_.peer_connected(request->target)) continue;
            if (request->action == PartyAction::kick)
                write_log(transport_.kick(request->target) ? "Guest kicked." : "Could not kick the guest.");
            else if (request->action == PartyAction::ban)
                write_log(transport_.ban(request->target) ? "Guest banned." : "Could not ban the guest.");
        }
        if (!restoring_) {
            if (const auto request = session_.take_peer_restore()) {
                game_.request_menu(false, true);
                begin_restore(request->checkpoint, request->same_map_only);
            }
        }
        if (const auto map = session_.take_heal(); map && !restoring_)
            game_.request_heal(*map, role_ == SessionRole::host);
        if (steam_ready_ && role_ == SessionRole::idle && !joining_public_ && !transport_.lobby_pending() &&
            now >= next_public_search_ && game_.public_browser_visible()) {
            next_public_search_ = now + PublicSearchIntervalMs;
            transport_.browse_public_lobbies();
        }
        if (menu || (game_.menu_open() && now >= next_menu_refresh_)) {
            next_menu_refresh_ = now + 125;
            sync_menu(local);
        }
        if (menu || escape || leave) game_.request_menu(menu, leave, escape);
        if (restoring_) {
            if (const auto result = game_.take_restore_result()) {
                restoring_ = false;
                if (restore_admission_) session_.complete_restore(*result);
                else session_.complete_peer_restore(*result);
                restore_admission_ = false;
                if (role_ == SessionRole::host) {
                    if (*result) protected_checkpoints_.erase(transport_.local_id());
                }
                write_log(*result ? "Saved player checkpoint restored." : "Saved player checkpoint could not be fully restored.");
            }
            // Same-map teleports retain a stationary pose. Actual travel clears the bridge's local pawn.
            local = game_.local_player(&retry);
        }
        observe_map(local ? local->map : 0);
        const auto send_loot_grants = [&] {
            for (const auto& grant : game_.take_host_loot_grants()) {
                if (session_.send_loot_grant(grant) && !grant.items.empty()) write_log("Host sent shared loot to its claimant.");
            }
        };
        // Settle native awards before a death changes the map owner or invalidates a claim.
        if (retry.enemy_map || session_.host_loot_suspended()) send_loot_grants();
        for (const auto& body : game_.take_bird_bodies()) session_.report_bird_body(body);
        session_.update(local, now, retry.host_loot, retry.enemy_map != 0, retry.dead);
        game_.exchange_party(session_);
        for (const auto& event : game_.exchange_throws(session_.take_throws())) session_.publish_throw(event);
        if (session_.pvp_enabled()) {
            if (pvp_contact && session_.submit_pvp_contact(*pvp_contact)) game_.accept_pvp_contact(*pvp_contact);
            for (const auto& strike : game_.take_approved_pvp_strikes()) session_.send_pvp_damage(strike);
        }
        game_.publish_pvp(local ? session_.pvp_rule() : 0, transport_.local_id(), role_ == SessionRole::host,
                          session_.take_pvp_strikes());
        if (const auto enemies = game_.local_enemies(session_.enemy_owner_generation())) {
            session_.update_enemies(*enemies, now);
        }
        if (const auto shot = game_.exchange_bird_shots(local ? local->map : 0, session_.enemy_owner_generation(),
                                                        session_.take_bird_shots())) {
            if (shot->attack) session_.report_bird_shot(shot->enemy, shot->carry, shot->attack);
            else session_.abort_bird_carry(shot->enemy, shot->carry);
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
        if (role_ != SessionRole::idle && now >= next_native_save_) {
            next_native_save_ = now + NativeSaveIntervalMs;
            save_hosted_runtime(now);
            if (local && !local->downed && !retry.dead) persist_native_save();
        }
        if (session_.overflowed()) {
            write_log("Leaving because the reliable session queue exhausted its capacity.");
            transport_.leave();
            sync_role();
        }
        mod_channels.pump(session_);
        send_packets(now);

        auto remotes = session_.visible_remotes();
        const GameBridge::EnemyAuthority authority{
            local ? local->map : retry.enemy_map, session_.remote_enemy_owner(), session_.enemy_owner_generation(),
            session_.local_enemy_owner()};
        game_.publish_enemies(role_ != SessionRole::idle, authority, authority.generation ? authority.remote : session_.host_id(),
                              session_.enemy_authority_map(), session_.visible_enemies(), session_.enemy_restore_seed());
        game_.publish_bird_bodies(session_.carry_dead_enabled(), session_.bird_bodies());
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
    /// Holds the target identity until the game thread finishes a native save operation.
    struct PendingServerSave {
        std::uint64_t request{};
        HostedServer target;
        std::optional<HostedServer> source; ///< Set while duplicating an existing hosted world.
        PeerId guest_host{}; ///< Set when booting the local guest's copy of a remote world.
        bool invite{};
        bool create_only{}; ///< Never open an occupied slot for a newly allocated server.
        bool flushing{}; ///< Wait for the previous native world before replacing its slot.
        bool publishing{}; ///< The native world opened, but Steam has yet to confirm its lobby.
    };

    /// Resolves a stored profile without altering any of the game's save files.
    PositionStore active_profile(Campaign campaign) const {
        return PositionStore::open_active(position_store_root(transport_.local_id(), campaign));
    }

    /// Copies the authenticated lobby roster and local save list only while the interface is in use.
    void sync_menu(const std::optional<LocalPlayer>& local) {
        MenuView view;
        const bool hosting = role_ == SessionRole::host;
        view.connected = role_ != SessionRole::idle && !joining_public_;
        view.hosting = hosting;
        view.public_game = hosting && transport_.is_public_lobby();
        view.active_server = hosted_ ? hosted_->id : 0;
        view.busy = transport_.lobby_pending() || pending_server_save_.has_value() || restoring_ || returning_;
        view.host_world_ready = hosting && positions_.has_value() && local && !restoring_;
        view.can_change_rules = hosting && (hosted_.has_value() || view.host_world_ready);
        const bool playable = local && local->campaign != Campaign::unknown;
        view.can_create = steam_ready_ && !transport_.lobby_pending() && role_ != SessionRole::guest &&
                          (playable || game_.title_menu_ready()) && !view.busy;
        view.can_start_server = view.can_create;
        view.server_name = hosted_ ? wide_name(hosted_->name) : transport_.lobby_name();
        if (view.server_name.empty() && positions_) view.server_name = wide_name(positions_->server_name());
        if (view.server_name.empty()) view.server_name = view.connected ? L"Steam lobby" : L"No active lobby";
        if (hosting) view.server_name += transport_.is_public_lobby() ? L"  ·  Public" : L"  ·  Invite-only";
        const auto id = transport_.local_id();
        const auto host = hosting ? id : session_.host_id();
        view.admin = session_.is_admin(id);
        view.party_ready = playable && !view.busy;
        auto members = transport_.lobby_members();
        if (members.empty() && id) members.push_back(id);
        for (const auto member : members) {
            const auto name = transport_.display_name(member);
            const bool manageable = member != id && session_.party_guest(member) &&
                                    (hosting ? transport_.peer_connected(member) : view.admin);
            view.players.push_back({member, name ? *name : member == id ? L"You" : L"Steam player", member == host,
                                    member == id, manageable, session_.is_admin(member)});
        }
        if (view.players.size() > 1) {
            std::stable_sort(view.players.begin(), view.players.end(), [](const auto& left, const auto& right) {
                return left.host && !right.host;
            });
        }
        view.can_invite = steam_ready_ && !transport_.lobby_pending() && role_ != SessionRole::guest &&
                          !transport_.lobby_full() && (hosting || view.can_create);
        view.can_browse_public = steam_ready_ && role_ == SessionRole::idle && !view.busy;
        view.pending_invite = steam_ready_ && !view.busy && role_ == SessionRole::idle
            ? transport_.pending_invite_lobby() : 0;
        view.joining_public = joining_public_;
        view.public_join_failed = public_join_failed_;
        if (view.can_browse_public && game_.public_browser_visible()) {
            switch (transport_.public_lobby_search()) {
            case PublicLobbySearch::idle: break;
            case PublicLobbySearch::searching: view.public_search = MenuLobbySearch::searching; break;
            case PublicLobbySearch::ready: view.public_search = MenuLobbySearch::ready; break;
            case PublicLobbySearch::failed: view.public_search = MenuLobbySearch::failed; break;
            }
            for (const auto& lobby : transport_.public_lobbies()) {
                view.public_lobbies.push_back({lobby.id, lobby.name, lobby.players, lobby.capacity, lobby.pvp});
            }
        }
        view.can_manage_bans = steam_ready_ && role_ != SessionRole::guest;
        if (view.can_manage_bans) {
            for (auto& ban : transport_.banned_players()) view.bans.push_back({ban.peer, std::move(ban.display_name)});
        }
        view.slots = menu_slots_;
        view.hosted_servers = hosted_servers_;
        view.pvp_enabled = session_.pvp_enabled();
        view.carry_dead_enabled = session_.carry_dead_enabled();
        game_.publish_menu(std::move(view));
    }

    /// Refreshes the saved checkpoint list after opening a profile or recording a snapshot.
    void refresh_slots() {
        auto slots = std::make_shared<std::vector<MenuSlot>>();
        if (positions_) {
            for (const auto& slot : positions_->slots()) {
                slots->push_back({slot.id, wide_name(slot.name), slot.level});
            }
        }
        menu_slots_ = std::move(slots);
    }

    /// Rebuilds the menu list when a world is started, copied, deleted, or edited.
    void refresh_hosted_servers() {
        if (!server_store_) return;
        auto catalog = std::make_shared<std::vector<MenuServerSave>>();
        for (const auto& server : server_store_->list()) {
            catalog->push_back({server.id, wide_name(server.name), server.last_hosted,
                                server.runtime_seconds, server.pvp, server.public_lobby});
        }
        hosted_servers_ = std::move(catalog);
    }

    /// Keep the old lobby and native world intact until the game thread confirms the final save.
    bool queue_world_launch(PendingServerSave pending) {
        const auto id = transport_.local_id();
        const bool active = game_.server_save_active();
        if (pending_server_save_ || restoring_ || returning_ || (!active && (pending.flushing || hosted_))) return false;
        pending.request = ++next_server_save_request_;
        if (active && !pending.flushing) {
            pending.flushing = true;
            const auto expected = hosted_ ? server_save_slot(id, id, hosted_->id) : std::wstring{};
            if (!game_.request_server_save({ServerSaveOperation::persist, expected, {},
                                             Campaign::unknown, false, pending.request})) return false;
        } else {
            pending.flushing = false;
            const auto owner = pending.guest_host ? pending.guest_host : id;
            const auto slot = server_save_slot(id, owner, pending.target.id);
            if (!save_locations() || !game_.request_server_save({ServerSaveOperation::launch, slot, {},
                    pending.target.campaign, pending.create_only, pending.request, transport_.local_name()})) return false;
            if (!pending.guest_host) {
                transport_.leave();
                sync_role(true); // This leave is part of a switch, not an exit to the title.
            }
            game_.request_menu(false, true);
        }
        pending_server_save_ = std::move(pending);
        return true;
    }

    /// Queues an isolated native load before advertising the hosted world to Steam.
    bool launch_hosted_server(HostedServer server, bool create_only, bool invite) {
        if (!server_store_ || transport_.lobby_pending() || role_ == SessionRole::guest) return false;
        return queue_world_launch({0, std::move(server), {}, 0, invite, create_only});
    }

    /// A late completion must never start or rejoin a lobby after Leave.
    void cancel_server_launch() {
        if (!pending_server_save_ || pending_server_save_->source) return;
        if (!pending_server_save_->publishing) game_.cancel_server_launch(pending_server_save_->request);
        pending_server_save_.reset();
    }

    /// Publish only after the game opens the new server's own campaign.
    void create_hosted_server(std::string_view name, bool public_lobby, bool invite,
                              const std::optional<LocalPlayer>& local) {
        if (!server_store_ || pending_server_save_ || (!local && !game_.title_menu_ready())) return;
        const auto campaign = local && local->campaign != Campaign::unknown ? local->campaign : Campaign::deep;
        const auto preferences = active_profile(campaign);
        auto server = server_store_->create(name, campaign, public_lobby, preferences.pvp_enabled(),
                                             preferences.carry_dead_enabled());
        if (!server || !launch_hosted_server(*server, true, invite)) {
            write_log("Could not prepare an isolated multiplayer server save.");
        }
    }

    /// Resumes a remote world's local save only after the host's Steam socket is authenticated.
    void launch_guest_save() {
        if (role_ != SessionRole::guest || !guest_host_ || guest_save_ready_ || pending_server_save_ || returning_) return;
        const auto server_id = transport_.lobby_server_id();
        if (!server_id) {
            write_log("The host did not provide a multiplayer save ID. Leaving the current character unchanged.");
            public_join_failed_ = true;
            transport_.leave();
            sync_role();
            return;
        }
        HostedServer target;
        target.id = server_id;
        target.campaign = transport_.lobby_campaign();
        if (!queue_world_launch({0, std::move(target), {}, guest_host_})) {
            write_log("Could not queue the guest's dedicated server save.");
            public_join_failed_ = true;
            transport_.leave();
            sync_role();
        }
    }

    /// Finishes one validated native-save transaction and preserves unrelated lobby state.
    void service_server_saves() {
        while (const auto result = game_.take_server_save_result()) {
            if (result->operation == ServerSaveOperation::return_title) {
                returning_ = false;
                write_log(result->success ? "Multiplayer session closed. Returned to title." :
                                            "Could not safely return to title. Retry with F8.");
                continue;
            }
            if (result->operation == ServerSaveOperation::persist && !result->request) {
                if (!result->success) write_log("Could not write the current multiplayer world to its native save.");
                else next_checkpoint_ = 0; // Commit the corresponding party positions on this pump.
                continue;
            }
            if (!pending_server_save_ || result->request != pending_server_save_->request) continue;
            auto finished = std::exchange(pending_server_save_, std::nullopt);
            const auto& target = finished->target;
            if (finished->guest_host && (role_ != SessionRole::guest || guest_host_ != finished->guest_host ||
                transport_.lobby_server_id() != target.id)) continue;
            if (finished->flushing) {
                const bool guest = finished->guest_host != 0;
                if (result->operation == ServerSaveOperation::persist && result->success &&
                    queue_world_launch(std::move(*finished))) continue;
                write_log("Server switch cancelled. The previous world could not be saved or the next load could not be queued.");
                if (guest) {
                    public_join_failed_ = true;
                    transport_.leave();
                    sync_role();
                }
                continue;
            }
            if (finished->source) {
                if (result->success && server_store_ && server_store_->duplicate_checkpoints(*finished->source, target)) {
                    refresh_hosted_servers();
                    write_log("Duplicated the multiplayer server save.");
                } else {
                    write_log("Could not duplicate the multiplayer server save.");
                }
            } else if (finished->guest_host) {
                if (result->success) guest_save_ready_ = true;
                else {
                    write_log("Could not load the dedicated guest save.");
                    public_join_failed_ = true;
                    if (game_.server_save_active()) request_title_return();
                    transport_.leave();
                    sync_role();
                }
            } else if (!result->success) {
                write_log("Could not start the saved multiplayer world.");
            } else if (transport_.host_or_invite(finished->invite, target.name, target.public_lobby,
                                                 target.pvp, target.id, target.campaign)) {
                finished->publishing = true;
                pending_server_save_ = std::move(finished);
            } else {
                write_log("Steam could not start the hosted world. Returning to title.");
                request_title_return();
            }
        }
        launch_guest_save();
    }

    /// Persists the currently loaded multiplayer slot without touching any numbered game save.
    bool persist_native_save() {
        if (!game_.server_save_active() || pending_server_save_ || restoring_ || returning_) return false;
        const auto local = transport_.local_id();
        const auto owner = role_ == SessionRole::host ? local : guest_host_;
        const auto server = hosted_ ? hosted_->id : transport_.lobby_server_id();
        const auto slot = server_save_slot(local, owner, server);
        if (slot.empty() || (role_ == SessionRole::guest && !guest_save_ready_)) return false;
        if (game_.request_server_save({ServerSaveOperation::persist, slot, {}, Campaign::unknown, false, 0})) return true;
        write_log("Could not queue a native multiplayer save.");
        return false;
    }

    /// Accounts for hosting time in whole seconds without losing the fractional remainder.
    void save_hosted_runtime(std::uint64_t now) {
        if (!hosted_ || !server_store_ || !hosted_since_ || now <= hosted_since_) return;
        const auto seconds = (now - hosted_since_) / 1000;
        if (!seconds) return;
        const auto previous = hosted_->runtime_seconds;
        hosted_->runtime_seconds += std::min(seconds, std::numeric_limits<std::uint64_t>::max() - previous);
        if (server_store_->update(*hosted_)) {
            hosted_since_ += seconds * 1000;
            if (hosted_servers_) {
                auto catalog = std::make_shared<std::vector<MenuServerSave>>(*hosted_servers_);
                for (auto& row : *catalog) {
                    if (row.id == hosted_->id) row.runtime_seconds = hosted_->runtime_seconds;
                }
                hosted_servers_ = std::move(catalog);
            }
        } else hosted_->runtime_seconds = previous;
    }

    /// A single queued exit covers the hotkey, the menu and a guest losing their host.
    void request_title_return() {
        if (returning_) return;
        game_.request_menu(false, true);
        returning_ = game_.request_server_save({ServerSaveOperation::return_title, {}, {}});
        if (!returning_) write_log("Could not queue the return to title. Retry with F8.");
    }

    /// Cancel a pending connection without sending a single-player game back to the title.
    void leave_session() {
        joining_public_ = public_join_failed_ = false;
        const bool starting = pending_server_save_ && !pending_server_save_->source;
        cancel_server_launch();
        if (game_.server_save_active() || starting) request_title_return();
        transport_.leave();
        sync_role();
    }

    /// Evaluates one local menu command using the current Steam role and gameplay snapshot.
    void apply_menu(const MenuCommand& command, const std::optional<LocalPlayer>& local, std::uint64_t now) {
        const auto id = transport_.local_id();
        if (command.action == MenuAction::leave) {
            leave_session();
            return;
        }
        if (returning_ || pending_server_save_) return;
        if (command.action == MenuAction::invite) {
            if (steam_ready_ && !transport_.lobby_pending() && role_ != SessionRole::guest && !transport_.lobby_full()) {
                if (role_ == SessionRole::host) transport_.host_or_invite();
                else create_hosted_server({}, false, true, local);
            }
            return;
        }
        if (command.action == MenuAction::browse_public) {
            if (steam_ready_ && role_ == SessionRole::idle && !joining_public_ && !transport_.lobby_pending() &&
                game_.public_browser_visible()) {
                public_join_failed_ = false;
                next_public_search_ = now + PublicSearchIntervalMs;
                transport_.browse_public_lobbies();
            }
            return;
        }
        if (command.action == MenuAction::join_public || command.action == MenuAction::accept_invite) {
            if (!steam_ready_ || role_ != SessionRole::idle || joining_public_ || transport_.lobby_pending()) return;
            joining_public_ = command.action == MenuAction::accept_invite
                ? transport_.join_pending_invite(command.selection) : transport_.join_public_lobby(command.selection);
            public_join_failed_ = !joining_public_;
            return;
        }
        if (command.action == MenuAction::unban) {
            if (steam_ready_ && role_ != SessionRole::guest) {
                write_log(transport_.unban(command.selection) ? "Guest unbanned." : "Could not remove the ban.");
            }
            return;
        }
        if (command.action == MenuAction::grant_admin || command.action == MenuAction::revoke_admin) {
            const bool grant = command.action == MenuAction::grant_admin;
            if (role_ == SessionRole::host && transport_.peer_connected(command.selection) &&
                session_.set_admin(command.selection, grant))
                write_log(grant ? "Admin access granted for this connection." : "Admin access revoked.");
            return;
        }
        // Only these six player actions are available to a guest with a host-issued role.
        const auto party = [&](PartyAction action) {
            if (!local || restoring_ || !session_.request_party_action(action, command.selection))
                write_log("Player action unavailable for this target or map.");
        };
        switch (command.action) {
        case MenuAction::teleport: return party(PartyAction::bring);
        case MenuAction::teleport_to_player: return party(PartyAction::visit);
        case MenuAction::teleport_all: return party(PartyAction::bring_all);
        case MenuAction::heal: return party(PartyAction::heal);
        case MenuAction::kick: return party(PartyAction::kick);
        case MenuAction::ban: return party(PartyAction::ban);
        default: break;
        }
        const bool public_host = command.action == MenuAction::new_public_server;
        if ((public_host || command.action == MenuAction::new_server) && steam_ready_ && !transport_.lobby_pending()) {
            if (!restoring_ && role_ != SessionRole::guest) create_hosted_server(utf8_name(command.name), public_host, false, local);
            return;
        }
        const bool server_action = command.action == MenuAction::start_server ||
            command.action == MenuAction::duplicate_server || command.action == MenuAction::delete_server ||
            command.action == MenuAction::toggle_server_pvp || command.action == MenuAction::toggle_server_visibility;
        if (server_action) {
            if (!server_store_ || pending_server_save_ || role_ == SessionRole::guest) return;
            auto server = server_store_->find(command.selection);
            if (!server || !server->last_hosted) return;
            switch (command.action) {
            case MenuAction::start_server:
                if (!restoring_ && !launch_hosted_server(*server, false, false))
                    write_log("Could not queue the saved multiplayer world.");
                return;
            case MenuAction::duplicate_server: {
                if (hosted_ && hosted_->id == server->id) {
                    if (!game_.server_save_active() || !save_locations()) {
                        write_log("Could not save the running world before duplication.");
                        return;
                    }
                    save_hosted_runtime(now);
                    *server = *hosted_;
                }
                auto copy = server_store_->create(server->name, server->campaign, server->public_lobby,
                                                   server->pvp, server->carry_dead);
                if (!copy) {
                    write_log("Could not reserve a new multiplayer save for the copy.");
                    return;
                }
                const auto request = ++next_server_save_request_;
                if (game_.request_server_save({ServerSaveOperation::duplicate, server_save_slot(id, id, server->id),
                                               server_save_slot(id, id, copy->id), server->campaign, false, request})) {
                    pending_server_save_ = PendingServerSave{request, std::move(*copy), std::move(server)};
                } else write_log("Could not queue duplication of the selected world.");
                return;
            }
            case MenuAction::delete_server:
                if ((!hosted_ || hosted_->id != server->id) && server_store_->retire(server->id)) refresh_hosted_servers();
                return;
            case MenuAction::toggle_server_pvp:
            case MenuAction::toggle_server_visibility:
                if (command.action == MenuAction::toggle_server_pvp) server->pvp = !server->pvp;
                else server->public_lobby = !server->public_lobby;
                if (!server_store_->update(*server)) {
                    write_log("Could not save the server options.");
                    return;
                }
                if (hosted_ && hosted_->id == server->id) {
                    if (command.action == MenuAction::toggle_server_visibility &&
                        !transport_.set_lobby_visibility(server->public_lobby, server->pvp)) {
                        write_log("Steam rejected the visibility change. The current lobby kept its previous type.");
                        if (!server_store_->update(*hosted_)) write_log("Could not restore saved lobby visibility.");
                        return;
                    }
                    *hosted_ = *server;
                    session_.set_pvp_enabled(server->pvp);
                    transport_.set_lobby_pvp(server->pvp);
                }
                refresh_hosted_servers();
                return;
            default: return;
            }
        }
        if (role_ == SessionRole::host && hosted_ && server_store_ &&
            (command.action == MenuAction::pvp || command.action == MenuAction::carry_dead)) {
            auto saved = *hosted_;
            const bool pvp = command.action == MenuAction::pvp;
            if (pvp) saved.pvp = !saved.pvp;
            else saved.carry_dead = !saved.carry_dead;
            if (!server_store_->update(saved)) {
                write_log("Could not save the multiplayer rule.");
                return;
            }
            *hosted_ = saved;
            if (pvp) {
                active_profile(saved.campaign).save_pvp(saved.pvp);
                session_.set_pvp_enabled(saved.pvp);
                transport_.set_lobby_pvp(saved.pvp);
                write_log(saved.pvp ? "PvP enabled." : "PvP disabled.");
            } else {
                active_profile(saved.campaign).save_carry_dead(saved.carry_dead);
                session_.set_carry_dead(saved.carry_dead);
            }
            refresh_hosted_servers();
            return;
        }
        if (!local || local->campaign == Campaign::unknown || restoring_ || role_ == SessionRole::guest) return;
        if (role_ != SessionRole::host || !positions_ || local->campaign != campaign_) return;
        switch (command.action) {
        case MenuAction::save:
            if (positions_->save_slot(command.selection, utf8_name(command.name), id, session_.checkpoints())) {
                refresh_slots();
                write_log("Party checkpoints saved.");
            } else {
                write_log("Could not save the party checkpoints.");
            }
            break;
        case MenuAction::load: {
            const auto saved = positions_->load_slot(command.selection);
            if (!saved) {
                write_log("Could not read the selected checkpoint slot.");
                break;
            }
            const auto host = std::ranges::find(*saved, id, &CheckpointRecord::first);
            if (host == saved->end() || host->second.campaign != campaign_) break;
            save_locations();
            auto loaded = positions_->activate_profile(positions_->server_name(), *saved);
            if (!loaded) {
                write_log("Could not activate the selected checkpoint slot.");
                break;
            }
            positions_ = std::move(loaded);
            committed_.clear();
            protected_checkpoints_.clear();
            next_checkpoint_ = now + CheckpointIntervalMs;
            for (const auto& [peer, checkpoint] : *saved) {
                protected_checkpoints_.insert(peer);
                if (peer != id) session_.restore_peer(peer, checkpoint);
            }
            begin_restore(host->second);
            game_.request_menu(false, true);
            write_log("Restoring party checkpoints.");
            break;
        }
        case MenuAction::duplicate_slot:
            if (positions_->duplicate_slot(command.selection, id)) {
                refresh_slots();
                write_log("Copied a named checkpoint.");
            } else {
                write_log("Could not copy the selected checkpoint.");
            }
            break;
        case MenuAction::delete_slot:
            if (positions_->delete_slot(command.selection, id)) {
                refresh_slots();
                write_log("Removed a named checkpoint from the save list.");
            } else {
                write_log("Could not remove the selected checkpoint.");
            }
            break;
        case MenuAction::carry_dead: {
            const bool enabled = !session_.carry_dead_enabled();
            if (positions_->save_carry_dead(enabled)) {
                session_.set_carry_dead(enabled);
                write_log(enabled ? "Corpse-Weeper fallen ally pickup enabled." : "Corpse-Weeper fallen ally pickup disabled.");
            }
            break;
        }
        case MenuAction::pvp: {
            const bool enabled = !session_.pvp_enabled();
            if (positions_->save_pvp(enabled)) {
                session_.set_pvp_enabled(enabled);
                transport_.set_lobby_pvp(enabled);
                write_log(enabled ? "PvP enabled." : "PvP disabled.");
            } else {
                write_log("Could not save the PvP setting.");
            }
            break;
        }
        default: break;
        }
    }

    /// Opens the host account's checkpoint store for the active campaign.
    void open_host_world(Campaign campaign) {
        host_world_ready_ = true;
        campaign_ = campaign;
        if (campaign != Campaign::unknown) {
            positions_ = hosted_ && server_store_ ? server_store_->checkpoints(hosted_->id) : active_profile(campaign);
            refresh_slots();
            const bool enabled = hosted_ ? hosted_->pvp : positions_->pvp_enabled();
            session_.set_pvp_enabled(enabled);
            session_.set_carry_dead(hosted_ ? hosted_->carry_dead : positions_->carry_dead_enabled());
            transport_.set_lobby_pvp(enabled);
            write_log(transport_.is_public_lobby() ? "Hosting a public Steam lobby." : "Hosting an invite-only Steam lobby.");
            if (const auto checkpoint = positions_->load(transport_.local_id());
                !hosted_ && checkpoint && checkpoint->campaign == campaign_) {
                protected_checkpoints_.insert(transport_.local_id());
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
        protected_checkpoints_.erase(peer); // Admission starts with no prior-session pose to overwrite the saved seed.
        write_log(checkpoint ? "Peer joined with a saved location." : "Peer joined without a saved location.");
    }

    /// Pauses published poses until the game thread finishes applying the checkpoint.
    void begin_restore(const PlayerCheckpoint& checkpoint, bool same_map_only = false, bool admission = false) {
        restoring_ = true;
        restore_admission_ = admission;
        game_.request_restore(checkpoint, same_map_only);
        write_log("Restoring saved player location.");
    }

    /// Flushes changed, verified locations on the pump and before discarding a peer.
    bool save_locations() noexcept {
        if (!positions_) return true;
        if (restoring_) return false;
        bool success = true;
        try {
            for (const auto& [peer, point] : session_.checkpoints()) {
                if (point.campaign != campaign_ || protected_checkpoints_.contains(peer)) {
                    continue;
                }
                const auto saved = committed_.find(peer);
                if (saved != committed_.end()) {
                    const auto& prev = saved->second;
                    if (prev.map == point.map && prev.level == point.level && prev.pose.x == point.pose.x &&
                        prev.pose.y == point.pose.y && prev.pose.z == point.pose.z && prev.pose.yaw == point.pose.yaw &&
                        prev.vitals == point.vitals && prev.live == point.live && same_stock_checkpoint(prev.stock, point.stock)) {
                        continue;
                    }
                }
                if (positions_->save(peer, point)) {
                    if (saved == committed_.end()) write_log("Saved player location checkpoint.");
                    committed_.insert_or_assign(peer, point);
                } else {
                    success = false;
                    if (checkpoint_error_) continue;
                    checkpoint_error_ = true;
                    write_log("Could not save a player location checkpoint.");
                }
            }
        } catch (...) {
            write_log("Player location checkpoint failed.");
            return false;
        }
        return success;
    }

    /// Starts a fresh gameplay roster when a new Steam role takes effect.
    void sync_role(bool switching_server = false) {
        const auto role = session_role(transport_.role());
        // A failed asynchronous CreateLobby never changes the role from idle.
        if (pending_server_save_ && pending_server_save_->publishing && !transport_.lobby_pending()) {
            const auto& target = pending_server_save_->target;
            if (role != SessionRole::host || transport_.lobby_server_id() != target.id ||
                transport_.lobby_campaign() != target.campaign || !game_.server_save_active()) {
                pending_server_save_.reset();
                if (role != SessionRole::idle) transport_.leave();
                write_log("Steam did not publish the loaded server. Returning to title.");
                if (game_.server_save_active()) request_title_return();
                return;
            }
        }
        if (role != role_) {
            if (role == SessionRole::idle && !switching_server && game_.server_save_active() &&
                (role_ == SessionRole::host || guest_save_ready_ || pending_server_save_))
                request_title_return();
            auto published = pending_server_save_ && pending_server_save_->publishing
                ? std::move(pending_server_save_->target) : std::optional<HostedServer>{};
            cancel_server_launch();
            /// Record the lobby role before the current map's simulation assignment is known.
            game_.set_spawn_role(role == SessionRole::host, false);
            save_hosted_runtime(next_update_);
            save_locations();
            game_.cancel_restore();
            restoring_ = false;
            restore_admission_ = false;
            host_world_ready_ = false;
            positions_.reset();
            menu_slots_.reset();
            pending_joins_.clear();
            committed_.clear();
            protected_checkpoints_.clear();
            checkpoint_error_ = false;
            next_checkpoint_ = 0;
            next_native_save_ = next_update_ + NativeSaveIntervalMs; // The game thread handles the settled map entry.
            role_ = role;
            hosted_.reset();
            hosted_since_ = 0;
            guest_host_ = 0;
            guest_save_ready_ = false;
            if (role == SessionRole::host && server_store_) {
                hosted_ = server_store_->find(transport_.lobby_server_id());
                // A transient catalog read failure must never open the general campaign profile.
                if (published && (!hosted_ || hosted_->campaign != published->campaign)) hosted_ = std::move(published);
                if (hosted_) {
                    hosted_->last_hosted = unix_seconds();
                    hosted_since_ = next_update_;
                    if (!server_store_->update(*hosted_)) write_log("Could not record the last hosted time.");
                    refresh_hosted_servers();
                }
            }
            session_.reset(role_, transport_.local_id());
            if (hosted_) {
                // Native travel already verified the campaign. Guests can resume while the
                // host is still in character creation or a scripted scene without a playable pawn.
                open_host_world(hosted_->campaign);
            }
            mod_channels.reset();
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
                        guest_host_ = event.peer;
                        game_.set_spawn_role(false, true);
                    }
                }
                break;
            case TransportEventKind::peer_left:
                save_locations();
                pending_joins_.erase(std::remove(pending_joins_.begin(), pending_joins_.end(), event.peer), pending_joins_.end());
                if (role_ == SessionRole::guest) {
                    persist_native_save();
                    guest_host_ = 0;
                    guest_save_ready_ = false;
                    game_.set_spawn_role(false, false);
                    game_.cancel_restore();
                    restoring_ = false;
                }
                session_.on_peer_left(event.peer);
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
                mod_channels.reset();
                break;
            }
        }
    }

    /// A blocked Steam socket must never hold up another guest's movement or reliable events.
    void send_packets(std::uint64_t now) {
        const auto stalled = session_.drain_packets(now, BatchLimit, [this](const SessionPacket& packet) {
            return transport_.send(packet.peer, packet.bytes.data(), packet.bytes.size(), packet.reliable);
        });
        if (!stalled.empty()) save_locations();
        for (const auto peer : stalled) {
            write_log("Disconnecting a peer whose reliable send queue could not make progress.");
            transport_.disconnect(peer);
            session_.on_peer_left(peer);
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
            next_checkpoint_ = 0;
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
    std::optional<HostedServerStore> server_store_; // Local Steam account's available multiplayer worlds.
    std::shared_ptr<const std::vector<MenuServerSave>> hosted_servers_; // Shared until a world changes.
    std::optional<HostedServer> hosted_; // Current Steam lobby's saved world.
    std::optional<PendingServerSave> pending_server_save_; // One native load or copy at a time.
    PeerId guest_host_{}; // Set only for the authenticated connection to the lobby host.
    bool guest_save_ready_{}; // Admission waits until the guest's isolated world has loaded.
    bool returning_{}; // Reject new menu actions until title travel finishes or fails.
    std::uint64_t hosted_since_{}; // Monotonic anchor for the current total play time.
    std::uint64_t next_server_save_request_{};
    std::uint64_t next_native_save_{};
    std::map<PeerId, PlayerCheckpoint> committed_; // Avoid rewriting unchanged records.
    std::set<PeerId> protected_checkpoints_; // Preserve freshly loaded seeds until the associated player restores or rejoins.
    std::vector<PeerId> pending_joins_; // Guests connected before the host loaded a campaign.
    Campaign campaign_{}; // Campaign selected when the host enters gameplay.
    std::uint64_t next_checkpoint_{}; // Next periodic checkpoint write time.
    bool host_world_ready_{}; // The host has entered gameplay.
    bool restoring_{}; // The game thread is applying a saved location.
    bool checkpoint_error_{}; // Avoid repeating messages on a failing disk.
    SessionRole role_{SessionRole::idle}; // Current gameplay session role.
    MapId last_map_{}; // Last logged map key.
    std::size_t visible_count_{}; // Last logged number of same-map peers.
    std::uint64_t next_update_{}; // Earliest next network pump in milliseconds.
    std::uint64_t next_steam_attempt_{}; // Earliest automatic retry after a startup failure.
    std::uint64_t next_menu_refresh_{}; // Menu state needs no per-frame Steam or filesystem work.
    std::uint64_t next_public_search_{};
    std::shared_ptr<const std::vector<MenuSlot>> menu_slots_; // Shared until a party slot changes.
    bool joining_public_{}; // The browser waits for the authenticated P2P connection.
    bool public_join_failed_{}; // Cleared by a fresh search or another join attempt.
    bool steam_ready_{}; // Steam initialization completed.
    bool menu_down_{}; // Previous state of F6.
    bool escape_down_{}; // Previous state of Escape.
    bool restore_admission_{}; // Only an initial join restore gates admission to the session.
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
