#include "enemy_retry.hpp"

#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace abyss;

namespace {

/// Builds a saved native actor at a known placement, separate from its displayed mesh offset.
EnemyRetryRecord survivor(std::uint32_t id, float x, float hp, const wchar_t* placement, const wchar_t* type) {
    EnemyVisual animal{};
    animal.id = id;
    animal.health = {hp, 100};
    return {animal, {x, 0, 0}, placement, type};
}

/// Keeps these regression checks active for Release builds.
void require(bool ok, const char* description) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", description);
        std::exit(1);
    }
}

} // namespace

/// Reconciles two identical species without binding the wrong placement, variant, or dead resident.
int main() {
    auto wolf = survivor(1, 0, 70, L"Spawn_Wolf_B", L"BP_1270Wolf_C");
    // A bite can be paused only by the checked attack path, never as a passive flight.
    const auto flight_clip = [](std::wstring name) {
        return L"/Game/MadeInAbyss/Enemies/1120Madokajaku/Montages/AM_1120_" + name + L".AM_1120_" + name;
    };
    constexpr auto tree = L"/Game/MadeInAbyss/Enemies/1120Madokajaku/AI/BT_1120Madokajaku.BT_1120Madokajaku";
    const auto bite = flight_clip(L"Attack_Bite_Attack");
    require(stock_handoff_clip(bite).tree == tree && pausable_enemy_attack(bite) && !passive_enemy_montage(bite),
            "a Madokajack bite must pass the live tree and notify veto");
    for (auto movement : {L"Move_Flap", L"Move_Glide", L"Move_Glide_End"}) {
        const auto clip = flight_clip(movement);
        require(stock_handoff_clip(clip).tree == tree && passive_enemy_montage(clip) && !pausable_enemy_attack(clip),
                "a stock flight can be parked after the active bite ends");
    }
    require(stock_handoff_clip(flight_clip(L"Damage")).tree.empty() &&
            stock_handoff_clip(flight_clip(L"Die")).tree.empty() && stock_handoff_clip(bite + L"_other").tree.empty(),
            "damage, death and unverified variants are not transferable flight clips");
    // Map 22 can independently roll A+B on the departing peer and only C locally.
    for (const auto& route : MadokajackRoutes) {
        const auto m = std::to_wstring(route.level);
        const auto site = L"/Game/MadeInAbyss/Maps/" + m + L"/Enemies/M" + m +
                          L"_Enemies.M" + m + L"_Enemies:PersistentLevel.Spawn_Madokajaku_" + std::wstring(route.site);
        auto flight = survivor(16, route.origin.x, 62, site.c_str(), MadokajackClass.data());
        auto marker = std::make_shared<EnemySpawnAnchor>();
        flight.enemy.spawn_anchor = marker;
        flight.enemy.mesh = MadokajackMesh;
        require(madokajack_route(flight,route.level) == &route && route.count <= 8 && route.group < 3 &&
                !madokajack_route(flight,route.level + 1), "each stock flight uses its own streamed map and group");
        flight.imported = true;
        EnemyView view{}, waiting{};
        auto unrelated = flight;
        unrelated.enemy.id = 17;
        std::array<std::uint32_t, 3> claims{};
        claims[route.group] = flight.enemy.id;
        retain_pending_enemies(view, waiting, {flight, unrelated}, 0, true, false, claims);
        require(view.enemies.size() == 1 && waiting.enemies.size() == 1 &&
                view.enemies.front().id == 16 && view.enemies.front().health.current == 62,
                "only the reserved survivor retains its ID and health through a bite");
        view.enemies.clear();
        retain_pending_enemies(view, waiting, {flight}, 0, true, false);
        require(view.enemies.empty() && waiting.enemies.empty(), "the extended flight grace must expire");
        marker->status_id = 1121;
        require(!madokajack_route(flight,route.level), "no Madokajack status override");
        marker->status_id = 0;
        flight.enemy.health.current = 0;
        require(!madokajack_route(flight,route.level), "dead Madokajacks cannot claim a flight");
        flight.enemy.health.current = 60;
        flight.placement += L"_other";
        require(!madokajack_route(flight,route.level), "a similar name is not a verified route");
    }
    require(MadokajackRoutes[1].point(3) == L"B4_7" && MadokajackRoutes[2].point(1) == L"C2_1" &&
            MadokajackRoutes[4].point(5) == L"A6", "preserve Map 21 suffixes and Map 22 checkpoint order");
    auto anchor = std::make_shared<EnemySpawnAnchor>();
    wolf.enemy.spawn_anchor = anchor;
    require(retry_status_matches(wolf, 0, wolf.enemy_class) &&
            !retry_status_matches(wolf, 0, L"BP_1271Wolf_C"), "no override requires the original class");
    const auto plain = *anchor;
    anchor->status_id = 1274;
    require(*anchor != plain && retry_status_matches(wolf, 1274, wolf.enemy_class) &&
            !retry_status_matches(wolf, 0, wolf.enemy_class) && !retry_status_matches(wolf, 1271, wolf.enemy_class) &&
            !retry_status_matches(wolf, std::nullopt, wolf.enemy_class), "keep the original spawner's monster row");

    const auto yellow = [](int i) { return i == 2; };
    require(retry_spawn_index(3, 3, 1, true, yellow) == 2, "a streamed table can restore a different stock roll");
    require(!retry_spawn_index(3, 2, 1, true, yellow), "a class without its native size cannot spawn");
    require(!retry_spawn_index(3, 3, 1, false, yellow), "scripted and unknown multi-class queues stay untouched");
    require(!retry_spawn_index(3, 3, 3, true, yellow), "reject an invalid queue head");
    require(!retry_spawn_index(257, 257, 1, true, yellow), "do not truncate a class index");
    require(!retry_spawn_index(2, 2, 1, true, yellow), "no fallback to an unrelated animal");
    require(retry_spawn_index(1, 1, 0, false, [](int i){ return i == 0; }) == 0,
            "stock single-species spawners keep index zero");
    require(retry_spawn_index(3, 3, 2, true, [](int){ return true; }) == 2,
            "an already correct roll keeps its authored slot");
    const Pose original_mesh{100, 200, 30, 0};
    const Pose original_pawn{120, 210, 170, 90};
    const auto turned = enemy_retry_origin(original_pawn, original_mesh, {400, 500, 80, 90});
    require(loot_distance_squared(turned, {390, 520, 220}) < 0.001f && turned.yaw == 180,
            "owner handoff restores the native capsule rather than the rotated mesh origin");
    const auto placement = L"/Game/Map10:PersistentLevel.Spawner_A";
    const auto species = L"/Game/Enemies/BP_1100Nakikabane_C";
    std::vector<EnemyRetryRecord> remaining{
        survivor(40, 49, 0, placement, species),
        survivor(41, 49, 75, L"/Game/Map10:PersistentLevel.Spawner_B", species),
        survivor(42, 49, 75, placement, L"/Game/Enemies/OtherVariant_C"),
        survivor(45, 60, 75, placement, species),
        survivor(44, 40, 30, placement, species),
    };
    const auto match = [&](float x) { return nearest_retry_enemy(remaining, placement, species, {x, 0, 0}); };
    require(!match(std::numeric_limits<float>::quiet_NaN()), "invalid actor position is never rebound");
    remaining[3].original_present = true;
    require(match(60) == std::size_t{4}, "a surviving native actor keeps its original ID even while hidden");
    remaining[3].original_present = false;
    require(match(59) == std::size_t{3}, "the nearest surviving animal wins among matching placements and classes");
    remaining[3].enemy.mesh = remaining[4].enemy.mesh = StockMothMesh;
    remaining[3].enemy.moth_variant = MothVariant::strength_sucker;
    require(nearest_retry_enemy(remaining, placement, species, {60, 0, 0}, StockMothMesh, MothVariant::stock_1200) == 4,
            "a nearer incompatible variant cannot mask a matching survivor");
    require(!nearest_retry_enemy(remaining, placement, species, {}, StockCorpseWeeperMesh),
            "an incompatible handoff mesh cannot claim a native actor");
    const auto first = match(50);
    require(first == std::size_t{4}, "equal distances choose the lower persistent ID independently of insertion order");
    remaining.erase(remaining.begin() + static_cast<std::ptrdiff_t>(*first));
    const auto second = match(49);
    require(second == std::size_t{3} && remaining[*second].enemy.id == 45, "a second replacement receives the remaining survivor");
    remaining.erase(remaining.begin() + static_cast<std::ptrdiff_t>(*second));
    require(!match(49), "dead residents and animals from other placements or classes cannot fill a missing survivor");

    require(forest_restore(ForestSite::absent, ForestSite::queued, false) == ForestRestore::sibling &&
            forest_restore(ForestSite::queued, ForestSite::absent, false) == ForestRestore::source,
            "the winning authored site can resume when its lottery partner has been discarded");
    require(forest_restore(ForestSite::absent, ForestSite::absent, true) == ForestRestore::temporary &&
            forest_restore(ForestSite::absent, ForestSite::absent, false) == ForestRestore::wait,
            "a streaming gap cannot by itself authorize a temporary site");
    for (const auto site : {ForestSite::absent, ForestSite::waiting, ForestSite::queued, ForestSite::occupied}) {
        require(forest_restore(site, ForestSite::occupied, true) == ForestRestore::wait &&
                forest_restore(ForestSite::occupied, site, true) == ForestRestore::wait,
                "a living native resident always prevents another recovery spawn");
    }
    require(forest_restore(ForestSite::waiting, ForestSite::absent, true) == ForestRestore::wait &&
            forest_restore(ForestSite::waiting, ForestSite::waiting, true) == ForestRestore::wait,
            "the tutorial fallback cannot override the stock readiness check");


    const auto a = L"/Game/MadeInAbyss/Maps/10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_A";
    const auto b = L"/Game/MadeInAbyss/Maps/10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.Spawn_Nakikabane_B";
    const auto bird = L"/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C";
    auto saved = survivor(50, 100, 25, a, bird);
    saved.enemy.mesh = StockCorpseWeeperMesh;
    std::vector<EnemyRetryRecord> forest{saved};
    require(std::wstring_view(forest_lottery_peer(a, bird)) == b && std::wstring_view(forest_lottery_peer(b, bird)) == a &&
            !forest_lottery_peer(placement, bird) && !forest_lottery_peer(b, species),
            "the stock lottery can only use its authored mate and species");
    require(nearest_retry_enemy(forest, a, bird, {}) == 0 && !forest_lottery_retry(forest, a, bird, 1),
            "the exact Forest source always uses normal reconciliation");
    require(forest_lottery_retry(forest, b, bird, 1) == 0, "one living Forest bird can retain its ID across the A/B lottery");
    require(!forest_lottery_retry(forest, b, bird, 2) && !forest_lottery_retry(forest, b, species, 1) &&
            !forest_lottery_retry(forest, placement, bird, 1), "ambiguous, wrong-class and other map candidates are refused");
    forest.front().original_present = true;
    require(!forest_lottery_retry(forest, b, bird, 1), "a surviving original cannot be replaced by a reroll");
    forest.front().original_present = false;
    forest.front().enemy.mesh = StockMothMesh;
    require(!forest_lottery_retry(forest, b, bird, 1), "a wrong mesh cannot claim a lottery queue");
    forest.front().enemy.mesh = StockCorpseWeeperMesh;
    forest.push_back(saved);
    require(!forest_lottery_retry(forest, b, bird, 1), "two saved Forest birds cannot claim one new resident");

    const auto azure = L"/Game/MadeInAbyss/Enemies/1020Zarigani/AI/BP_1021Zarigani.BP_1021Zarigani_C";
    const auto spawn_b = L"/Game/MadeInAbyss/Maps/19/Enemies/M19_Enemies.M19_Enemies:PersistentLevel.Spawn_Zarigani_B";
    const auto spawn_c = L"/Game/MadeInAbyss/Maps/19/Enemies/M19_Enemies.M19_Enemies:PersistentLevel.Spawn_Zarigani_C";
    std::vector<EnemyRetryRecord> imported{survivor(204, -794, 831, spawn_b, azure)};
    auto& crab = imported.front();
    crab.enemy.health.maximum = 1200;
    crab.enemy.mesh = ZariganiBody;
    crab.imported = true;
    const auto alternate = resident_lottery_retry(imported, spawn_c, azure, ZariganiBody);
    require(alternate && alternate->survivor == 0 && alternate->rule->species == 1021 &&
            alternate->rule->group == 0 && alternate->index == 2 && !alternate->rule->check_stop,
            "Map 19 can retain its Azure when the successor rolled C instead of B");
    require(!resident_lottery_retry(imported, spawn_b, azure, ZariganiBody) &&
            !resident_lottery_retry(imported, spawn_c, bird, ZariganiBody) &&
            !resident_lottery_retry(imported, spawn_c, azure, StockMothMesh) &&
            !resident_lottery_retry(imported, L"/Game/MadeInAbyss/Maps/17/Enemies/M17_Enemies.M17_Enemies:PersistentLevel.Spawn_Zarigani_C",
                                    azure, ZariganiBody), "never borrow an unrelated site, actor or map");
    crab.original_present = true;
    require(!resident_lottery_retry(imported, spawn_c, azure, ZariganiBody), "never replace the surviving original");
    crab.original_present = false;
    crab.enemy.health.current = 0;
    require(!resident_lottery_retry(imported, spawn_c, azure, ZariganiBody), "never resurrect a defeated Azure");
    crab.enemy.health.current = 831;
    imported.push_back(crab);
    require(!resident_lottery_retry(imported, spawn_c, azure, ZariganiBody), "reject ambiguous lottery survivors");

    EnemyView roster{10}, pending;
    forest[1].enemy.id = 51;
    forest.push_back(survivor(52, 0, 0, a, bird));
    forest[0].original_present = true;
    retain_pending_enemies(roster, pending, forest, 0);
    require(pending.map == 10 && pending.enemies.size() == 1 && pending.enemies.front().id == 51 &&
            roster.enemies.size() == 1 && roster.enemies.front().id == 51,
            "no visual duplicate of a surviving pawn and no resurrection of a dead one");
    roster.enemies.resize(MaxSharedEnemies - 1);
    retain_pending_enemies(roster, pending, forest, 1);
    require(pending.enemies.empty() && roster.enemies.size() == MaxSharedEnemies - 1,
            "a pending visual cannot displace a restored actor from a full roster");
    roster = EnemyView{11};
    retain_pending_enemies(roster, pending, {}, 0);
    require(pending.map == 11 && pending.enemies.empty(), "travel clears the previous map's pending display");
}
