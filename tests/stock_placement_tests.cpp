#include "types.hpp"
#include "enemy_materials.hpp"

#include <cstdio>

/// Checks real stock placements and nearby paths that must stay outside shared encounters.
int main() {
    for (const auto& skin : abyss::enemy_materials::Skins) {
        if (!abyss::valid_enemy_material(skin.mesh, skin.id) || abyss::valid_enemy_material(abyss::StockSplitjawMesh, skin.id) ||
            skin.path(0).empty() || !skin.path(4).empty()) return 1;
    }
    if (!abyss::valid_enemy_material(abyss::StockSplitjawMesh, 0) ||
        abyss::valid_enemy_material(abyss::StockSplitjawMesh, 65535)) return 1;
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
        {L"09/Enemies/M09_Enemies_HD.M09_Enemies_HD:PersistentLevel.Spawn_A", PlacementKind::ambient},
        {L"30/Enemies/M30_Enemies_C.M30_Enemies_C:PersistentLevel.Spawn_A", PlacementKind::ambient},
        {L"42/Enemies/M42_Enemies_A.M42_Enemies_B:PersistentLevel.Spawn_A", PlacementKind::unsupported},
        {L"42/Enemies/M42_Enemies_D.M42_Enemies_D:PersistentLevel.Spawn_A", PlacementKind::unsupported},
        {L"13/Map13.Map13:PersistentLevel.Spawn_Hachidori_A9", PlacementKind::ambient},
        {L"13/Map13.Map13:PersistentLevel.Spawn_Hachidori_A90", PlacementKind::unsupported},
        {L"09/Enemies/M09_Enemies_D.M09_Enemies_D:PersistentLevel.Spawn_Nakikabane_A", PlacementKind::unsupported},
    };
    for (const auto& test : cases) {
        if (abyss::stock_spawner_placement(test.path) != test.kind) {
            std::fprintf(stderr, "Unexpected ambient spawner classification for %ls\n", test.path);
            return 1;
        }
    }
    using abyss::stock_spawner_event_flags;
    using abyss::passive_enemy_montage;
    if (!passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1280Kame/Montages/AM_1280_Sleep.AM_1280_Sleep") ||
        !passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1230Yamori/Montages/AM_1230_Idle_B.AM_1230_Idle_B") ||
        !passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1330Musasabi/Montages/AM_1330_Move_FwdRt.AM_1330_Move_FwdRt") ||
        !passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1300Takaashigani/Montages/AM_1300_Sleep_Ac1.AM_1300_Sleep_Ac1") ||
        passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1300Takaashigani/Montages/AM_1300_SleepToIdle.AM_1300_SleepToIdle") ||
        passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1230Yamori/Montages/AM_1280_Sleep.AM_1280_Sleep") ||
        passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Montages/AM_1110_Attack8.AM_1110_Attack8"))
        return 1;
    using Resident = abyss::ResidentSpawner;
    using abyss::stock_resident_spawner;
    constexpr auto splitjaw = L"1110Benikuchinawa/AI/BP_1110Benikuchinawa";
    constexpr auto source = L"BP_SpawnBenikuchinawa";
    constexpr auto first = L"08/Enemies/M08_Enemies.M08_Enemies:PersistentLevel.Spawn_Benikuchinawa_A";
    if (stock_resident_spawner(first, source, splitjaw, true) != Resident::simple ||
        stock_resident_spawner(L"20/Enemies/M20_Enemies.M20_Enemies:PersistentLevel.Spawn_Benikuchinawa_C",
                               source, splitjaw, true) != Resident::simple ||
        stock_resident_spawner(first, source, L"1110Benikuchinawa/AI/BP_1110BenikuchinawaQTE", true) != Resident::none ||
        stock_resident_spawner(first, source, splitjaw, false) != Resident::none ||
        stock_resident_spawner(L"26/Enemies/M26_Enemies_S3015.M26_Enemies_S3015:PersistentLevel.BP_Spawn_Benikuchinawa",
                               source, splitjaw, true) != Resident::none ||
        stock_spawner_event_flags(abyss::stock_spawner_placement(first), true, false)) {
        std::fputs("Splitjaw residents must not authorize event execution or story encounters.\n", stderr);
        return 1;
    }
    if (!abyss::stock_enemy_notify_socket("@00") || !abyss::stock_enemy_notify_socket("base-R-Leg") ||
        !abyss::stock_enemy_notify_socket("") || abyss::stock_enemy_notify_socket("@01") ||
        abyss::stock_enemy_notify_socket("../base") || abyss::stock_enemy_notify_socket(std::string(65, 'a'))) return 1;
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
