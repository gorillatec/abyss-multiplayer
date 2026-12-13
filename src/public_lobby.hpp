#pragma once

#include <cstdint>
#include <string>

namespace abyss {

/// One compatible, joinable lobby returned by Steam matchmaking.
struct PublicLobby {
    std::uint64_t id{};
    std::wstring name;
    unsigned players{};
    unsigned capacity{};
    bool pvp{};
    bool operator==(const PublicLobby&) const = default;
};

/// State of the last explicitly requested public lobby search.
enum class PublicLobbySearch { idle, searching, ready, failed };

} // namespace abyss
