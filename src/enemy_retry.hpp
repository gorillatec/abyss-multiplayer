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
                                   bool respawn_grace = true, bool transfer_grace = false) {
    pending.map = view.map;
    pending.enemies.clear();
    if (!respawn_grace) return;
    for (const auto& row : survivors) {
        if (view.enemies.size() + reserved >= MaxSharedEnemies) break;
        if (row.original_present || !row.enemy.id || !(row.enemy.health.current > 0)) continue;
        // Bridge only the first streaming scans. Never invent a butterfly for a
        // table roll, and never displace an already rebound native resident.
        if (row.imported && (!transfer_grace || !row.enemy.spawn_anchor)) continue;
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

/// Hail Jail and Water Crystals each have a single resident lottery for this species.
struct ResidentLottery {
    std::size_t survivor;
    std::int32_t group;
    bool check_stop;
};

inline std::optional<ResidentLottery> resident_lottery_retry(const std::vector<EnemyRetryRecord>& records,
    std::wstring_view site, std::wstring_view type, std::string_view mesh) {
    constexpr std::wstring_view jail = L"/Game/MadeInAbyss/Maps/41/Enemies/M41_Enemies.M41_Enemies:PersistentLevel.Spawn_Kani_";
    constexpr std::wstring_view first = L"/Game/MadeInAbyss/Maps/42/Enemies/M42_Enemies.M42_Enemies:PersistentLevel.Spawn_LearfySeaDragon_";
    constexpr std::wstring_view second = L"/Game/MadeInAbyss/Maps/43/Enemies/M43_Enemies.M43_Enemies:PersistentLevel.Spawn_LearfySeaDragon_";
    if (site.empty()) return {};
    const auto prefix = site.substr(0, site.size() - 1);
    const bool crab = prefix == jail;
    if (crab) {
        if (type != L"/Game/MadeInAbyss/Enemies/1300Takaashigani/AI/BP_1300Takaashigani.BP_1300Takaashigani_C" ||
            mesh != "/Game/MadeInAbyss/Enemies/1300Takaashigani/Meshes/SK_1300_Body.SK_1300_Body") return {};
    } else if ((prefix != first && prefix != second) ||
        type != L"/Game/MadeInAbyss/Enemies/1310LeafySeadragon/AI/BP_1310LeafySeadragon.BP_1310LeafySeadragon_C" ||
        mesh != "/Game/MadeInAbyss/Enemies/1310LeafySeadragon/Meshes/SK_1310_Body.SK_1310_Body") return {};
    const auto last = crab ? L'C' : L'B';
    if (site.back() < L'A' || site.back() > last) return {};
    std::optional<ResidentLottery> match;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& row = records[i];
        if (row.enemy_class != type || !row.enemy.id || !(row.enemy.health.current > 0)) continue;
        if (match || !row.imported || row.original_present || row.enemy.mesh != mesh || row.enemy.moth_variant != MothVariant{} ||
            row.placement.size() != site.size() || std::wstring_view(row.placement).substr(0, prefix.size()) != prefix ||
            row.placement.back() == site.back() || row.placement.back() < L'A' || row.placement.back() > last) return {};
        match = ResidentLottery{i, crab ? 1 : 0, !crab};
    }
    return match;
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
