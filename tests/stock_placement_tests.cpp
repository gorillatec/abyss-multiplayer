#include "types.hpp"

#include <cstdio>

/// Checks real stock placements and nearby paths that must stay outside shared encounters.
int main() {
    using PlacementKind = abyss::StockSpawnerPlacement;
    struct Placement {
        const wchar_t* path;
        PlacementKind kind;
    };
    constexpr Placement cases[] = {
        {L"10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_A", PlacementKind::forest_bird},
        {L"10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_B", PlacementKind::forest_bird},
        {L"10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.TP_Nakikabane_A1", PlacementKind::unsupported},
        {L"10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_C", PlacementKind::unsupported},
        {L"10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_A.Root", PlacementKind::unsupported},
        {L"10/Enemies/M10_Enemies_D.M10_Enemies:PersistentLevel.Spawn_Nakikabane_A", PlacementKind::unsupported},
        {L"10/Enemies/M10_Enemies.M10_Enemies:PersistentLevel.Spawn_Houdai_A", PlacementKind::ambient},
        {L"11/Enemies/M11_Enemies_D.M11_Enemies_D:PersistentLevel.Spawn_Oryx_C", PlacementKind::ambient},
        {L"11/Enemies/M11_Enemies_S3006.M11_Enemies_S3006:PersistentLevel.Spawn_Explorer_A1", PlacementKind::unsupported},
        {L"09/Enemies/M09_Enemies_D.M09_Enemies_D:PersistentLevel.Spawn_Nakikabane_A", PlacementKind::unsupported},
    };
    for (const auto& test : cases) {
        if (abyss::stock_spawner_placement(test.path) != test.kind) {
            std::fprintf(stderr, "Unexpected ambient spawner classification for %ls\n", test.path);
            return 1;
        }
    }
    using abyss::stock_spawner_event_flags;
    if (!stock_spawner_event_flags(PlacementKind::forest_bird, true, false) ||
        !stock_spawner_event_flags(PlacementKind::ambient, false, false) ||
        stock_spawner_event_flags(PlacementKind::forest_bird, false, false) ||
        stock_spawner_event_flags(PlacementKind::forest_bird, true, true) ||
        stock_spawner_event_flags(PlacementKind::forest_bird, true, std::nullopt) ||
        stock_spawner_event_flags(PlacementKind::ambient, true, false) ||
        stock_spawner_event_flags(PlacementKind::ambient, std::nullopt, false)) {
        std::fputs("Unexpected stock event-flag eligibility.\n", stderr);
        return 1;
    }
}
