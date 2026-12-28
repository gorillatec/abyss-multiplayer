#pragma once

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace abyss::updates {

// Use the same stable release format as the publisher. Never display arbitrary server text.
inline std::optional<std::array<unsigned, 3>> version(std::wstring_view text) {
    std::array<unsigned, 3> value{};
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (index) {
            if (!text.starts_with(L'.')) return {};
            text.remove_prefix(1);
        }
        unsigned digits{};
        while (!text.empty() && text.front() >= L'0' && text.front() <= L'9') {
            if (++digits > 6) return {};
            value[index] = 10 * value[index] + (text.front() - L'0');
            text.remove_prefix(1);
        }
        if (!digits) return {};
    }
    if (!text.empty()) return {};
    return value;
}

enum class Channel { none, github, nexus, vortex };

inline Channel channel(std::string_view package, bool managed) {
    if (package == "Vortex") return Channel::vortex;
    if (package != "GitHub" && package != "Nexus") return Channel::none;
    if (managed) return Channel::vortex;
    return package == "Nexus" ? Channel::nexus : Channel::github;
}

inline std::wstring notice(Channel source, std::wstring_view installed, std::wstring_view latest) {
    const auto current = version(installed), next = version(latest);
    if (source == Channel::none || !current || !next || *next <= *current) return {};
    const auto where = source == Channel::vortex ? L"Update in Vortex" :
                       source == Channel::nexus ? L"Update on Nexus Mods" : L"Update on GitHub Releases";
    return L"\nv" + std::wstring(latest) + L" available   ·   " + where;
}

// Called once, outside Unreal and the session pump.
std::wstring check_release(const std::filesystem::path& folder, std::wstring_view installed);

} // namespace abyss::updates
