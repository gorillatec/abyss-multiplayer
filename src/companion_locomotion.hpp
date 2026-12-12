#pragma once

#include <cstddef>
#include <string_view>

namespace abyss {

inline constexpr std::size_t MaxCompanionLocomotion = 96; ///< Relative stock BlendSpace package key.

/// Only allow named character or Seeker idle/walk/run blends under the fixed character root.
inline bool valid_companion_locomotion(std::string_view key) {
    constexpr std::string_view folder = "/BlendSpaces/";
    constexpr std::string_view suffix = "_IdleWalkRun";
    const auto split = key.find('/');
    if (key.size() > MaxCompanionLocomotion || split == key.npos || split < 5 ||
        key.substr(split, folder.size()) != folder ||
        key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/") != key.npos)
        return false;
    const auto family = key.substr(0, split);
    auto name = key.substr(split + folder.size());
    if (family == "Seeker") {
        const auto category = name.find('/');
        if (!category || category == name.npos) return false;
        name.remove_prefix(category + 1);
        if (name.substr(0, 10) != "BS_Seeker_") return false;
        if (name.size() >= 5 && name.substr(name.size() - 5) == "_Bkpk") name.remove_suffix(5);
    } else if (name.size() < 8 || family.substr(0, 4).find_first_not_of("0123456789") != family.npos ||
               name.substr(0, 3) != "BS_" || name.substr(3, 4) != family.substr(0, 4) || name[7] != '_') {
        return false;
    }
    return name.find('/') == name.npos && name.size() >= suffix.size() && name.substr(name.size() - suffix.size()) == suffix;
}

} // namespace abyss
