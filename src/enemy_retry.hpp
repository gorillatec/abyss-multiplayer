#pragma once

#include "types.hpp"

namespace abyss {

/// One living animal observed when its map owner died. Only copied values survive a map reload.
struct EnemyRetryRecord {
    EnemyVisual enemy;
    Pose actor_pose; ///< Native pawn origin, independent of the displayed skeletal mesh offset.
    std::wstring placement; ///< Exact cooked spawner path, including its streamed level.
    std::wstring enemy_class; ///< Exact stock Blueprint, including variants sharing the same mesh.
    bool original_present{}; ///< A surviving native pawn keeps its claim even while hidden.
};

/// Publish the same unmatched residents that the temporary owner draws. Only a live binding,
/// a confirmed death or leaving the map ends the hold, regardless of how long streaming takes.
inline void retain_pending_enemies(EnemyView& view, EnemyView& pending,
                                   const std::vector<EnemyRetryRecord>& survivors, std::size_t reserved) {
    pending.map = view.map;
    pending.enemies.clear();
    for (const auto& row : survivors) {
        if (view.enemies.size() + reserved >= MaxSharedEnemies) break;
        if (row.original_present || !row.enemy.id || !(row.enemy.health.current > 0)) continue;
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
    std::wstring_view placement, std::wstring_view enemy_class, const Pose& position) {
    std::optional<std::size_t> best;
    float nearest = std::numeric_limits<float>::infinity();
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& row = records[i];
        if (row.original_present || !row.enemy.id || !(row.enemy.health.current > 0) ||
            row.placement != placement || row.enemy_class != enemy_class) continue;
        const float distance = loot_distance_squared(position, row.actor_pose);
        if (std::isfinite(distance) && (distance < nearest ||
            (best && distance == nearest && row.enemy.id < records[*best].enemy.id))) {
            nearest = distance;
            best = i;
        }
    }
    return best;
}

/// Allows exactly one saved Forest lottery bird to follow a switch between its two authored sources.
inline std::optional<std::size_t> forest_lottery_retry(const std::vector<EnemyRetryRecord>& records,
    std::wstring_view replacement, std::wstring_view enemy_class, std::size_t live_forest_birds) {
    constexpr std::wstring_view source_a = L"/Game/MadeInAbyss/Maps/10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_A";
    constexpr std::wstring_view source_b = L"/Game/MadeInAbyss/Maps/10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_B";
    constexpr std::wstring_view bird = L"/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C";
    if (live_forest_birds != 1 || enemy_class != bird || (replacement != source_a && replacement != source_b)) return {};
    std::optional<std::size_t> match;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& row = records[i];
        if (!row.enemy.id || row.enemy.health.current <= 0 || row.enemy.mesh != StockCorpseWeeperMesh ||
            row.enemy_class != bird || (row.placement != source_a && row.placement != source_b)) continue;
        if (match || row.original_present || row.placement == replacement) return {};
        match = i;
    }
    return match;
}

} // namespace abyss
