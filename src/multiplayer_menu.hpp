#pragma once

#include "types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace abyss {

/// A user action transferred from the Unreal UI to the session owner.
enum class MenuAction {
    invite, leave, save, load, new_server, new_public_server, browse_public, join_public, teleport, teleport_all,
    pvp, heal, kick, ban, unban, duplicate_slot, delete_slot, carry_dead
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

/// One Steam lobby member shown regardless of their current map.
struct MenuPlayer {
    PeerId id{};
    std::wstring name;
    bool host{};
    bool local{};
    bool manageable{}; ///< This lobby member has an authenticated guest connection.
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
    std::vector<MenuSlot> slots;
    std::vector<MenuPlayer> players;
    std::vector<MenuBan> bans;
    std::vector<MenuPublicLobby> public_lobbies;
    MenuLobbySearch public_search{};
    bool connected{};
    bool can_create{};
    bool can_invite{};
    bool host_world_ready{};
    bool can_manage_bans{};
    bool pvp_enabled{};
    bool carry_dead_enabled{}; ///< Allows Corpse-Weepers to pick up fallen players and supporters.
    bool can_browse_public{};
    bool joining_public{};
    bool public_join_failed{};
    bool operator==(const MenuView&) const = default;
};

} // namespace abyss
