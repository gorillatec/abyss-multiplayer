#pragma once

#include "types.hpp"

namespace abyss {

/// One living animal retained across a retry or ownership change.
struct EnemyRetryRecord {
    EnemyVisual enemy;
    Pose actor_pose; ///< Native pawn origin, independent of the displayed skeletal mesh offset.
    std::wstring placement; ///< Exact cooked spawner path, including its streamed level.
    std::wstring enemy_class; ///< Exact stock Blueprint, including variants sharing the same mesh.
    bool original_present{}; ///< A surviving native pawn keeps its claim even while hidden.
    bool imported{}; ///< The previous simulator supplied this living resident.
};

// With no spawner override, BeginPlay selects the class's own EnemyId. A different
// roll (for example the rare Man-toyer) must not inherit that resident's health.
inline bool retry_status_matches(const EnemyRetryRecord& saved, std::optional<std::int32_t> local,
                                 std::wstring_view enemy_class) {
    const auto& anchor = saved.enemy.spawn_anchor;
    return local && anchor && anchor->status_id == *local && (*local > 0 || saved.enemy_class == enemy_class);
}

/// Only an exact, locally available class with a corresponding size row can replace a survivor.
/// The retail queue selector is one byte. Prefer the original roll when it already matches.
template<class Matches>
std::optional<std::uint8_t> retry_spawn_index(int classes, int sizes, std::uint8_t rolled,
                                               bool table, Matches matches) {
    if (classes < 1 || sizes < 1 || classes > 256 || sizes > 256 ||
        rolled >= classes || rolled >= sizes || (classes > 1 && !table)) return {};
    if (matches(rolled)) return rolled;
    for (int i = 0; i < std::min(classes, sizes); ++i) {
        if (i != rolled && matches(i)) return static_cast<std::uint8_t>(i);
    }
    return {};
}

/// A local death has a short display grace. Keep the saved records for later native binding.
inline void retain_pending_enemies(EnemyView& view, EnemyView& pending,
                                   const std::vector<EnemyRetryRecord>& survivors, std::size_t reserved,
                                   bool respawn_grace = true, bool transfer_grace = false,
                                   const std::array<std::uint32_t, 3>& pending_flights = {}) {
    pending.map = view.map;
    pending.enemies.clear();
    if (!respawn_grace) return;
    for (const auto& row : survivors) {
        if (view.enemies.size() + reserved >= MaxSharedEnemies) break;
        if (row.original_present || !row.enemy.id || !(row.enemy.health.current > 0)) continue;
        // Bridge only the first streaming scans. Never invent a butterfly for a
        // table roll, and never displace an already rebound native resident.
        if (row.imported && (!row.enemy.spawn_anchor || (!transfer_grace &&
            std::find(pending_flights.begin(), pending_flights.end(), row.enemy.id) == pending_flights.end()))) continue;
        if (row.enemy.mesh == StockMothMesh && (!transfer_grace || !row.enemy.spawn_anchor ||
            row.enemy.spawn_anchor->placement.find("SpawnRaid_Chou") == std::string::npos)) continue;
        view.enemies.push_back(row.enemy);
        pending.enemies.push_back(row.enemy);
    }
}

/// Converts the latest replicated mesh pose back to the native pawn origin using its seeded stock offset.
inline Pose enemy_retry_origin(const Pose& anchor, const Pose& anchor_mesh, const Pose& mesh) {
    constexpr float Radians = 0.01745329251994329577f;
    const float turn = std::remainder(mesh.yaw - anchor_mesh.yaw, 360.0f);
    const float x = anchor.x - anchor_mesh.x, y = anchor.y - anchor_mesh.y;
    const float c = std::cos(turn * Radians), s = std::sin(turn * Radians);
    return {mesh.x + c * x - s * y, mesh.y + s * x + c * y, mesh.z + anchor.z - anchor_mesh.z,
            std::remainder(anchor.yaw + turn, 360.0f)};
}

/// Matches one replacement to an unclaimed survivor from the same placement and stock class.
inline std::optional<std::size_t> nearest_retry_enemy(const std::vector<EnemyRetryRecord>& records,
    std::wstring_view placement, std::wstring_view enemy_class, const Pose& position,
    std::string_view mesh = {}, MothVariant variant = {}, PeerId rider = 0, std::uint8_t slot = 0) {
    std::optional<std::size_t> best;
    float nearest = std::numeric_limits<float>::infinity();
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& row = records[i];
        const auto* anchor = row.enemy.spawn_anchor.get();
        if (rider != (anchor ? anchor->raid_rider : 0) || slot != (anchor ? anchor->raid_slot : 0)) continue;
        if (row.original_present || !row.enemy.id || !(row.enemy.health.current > 0) ||
            row.placement != placement || row.enemy_class != enemy_class ||
            (!mesh.empty() && (row.enemy.mesh != mesh || row.enemy.moth_variant != variant))) continue;
        const float distance = loot_distance_squared(position, row.actor_pose);
        if (std::isfinite(distance) && (distance < nearest ||
            (best && distance == nearest && row.enemy.id < records[*best].enemy.id))) {
            nearest = distance;
            best = i;
        }
    }
    return best;
}

// Only interchangeable native residents from the same retail lottery may
// share an identity. Letter order is RandomIndex order, not alphabetical.
struct LotteryGroup {
    std::wstring_view level, stem, alternatives;
    std::uint16_t species;
    std::int32_t group;
    bool check_stop;
};
inline constexpr LotteryGroup ResidentGroups[] = {
    {L"08",L"Benikuchinawa",L"ABC",1110,0,true},
    {L"11",L"Nakikabane",L"AB",1100,0,true}, {L"11",L"Nakikabane",L"CD",1100,1,true},
    {L"17",L"Zarigani",L"BC",1021,1,false}, {L"19",L"Zarigani",L"ABC",1021,0,false},
    {L"20",L"Benikuchinawa",L"ABC",1110,1,false},
    {L"26",L"Zarigani",L"BC",1022,1,false},
    {L"41",L"Kani",L"ABC",1300,1,false},
    {L"42",L"LearfySeaDragon",L"AB",1310,0,true}, {L"43",L"LearfySeaDragon",L"AB",1310,0,true},
    {L"46",L"Kani",L"BCD",1300,1,false},
    {L"47",L"Kani",L"ACE",1300,0,false}, {L"47",L"Kani",L"BD",1300,1,false}
};

inline const LotteryGroup* resident_group(std::wstring_view site) {
    constexpr std::wstring_view root=L"/Game/MadeInAbyss/Maps/";
    if (site.substr(0,root.size())!=root || site.size()<root.size()+3) return nullptr;
    site.remove_prefix(root.size());
    const auto level=site.substr(0,2);
    for (const auto& rule : ResidentGroups) {
        if (rule.level!=level || rule.alternatives.find(site.back())==rule.alternatives.npos) continue;
        const std::wstring map(level);
        if (site == map+L"/Enemies/M"+map+L"_Enemies.M"+map+L"_Enemies:PersistentLevel.Spawn_"+
                    std::wstring(rule.stem)+L"_"+site.back()) return &rule;
    }
    return nullptr;
}

struct ResidentLottery {
    std::size_t survivor;
    const LotteryGroup* rule;
    std::int32_t index;
};

inline std::optional<ResidentLottery> resident_lottery_retry(const std::vector<EnemyRetryRecord>& records,
    std::wstring_view site, std::wstring_view type, std::string_view mesh) {
    const auto* group=resident_group(site);
    if (!group || mesh.empty()) return {};
    std::optional<ResidentLottery> match;
    for (std::size_t i=0; i<records.size(); ++i) {
        const auto& row=records[i];
        if (row.enemy_class!=type || resident_group(row.placement)!=group) continue;
        if (match || !row.imported || row.original_present || !row.enemy.id ||
            !(row.enemy.health.current>0) || row.enemy.mesh!=mesh ||
            row.enemy.moth_variant!=MothVariant{} || row.placement==site) return {};
        match=ResidentLottery{i,group,static_cast<std::int32_t>(group->alternatives.find(site.back()))};
    }
    return match;
}

// Madokajack lottery rolls can remove the spawner, but the original flight points
// remain in the level. Only the exact local layout can supply a replacement.
inline constexpr std::wstring_view MadokajackClass =
    L"/Game/MadeInAbyss/Enemies/1120Madokajaku/AI/BP_1120Madokajaku.BP_1120Madokajaku_C";
inline constexpr std::string_view MadokajackMesh =
    "/Game/MadeInAbyss/Enemies/1120Madokajaku/Meshes/SK_1120_Body.SK_1120_Body";

struct MadokajackRoute {
    unsigned level, group;
    std::wstring_view site, target;
    Pose origin;
    unsigned count;
    std::array<unsigned, 4> suffix{};

    std::wstring point(unsigned i) const {
        auto name = std::wstring(1, site.front()) + std::to_wstring(i + 1);
        if (i < suffix.size() && suffix[i]) name += L"_" + std::to_wstring(suffix[i]);
        return name;
    }
};

inline constexpr MadokajackRoute MadokajackRoutes[] = {
    {21,0,L"A",  L"A",   {3178.485f, -445.022f,5251.64f},5},
    {21,1,L"B_2",L"B_1", {3182.485f,-1934.022f,2333},7,{4,5,6,7}},
    {21,1,L"C_3",L"C",   {3171.485f,  714.978f,1918},5,{0,1,3,5}},
    {21,0,L"D",  L"D",   {3188.485f,  934.978f,4551.64f},5},
    {22,0,L"A_0",L"A",   {3152.485f,-1773.022f,5882},6},
    {22,2,L"B",  L"B",   {3671.936f,-5872.885f,4026.55f},3},
    {22,1,L"C",  L"C",   {3212.485f,-2923.022f,3172},6},
    {25,0,L"A_0",L"A",   {3140,-1190,4640},8},
    {25,1,L"B_2",L"B",   {3140,-1190,1040},6},
    {28,0,L"A_1",L"A",   {3220,-420,3220},5},
    {28,1,L"B",  L"B",   {3230,-1400,4750},5},
};

inline const MadokajackRoute* madokajack_route(const EnemyRetryRecord& row, unsigned level) {
    const auto& anchor = row.enemy.spawn_anchor;
    if (row.enemy_class != MadokajackClass || row.enemy.mesh != MadokajackMesh ||
        !anchor || anchor->raid_rider || anchor->raid_slot || anchor->status_id || !row.enemy.id ||
        !(row.enemy.health.current > 0 && row.enemy.health.current <= row.enemy.health.maximum)) return nullptr;
    const auto m = std::to_wstring(level);
    const auto prefix = L"/Game/MadeInAbyss/Maps/" + m + L"/Enemies/M" + m +
                        L"_Enemies.M" + m + L"_Enemies:PersistentLevel.Spawn_Madokajaku_";
    if (!row.placement.starts_with(prefix)) return nullptr;
    const auto site = std::wstring_view(row.placement).substr(prefix.size());
    for (const auto& route : MadokajackRoutes)
        if (route.level == level && route.site == site) return &route;
    return nullptr;
}

/// A lottery can retire the losing site or, in Deep's tutorial, both sites. Reuse an
/// authored queue first and consider an isolated replacement only when neither exists.
enum class ForestSite { absent, occupied, queued, waiting };
enum class ForestRestore { wait, source, sibling, temporary };

inline ForestRestore forest_restore(ForestSite source, ForestSite sibling, bool stopped) {
    if (source == ForestSite::occupied || sibling == ForestSite::occupied) return ForestRestore::wait;
    if (source == ForestSite::queued) return ForestRestore::source;
    if (sibling == ForestSite::queued) return ForestRestore::sibling;
    if (source == ForestSite::absent && sibling == ForestSite::absent && stopped) return ForestRestore::temporary;
    return ForestRestore::wait;
}

/// The Deep Forest lottery has two authored choices. Never infer a sibling from an arbitrary path.
inline const wchar_t* forest_lottery_peer(std::wstring_view source, std::wstring_view enemy_class) {
    constexpr auto source_a = L"/Game/MadeInAbyss/Maps/10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_A";
    constexpr auto source_b = L"/Game/MadeInAbyss/Maps/10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_B";
    constexpr std::wstring_view bird = L"/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C";
    if (enemy_class != bird) return nullptr;
    return source == source_a ? source_b : source == source_b ? source_a : nullptr;
}

/// Allows exactly one saved Forest lottery bird to follow a switch between its two authored sources.
inline std::optional<std::size_t> forest_lottery_retry(const std::vector<EnemyRetryRecord>& records,
    std::wstring_view replacement, std::wstring_view enemy_class, std::size_t live_forest_birds) {
    const auto* prior = forest_lottery_peer(replacement, enemy_class);
    if (live_forest_birds != 1 || !prior) return {};
    std::optional<std::size_t> match;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& row = records[i];
        if (!row.enemy.id || !(row.enemy.health.current > 0) || row.enemy_class != enemy_class ||
            (row.placement != prior && row.placement != replacement)) continue;
        if (match || row.original_present || row.placement == replacement || row.enemy.mesh != StockCorpseWeeperMesh ||
            row.enemy.moth_variant != MothVariant{}) return {};
        match = i;
    }
    return match;
}

} // namespace abyss
