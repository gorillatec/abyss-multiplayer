#pragma once

#include "types.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace abyss {

/// A user action transferred from the Unreal UI to the session owner.
enum class MenuAction {
    invite, leave, save, load, new_server, new_public_server, browse_public, join_public, teleport, teleport_all,
    pvp, heal, kick, ban, unban, duplicate_slot, delete_slot, carry_dead,
    accept_invite, start_server, duplicate_server, delete_server, toggle_server_pvp, toggle_server_visibility,
    teleport_to_player, grant_admin, revoke_admin
};

/// One click, with a selected player or slot and an optional display name.
struct MenuCommand {
    MenuAction action{};
    std::uint64_t selection{};
    std::wstring name;
};

/// One saved multiplayer checkpoint shown in the menu.
struct MenuSlot {
    std::uint64_t id{};
    std::wstring name;
    std::uint32_t level{};
    bool operator==(const MenuSlot&) const = default;
};

/// A saved campaign previously hosted on this Steam account.
struct MenuServerSave {
    std::uint64_t id{};
    std::wstring name;
    std::uint64_t last_hosted{};
    std::uint64_t runtime_seconds{};
    bool pvp{};
    bool public_lobby{};
    bool operator==(const MenuServerSave&) const = default;
};

/// One Steam lobby member shown regardless of their current map.
struct MenuPlayer {
    PeerId id{};
    std::wstring name;
    bool host{};
    bool local{};
    bool manageable{}; ///< This lobby member has an authenticated guest connection.
    bool admin{}; ///< The host granted this guest party controls for this connection.
    bool operator==(const MenuPlayer&) const = default;
};

/// A host's persisted ban and the last Steam name obtained for that account.
struct MenuBan {
    PeerId id{};
    std::wstring name;
    bool operator==(const MenuBan&) const = default;
};

/// A compatible, joinable Steam lobby returned by the public search.
struct MenuPublicLobby {
    std::uint64_t id{};
    std::wstring name;
    unsigned players{};
    unsigned capacity{};
    bool pvp{};
    bool operator==(const MenuPublicLobby&) const = default;
};

/// Status of the latest public-lobby search.
enum class MenuLobbySearch { idle, searching, ready, failed };

/// Supplies labels and permissions without exposing Steam or disk I/O to Unreal.
struct MenuView {
    std::wstring server_name;
    std::shared_ptr<const std::vector<MenuSlot>> slots; ///< Replaced only when the slot catalog changes.
    std::vector<MenuPlayer> players;
    std::vector<MenuBan> bans;
    std::vector<MenuPublicLobby> public_lobbies;
    MenuLobbySearch public_search{};
    bool connected{};
    bool hosting{}; ///< Only the active host can grant roles or change server settings.
    bool public_game{}; ///< The visibility currently applied by Steam.
    bool busy{}; ///< A save, lobby transition, or restore is pending.
    std::uint64_t active_server{}; ///< The active hosted save cannot be deleted.
    bool can_create{};
    bool can_invite{};
    bool host_world_ready{};
    bool can_manage_bans{};
    bool pvp_enabled{};
    bool carry_dead_enabled{}; ///< Allows Corpse-Weepers to pick up fallen players and supporters.
    bool can_browse_public{};
    bool joining_public{};
    bool public_join_failed{};
    std::shared_ptr<const std::vector<MenuServerSave>> hosted_servers; ///< Newest host session first.
    PeerId pending_invite{}; ///< The specific Steam lobby shown by Join Invite, or zero for public browsing.
    bool can_start_server{};
    bool can_change_rules{}; ///< Active lobby host rights, including while in Orth.
    bool admin{}; ///< The local guest has been granted party controls.
    bool party_ready{}; ///< A playable local pawn is ready for player actions.
    /// An empty Steam profile has no saved records yet.
    const std::vector<MenuSlot>& slot_list() const {
        static const std::vector<MenuSlot> empty;
        return slots ? *slots : empty;
    }
    const std::vector<MenuServerSave>& server_list() const {
        static const std::vector<MenuServerSave> empty;
        return hosted_servers ? *hosted_servers : empty;
    }
    bool operator==(const MenuView&) const = default;
};

} // namespace abyss
