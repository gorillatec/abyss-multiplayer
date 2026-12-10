#include <windows.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <set>
#include <share.h>
#include <utility>

#include <LuaMadeSimple/LuaMadeSimple.hpp>
#include <Mod/CppUserModBase.hpp>

#include "blackjack_mailbox.hpp"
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

#include "blackjack_lua.inc"

/// Owns the session and routes state between Steam and the game-thread bridge.
class MultiplayerMod final : public RC::CppUserModBase {
public:
    /// Registers the standalone UE4SS mod and opens its diagnostic log.
    MultiplayerMod() : game_(write_log), transport_(write_log) {
        ModName = STR("AbyssMultiplayer");
        ModVersion = STR("0.1.92");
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
        blackjack_mailbox.activate(false);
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

    void on_lua_start(RC::StringViewType mod_name, RC::LuaMadeSimple::Lua& lua,
                      RC::LuaMadeSimple::Lua&, RC::LuaMadeSimple::Lua&,
                      std::vector<RC::LuaMadeSimple::Lua*>&) override {
        if (mod_name != STR("AbyssBlackjack")) return;
        lua.register_function("AbyssBlackjackNetworkStatus", blackjack_lua_status);
        lua.register_function("AbyssBlackjackNetworkSend", blackjack_lua_send);
        lua.register_function("AbyssBlackjackNetworkPoll", blackjack_lua_poll);
        blackjack_mailbox.activate(true);
    }

    void on_lua_stop(RC::StringViewType mod_name, RC::LuaMadeSimple::Lua&,
                     RC::LuaMadeSimple::Lua&, RC::LuaMadeSimple::Lua&,
                     std::vector<RC::LuaMadeSimple::Lua*>&) override {
        if (mod_name == STR("AbyssBlackjack")) blackjack_mailbox.activate(false);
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
        }
        if (steam_ready_) {
            if (leave) {
                joining_public_ = false;
                public_join_failed_ = false;
                transport_.leave();
            }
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
        if (role_ == SessionRole::guest && !game_.menu_open() && !menu) {
            if (loot) game_.request_loot(false);
            if (interact) game_.request_loot(true);
        }

        const auto guest_contacts = game_.take_local_enemy_hits(); // Read contacts before the actor snapshot that produced them.
        const auto pvp_contact = session_.pvp_enabled() ? game_.take_pvp_contact() : std::nullopt;
        GameBridge::RetryHold retry;
        auto local = game_.local_player(&retry);
        if (role_ == SessionRole::host && !host_world_ready_ && local) {
            open_host_world(local->campaign);
        }
        if (auto checkpoint = session_.take_restore()) {
            begin_restore(*checkpoint, false, true);
        }
        if (!restoring_) {
            if (const auto request = session_.take_peer_restore()) begin_restore(request->checkpoint, request->same_map_only);
        }
        if (const auto map = session_.take_heal(); map && !restoring_) game_.request_heal(*map);
        for (const auto& result : session_.take_peer_restore_results()) {
            if (result.restored) protected_checkpoints_.erase(result.peer);
            else write_log("A guest could not apply their checkpoint. Their saved slot is still available.");
        }
        for (const auto& command : game_.take_menu_commands()) {
            apply_menu(command, local, now);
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
                local = game_.local_player(&retry);
                if (role_ == SessionRole::host) {
                    if (*result) protected_checkpoints_.erase(transport_.local_id());
                }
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
        for (const auto& body : game_.take_bird_bodies()) session_.report_bird_body(body);
        session_.update(local, now, retry.host_loot, retry.enemy_map != 0);
        if (session_.pvp_enabled()) {
            if (pvp_contact) session_.submit_pvp_contact(*pvp_contact);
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
        if (session_.overflowed()) {
            write_log("Leaving because the reliable session queue exhausted its capacity.");
            transport_.leave();
            sync_role();
        }
        blackjack_mailbox.pump(session_);
        send_packets(now);

        auto remotes = session_.visible_remotes();
        const GameBridge::EnemyAuthority authority{
            local ? local->map : retry.enemy_map, session_.remote_enemy_owner(), session_.enemy_owner_generation(),
            session_.local_enemy_owner()};
        game_.publish_enemies(role_ != SessionRole::idle, authority, session_.host_id(),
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
    /// Resolves a stored profile without altering any of the game's save files.
    PositionStore active_profile(Campaign campaign) const {
        return PositionStore::open_active(position_store_root(transport_.local_id(), campaign));
    }

    /// Copies the authenticated lobby roster and local save list only while the interface is in use.
    void sync_menu(const std::optional<LocalPlayer>& local) {
        MenuView view;
        const bool hosting = role_ == SessionRole::host;
        view.connected = role_ != SessionRole::idle && !joining_public_;
        view.host_world_ready = hosting && positions_.has_value() && local && !restoring_;
        view.can_create = steam_ready_ && !transport_.lobby_pending() && role_ != SessionRole::guest && local &&
                          local->campaign != Campaign::unknown && !restoring_;
        view.server_name = positions_ ? wide_name(positions_->server_name()) : transport_.lobby_name();
        if (view.server_name.empty()) view.server_name = view.connected ? L"Steam lobby" : L"No active lobby";
        if (hosting) view.server_name += transport_.is_public_lobby() ? L"  ·  Public" : L"  ·  Invite-only";
        const auto id = transport_.local_id();
        const auto host = hosting ? id : session_.host_id();
        auto members = transport_.lobby_members();
        if (members.empty() && id) members.push_back(id);
        for (const auto member : members) {
            const auto name = transport_.display_name(member);
            view.players.push_back({member, name ? *name : member == id ? L"You" : L"Steam player", member == host,
                                    member == id, hosting && member != id && transport_.peer_connected(member)});
        }
        if (view.players.size() > 1) {
            std::stable_sort(view.players.begin(), view.players.end(), [](const auto& left, const auto& right) {
                return left.host && !right.host;
            });
        }
        view.can_invite = steam_ready_ && !transport_.lobby_pending() && role_ != SessionRole::guest && !transport_.lobby_full();
        view.can_browse_public = steam_ready_ && (role_ == SessionRole::idle || joining_public_);
        view.joining_public = joining_public_;
        view.public_join_failed = public_join_failed_;
        if (view.can_browse_public) {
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
        view.pvp_enabled = session_.pvp_enabled();
        view.carry_dead_enabled = session_.carry_dead_enabled();
        game_.publish_menu(std::move(view));
    }

    /// Refreshes the saved checkpoint list after opening a profile or recording a snapshot.
    void refresh_slots() {
        menu_slots_.clear();
        if (positions_) {
            for (const auto& slot : positions_->slots()) {
                menu_slots_.push_back({slot.id, wide_name(slot.name), slot.level});
            }
        }
    }

    /// Evaluates one local menu command using the current Steam role and gameplay snapshot.
    void apply_menu(const MenuCommand& command, const std::optional<LocalPlayer>& local, std::uint64_t now) {
        const auto id = transport_.local_id();
        if (command.action == MenuAction::leave) {
            if (role_ != SessionRole::idle) {
                transport_.leave();
                sync_role();
                game_.request_menu(false, true);
            }
            return;
        }
        if (command.action == MenuAction::invite) {
            if (steam_ready_ && !transport_.lobby_pending() && role_ != SessionRole::guest && !transport_.lobby_full()) {
                const auto name = local && role_ == SessionRole::idle ? active_profile(local->campaign).server_name() : std::string{};
                transport_.host_or_invite(true, name);
            }
            return;
        }
        if (command.action == MenuAction::browse_public || command.action == MenuAction::join_public) {
            if (!steam_ready_ || role_ != SessionRole::idle || joining_public_ || transport_.lobby_pending()) return;
            public_join_failed_ = false;
            if (command.action == MenuAction::browse_public) {
                transport_.browse_public_lobbies();
            } else {
                joining_public_ = transport_.join_public_lobby(command.selection);
                public_join_failed_ = !joining_public_;
            }
            return;
        }
        if (command.action == MenuAction::unban) {
            if (steam_ready_ && role_ != SessionRole::guest) {
                write_log(transport_.unban(command.selection) ? "Guest unbanned." : "Could not remove the ban.");
            }
            return;
        }
        if (command.action == MenuAction::kick || command.action == MenuAction::ban) {
            if (role_ == SessionRole::host) {
                if (command.action == MenuAction::kick) {
                    write_log(transport_.kick(command.selection) ? "Guest kicked." : "Could not kick the guest.");
                } else {
                    write_log(transport_.ban(command.selection) ? "Guest banned." : "Could not ban the guest.");
                }
            }
            return;
        }
        if (!local || local->campaign == Campaign::unknown || restoring_ || role_ == SessionRole::guest) return;
        const bool public_host = command.action == MenuAction::new_public_server;
        if ((public_host || command.action == MenuAction::new_server) && steam_ready_ && !transport_.lobby_pending()) {
            save_locations();
            const auto name = utf8_name(command.name);
            auto fresh = active_profile(local->campaign).activate_profile(name.empty() ? "New server" : name);
            if (!fresh) {
                write_log("Could not create the server profile.");
                return;
            }
            transport_.leave();
            sync_role();
            if (transport_.host_or_invite(false, fresh->server_name(), public_host, fresh->pvp_enabled())) {
                write_log(public_host ? "Creating a public Steam lobby." : "Creating an invite-only Steam lobby.");
            }
            return;
        }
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
        case MenuAction::teleport:
        case MenuAction::teleport_all: {
            const auto target = command.action == MenuAction::teleport ? std::optional<PeerId>(command.selection) : std::nullopt;
            const auto count = session_.teleport_to_host(target);
            if (count) {
                char message[64];
                std::snprintf(message, sizeof(message), "Teleport requested for %zu player(s).", count);
                write_log(message);
            } else {
                write_log("No eligible guests are ready to teleport in the current campaign.");
            }
            break;
        }
        case MenuAction::heal:
            if (command.selection == id) {
                game_.request_heal(local->map, true);
            } else {
                write_log(session_.heal_peer(command.selection) ? "Guest healing requested." : "The guest could not be healed.");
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
            positions_ = active_profile(campaign);
            refresh_slots();
            const bool enabled = positions_->pvp_enabled();
            session_.set_pvp_enabled(enabled);
            session_.set_carry_dead(positions_->carry_dead_enabled());
            transport_.set_lobby_pvp(enabled);
            write_log(transport_.is_public_lobby() ? "Hosting a public Steam lobby." : "Hosting an invite-only Steam lobby.");
            if (const auto checkpoint = positions_->load(transport_.local_id());
                checkpoint && checkpoint->campaign == campaign_) {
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
    void save_locations() noexcept {
        if (!positions_ || restoring_) {
            return;
        }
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
            /// Record the lobby role before the current map's simulation assignment is known.
            game_.set_spawn_role(role == SessionRole::host, false);
            save_locations();
            game_.cancel_restore();
            restoring_ = false;
            restore_admission_ = false;
            host_world_ready_ = false;
            positions_.reset();
            menu_slots_.clear();
            pending_joins_.clear();
            committed_.clear();
            protected_checkpoints_.clear();
            checkpoint_error_ = false;
            next_checkpoint_ = 0;
            role_ = role;
            session_.reset(role_, transport_.local_id());
            blackjack_mailbox.reset();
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
                blackjack_mailbox.reset();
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
    PeerId blocked_peer_{}; // Peer at the front of a blocked reliable queue.
    std::uint64_t blocked_since_{}; // Time the current reliable retry began.
    std::uint64_t next_update_{}; // Earliest next network pump in milliseconds.
    std::uint64_t next_steam_attempt_{}; // Earliest automatic retry after a startup failure.
    std::uint64_t next_menu_refresh_{}; // Menu state needs no per-frame Steam or filesystem work.
    std::vector<MenuSlot> menu_slots_; // Changed when the local checkpoint list changes.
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
