#pragma once

#include "types.hpp"
#include <algorithm>
#include <vector>

namespace abyss {

/// Only released attacks in the stock supporter combo set can hurt another party.
inline float supporter_attack_reach(std::string_view asset) {
    constexpr std::string_view root = "/Game/MadeInAbyss/Characters/";
    if (asset.substr(0, root.size()) != root) return 0;
    asset.remove_prefix(root.size());
    const auto dot = asset.find('.');
    const auto name = asset.rfind('/') + 1;
    if (!name || dot == asset.npos || dot <= name || asset.substr(name, dot - name) != asset.substr(dot + 1)) return 0;
    asset = asset.substr(0, dot);
    if (asset == "Seeker/Animations/Bow/A_Seeker_C_Bow_Aim_Shot") return 1200.f;
    if (asset == "0025Reg/Animations/A_0025_Btl_ChargeAttack_Swing") return 250.f;
    constexpr std::string_view pick = "Seeker/Animations/Pickel/A_Seeker_C_Pickel_";
    constexpr std::string_view blade = "Seeker/Animations/Machete/A_Seeker_C_Machete_";
    constexpr std::string_view reg = "0025Reg/Animations/A_0025_Btl_Atk";
    const auto combo = [&](std::string_view prefix, char last, char pack) {
        if (asset.size() <= prefix.size() || asset.substr(0, prefix.size()) != prefix) return false;
        const auto number = asset[prefix.size()];
        const auto phase = asset.substr(prefix.size() + 1);
        return number >= '1' && number <= last && (phase == "_Swing" || (number <= pack && phase == "_Bkpk"));
    };
    if (combo(reg, '5', '0')) return asset[reg.size()] == '5' ? 300.f : 175.f;
    if (asset.substr(0, pick.size()) == pick) {
        asset.remove_prefix(pick.size());
        if (combo("Attack_", '4', '3') || combo("ChargeAttack_", '6', '0') || asset == "ChargeAttack_Swing_Bkpk") return 175.f;
    } else if (asset.substr(0, blade.size()) == blade) {
        asset.remove_prefix(blade.size());
        if (combo("Atk", '6', '4') || combo("Charge_Atk", '5', '0') ||
            asset == "Charge_Atk_Swing" || asset == "Charge_Atk_Swing_Bkpk") return 175.f;
    }
    return 0;
}

/// A defending party tracks each aggressor independently, scoped to their current map visits.
struct PvpThreat {
    PeerId defender{}, attacker{};
    std::uint32_t defender_visit{}, attacker_visit{};
    std::uint64_t until{}; ///< Exclusive deadline in monotonic milliseconds.
};

/// Player hits refresh the deadline. Retaliating companions cannot prolong the fight.
class PvpThreats {
    std::vector<PvpThreat> entries_; ///< At most one entry per ordered pair of active players.
public:
    /// A fresh player hit replaces the old deadline, including hits on a different defender slot.
    void record(const PvpStrike& hit, std::uint64_t now) {
        const auto& c = hit.contact;
        if (c.source_slot || !hit.attacker || !c.target || hit.attacker == c.target) return;
        const PvpThreat entry{c.target, hit.attacker, c.appearance, hit.attacker_appearance, now + 10000};
        for (auto& current : entries_) {
            if (current.defender == entry.defender && current.attacker == entry.attacker) {
                current = entry;
                return;
            }
        }
        entries_.push_back(entry);
    }

    /// Drop departed or replaced players before an old grant can affect a new character.
    template<class Present>
    void expire(std::uint64_t now, Present present) {
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [&](const auto& t) {
            return now >= t.until || !present(t.defender, t.defender_visit) || !present(t.attacker, t.attacker_visit);
        }), entries_.end());
    }

    /// Lookup the exact attacker the defender is allowed to retaliate against.
    const PvpThreat* find(PeerId defender, PeerId attacker) const {
        for (const auto& entry : entries_)
            if (entry.defender == defender && entry.attacker == attacker) return &entry;
        return nullptr;
    }

    /// Skip all target selection when the party is at peace.
    bool empty() const { return entries_.empty(); }
    /// No fight survives travel or a rule change.
    void clear() { entries_.clear(); }
};
} // namespace abyss
