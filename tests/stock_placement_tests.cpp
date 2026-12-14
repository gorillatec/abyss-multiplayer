#include "types.hpp"
#include <string>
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
    using abyss::pausable_enemy_attack;
    // Horncrier family variants share 1040 montages. Only the stock task phases are resumable.
    constexpr std::wstring_view oryx = L"/Game/MadeInAbyss/Enemies/1040Oryx/Montages/";
    const auto oryx_clip = [&](std::wstring_view suffix) {
        const auto name = L"AM_1040_" + std::wstring(suffix);
        return std::wstring(oryx) + name + L"." + name;
    };
    for (const auto* action : {L"Attack1_Start", L"Attack1_Loop", L"Attack1_Attack",
                               L"Attack5", L"Attack6", L"Attack7", L"Attack8"}) {
        if (!pausable_enemy_attack(oryx_clip(action)) || passive_enemy_montage(oryx_clip(action))) return 1;
    }
    for (const auto* pose : {L"Observe", L"Idle2_Start", L"Idle2_End", L"Sit", L"Turn", L"Idle_To_Sit", L"Sit_To_Idle"}) {
        if (!passive_enemy_montage(oryx_clip(pose)) || pausable_enemy_attack(oryx_clip(pose))) return 1;
    }
    for (const auto* unsafe : {L"Die", L"Trap", L"Bind", L"Paralyze", L"Attack9", L"Attack1_Loop_Seq"}) {
        if (pausable_enemy_attack(oryx_clip(unsafe)) || passive_enemy_montage(oryx_clip(unsafe))) return 1;
    }
    if (pausable_enemy_attack(std::wstring(oryx) + L"AM_1040_Attack1_Loop.AM_1040_Attack1_Start") ||
        pausable_enemy_attack(L"/Game/MadeInAbyss/Enemies/1040Oryx/Montages/Event/AM_1040_Attack7.AM_1040_Attack7") ||
        passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1040Other/Montages/AM_1040_Observe.AM_1040_Observe")) return 1;
    if (!pausable_enemy_attack(L"/Game/MadeInAbyss/Enemies/1280Kame/Montages/AM_1280_Attack5_Start.AM_1280_Attack5_Start") ||
        !pausable_enemy_attack(L"/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Montages/AM_1180_Attack.AM_1180_Attack") ||
        pausable_enemy_attack(L"/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Montages/AM_1180_Attack.AM_1180_Die") ||
        pausable_enemy_attack(L"/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Montages/Event/AM_1180_Attack.AM_1180_Attack") ||
        !abyss::splitjaw_patrol(L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Montages/AM_1110_Wait_Turn_Rt.AM_1110_Wait_Turn_Rt") ||
        abyss::splitjaw_patrol(L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Montages/AM_1110_Attack8.AM_1110_Attack8"))
        return 1;
    // The three Kame variants share one behavior tree and use their own attack names.
    for (const auto* variant : {L"1280", L"1281", L"1282"}) {
        for (const auto* phase : {L"Start", L"Loop", L"End"}) {
            const auto object = L"AM_" + std::wstring(variant) + L"_Attack5_" + phase;
            const auto path = L"/Game/MadeInAbyss/Enemies/1280Kame/Montages/" + object + L"." + object;
            if (!pausable_enemy_attack(path) || passive_enemy_montage(path) ||
                abyss::stock_handoff_clip(path).tree != L"/Game/MadeInAbyss/Enemies/1280Kame/AI/BT_1280Kame.BT_1280Kame")
                return 1;
        }
    }
    if (pausable_enemy_attack(L"/Game/MadeInAbyss/Enemies/1280Kame/Montages/AM_1283_Attack5_End.AM_1283_Attack5_End") ||
        pausable_enemy_attack(L"/Game/MadeInAbyss/Enemies/1280Kame/Montages/AM_1281_Attack5_End.AM_1280_Attack5_End") ||
        pausable_enemy_attack(L"/Game/MadeInAbyss/Enemies/1280Kame/Montages/AM_1282_Attack5_Exit.AM_1282_Attack5_Exit"))
        return 1;
    using abyss::pausable_croaker_action;
    if (!pausable_croaker_action(L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Shot.AM_1190_Shot") ||
        !pausable_croaker_action(L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Move_Fwd.AM_1190_Move_Fwd") ||
        !pausable_croaker_action(L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_JumpPress.AM_1190_JumpPress") ||
        pausable_croaker_action(L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Die.AM_1190_Die") ||
        pausable_croaker_action(L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Shot.AM_1190_Die") ||
        pausable_croaker_action(L"/Game/MadeInAbyss/Enemies/1190Other/Montages/AM_1190_Shot.AM_1190_Shot")) return 1;
    if (!passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1090Ottobus/Montages/AM_1090_Idle2.AM_1090_Idle2") ||
        !passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1140Tamaugachi/Montages/AM_1140_Idle_Turn_Lt.AM_1140_Idle_Turn_Lt") ||
        !passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1260Morokutokage/Montages/AM_1260_Idle2_Start.AM_1260_Idle2_Start") ||
        passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1140Tamaugachi/Montages/AM_1140_Turn_Jump_Lt.AM_1140_Turn_Jump_Lt"))
        return 1;
    if (!passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Enter.AM_1190_Enter") ||
        !passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Exit.AM_1190_Exit") ||
        !passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Rotate.AM_1190_Rotate") ||
        passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Enter.AM_1190_Exit") ||
        passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Attack.AM_1190_Attack") ||
        passive_enemy_montage(L"/Game/MadeInAbyss/Enemies/1190Other/Montages/AM_1190_Exit.AM_1190_Exit")) return 1;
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
    constexpr auto ottobas = L"1090Ottobus/AI/BP_1090Ottobus";
    constexpr auto orb = L"1140Tamaugachi/AI/BP_1140Tamaugachi";
    if (stock_resident_spawner(L"18/Enemies/M18_Enemies.M18_Enemies:PersistentLevel.Spawn_Ottobus_A",
                               L"BP_SpawnSimple", ottobas, true) != Resident::qte ||
        stock_resident_spawner(L"18/Enemies/M18_Enemies_C402310.M18_Enemies_C402310:PersistentLevel.Spawn_Ottobus_EV",
                               L"BP_SpawnSimple", ottobas, true) != Resident::none ||
        stock_resident_spawner(L"30/Enemies/M30_Enemies_A.M30_Enemies_A:PersistentLevel.Spawn_Tamaugachi_A",
                               L"BP_SpawnSimple", orb, true) != Resident::qte ||
        stock_resident_spawner(L"30/Enemies/M30_Enemies_A.M30_Enemies_A:PersistentLevel.Spawn_Tamaugachi_B",
                               L"BP_SpawnSimple", orb, true) != Resident::none ||
        stock_resident_spawner(L"38/Enemies/M38_Enemies.M38_Enemies:PersistentLevel.Spawn_Tamaugachi_A_0",
                               L"BP_SpawnSimple", orb, true) != Resident::none ||
        stock_resident_spawner(L"39/Enemies/M39_Enemies.M39_Enemies:PersistentLevel.Spawn_Morokutokage_A",
                               L"BP_SpawnMorokutokage", L"1260Morokutokage/AI/BP_1261Morokutokage", false) != Resident::qte)
        return 1;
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
