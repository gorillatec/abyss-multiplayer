#pragma once

#include "types.hpp"

#include <string>
#include <string_view>

namespace abyss {

/// Stock campaign saves use numbered slots. Only accept canonical IDs in our own namespace.
inline bool valid_server_save_slot(std::wstring_view slot) noexcept {
    constexpr std::wstring_view prefix = L"AbyssMP_";
    if (slot.substr(0, prefix.size()) != prefix) return false;
    slot.remove_prefix(prefix.size());
    for (unsigned index = 0; index < 3; ++index) {
        const auto separator = slot.find(L'_');
        if ((separator == std::wstring_view::npos) != (index == 2)) return false;
        const auto id = slot.substr(0, separator);
        constexpr std::wstring_view largest = L"18446744073709551615";
        if (id.empty() || id.size() > largest.size() || id.front() == L'0' ||
            id.find_first_not_of(L"0123456789") != std::wstring_view::npos ||
            (id.size() == largest.size() && id > largest)) return false;
        if (separator != std::wstring_view::npos) slot.remove_prefix(separator + 1);
    }
    return true;
}

/// Uses the local Steam account and the authenticated host's stable server ID.
inline std::wstring server_save_slot(PeerId local, PeerId host, std::uint64_t server) {
    if (!local || !host || !server) return {};
    return L"AbyssMP_" + std::to_wstring(local) + L"_" + std::to_wstring(host) + L"_" + std::to_wstring(server);
}

/// Commands submitted by the session pump and serviced on Unreal's game thread.
enum class ServerSaveOperation { launch, persist, duplicate, return_title };

struct ServerSaveCommand {
    ServerSaveOperation operation{};
    std::wstring slot; ///< Dedicated source or launch slot.
    std::wstring destination; ///< A new dedicated slot when duplicating.
    Campaign campaign{Campaign::deep}; ///< The selected lobby's stock story mode.
    bool create_only{}; ///< New Server must never open an already occupied slot.
    std::uint64_t request{}; ///< Correlates the asynchronous result.
    std::wstring character_name{}; ///< Local suggestion for the first Deep character on this server.
};

struct ServerSaveResult {
    ServerSaveOperation operation{};
    std::uint64_t request{};
    bool success{};
};

} // namespace abyss
