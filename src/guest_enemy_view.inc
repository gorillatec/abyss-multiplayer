/// Requires a live placed actor in a verified stock enemy sublevel.
StockSpawnerPlacement spawner_placement(UObject* spawner) {
    constexpr auto template_flags = static_cast<EObjectFlags>(RF_ClassDefaultObject | RF_ArchetypeObject);
    if (!spawner->HasAnyFlags(RF_WasLoaded) || spawner->HasAnyFlags(template_flags)) return StockSpawnerPlacement::unsupported;
    const auto path = spawner->GetPathName();
    auto name = std::wstring_view(path);
    if (!name.starts_with(MapDirectory)) return StockSpawnerPlacement::unsupported;
    name.remove_prefix(MapDirectory.size());
    const auto kind = stock_spawner_placement(name);
    if (kind == StockSpawnerPlacement::unsupported) return kind;
    return stock_spawner_event_flags(kind, enemy_flag(spawner, L"bInvokeEvent"), enemy_flag(spawner, L"bEventBattle")) ?
        kind : StockSpawnerPlacement::unsupported;
}

/// A stock raid uses the native raid class, independent of the animal or map that places it.
bool ambient_raid_spawner(UObject* spawner) {
    auto* type = spawner->GetClassPrivate();
    auto* raid = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIASpawnRaidEnemy"));
    auto* stock_base = type->GetSuperClass();
    const auto path = type->GetPathName();
    return usable(raid) && spawner->IsA(raid) && usable(stock_base) &&
           stock_base->GetPathName() == L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnRaidEnemyBase.BP_SpawnRaidEnemyBase_C" &&
           std::wstring_view(path).starts_with(L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnRaid_");
}

/// Borrow the authored class slots only until the next native call. Their order
/// also determines which size record the stock activity check uses.
std::span<UClass* const> spawn_classes(UObject* spawner) {
    auto* field = scalar(spawner, L"SpawnEnemies", L"ArrayProperty", sizeof(FScriptArray),
                         spawner->GetClassPrivate()->GetPropertiesSize());
    auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
    if (!inner || field->GetOwnerVariant().ToUObject() != find(L"/Script/MadeInAbyss.MIASpawnBase") ||
        inner->GetArrayDim() != 1 || inner->GetElementSize() != sizeof(UClass*) ||
        inner->GetClass().GetFName().ToString() != L"ClassProperty") return {};
    const auto* classes = field->ContainerPtrToValuePtr<FScriptArray>(spawner);
    auto* const* entries = static_cast<UClass* const*>(classes->GetData());
    if (!entries || classes->Num() < 1 || classes->Num() > 64 || classes->Max() < classes->Num()) return {};
    return {entries, static_cast<std::size_t>(classes->Num())};
}

/// Single-species encounters still require exactly one matching slot.
bool spawns_only(UObject* spawner, std::wstring_view enemy) {
    const auto classes = spawn_classes(spawner);
    return classes.size() == 1 && usable(classes.front()) && classes.front()->GetPathName() == enemy;
}

std::wstring_view stock_blueprint_package(std::wstring_view path, std::wstring_view root);

/// Reuse the resident catalogue for the stock pollen-counter subclass. Never
/// execute an event placement, a random alternative or a mixed class list.
bool ambient_plant(UObject* spawner) {
    const auto* slots = stock_array_view(spawner, L"SpawnEnemies", L"ClassProperty", sizeof(UClass*), 1);
    auto* enemy = slots && slots->Num() == 1 ? *static_cast<UClass* const*>(slots->GetData()) : nullptr;
    if (!usable(enemy) || animation_field<std::int32_t>({spawner->GetClassPrivate(), spawner},
            L"RandomGroup", L"IntProperty").value_or(0) >= 0) return false;
    const auto path = spawner->GetPathName();
    return path.starts_with(MapDirectory) && stock_resident_spawner(
        std::wstring_view(path).substr(MapDirectory.size()), L"BP_SpawnBakuhaShokubutu",
        stock_blueprint_package(enemy->GetPathName(), L"/Game/MadeInAbyss/Enemies/"), false) == ResidentSpawner::blueprint;
}

/// Butterfly schedules own their timers. Even near a guest, wait for stock readiness.
bool butterfly_schedule(std::wstring_view table) {
    return table == L"/Game/MadeInAbyss/Core/AI/Spawner/DT_ChouSpawn.DT_ChouSpawn" ||
           table == L"/Game/MadeInAbyss/Core/AI/Spawner/DT_ChouSpawnForMap33.DT_ChouSpawnForMap33";
}

/// Only called on verified stock placements. Keep their actual residents eligible for sharing.
bool native_butterfly_population(AActor* spawner) {
    static const FName from_table(L"BP_SpawnFromTable_C", FNAME_Add);
    if (spawner->GetClassPrivate()->GetNamePrivate() != from_table) return false;
    auto* table = object_field(spawner, L"DataTable");
    return table && butterfly_schedule(table->GetPathName());
}

constexpr std::wstring_view SpawnTableBlueprint =
    L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnFromTable.BP_SpawnFromTable_C";

/// The DataTable field is declared by the native base even for a Blueprint subclass.
bool stock_spawn_table(UObject* spawner, UClass* native, bool conditional) {
    if (!usable(native) || native != find(L"/Script/MadeInAbyss.MIASpawnFromTable")) return false;
    auto* field = scalar(spawner, L"DataTable", L"ObjectProperty", sizeof(UObject*),
                         spawner->GetClassPrivate()->GetPropertiesSize());
    if (!field || field->GetOwnerVariant().ToUObject() != native) return false;
    auto* source = *field->ContainerPtrToValuePtr<UObject*>(spawner);
    auto* table_class = static_cast<UClass*>(find(L"/Script/Engine.DataTable"));
    if (!usable(source) || !usable(table_class) || !source->IsA(table_class)) return false;
    const auto table = source->GetPathName();
    if (conditional) {
        if (table != L"/Game/MadeInAbyss/Core/AI/Spawner/DT_FrogSpawn_Quest020.DT_FrogSpawn_Quest020") return false;
    } else if (!butterfly_schedule(table) &&
               table != L"/Game/MadeInAbyss/Core/AI/Spawner/DT_FrogSpawn3.DT_FrogSpawn3") return false;
    auto* rows = static_cast<UDataTable*>(source)->GetRowStruct().Get();
    return usable(rows) && rows == find(L"/Script/MadeInAbyss.SpawnTableData");
}

bool ambient_table_spawner(UObject* spawner, UClass* native, std::wstring_view path) {
    return path == SpawnTableBlueprint && stock_spawn_table(spawner, native, false);
}

/// Only the map owner runs IsConditionMatch and the quest death callback. An
/// event notification is not permission to create an enemy or advance a quest.
bool conditional_table_spawner(UObject* spawner) {
    static const FName gated(L"BP_SpawnFromTable_H100930_C", FNAME_Add);
    auto* type = spawner->GetClassPrivate();
    if (type->GetNamePrivate() != gated || !spawner->HasAnyFlags(RF_WasLoaded) ||
        spawner->HasAnyFlags(static_cast<EObjectFlags>(RF_ClassDefaultObject | RF_ArchetypeObject)) ||
        enemy_flag(spawner, L"bInvokeEvent") != true || enemy_flag(spawner, L"bEventBattle") != false) return false;
    auto* parent = type->GetSuperClass();
    const auto path = spawner->GetPathName();
    return usable(parent) && parent->GetPathName() == SpawnTableBlueprint &&
           type->GetPathName() == L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnFromTable_H100930.BP_SpawnFromTable_H100930_C" &&
           path.starts_with(MapDirectory) &&
           stock_spawner_placement(std::wstring_view(path).substr(MapDirectory.size())) == StockSpawnerPlacement::ambient &&
           stock_spawn_table(spawner, parent->GetSuperClass(), true);
}

/// A simple spawner reserves three null supporter slots even for ordinary encounters.
bool simple_spawner_without_qte(UObject* spawner, UObject* native_simple) {
    const auto size = spawner->GetClassPrivate()->GetPropertiesSize();
    for (const auto* name : {L"QTE_PlayLocation", L"QTE_PlayerLocation", L"QTE_EnemyLocation"}) {
        auto* field = scalar(spawner, name, L"ObjectProperty", sizeof(UObject*), size);
        if (!field || *field->ContainerPtrToValuePtr<UObject*>(spawner)) return false;
    }
    auto* supporters = scalar(spawner, L"QTE_SupporterLocations", L"ArrayProperty", sizeof(FScriptArray), size);
    auto* inner = supporters ? static_cast<FArrayProperty*>(supporters)->GetInner() : nullptr;
    if (!inner || supporters->GetOwnerVariant().ToUObject() != native_simple ||
        inner->GetArrayDim() != 1 || inner->GetElementSize() != sizeof(UObject*) ||
        inner->GetClass().GetFName().ToString() != L"ObjectProperty") return false;
    /// MIASpawnSimple reserves three null supporter slots even for ordinary encounters.
    const auto* locations = supporters->ContainerPtrToValuePtr<FScriptArray>(spawner);
    const auto count = locations->Num();
    const auto capacity = locations->Max();
    const auto* entries = static_cast<UObject* const*>(locations->GetData());
    if (count < 0 || count > 16 || capacity < count || (capacity != 0) != (entries != nullptr)) return false;
    return count == 0 || std::all_of(entries, entries + count, [](const auto* entry) { return entry == nullptr; });
}

/// Classifies the stock placement from its serialized encounter settings.
bool ordinary_spawner_definition(UObject* spawner) {
    auto* type = spawner ? spawner->GetClassPrivate() : nullptr;
    if (!usable(type) || spawner_placement(spawner) != StockSpawnerPlacement::ambient) {
        return false;
    }
    const auto path = type->GetPathName();
    const auto size = type->GetPropertiesSize();
    if (path == L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnReinforce.BP_SpawnReinforce_C" &&
        type->GetSuperClass() == find(L"/Script/MadeInAbyss.MIASpawnReinforce")) {
        /// Ordinary reinforcement placements have no scripted refill condition or quota.
        auto* condition = scalar(spawner, L"RefillConditions", L"IntProperty", sizeof(std::int32_t), size);
        auto* count = scalar(spawner, L"RefillNum", L"IntProperty", sizeof(std::int32_t), size);
        return condition && count && *condition->ContainerPtrToValuePtr<std::int32_t>(spawner) == 0 &&
               *count->ContainerPtrToValuePtr<std::int32_t>(spawner) == 0;
    }
    auto* base = type->GetSuperClass();
    if (ambient_table_spawner(spawner, base, path)) return true;
    auto* native_simple = find(L"/Script/MadeInAbyss.MIASpawnSimple");
    constexpr auto Simple = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnSimple.BP_SpawnSimple_C";
    constexpr auto Plant = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnBakuhaShokubutu.BP_SpawnBakuhaShokubutu_C";
    const bool standard = path == Simple && usable(native_simple) && base == native_simple;
    const bool plant = path == Plant && usable(native_simple) && usable(base) &&
        base->GetPathName() == Simple && base->GetSuperClass() == native_simple && ambient_plant(spawner);
    if (!standard && !plant) {
        return ambient_raid_spawner(spawner);
    }
    return simple_spawner_without_qte(spawner, native_simple);
}

/// Only a placement belonging to this gameplay world may join the live ambient roster.
bool ordinary_spawner(UObject* spawner, UWorld* world) {
    return ordinary_spawner_definition(spawner) && spawner->GetWorld() == world;
}

constexpr std::wstring_view ForestCorpseWeeperClass =
    L"/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C";
constexpr std::wstring_view SplitjawClass =
    L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/AI/BP_1110Benikuchinawa.BP_1110Benikuchinawa_C";

/// A and B run stock random selection and event callbacks. Only their existing birds are shared.
bool forest_corpse_weeper_spawner(UObject* spawner, UWorld* world) {
    if (!usable(spawner) || !usable(world) || spawner->GetWorld() != world ||
        spawner_placement(spawner) != StockSpawnerPlacement::forest_bird ||
        world->GetPathName() != L"/Game/MadeInAbyss/Maps/10/Map10.Map10") return false;
    auto* type = spawner->GetClassPrivate();
    auto* native = find(L"/Script/MadeInAbyss.MIASpawnSimple");
    return usable(native) && type->GetSuperClass() == native &&
        type->GetPathName() == L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnSimple.BP_SpawnSimple_C" &&
        enemy_flag(spawner, L"bCheckStopRandomSpawn").value_or(false) && spawns_only(spawner, ForestCorpseWeeperClass) &&
        simple_spawner_without_qte(spawner, native);
}

constexpr std::wstring_view SilkfangClass =
    L"/Game/MadeInAbyss/Enemies/1070Gokouge/AI/BP_1070Gokouge.BP_1070Gokouge_C";

/// Keys a world encounter by its exact authored placement, excluding Map03's D200420 story encounter.
struct SilkfangPlacement {
    std::wstring_view world;
    const wchar_t* spawner;
};
constexpr SilkfangPlacement SilkfangPlacements[] = {
    {L"/Game/MadeInAbyss/Maps/01/Map01.Map01",
     L"/Game/MadeInAbyss/Maps/01/Enemies/M01_Enemies.M01_Enemies:PersistentLevel.Spawn_Gokouge"},
    {L"/Game/MadeInAbyss/Maps/02/Map02.Map02",
     L"/Game/MadeInAbyss/Maps/02/Enemies/M02_Enemies.M02_Enemies:PersistentLevel.Spawn_Gokouge"},
    {L"/Game/MadeInAbyss/Maps/03/Map03.Map03",
     L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.Spawn_Gokouge_A"},
    {L"/Game/MadeInAbyss/Maps/03/Map03.Map03",
     L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.Spawn_Gokouge_B"},
    {L"/Game/MadeInAbyss/Maps/04/Map04.Map04",
     L"/Game/MadeInAbyss/Maps/04/Enemies/M04_Enemies.M04_Enemies:PersistentLevel.Spawn_Gokouge"},
    {L"/Game/MadeInAbyss/Maps/06/Map06.Map06",
     L"/Game/MadeInAbyss/Maps/06/Enemies/M06_Enemies.M06_Enemies:PersistentLevel.Spawn_Gokouge"},
    {L"/Game/MadeInAbyss/Maps/07/Map07.Map07",
     L"/Game/MadeInAbyss/Maps/07/Enemies/M07_Enemies.M07_Enemies:PersistentLevel.BP_SpawnGokouge"},
    {L"/Game/MadeInAbyss/Maps/09/Map09.Map09",
     L"/Game/MadeInAbyss/Maps/09/Enemies/M09_Enemies.M09_Enemies:PersistentLevel.Spawn_Gokouge_A"},
};

/// Identifies the exact cooked single-species encounter without inspecting its mutable spawn conditions.
bool silkfang_spawner_definition(UObject* spawner, std::wstring_view placement) {
    if (!spawner || std::none_of(std::begin(SilkfangPlacements), std::end(SilkfangPlacements),
        [placement](const SilkfangPlacement& source) { return placement == source.spawner; })) return false;
    auto* type = spawner->GetClassPrivate();
    if (!usable(type) || type->GetPathName() != L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnSimple.BP_SpawnSimple_C" ||
        type->GetSuperClass() != find(L"/Script/MadeInAbyss.MIASpawnSimple")) return false;
    auto* classes = scalar(spawner, L"SpawnEnemies", L"ArrayProperty", sizeof(FScriptArray), type->GetPropertiesSize());
    auto* inner = classes ? static_cast<FArrayProperty*>(classes)->GetInner() : nullptr;
    if (!inner || inner->GetClass().GetFName().ToString() != L"ClassProperty" || inner->GetElementSize() != sizeof(UClass*)) return false;
    const auto* selected = classes->ContainerPtrToValuePtr<FScriptArray>(spawner);
    auto* const* entries = static_cast<UClass* const*>(selected->GetData());
    return entries && selected->Num() == 1 && selected->Max() >= selected->Num() &&
           usable(entries[0]) && entries[0]->GetPathName() == SilkfangClass;
}

/// Matches the live Deep encounter while leaving all stock host spawn conditions in control.
bool shared_silkfang_spawner(UObject* spawner, UWorld* world) {
    if (!usable(world) || !usable(spawner) || spawner->GetWorld() != world) return false;
    const auto world_path = world->GetPathName();
    const auto spawn_path = spawner->GetPathName();
    return std::any_of(std::begin(SilkfangPlacements), std::end(SilkfangPlacements), [&](const SilkfangPlacement& source) {
        return source.world == world_path && spawn_path == source.spawner;
    }) && silkfang_spawner_definition(spawner, spawn_path) && player_campaign(world) == Campaign::deep;
}

/// Reads the stock spawner's bounded resident list without changing its spawn state.
const FScriptArray* stock_spawned_enemies(UObject* spawner) {
    auto* field = scalar(spawner, L"SpawnedList", L"ArrayProperty", sizeof(FScriptArray),
                         spawner->GetClassPrivate()->GetPropertiesSize());
    auto* item = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
    auto* base = find(L"/Script/MadeInAbyss.MIASpawnBase");
    if (!item || !usable(base) || field->GetOwnerVariant().ToUObject() != base || item->GetArrayDim() != 1 ||
        item->GetElementSize() != sizeof(UObject*) || item->GetClass().GetFName().ToString() != L"ObjectProperty") return nullptr;
    const auto* spawned = field->ContainerPtrToValuePtr<FScriptArray>(spawner);
    return spawned->Num() >= 0 && spawned->Num() <= 64 && spawned->Max() >= spawned->Num() &&
        (!spawned->Num() || spawned->GetData()) ? spawned : nullptr;
}

/// Keeps the stock ownership witness even during initial assignment of OwnerSpawner.
bool spawner_tracks_enemy(UObject* spawner, AActor* actor) {
    const auto* spawned = stock_spawned_enemies(spawner);
    if (!spawned || !spawned->Num()) return false;
    auto* const* entries = static_cast<UObject* const*>(spawned->GetData());
    const auto count = spawned->Num();
    return std::find(entries, entries + count, actor) != entries + count;
}

// The game caches the monster row at enemy BeginPlay. Only read the local
// spawner's reflected override. Nonpositive values select the enemy's own ID.
std::optional<std::int32_t> spawn_status(UObject* spawner) {
    if (!usable(spawner)) return {};
    const auto value = animation_field<std::int32_t>({spawner->GetClassPrivate(),spawner}, L"StatusID", L"IntProperty");
    if (!value) return {};
    return std::max(*value, 0);
}

// Some placed Blueprint actors have an inferred site but no native owner.
// Only the actual owner could supply a status override at BeginPlay.
std::optional<std::int32_t> resident_status(AActor* actor, AActor* site) {
    auto* owner = object_field(actor, L"OwnerSpawner");
    if (!owner) return 0;
    return owner == site ? spawn_status(owner) : std::nullopt;
}

#include "bird_handoff.inc"
#include "rope_raid_site.inc"

// A slot is reserved before BeginPlay. Only the map simulator can bind an actual
// stock resident to it, and only its authored raid placement goes over the wire.
class EnemyGuestTargets;
class RopeRaids {
    using Slot = std::pair<PeerId, std::uint8_t>;
    struct Entry {
        RopeRaidSite spawn;
        FWeakObjectPtr raid;
        ULONGLONG due{}, started{};
        bool committed{}, present{}, tried_saved_pose{}, reported{};
    };
    std::map<Slot, Entry> slots_;
    FWeakObjectPtr source_, paused_;
    ULONGLONG next_lookup_{};
    float last_clock_{-1.f};

    void release_tick() {
        auto* actor = static_cast<AActor*>(paused_.Get());
        if (usable(actor)) actor->SetActorTickEnabled(true);
        paused_ = FWeakObjectPtr{};
    }

public:
    Slot slot(UObject* site) const {
        if (!slots_.empty() && usable(site) && site->HasAnyFlags(RF_Transient))
            for (const auto& [id, row] : slots_) if (row.spawn.site() == site) return id;
        return {};
    }
    PeerId rider(UObject* site) const { return slot(site).first; }
    bool owns(UObject* site) const { return rider(site) != 0; }
    bool pending(AActor* site) const {
        const auto it = slots_.find(slot(site));
        return it != slots_.end() && !it->second.committed && it->second.spawn.pending();
    }
    std::wstring placement(UObject* site) const {
        const auto it = slots_.find(slot(site));
        if (const auto* flight = flight_site(site)) return flight->placement(site);
        if (it == slots_.end()) return forest_handoff.placement(site);
        auto* raid = it->second.raid.Get();
        return usable(raid) ? raid->GetPathName() : std::wstring{};
    }
    void clear() {
        for (auto& [id, row] : slots_) row.spawn.clear();
        slots_.clear();
        release_tick();
        source_ = FWeakObjectPtr{};
        next_lookup_ = 0;
        last_clock_ = -1.f;
    }
    void update(AActor* player, UWorld* world, const LocalPlayer& local, PeerId self, float elapsed,
                const std::vector<RemotePlayer>& peers, EnemyGuestTargets& targets,
                std::vector<EnemyRetryRecord>& survivors, bool roster_full, ULONGLONG now, GameBridge::Log log);
};
thread_local RopeRaids rope_raids;

/// Finds only the native world creature's owner, excluding stock story or sequence actors.
AActor* silkfang_enemy_spawner(AActor* actor, UWorld* world) {
    if (!usable(actor) || actor->GetClassPrivate()->GetPathName() != SilkfangClass ||
        !usable(world) || actor->GetWorld() != world || enemy_flag(actor, L"bSpawnSequence").value_or(true)) return nullptr;
    auto* owner = object_field(actor, L"OwnerSpawner");
    if (owner) return shared_silkfang_spawner(owner, world) ? static_cast<AActor*>(owner) : nullptr;
    const auto world_path = world->GetPathName();
    for (const auto& placement : SilkfangPlacements) {
        if (placement.world != world_path) continue;
        auto* spawner = find(placement.spawner);
        if (shared_silkfang_spawner(spawner, world) && spawner_tracks_enemy(spawner, actor)) {
            return static_cast<AActor*>(spawner);
        }
    }
    return nullptr;
}

/// Publishes only the exact Deep world encounter.
bool shared_silkfang(AActor* actor, UWorld* world) {
    return silkfang_enemy_spawner(actor, world) != nullptr;
}

/// The stock sequence lifecycle clears this field when the current QTE finishes.
bool enemy_has_no_qte(AActor* actor) {
    auto* sequence = scalar(actor, L"QteSequencePlayer", L"ObjectProperty", sizeof(UObject*),
                            actor->GetClassPrivate()->GetPropertiesSize());
    return sequence && !*sequence->ContainerPtrToValuePtr<UObject*>(actor);
}

/// Accept only a canonical generated class in the stock directory, such as BP_Name.BP_Name_C.
std::wstring_view stock_blueprint_package(std::wstring_view path, std::wstring_view root) {
    if (!path.starts_with(root)) return {};
    path.remove_prefix(root.size());
    const auto dot = path.find(L'.');
    if (dot == path.npos || !path.ends_with(L"_C")) return {};
    const auto package = path.substr(0, dot);
    return package.substr(package.rfind(L'/') + 1) == path.substr(dot + 1, path.size() - dot - 3) ?
        package : std::wstring_view{};
}

/// Observe the stock game's selection without executing a lottery or a scripted spawn on another machine.
bool specialized_resident(UObject* spawner, AActor* resident, UWorld* world) {
    if (!usable(spawner) || !usable(world) || spawner->GetWorld() != world ||
        !spawner->HasAnyFlags(RF_WasLoaded) || spawner->HasAnyFlags(static_cast<EObjectFlags>(RF_ClassDefaultObject | RF_ArchetypeObject)) ||
        enemy_flag(spawner, L"bEventBattle") != false) return false;
    const auto path = spawner->GetPathName();
    if (!path.starts_with(MapDirectory)) return false;
    const auto invoke = enemy_flag(spawner, L"bInvokeEvent");
    auto* type = spawner->GetClassPrivate();
    if (!invoke || !usable(type)) return false;
    if (*invoke && conditional_table_spawner(spawner)) {
        if (!enemy_has_no_qte(resident) || !spawner_tracks_enemy(spawner, resident)) return false;
        const auto classes = spawn_classes(spawner);
        return std::ranges::find(classes, resident->GetClassPrivate()) != classes.end();
    }
    const auto enemy = resident->GetClassPrivate()->GetPathName();
    const auto kind = stock_resident_spawner(std::wstring_view(path).substr(MapDirectory.size()),
        stock_blueprint_package(type->GetPathName(), L"/Game/MadeInAbyss/Core/AI/Spawner/"),
        stock_blueprint_package(enemy, L"/Game/MadeInAbyss/Enemies/"), *invoke);
    if (kind == ResidentSpawner::none || !spawns_only(spawner, enemy) || !enemy_has_no_qte(resident)) return false;
    auto* native = find(L"/Script/MadeInAbyss.MIASpawnSimple");
    auto* base = type->GetSuperClass();
    if (!usable(native) || !usable(base)) return false;
    if (kind == ResidentSpawner::qte) {
        // The native finish sequence owns its actors. Only lend a live, tracked roaming resident.
        return base == native && player_campaign(world) == Campaign::deep && spawner_tracks_enemy(spawner, resident);
    }
    if (kind == ResidentSpawner::reinforcement) {
        if (base != find(L"/Script/MadeInAbyss.MIASpawnReinforce")) return false;
        const AnimRow config{type, spawner};
        return animation_field<std::int32_t>(config, L"RefillNum", L"IntProperty") == 3 &&
               animation_field<std::int32_t>(config, L"RefillConditions", L"IntProperty") ==
                   (path.ends_with(L"Spawn_Fuchiitachi_F_1") ? 2 : 3);
    }
    if (kind == ResidentSpawner::blueprint && base->GetPathName() !=
        L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnSimple.BP_SpawnSimple_C") return false;
    if (kind == ResidentSpawner::kassho && base != find(L"/Script/MadeInAbyss.MIASpawnKassho")) return false;
    return (kind == ResidentSpawner::simple ? base == native : base->GetSuperClass() == native) &&
           simple_spawner_without_qte(spawner, native);
}

/// Resident admission is deliberately separate from permission to execute the spawner.
bool shared_resident_source(UObject* spawner, AActor* resident, UWorld* world) {
    return (rope_raids.owns(spawner) && spawner->GetWorld() == world && spawner_tracks_enemy(spawner, resident)) ||
        ordinary_spawner(spawner, world) ||
        (resident->GetClassPrivate()->GetPathName() == ForestCorpseWeeperClass &&
            (forest_handoff.owns(spawner) || forest_corpse_weeper_spawner(spawner, world))) ||
        flight_resident(spawner, resident, world) || specialized_resident(spawner, resident, world);
}

/// Allows a local Silkfang to be suspended only outside its live stock QTE.
bool view_only_silkfang(AActor* actor, UWorld* world) {
    return shared_silkfang(actor, world) && enemy_has_no_qte(actor);
}

/// A valid story actor must occupy its sole authored site in this world.
/// Talk actors, sequence doubles, normal spawners and detached pawns fail.
const StoryFight* story_resident(AActor* actor, UWorld* world) {
    if (!usable(actor) || !usable(world)) return nullptr;
    static const auto names = [] {
        std::array<FName,std::size(StoryFights)> result{};
        for (std::size_t i=0; i<result.size(); ++i) {
            const std::wstring_view path=StoryFights[i].type;
            result[i]=FName(path.substr(path.rfind(L'.')+1).data(),FNAME_Add);
        }
        return result;
    }();
    auto* type=actor->GetClassPrivate();
    const auto found=std::ranges::find(names,type->GetNamePrivate());
    if (found==names.end()) return nullptr;
    const auto& fight=StoryFights[found-names.begin()];
    const std::wstring map=std::wstring(fight.placement+MapDirectory.size(),2);
    if (type->GetPathName()!=fight.type || actor->GetWorld()!=world ||
        world->GetPathName()!=std::wstring(MapDirectory)+map+L"/Map"+map+L".Map"+map ||
        player_campaign(world)!=Campaign::deep || enemy_flag(actor,L"bSpawnSequence")!=false ||
        animation_field<int>({type,actor},L"EnemyId",L"IntProperty")!=fight.id) return nullptr;
    auto* site=object_field(actor,L"OwnerSpawner");
    if (!site || site->GetWorld()!=world || !site->HasAnyFlags(RF_WasLoaded) ||
        site->GetPathName()!=fight.placement || !spawns_only(site,fight.type) ||
        enemy_flag(site,L"bEventBattle")!=true || enemy_flag(site,L"bInvokeEvent")!=true ||
        !spawner_tracks_enemy(site,actor)) return nullptr;
    const auto* tags=stock_array_view(site,L"Tags",L"NameProperty",sizeof(FName),64);
    return tags && tags->Num()>0 && tags->GetData() &&
        *static_cast<const FName*>(tags->GetData())==FName(fight.tag,FNAME_Find) ? &fight : nullptr;
}

const StoryFight* combat_story(AActor* actor, UWorld* world) {
    const auto* fight=story_resident(actor,world);
    return fight && enemy_has_no_qte(actor) && enemy_flag(actor,L"bHidden")==false ? fight : nullptr;
}

/// Forward only the stock story notification. Never replay the monster kill or reward path.
bool story_victory(AActor* level, UFunction* event, void* observed, const StoryFight& fight) {
    if (!usable(level) || !usable(event) || event->GetNumParms() != 2 || event->GetParmsSize() > 32 ||
        !event->HasAnyFunctionFlags(FUNC_BlueprintEvent) || level->GetFunctionByNameInChain(L"EnemyDeathEvent") != event)
        return false;
    auto* tag = scalar(event, L"Tag", L"NameProperty", sizeof(FName), event->GetParmsSize());
    auto* enemy = scalar(event, L"EnemyId", L"IntProperty", sizeof(std::int32_t), event->GetParmsSize());
    if (!tag || !enemy) return false;
    const FName challenge(fight.tag, FNAME_Find);
    if (!challenge.GetComparisonIndex()) return false;
    if (observed) return *tag->ContainerPtrToValuePtr<FName>(observed) == challenge &&
                         *enemy->ContainerPtrToValuePtr<std::int32_t>(observed) == fight.id;
    alignas(16) std::array<std::byte, 32> frame{};
    *tag->ContainerPtrToValuePtr<FName>(frame.data()) = challenge;
    *enemy->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = fight.id;
    level->ProcessEvent(event, frame.data());
    return true;
}

/// A retained stock Silkfang can still own a QTE that must finish under the native game.
bool silkfang_qte_in_progress(UObject* spawner) {
    const auto* spawned = stock_spawned_enemies(spawner);
    if (!spawned) return true;
    const auto* residents = static_cast<UObject* const*>(spawned->GetData());
    for (std::int32_t index = 0; index < spawned->Num(); ++index) {
        auto* resident = residents[index];
        if (!usable(resident)) continue;
        if (resident->GetClassPrivate()->GetPathName() != SilkfangClass ||
            enemy_flag(resident, L"bSpawnSequence").value_or(true)) return true;
        auto* sequence = scalar(resident, L"QteSequencePlayer", L"ObjectProperty", sizeof(UObject*),
                                resident->GetClassPrivate()->GetPropertiesSize());
        if (!sequence || *sequence->ContainerPtrToValuePtr<UObject*>(resident)) return true;
    }
    return false;
}

constexpr auto KuongatariSpawner =
    L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnPlayerIsInside.BP_SpawnPlayerIsInside_C";

/// The infinite 1130 wave checks the local player. A viewer must not build a
/// second population for the next handoff. This never authorizes a spawn.
bool kuongatari_wave(AActor* site) {
    static const FName wave(L"BP_SpawnPlayerIsInside_C", FNAME_Add);
    auto* type = usable(site) ? site->GetClassPrivate() : nullptr;
    if (!usable(type) || type->GetNamePrivate() != wave || type->GetPathName() != KuongatariSpawner ||
        !site->HasAnyFlags(RF_WasLoaded) || site->HasAnyFlags(static_cast<EObjectFlags>(RF_ClassDefaultObject | RF_ArchetypeObject)))
        return false;
    const auto path = site->GetPathName();
    if (!path.starts_with(MapDirectory) ||
        stock_spawner_placement(std::wstring_view(path).substr(MapDirectory.size())) != StockSpawnerPlacement::ambient ||
        enemy_flag(site, L"bInfiniteSpawn") != true || enemy_flag(site, L"bInvokeEvent") != true ||
        enemy_flag(site, L"bEventBattle") != false) return false;
    auto* base = type->GetSuperClass();
    auto* native = find(L"/Script/MadeInAbyss.MIASpawnSimple");
    return usable(base) && usable(native) && base->GetSuperClass() == native &&
        base->GetPathName() == L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnSimple.BP_SpawnSimple_C" &&
        spawns_only(site, L"/Game/MadeInAbyss/Enemies/1130Kuongatari/AI/BP_1130Kuongatari.BP_1130Kuongatari_C") &&
        simple_spawner_without_qte(site, native);
}

/// The gate needs ordinary ticks for guest notices. Resident-only waves have
/// no guest spawn requests and resume their original tick on authority change.
bool guest_paused_spawner(AActor* spawner, UWorld* world, bool intercepting = false) {
    if (kuongatari_wave(spawner) && placement_world(spawner) == world) return true;
    return !intercepting && (ordinary_spawner(spawner, world) ||
           (conditional_table_spawner(spawner) && placement_world(spawner) == world) ||
           (shared_silkfang_spawner(spawner, world) && !silkfang_qte_in_progress(spawner)));
}

constexpr std::wstring_view VineBinderClass =
    L"/Game/MadeInAbyss/Enemies/1400Tsurufurisou/AI/BP_1400Tsurufurisou.BP_1400Tsurufurisou_C";
constexpr std::wstring_view TallVineBinderClass =
    L"/Game/MadeInAbyss/Enemies/1400Tsurufurisou/AI/BP_1410Tsurufurisou.BP_1410Tsurufurisou_C";

/// Binds each exact stock plant to its own passive sleep montage.
const wchar_t* stock_vine_sleep(AActor* actor) {
    const auto type = actor->GetClassPrivate()->GetPathName();
    if (type == VineBinderClass) {
        return L"/Game/MadeInAbyss/Enemies/1400Tsurufurisou/Montages/AM_1400_Sleep.AM_1400_Sleep";
    }
    return type == TallVineBinderClass ?
        L"/Game/MadeInAbyss/Enemies/1410Tsurufurisou/Montages/AM_1410_Sleep.AM_1410_Sleep" : nullptr;
}

/// Recovers a missing owner from the live stock spawner's resident list, independently of the species.
AActor* placed_ordinary_spawner(AActor* candidate, UWorld* world) {
    struct ResidentIndex {
        UWorld* world{}; // Only compared with the current game-thread world.
        ULONGLONG refresh_at{}; // Rate limits discovery if multiple actors have not received OwnerSpawner.
        std::unordered_map<UObject*, FWeakObjectPtr> owners; // The pointer is only a key; the witness is checked live.
    };
    const auto type = candidate->GetClassPrivate()->GetPathName();
    auto* enemy = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyBase"));
    if (!std::wstring_view(type).starts_with(L"/Game/MadeInAbyss/Enemies/") || !usable(enemy) || !candidate->IsA(enemy)) return nullptr;
    static thread_local ResidentIndex index;
    const auto now = game_time_ms();
    if (index.world != world || now >= index.refresh_at) {
        index.world = world;
        index.refresh_at = now + 200;
        index.owners.clear();
        if (!for_each_stock_actor(candidate, world, L"/Script/MadeInAbyss.MIASpawnBase", [&](AActor* spawner) {
            // This is a lookup index only. Validate the exact resident and source at the point of use.
            const auto* spawned = stock_spawned_enemies(spawner);
            if (!spawned || !spawned->Num()) return;
            const auto identity = enemy_identity(spawner);
            if (identity.Get() != spawner) return;
            const auto* residents = static_cast<UObject* const*>(spawned->GetData());
            for (std::int32_t row = 0; row < spawned->Num(); ++row) {
                if (!residents[row]) continue;
                auto [found, added] = index.owners.try_emplace(residents[row], identity);
                if (!added && found->second.Get() != spawner) found->second = FWeakObjectPtr{};
            }
        }, placement_world)) index.owners.clear();
    }
    const auto found = index.owners.find(candidate);
    auto* spawner = found == index.owners.end() ? nullptr : static_cast<AActor*>(found->second.Get());
    return usable(spawner) && shared_resident_source(spawner, candidate, world) && spawner_tracks_enemy(spawner, candidate) ? spawner : nullptr;
}

/// The stock wolf creates its own children and copies its OwnerSpawner onto them.
std::uint16_t wolf_phantom_id(AActor* actor) {
    static const FName first(L"BP_1272Wolf_C", FNAME_Add);
    static const FName second(L"BP_1273Wolf_C", FNAME_Add);
    const auto name = actor->GetClassPrivate()->GetNamePrivate();
    return name == first ? 1272 : name == second ? 1273 : 0;
}

/// Verify both ends of SpawnPhantom's relationship before using the parent's ordinary encounter.
bool ordinary_wolf_phantom(AActor* child, std::uint16_t id, UObject* source, UWorld* world) {
    const auto* variant = enemy_materials::lookup(enemy_materials::Mesh1270, id);
    if (!variant || child->GetClassPrivate()->GetPathName() != variant->actor ||
        !usable(source) || !ordinary_spawner(source, world)) return false;
    // APawn::PossessedBy transfers Owner to the controller. SpawnPhantom sets its own pawn as Instigator.
    auto* parent = static_cast<AActor*>(object_field(child, L"Instigator"));
    auto* owner = object_field(child, L"Owner");
    auto* controller = object_field(child, L"Controller");
    constexpr auto templates = static_cast<EObjectFlags>(RF_ClassDefaultObject | RF_ArchetypeObject);
    if (!parent || !owner || parent == child || parent->GetWorld() != world || parent->HasAnyFlags(templates) ||
        child->HasAnyFlags(templates) || object_field(parent, L"OwnerSpawner") != source) return false;
    if (controller ? owner != controller || controller->GetWorld() != world || object_field(controller, L"Pawn") != child
                   : owner != parent) return false;
    const auto expected = id == 1272 ?
        L"/Game/MadeInAbyss/Enemies/1270Wolf/AI/BP_1270Wolf.BP_1270Wolf_C" :
        L"/Game/MadeInAbyss/Enemies/1270Wolf/AI/BP_1271Wolf.BP_1271Wolf_C";
    auto* type = parent->GetClassPrivate();
    if (type->GetPathName() != expected || !spawns_only(source, expected) || !spawner_tracks_enemy(source, parent) ||
        enemy_flag(parent, L"bSpawnSequence") != false || !enemy_has_no_qte(parent) || !enemy_has_no_qte(child)) return false;
    auto* selected = scalar(parent, L"PhantomBP", L"ClassProperty", sizeof(UClass*), type->GetPropertiesSize());
    if (!selected || *selected->ContainerPtrToValuePtr<UClass*>(parent) != child->GetClassPrivate()) return false;
    const auto* list = stock_array_view(parent, L"ChildPhantom", L"ObjectProperty", sizeof(UObject*));
    if (!list || !list->Num()) return false;
    auto* const* children = static_cast<UObject* const*>(list->GetData());
    return std::count(children, children + list->Num(), child) == 1;
}

/// A non-ordinary explicit owner remains authoritative and cannot be replaced by a fallback.
AActor* ordinary_enemy_spawner(AActor* candidate, UWorld* world) {
    if (!usable(candidate) || !usable(world) || candidate->GetWorld() != world ||
        enemy_flag(candidate, L"bSpawnSequence").value_or(true)) return nullptr;
    static const FName silkfang(L"BP_1070Gokouge_C", FNAME_Add);
    if (candidate->GetClassPrivate()->GetNamePrivate() == silkfang) return nullptr;
    auto* owner = object_field(candidate, L"OwnerSpawner");
    if (const auto id = wolf_phantom_id(candidate))
        return ordinary_wolf_phantom(candidate, id, owner, world) ? static_cast<AActor*>(owner) : nullptr;
    if (owner) return shared_resident_source(owner, candidate, world) ? static_cast<AActor*>(owner) : nullptr;
    return placed_ordinary_spawner(candidate, world);
}

/// Recognizes the same stock provenance for host capture, combat and guest suppression.
bool ordinary_enemy(AActor* candidate, UWorld* world) {
    return ordinary_enemy_spawner(candidate, world) != nullptr;
}

/// Exposes verified provenance for a natural guest encounter already created by the stock game.
AActor* authoritative_spawn_source(AActor* enemy, UWorld* world) {
    if (auto* ordinary = ordinary_enemy_spawner(enemy, world)) return ordinary;
    auto* silkfang = silkfang_enemy_spawner(enemy, world);
    return silkfang && enemy_has_no_qte(enemy) ? silkfang : nullptr;
}

/// Event notification alone does not make an ambient animal a scripted battle.
bool verified_event_resident(AActor* enemy, UObject* spawner) {
    auto* world = enemy->GetWorld();
    return flight_resident(spawner, enemy, world) || specialized_resident(spawner, enemy, world) ||
           view_only_silkfang(enemy, world) ||
           (enemy->GetClassPrivate()->GetPathName() == ForestCorpseWeeperClass &&
            forest_corpse_weeper_spawner(spawner, world) && enemy_has_no_qte(enemy));
}

std::uint64_t guest_spawn_placement_key(AActor* spawner);

/// Disables a guest's eligible stock enemies until the authenticated host view expires or leaves.
class GuestEnemyView {
    friend class LiveSupport; // Share a checked API for the duration of one game-thread pass.
    friend class CorpseWeeperCarry; // Share the stock AI lock while the bird follows its carry flight.
    /// A bound bool function uses Unreal's reflected parameter layout for both reads and writes.
    struct BoolCall {
        UFunction* call{}; // Checked native function.
        FBoolProperty* field{}; // Validated input or return field.

        BoolCall(const wchar_t* path, const wchar_t* parameter)
            : call(function(path, 1, 8)), field(call ? static_cast<FBoolProperty*>(
                scalar(call, parameter, L"BoolProperty", 1, call->GetParmsSize())) : nullptr) {}

        /// A missing or mismatched function leaves the caller's state untouched.
        std::optional<bool> operator()(UObject* object, bool input = false) const {
            if (!usable(object) || !field || !object->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) {
                return std::nullopt;
            }
            alignas(16) std::array<std::byte, 8> frame{}; // Stock functions each have one bool parameter.
            field->SetPropertyValueInContainer(frame.data(), input);
            object->ProcessEvent(call, frame.data());
            return field->GetPropertyValueInContainer(frame.data());
        }
    };

    /// UE4.25 exposes native behavior-tree pause/resume through its animation AI resource API.
    struct AiLock {
        UFunction* call{}; // Lock or unlock entry point.
        FProperty* anim{}; // AnimInstance that resolves back to the same possessed enemy.
        FBoolProperty* movement{}; // Leave the existing navigation lock unchanged.
        FBoolProperty* logic{}; // Set or clear the stock hard-script brain lock.

        AiLock(const wchar_t* path, const wchar_t* movement_name, const wchar_t* logic_name)
            : call(function(path, 3, 24, true)),
              anim(call ? scalar(call, L"AnimInstance", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize()) : nullptr),
              movement(call ? static_cast<FBoolProperty*>(scalar(call, movement_name, L"BoolProperty", 1,
                                                                  call->GetParmsSize())) : nullptr),
              logic(call ? static_cast<FBoolProperty*>(scalar(call, logic_name, L"BoolProperty", 1,
                                                               call->GetParmsSize())) : nullptr) {}

        /// Uses the exact engine helper class default object.
        bool ready(UObject* library) const {
            return usable(library) && anim && movement && logic && call->GetOuterPrivate() == library->GetClassPrivate();
        }

        /// Pauses or resumes logic while preserving the existing branch and blackboard.
        void operator()(UObject* library, UObject* instance) const {
            alignas(16) std::array<std::byte, 24> frame{}; // Zero is the false movement parameter.
            *anim->ContainerPtrToValuePtr<UObject*>(frame.data()) = instance;
            movement->SetPropertyValueInContainer(frame.data(), false);
            logic->SetPropertyValueInContainer(frame.data(), true);
            library->ProcessEvent(call, frame.data());
        }
    };

    /// Holds the checked engine entry points for one maintenance pass.
    struct Api {
        UObject* library = find(L"/Script/AIModule.Default__AIBlueprintHelperLibrary");
        AiLock lock{L"/Script/AIModule.AIBlueprintHelperLibrary:LockAIResourcesWithAnimation", L"bLockMovement", L"LockAILogic"};
        AiLock unlock{L"/Script/AIModule.AIBlueprintHelperLibrary:UnlockAIResourcesWithAnimation", L"bUnlockMovement", L"UnlockAILogic"};
        BoolCall running{L"/Script/AIModule.BrainComponent:IsRunning", L"ReturnValue"};
        BoolCall paused{L"/Script/AIModule.BrainComponent:IsPaused", L"ReturnValue"};
        BoolCall montage{L"/Script/Engine.AnimInstance:IsAnyMontagePlaying", L"ReturnValue"};
        BoolCall collision{L"/Script/Engine.Actor:GetActorEnableCollision", L"ReturnValue"};
        BoolCall tick{L"/Script/Engine.ActorComponent:IsComponentTickEnabled", L"ReturnValue"};
        BoolCall set_tick{L"/Script/Engine.ActorComponent:SetComponentTickEnabled", L"bEnabled"};
    };

    /// Saves flags for the same native actor and only accesses component addresses through live owner fields.
    struct Saved {
        FWeakObjectPtr actor; // Rejects recycled actor slots on restore.
        FWeakObjectPtr controller; // A new controller can reuse the previous one's address.
        UObject* brain{}; // Saved identity compared with the live controller's current brain.
        std::array<UObject*, 5> components{}; // Mesh, movement, path following, engine brain and game tree.
        std::array<bool, 5> ticks{}; // Original component tick states.
        bool actor_tick{}; // Original enemy actor tick state.
        bool controller_tick{}; // Original enemy controller tick state.
        bool collision{}; // Original actor collision flag.
        bool hidden{}; // A dormant stock plant can already be hidden before the lease.
        bool brain_locked{}; // Only the engine lock this view acquired may be released.
        bool disabled_here{}; // Restore only a native disable flag acquired for this resident.
        bool stand_in{}; // Its frozen mesh covers a same-map authority change until the replica is ready.
        FWeakObjectPtr pending_return; // StrikeAttack schedules a new Back section even while AI is locked.
        FWeakObjectPtr paused_anim, paused_clip; // Only the exact montage paused by this lease can resume.
        std::vector<FWeakObjectPtr> moving_blocks; // Splitjaw's separate stock movement actors.
    };

    // BP_1110Benikuchinawa spawns five spheres and five capsules as
    // separate actors. Hiding the duplicate enemy does not stop them.
    // Only touch a listed helper that is still attached to this body.
    static void splitjaw_blocks(Saved& saved, AActor* enemy) {
        if (!usable(enemy) || enemy->GetClassPrivate()->GetPathName()!=SplitjawClass) return;
        const auto* list=stock_array_view(enemy,L"BlockSphere",L"ObjectProperty",sizeof(UObject*),16);
        if (!list || !list->GetData()) return;
        std::erase_if(saved.moving_blocks, [](const auto& key) { return !key.Get(); });
        auto* const* entries=static_cast<AActor* const*>(list->GetData());
        for (int i=0; i<list->Num(); ++i) {
            auto* helper=entries[i];
            if (!attached_block(enemy,helper) || !helper->GetActorEnableCollision()) continue;
            if (std::ranges::none_of(saved.moving_blocks,[helper](const auto& id){ return id.Get()==helper; })) {
                auto id=enemy_identity(helper);
                if (id.Get()!=helper) continue;
                saved.moving_blocks.push_back(id);
            }
            helper->SetActorEnableCollision(false);
        }
    }

    static bool attached_block(AActor* enemy,AActor* helper) {
        if (!usable(helper) || helper->GetWorld()!=enemy->GetWorld()) return false;
        auto* parent=object_field(object_field(helper,L"RootComponent"),L"AttachParent");
        if (!parent || parent->GetOuterPrivate()!=enemy) return false;
        const auto type=helper->GetClassPrivate()->GetPathName();
        return type==L"/Game/MadeInAbyss/Core/Characters/Enemy/BP_MovingBlockSphereCollison.BP_MovingBlockSphereCollison_C" ||
               type==L"/Game/MadeInAbyss/Core/Characters/Enemy/BP_MovingBlockCapsuleCollison.BP_MovingBlockCapsuleCollison_C";
    }

    struct Transfer {
        FWeakObjectPtr actor;
        std::uint32_t id;
        std::string mesh;
        MothVariant variant;
        std::uint16_t material;
        std::shared_ptr<const EnemySpawnAnchor> anchor;

        bool matches(const EnemyVisual& row) const {
            if (id != row.id || mesh != row.mesh || variant != row.moth_variant || row.health.current <= 0) return false;
            // A new owner can reuse the ID for another resident. Details may follow the roster.
            if (row.presentation && row.presentation->material_id != material) return false;
            return !anchor || !row.spawn_anchor || (anchor->placement == row.spawn_anchor->placement &&
                                                    anchor->enemy_class == row.spawn_anchor->enemy_class &&
                                                    anchor->status_id == row.spawn_anchor->status_id);
        }
    };
    std::vector<Transfer> transfers_;
    ULONGLONG transfer_until_{};

    /// Retains the exact native spawner and its pre-session ticking state.
    struct SavedSpawner {
        FWeakObjectPtr actor;
        bool tick{};
    };

    /// Reads component links again so no retained raw UObject pointer is dereferenced.
    static std::array<UObject*, 5> components_of(AActor* actor, UObject* controller) {
        auto* brain = object_field(controller, L"BrainComponent");
        auto* behavior = object_field(controller, L"BehaviorTreeComponent");
        return {object_field(actor, L"Mesh"), object_field(actor, L"CharacterMovement"),
                object_field(controller, L"PathFollowingComponent"), brain, behavior != brain ? behavior : nullptr};
    }

    /// Checks the retained stock possession before unlocking logic or restoring a controller flag.
    static bool same_controller(const Saved& saved, AActor* actor, UObject* controller) {
        return controller && controller == saved.controller.Get() && object_field(controller, L"Pawn") == actor &&
               object_field(controller, L"BrainComponent") == saved.brain;
    }

    /// A native tick can report enabled even when its class never registers it for execution.
    static bool can_tick(UObject* object, const wchar_t* field_name, std::wstring_view struct_name) {
        auto* field = object->GetPropertyByNameInChain(field_name);
        if (!field || field->GetClass().GetFName().ToString() != L"StructProperty" || field->GetElementSize() <= 0) return true;
        auto* type = static_cast<FStructProperty*>(field)->GetStruct().Get();
        const auto width = static_cast<std::size_t>(field->GetElementSize());
        if (!usable(type) || type->GetPathName() != struct_name || type->GetStructureSize() != field->GetElementSize() ||
            !scalar(object, field_name, L"StructProperty", width, object->GetClassPrivate()->GetPropertiesSize())) return true;
        auto* eligible = scalar(type, L"bCanEverTick", L"BoolProperty", 1, width);
        if (!eligible) eligible = scalar(type, L"bCanEverTick", L"BoolProperty", sizeof(std::uint32_t), width);
        return !eligible || static_cast<FBoolProperty*>(eligible)->GetPropertyValueInContainer(
                                field->ContainerPtrToValuePtr<void>(object));
    }

    /// Confirms that neither AI nor a movement or skeletal tick can run while the replica owns this view.
    static bool ticks_stopped(const Api& api, const Saved& saved, AActor* actor, AActor* controller, bool ai_only = false) {
        const auto stopped = [&](AActor* entry) {
            return !entry->IsActorTickEnabled() ||
                   !can_tick(entry, L"PrimaryActorTick", L"/Script/Engine.ActorTickFunction");
        };
        // The story sequence owns the boss pawn ticks. Only the engine brain and game tree are checked for that event.
        const auto first = saved.components.begin() + (ai_only ? 3 : 0);
        return (ai_only || stopped(actor)) && stopped(controller) && std::all_of(first, saved.components.end(),
            [&](UObject* component) {
                return !component || !api.tick(component).value_or(true) ||
                       !can_tick(component, L"PrimaryComponentTick", L"/Script/Engine.ActorComponentTickFunction");
            });
    }

    /// The stock controller and all suspended components must still belong to this same actor.
    static bool still_suspended(const Api& api, const Saved& saved, AActor* actor, bool story = false) {
        auto* controller = object_field(actor, L"Controller");
        if (!same_controller(saved, actor, controller) || components_of(actor, controller) != saved.components ||
            enemy_flag(actor, L"bHidden") != !saved.stand_in || api.collision(actor).value_or(true) ||
            (saved.brain_locked && !api.paused(saved.brain).value_or(false))) return false;
        auto* ai = static_cast<AActor*>(controller);
        if (story && (!saved.brain_locked || enemy_flag(actor, L"bIsDisabled") != true ||
                     api.running(saved.brain) != false)) return false;
        if (ticks_stopped(api, saved, actor, ai, story)) return true;
        if (!saved.brain_locked || (!story && api.running(saved.brain) != false)) return false;
        // Stock SetTickInterval can wake both the controller and its behavior tree.
        // Keep our existing logic lock and the game's current intervals. The script owns
        // its disabled boss's character, movement and mesh ticks even while hidden.
        if (ai->IsActorTickEnabled()) ai->SetActorTickEnabled(false);
        if (!story && actor->IsActorTickEnabled()) actor->SetActorTickEnabled(false);
        for (std::size_t i = story ? 3 : 0; i < saved.components.size(); ++i) {
            auto* part = saved.components[i];
            if (part && api.tick(part).value_or(false)) api.set_tick(part, false);
        }
        return ticks_stopped(api, saved, actor, ai, story);
    }

    /// Never pause every montage or restart an attack that was already stopped by the game.
    static bool set_action_pause(UObject* anim, UObject* clip, bool pause) {
        if (!usable(anim) || !usable(clip) ||
            animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage") != clip) return false;
        auto* query = function(L"/Script/Engine.AnimInstance:Montage_IsPlaying", 2, 16);
        auto* stop = function(L"/Script/Engine.AnimInstance:Montage_Pause", 1, 8);
        auto* resume = function(L"/Script/Engine.AnimInstance:Montage_Resume", 1, 8);
        if (!query || !stop || !resume || !scalar(stop, L"Montage", L"ObjectProperty", sizeof(clip), 8) ||
            !scalar(resume, L"Montage", L"ObjectProperty", sizeof(clip), 8)) return false;
        auto* input = scalar(query, L"Montage", L"ObjectProperty", sizeof(clip), query->GetParmsSize());
        auto* result = scalar(query, L"ReturnValue", L"BoolProperty", 1, query->GetParmsSize());
        if (!input || !result) return false;
        alignas(16) std::array<std::byte, 16> frame{};
        *input->ContainerPtrToValuePtr<UObject*>(frame.data()) = clip;
        const auto playing = [&] {
            anim->ProcessEvent(query, frame.data());
            return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
        };
        if (playing() != pause) return false;
        anim->ProcessEvent(pause ? stop : resume, &clip);
        return playing() != pause;
    }

    /// Read the live section so an authored delay is independent of frame time and play rate.
    static FName current_section(UObject* anim, UObject* clip) {
        auto* call = function(L"/Script/Engine.AnimInstance:Montage_GetCurrentSection", 2, 24);
        if (!call || !usable(anim) || !usable(clip) || !anim->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return {};
        auto* input = scalar(call, L"Montage", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        auto* output = scalar(call, L"ReturnValue", L"NameProperty", sizeof(FName), call->GetParmsSize());
        if (!input || !output) return {};
        alignas(16) std::array<std::byte, 24> frame{};
        *input->ContainerPtrToValuePtr<UObject*>(frame.data()) = clip;
        anim->ProcessEvent(call, frame.data());
        return *output->ContainerPtrToValuePtr<FName>(frame.data());
    }

    static bool defer_stinger_pause(std::wstring_view path, UObject* anim, UObject* clip) {
        if (path != L"/Game/MadeInAbyss/Enemies/1210Hachidori/Montages/AM_1210_Attack1.AM_1210_Attack1") return false;
        const auto section = current_section(anim, clip);
        return section != FName{} && (section == FName(L"Fail", FNAME_Find) || section == FName(L"Fail_loop", FNAME_Find));
    }

    /// Only lease the new playback after the stock task has started its final section.
    static void pause_stinger_return(Saved& saved) {
        auto* clip = saved.pending_return.Get();
        if (!clip) return;
        auto* anim = saved.paused_anim.Get();
        if (!usable(anim) || !usable(clip) ||
            animation_object(saved.components[0], L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance") != anim ||
            animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage") != clip) {
            saved.pending_return = FWeakObjectPtr{};
            return;
        }
        const auto section = current_section(anim, clip);
        if (section != FName{} && section == FName(L"Back", FNAME_Find) && set_action_pause(anim, clip, true)) {
            saved.paused_clip = saved.pending_return;
            saved.pending_return = FWeakObjectPtr{};
        }
    }

    /// Restores visibility and gameplay flags before allowing the original AI to resume.
    static void restore(const Api& api, const Saved& saved) {
        auto* actor = static_cast<AActor*>(saved.actor.Get());
        if (!usable(actor)) return;
        if (saved.disabled_here && enemy_flag(actor, L"bIsDisabled") == true) {
            const BoolCall disable(L"/Script/MadeInAbyss.MIACharacterBase:SetDisable", L"bDisable");
            disable(actor, false);
            if (saved.actor.Get() != actor || !usable(actor)) return;
        }
        auto* controller = object_field(actor, L"Controller");
        const bool same = same_controller(saved, actor, controller);
        const auto current = components_of(actor, same ? controller : nullptr);
        if (same && saved.paused_clip.Get() && current[0] == saved.components[0]) {
            auto* anim = animation_object(current[0], L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
            if (anim == saved.paused_anim.Get()) set_action_pause(anim, saved.paused_clip.Get(), false);
        }
        for (std::size_t index = 0; index < current.size(); ++index) {
            if (current[index] && current[index] == saved.components[index] &&
                api.tick(current[index]) != saved.ticks[index]) {
                api.set_tick(current[index], saved.ticks[index]);
            }
        }
        actor->SetActorHiddenInGame(saved.hidden);
        actor->SetActorEnableCollision(saved.collision);
        // Re-enabling overlaps can trigger destruction or a new possession.
        if (saved.actor.Get() != actor || !usable(actor)) return;
        if (!saved.moving_blocks.empty() && PeerHealthHud::living(actor)) {
            const auto* list=stock_array_view(actor,L"BlockSphere",L"ObjectProperty",sizeof(UObject*),16);
            if (list && list->GetData()) {
                const auto blocks=std::span(static_cast<AActor* const*>(list->GetData()),list->Num());
                for (const auto& id : saved.moving_blocks) {
                    auto* helper=static_cast<AActor*>(id.Get());
                    if (attached_block(actor,helper) && std::ranges::find(blocks,helper)!=blocks.end())
                        helper->SetActorEnableCollision(true);
                }
            }
        }
        actor->SetActorTickEnabled(saved.actor_tick);
        if (same && same_controller(saved, actor, object_field(actor, L"Controller"))) {
            static_cast<AActor*>(controller)->SetActorTickEnabled(saved.controller_tick);
            auto* instance = saved.brain_locked ?
                animation_object(object_field(actor, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance") : nullptr;
            if (instance && api.unlock.ready(api.library) &&
                animation_object(instance, L"/Script/Engine.AnimInstance:TryGetPawnOwner") == actor) {
                api.unlock(api.library, instance);
            }
        }
    }

    static bool invincibility_only(UObject* state) {
        const auto tags = animation_tags({state->GetClassPrivate(), state});
        static const FName protection(L"State.Invincible", FNAME_Find);
        return tags.count == 1 && protection != FName{} &&
            animation_field<FName>(tags.row(0), L"TagName", L"NameProperty") == protection;
    }

    /// This stock idle holds two movement tags in its animation graph, outside a montage.
    static bool idle_movement_state(UObject* owner, UObject* state) {
        if (owner->GetPathName() != L"/Game/MadeInAbyss/Enemies/1080Inbyou/Animations/A_1080_Idle.A_1080_Idle") return false;
        const auto tags = animation_tags({state->GetClassPrivate(), state});
        if (tags.count != 2) return false;
        static const FName aiming(L"State.Aiming", FNAME_Find);
        static const FName moving(L"State.Moving", FNAME_Find);
        const auto first = animation_field<FName>(tags.row(0), L"TagName", L"NameProperty");
        const auto second = animation_field<FName>(tags.row(1), L"TagName", L"NameProperty");
        return aiming != FName{} && moving != FName{} &&
            ((first == aiming && second == moving) || (first == moving && second == aiming));
    }

    /// An ordinary attack can overlap its own invincibility window. Leave other active
    /// states, including hit windows from an outgoing sequence, for the stock game to finish.
    static bool accepts_handoff(const Api& api, const StockHandoffClip& rule, AActor* actor, UObject* anim, UObject* active) {
        auto* tree = object_field(actor, L"BTAsset");
        if (!tree || tree->GetPathName() != rule.tree || !active || !enemy_has_no_qte(actor) ||
            enemy_flag(actor, L"bSpawnSequence") != false || !api.montage(anim).value_or(false)) return false;
        auto* field = scalar(anim, L"ActiveAnimNotifyState", L"ArrayProperty", sizeof(FScriptArray),
                             anim->GetClassPrivate()->GetPropertiesSize());
        if (!field) return false;
        auto* array = field->ContainerPtrToValuePtr<FScriptArray>(anim);
        if (!array->Num()) return true;
        if (!rule.attack || array->Num() != 1) return false;
        const auto states = animation_rows({anim->GetClassPrivate(), anim}, L"ActiveAnimNotifyState",
                                           L"/Script/Engine.AnimNotifyEvent", 1);
        if (states.count != 1) return false;
        auto* state = animation_field<UObject*>(states.row(0), L"NotifyStateClass", L"ObjectProperty").value_or(nullptr);
        return usable(state) && state->GetOuterPrivate() == active &&
            state->GetClassPrivate()->GetPathName() == L"/Script/MadeInAbyss.MIAANS_GameplayTags" &&
            invincibility_only(state);
    }

    /// The Seeker idle loop holds its facial expression for the entire sequence.
    static bool supporter_idle_face(const AnimRows& states) {
        if (states.count != 1) return false;
        const auto row = states.row(0);
        const auto cue = animation_field<UObject*>(row, L"Notify", L"ObjectProperty");
        auto* state = animation_field<UObject*>(row, L"NotifyStateClass", L"ObjectProperty").value_or(nullptr);
        if (!cue || *cue || !usable(state) ||
            state->GetClassPrivate()->GetPathName() != L"/Script/MadeInAbyss.MIAANS_Facial") return false;
        auto* owner = state->GetOuterPrivate();
        if (!usable(owner) || owner->GetPathName() !=
            L"/Game/MadeInAbyss/Characters/Seeker/Animations/Default/A_Seeker_C_Idle.A_Seeker_C_Idle") return false;
        const auto tags = animation_tags({state->GetClassPrivate(), state});
        const FName idle(L"Facial.Idle.Normal", FNAME_Find);
        return tags.count == 1 && idle != FName{} &&
            animation_field<FName>(tags.row(0), L"TagName", L"NameProperty") == idle;
    }

    /// Confirm every live notify on the specific passive montage before suspending its duplicate.
    static bool safe_pose(const Api& api, std::wstring_view clip, UObject* anim, UObject* active,
                          bool croaker, bool story, bool supporter) {
        const auto playing = api.montage(anim);
        if (!playing) return false;
        // UE keeps IsAnyMontagePlaying set during blend-out even after clearing the active montage.
        const bool graph_only = !*playing && !active;
        if (supporter && !graph_only) return false;
        if (!graph_only && (active ? clip.empty() || active->GetPathName() != clip : story)) return false;
        /// A combat notify from a preceding blended-out montage must already have ended.
        auto* notifies = scalar(anim, L"ActiveAnimNotifyState", L"ArrayProperty", sizeof(FScriptArray),
                               anim->GetClassPrivate()->GetPropertiesSize());
        if (!notifies) return false;
        if (!notifies->ContainerPtrToValuePtr<FScriptArray>(anim)->Num()) return true;
        // Some sleep loops keep a timed cosmetic emitter active for the full clip.
        if (!graph_only && (active ? !passive_enemy_montage(clip) : !croaker)) return false;
        const auto states = animation_rows({anim->GetClassPrivate(), anim}, L"ActiveAnimNotifyState",
                                           L"/Script/Engine.AnimNotifyEvent", 16);
        if (supporter) return supporter_idle_face(states);
        if (states.count <= 0) return false;
        for (int i = 0; i < states.count; ++i) {
            auto* state = animation_field<UObject*>(states.row(i), L"NotifyStateClass", L"ObjectProperty").value_or(nullptr);
            if (!usable(state)) return false;
            const auto path = state->GetClassPrivate()->GetPathName();
            if (path == L"/Script/MadeInAbyss.MIAANS_GameplayTags") {
                auto* owner = state->GetOuterPrivate();
                if (!usable(owner)) return false;
                if (graph_only) {
                    if (story || croaker || !idle_movement_state(owner, state)) return false;
                    continue;
                }
                if (clip.starts_with(L"/Game/MadeInAbyss/Enemies/1300Takaashigani/Montages/AM_1300_Sleep")) {
                    const auto name = owner->GetPathName();
                    if (!name.starts_with(L"/Game/MadeInAbyss/Enemies/1300Takaashigani/") || !passive_enemy_montage(name)) return false;
                } else {
                    if (!croaker || (active && owner != active)) return false;
                    const auto name = owner->GetPathName();
                    if (name != CroakerEnter && name != CroakerExit) return false;
                }
                if (invincibility_only(state)) continue;
            }
            if (path != L"/Script/Engine.AnimNotifyState_TimedParticleEffect" &&
                path != L"/Script/MadeInAbyss.MIAANS_TimedParticleEffect") return false;
        }
        return true;
    }

    /// Waits for an idle or passive stock sleep pose and verifies that native AI paused.
    void suppress(const Api& api, AActor* actor, bool story = false, bool supporter = false) {
        auto* controller = object_field(actor, L"Controller");
        auto* controller_type = static_cast<UClass*>(find(supporter ? L"/Script/MadeInAbyss.MIAAIControllerBase" :
            L"/Script/MadeInAbyss.MIAEnemyAIController"));
        const auto* sleep = supporter ? nullptr : stock_vine_sleep(actor);
        const auto hidden = enemy_flag(actor, L"bHidden");
        if (!controller || !usable(controller_type) || !controller->IsA(controller_type) ||
            object_field(controller, L"Pawn") != actor || !hidden || (*hidden && !sleep)) return;

        Saved saved; // Preserve the original flags before the first engine mutation.
        saved.brain = object_field(controller, L"BrainComponent");
        saved.components = components_of(actor, controller);
        saved.hidden = *hidden;
        auto* anim = animation_object(saved.components[0], L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        const auto health = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        const auto collision = api.collision(actor);
        const auto type = actor->GetClassPrivate()->GetPathName();
        const bool croaker = type.starts_with(L"/Game/MadeInAbyss/Enemies/1190Frog/AI/");
        if (croaker && !enemy_has_no_qte(actor)) return;
        auto* active = animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
        const auto patrol = active ? active->GetPathName() : std::wstring{};
        const auto rule = stock_handoff_clip(patrol);
        if (!rule.tree.empty() && (story || !accepts_handoff(api, rule, actor, anim, active))) return;
        std::wstring_view passive = sleep ? sleep : L"";
        // The Splitjaw can spend the whole encounter in nine-second patrol turns.
        // These stock clips contain only audio. Active notify states still veto suspension.
        if (!story && type == SplitjawClass && splitjaw_patrol(patrol)) passive = patrol;
        if (!story && !rule.attack && passive_enemy_montage(patrol)) passive = patrol;
        if (story) {
            // Wait out an attack, grab or other active montage before transferring presentation.
            constexpr const wchar_t* idle[] = {
                L"/Game/MadeInAbyss/Enemies/1660Bondrewd/Montages/AM_1660_Idle1.AM_1660_Idle1",
                L"/Game/MadeInAbyss/Enemies/1660Bondrewd/Montages/AM_1660_Idle2.AM_1660_Idle2",
                L"/Game/MadeInAbyss/Enemies/1660Bondrewd/Montages/AM_1660_Idle3.AM_1660_Idle3",
                L"/Game/MadeInAbyss/Enemies/1670Dechuanga/Montages/AM_1670_Idle1.AM_1670_Idle1",
                L"/Game/MadeInAbyss/Enemies/1670Dechuanga/Montages/AM_1670_Idle2.AM_1670_Idle2",
                L"/Game/MadeInAbyss/Enemies/1670Dechuanga/Montages/AM_1670_Idle3.AM_1670_Idle3",
                L"/Game/MadeInAbyss/Enemies/1650Ozen/Montages/AM_1650_Idle1.AM_1650_Idle1",
                L"/Game/MadeInAbyss/Enemies/1650Ozen/Montages/AM_1650_Idle2.AM_1650_Idle2",
                L"/Game/MadeInAbyss/Enemies/1650Ozen/Montages/AM_1650_Idle3.AM_1650_Idle3"};
            for (const auto* path : idle) if (patrol == path) passive = path;
        }
        const bool park = !story && ((croaker && pausable_croaker_action(patrol)) ||
                          (rule.attack && enemy_has_no_qte(actor)));
        if (!health || *health <= 0.0f || !collision || !api.set_tick.field ||
            (!park && !safe_pose(api, passive, anim, active, croaker, story, supporter)) ||
            animation_object(anim, L"/Script/Engine.AnimInstance:TryGetPawnOwner") != actor) return;

        const auto running = api.running(saved.brain);
        const auto paused = api.paused(saved.brain);
        saved.brain_locked = running.value_or(false) && !paused.value_or(true);
        if (supporter && (active || !*collision || api.montage(anim) != false)) return;
        if ((story || park || supporter) && !saved.brain_locked) return; // Never assume ownership of a scripted AI pause.
        if (saved.brain_locked) {
            if (!api.lock.ready(api.library) || !api.unlock.ready(api.library)) return;
        } else {
            /// Some stock animals use only their game-owned tree or an already inactive engine brain.
            auto* tree = saved.components[4] ? saved.components[4] : saved.brain;
            auto* type = static_cast<UClass*>(find(L"/Script/AIModule.BehaviorTreeComponent"));
            if (!usable(type) || !tree || !tree->IsA(type) ||
                (saved.brain && (!running || !paused || (*running && !*paused)))) return;
        }

        saved.actor = enemy_identity(actor);
        saved.controller = enemy_identity(static_cast<AActor*>(controller));
        if (saved.actor.Get() != actor || saved.controller.Get() != controller) return;
        saved.actor_tick = actor->IsActorTickEnabled();
        saved.controller_tick = static_cast<AActor*>(controller)->IsActorTickEnabled();
        saved.collision = *collision;
        for (std::size_t index = 0; index < saved.components.size(); ++index) {
            if (!saved.components[index] && (index == 3 || index == 4)) {
                continue; // The game tree can alias or replace the engine brain.
            }
            const auto enabled = api.tick(saved.components[index]); // Reject unknown tick state.
            if (!enabled) return;
            saved.ticks[index] = *enabled;
        }

        saved.stand_in = !saved.hidden && !story && std::ranges::any_of(transfers_,
            [actor](const Transfer& row) { return row.actor.Get() == actor; });
        saved_.push_back(saved); // Keep a restore record before changing any native state.
        if (saved.brain_locked) {
            api.lock(api.library, anim);
            if (!api.paused(saved.brain).value_or(false)) {
                api.unlock(api.library, anim);
                saved_.pop_back();
                return;
            }
        }
        if (park) {
            saved.paused_anim = anim;
            const bool waiting = defer_stinger_pause(patrol, anim, active);
            auto& clip = waiting ? saved.pending_return : saved.paused_clip;
            clip = active;
            if (saved.paused_anim.Get() != anim || clip.Get() != active ||
                (!waiting && !set_action_pause(anim, active, true))) {
                api.unlock(api.library, anim);
                saved_.pop_back();
                return;
            }
            saved_.back() = saved;
        }
        // Use the stock disable state on Splitjaw, whose distance manager wakes it even when hidden.
        if (saved.brain_locked && actor->GetClassPrivate()->GetPathName() == SplitjawClass &&
            enemy_flag(actor, L"bIsDisabled") == false) {
            const BoolCall disable(L"/Script/MadeInAbyss.MIACharacterBase:SetDisable", L"bDisable");
            disable(actor, true);
            if (saved.actor.Get() != actor || !usable(actor)) {
                saved_.pop_back();
                return;
            }
            saved_.back().disabled_here = saved.disabled_here = enemy_flag(actor, L"bIsDisabled") == true;
        }
        // Native lock, montage and disable calls can change the possession or tree.
        if (saved.actor.Get() != actor || !same_controller(saved, actor, object_field(actor, L"Controller")) ||
            components_of(actor, controller) != saved.components || (saved.brain_locked && api.paused(saved.brain) != true)) {
            restore(api, saved);
            saved_.pop_back();
            return;
        }
        for (auto* component : saved.components) {
            if (component) {
                api.set_tick(component, false);
            }
        }
        static_cast<AActor*>(controller)->SetActorTickEnabled(false);
        actor->SetActorTickEnabled(false);
        if (!ticks_stopped(api, saved, actor, static_cast<AActor*>(controller))) {
            restore(api, saved);
            saved_.pop_back();
            return;
        }
        actor->SetActorEnableCollision(false);
        if (api.collision(actor).value_or(true)) {
            restore(api, saved);
            saved_.pop_back();
            return;
        }
        actor->SetActorHiddenInGame(!saved.stand_in);
        if (enemy_flag(actor, L"bHidden") != !saved.stand_in) {
            restore(api, saved);
            saved_.pop_back();
            return;
        }
        if (story) {
            challenge_ = saved_.back();
            saved_.pop_back(); // This event spawner must never send a normal spawn request.
        } else if (!supporter) {
            if (type==SplitjawClass) splitjaw_blocks(saved_.back(),actor);
            if (patrol != CroakerExit) notice_existing_guest_spawn(actor);
        }
    }

    /// Releases the tick lease for a live spawner without changing its spawn stack or timers.
    static void restore_spawner(const SavedSpawner& saved) {
        if (auto* actor = static_cast<AActor*>(saved.actor.Get()); usable(actor)) {
            actor->SetActorTickEnabled(saved.tick);
        }
    }

    /// Pause eligible local sources before inspecting any residents they already created.
    bool update_spawners(AActor* player, UWorld* world, bool intercepting) {
        std::unordered_set<AActor*> retained; // Native pointers live only for this game-thread sweep.
        retained.reserve(spawners_.size());
        std::erase_if(spawners_, [&](const SavedSpawner& saved) {
            auto* actor = static_cast<AActor*>(saved.actor.Get());
            if (usable(actor) && guest_paused_spawner(actor, world, intercepting)) {
                if (actor->IsActorTickEnabled()) {
                    actor->SetActorTickEnabled(false);
                }
                retained.insert(actor);
                return false;
            }
            restore_spawner(saved);
            return true;
        });
        const auto* type = intercepting ? KuongatariSpawner : L"/Script/MadeInAbyss.MIASpawnBase";
        if (intercepting && !usable(find(type))) return true;
        return for_each_stock_actor(player, world, type, [&](AActor* actor) {
            if (retained.contains(actor) || !guest_paused_spawner(actor, world, intercepting)) return;
            const auto identity = enemy_identity(actor); // Uses the stock weak reference allocator.
            if (identity.Get() == actor) {
                retained.insert(actor);
                spawners_.push_back({identity, actor->IsActorTickEnabled()});
                actor->SetActorTickEnabled(false);
            }
        }, placement_world);
    }

public:
    /// A separate single-actor view owns a reversible AI lock for the live supporter handshake.
    bool hold_supporter(AActor* actor, GameBridge::Log log = nullptr) {
        auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAAISupporterBase"));
        if (!usable(actor) || !usable(base) || !actor->IsA(base) || !saved_.empty() ||
            enemy_flag(actor, L"bIsDisabled") != false) {
            if (log) log("Live supporter hold requires an enabled native supporter.");
            return false;
        }
        const Api api;
        auto* brain = object_field(object_field(actor, L"Controller"), L"BrainComponent");
        if (api.running(brain) != true || api.paused(brain) != false) {
            if (log) log("Live supporter brain is missing, inactive or already paused.");
            return false;
        }
        auto* anim = animation_object(object_field(actor, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        if (api.montage(anim) != false) {
            if (log) log("Live supporter has an active montage or unavailable animation state.");
            return false;
        }
        suppress(api, actor, false, true);
        if (saved_.size() == 1 && saved_.front().actor.Get() == actor) return true;
        if (log && usable(anim)) {
            const auto states = animation_rows({anim->GetClassPrivate(), anim}, L"ActiveAnimNotifyState",
                                               L"/Script/Engine.AnimNotifyEvent", 16);
            auto* state = states.count ? animation_field<UObject*>(states.row(0), L"NotifyStateClass",
                L"ObjectProperty").value_or(nullptr) : nullptr;
            if (usable(state)) {
                char line[384]{};
                std::snprintf(line, sizeof(line), "Live supporter hold deferred with %d active states, first %ls.",
                              states.count, state->GetPathName().c_str());
                log(line);
            } else log("Live supporter could not verify a safe pose, AI lock, ticks or collision.");
        }
        return false;
    }
    bool resume_supporter(AActor* actor) {
        if (!holds_supporter(actor, Api{})) return false;
        const auto saved = saved_.front();
        clear();
        return saved.actor.Get() == actor && usable(actor) && same_controller(saved, actor, object_field(actor, L"Controller")) &&
               actor->GetActorEnableCollision() == saved.collision && enemy_flag(actor, L"bHidden") == saved.hidden &&
               BoolCall(L"/Script/AIModule.BrainComponent:IsPaused", L"ReturnValue")(saved.brain) == false;
    }
    bool holds_supporter(AActor* actor, const Api& api) const {
        return saved_.size() == 1 && saved_.front().actor.Get() == actor && usable(actor) &&
               still_suspended(api, saved_.front(), actor);
    }

    /// Only a native enemy hidden by this view. Scripted hides and visible handoff meshes stay untouched.
    bool parked_target(AActor* actor, UWorld* world) const {
        if (!world || world != world_ || !usable(actor) || actor->GetWorld() != world ||
            actor->GetActorEnableCollision() || enemy_flag(actor, L"bHidden") != true) return false;
        return std::ranges::any_of(saved_, [actor](const Saved& saved) {
            return !saved.hidden && !saved.stand_in && saved.actor.Get() == actor &&
                   same_controller(saved, actor, object_field(actor, L"Controller"));
        });
    }

    // The replica is only a mesh. A parked native resident from the same
    // placement and monster row can run the stock read-only damage selector.
    AActor* damage_source(UWorld* world, const EnemyVisual& row, std::uint16_t species, std::uint16_t monster) const {
        if (!world || world != world_ || !row.presentation || row.presentation->gauge_id != species ||
            !row.presentation->gauge_site) return nullptr;
        for (const auto& saved : saved_) {
            auto* actor = static_cast<AActor*>(saved.actor.Get());
            if (!usable(actor) || actor->GetWorld() != world || saved.stand_in || saved.hidden ||
                actor->GetActorEnableCollision() || enemy_flag(actor, L"bHidden") != true ||
                animation_field<std::int32_t>({actor->GetClassPrivate(), actor}, L"EnemyId", L"IntProperty") != species) continue;
            auto* owner = static_cast<AActor*>(object_field(actor, L"OwnerSpawner"));
            const auto status = spawn_status(owner);
            if (!status || (*status ? *status : species) != monster || owner->GetWorld() != world ||
                !spawner_tracks_enemy(owner, actor) || guest_spawn_placement_key(owner) != row.presentation->gauge_site) continue;
            auto* mesh = object_field(object_field(actor, L"Mesh"), L"SkeletalMesh");
            if (mesh && item_name(mesh->GetPathName()) == row.mesh && same_controller(saved, actor, object_field(actor, L"Controller")))
                return actor;
        }
        return nullptr;
    }

    /// Only a former owner may associate its native pawn with this exact network ID.
    void retain_mesh(UWorld* world, FWeakObjectPtr actor, const EnemyVisual& row, ULONGLONG now) {
        world_ = world;
        const auto material = row.presentation ? row.presentation->material_id : std::uint16_t{};
        transfers_.push_back({actor, row.id, row.mesh, row.moth_variant, material, row.spawn_anchor});
        transfer_until_ = now + 1000;
    }

    /// A still-running stock pawn must be suspended before an inert copy replaces it.
    bool awaiting_suspension(const EnemyVisual& enemy) const {
        if (transfers_.empty() || enemy.health.current <= 0) return false;
        const auto row = std::ranges::find(transfers_, enemy.id, &Transfer::id);
        if (row == transfers_.end() || !row->matches(enemy)) return false;
        auto* actor = static_cast<AActor*>(row->actor.Get());
        return usable(actor) && actor->GetWorld() == world_ && needs_suspension(actor);
    }

    bool needs_suspension(AActor* actor) const {
        return enemy_flag(actor, L"bHidden") != true &&
            std::ranges::none_of(saved_, [actor](const Saved& saved) { return saved.actor.Get() == actor; });
    }

    /// Start the new replica at the visible mesh we just froze, then blend to the owner's latest pose.
    Pose transfer_pose(const EnemyVisual& enemy) const {
        const auto row = std::ranges::find(transfers_, enemy.id, &Transfer::id);
        if (row == transfers_.end() || !row->matches(enemy)) return enemy.pose;
        auto* actor = static_cast<AActor*>(row->actor.Get());
        if (!usable(actor) || actor->GetWorld() != world_ || std::ranges::none_of(saved_, [actor](const Saved& saved) {
            return saved.stand_in && saved.actor.Get() == actor;
        })) return enemy.pose;
        auto* mesh = object_field(actor, L"Mesh");
        std::array<float, 3> point{}, rotation{};
        if (!mesh || !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point) ||
            !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", rotation)) return enemy.pose;
        const Pose pose{point[0], point[1], point[2], rotation[1]};
        return finite(pose) ? pose : enemy.pose;
    }

    /// Retire the old visual in the same frame that its replacement appears.
    template<class Ready>
    void finish_transfers(const EnemyView& view, ULONGLONG now, Ready ready) {
        if (transfers_.empty()) return;
        std::erase_if(transfers_, [&](const Transfer& row) {
            auto* actor = static_cast<AActor*>(row.actor.Get());
            if (!usable(actor) || actor->GetWorld() != world_) return true;
            const auto found = std::ranges::find(view.enemies, row.id, &EnemyVisual::id);
            // The deadline limits a frozen stand-in. It cannot make an attacking
            // native safe to duplicate if the stock montage still owns a live notify.
            const bool pending = !view.map || (found != view.enemies.end() && row.matches(*found));
            if (pending && (needs_suspension(actor) || (now < transfer_until_ && !ready(row.id)))) return false;
            for (auto& saved : saved_) {
                if (!saved.stand_in || saved.actor.Get() != actor) continue;
                actor->SetActorHiddenInGame(true);
                if (saved.actor.Get() == actor && usable(actor) && enemy_flag(actor, L"bHidden") != true) return false;
                saved.stand_in = false;
                break;
            }
            return true;
        });
    }

    // The lobby host can enter a map after a guest. Only a real tracked,
    // living combat resident can ask to take back that map's simulation.
    static std::uint16_t active_challenge(UWorld* world, std::uint32_t level) {
        for (const auto& fight : StoryFights) {
            if (fight.level != level) continue;
            auto* resident = local_boss(world, fight);
            if (combat_story(resident, world) == &fight && PeerHealthHud::living(resident)) return fight.id;
        }
        return 0;
    }

    /// A guest may arrive without the host's quest sublevel. A visitor has
    /// no local boss, victory callback or quest to advance. If the spawner
    /// streams in, return to the checked native suspension path.
    std::uint32_t bind_challenge(AActor* player, UWorld* world, const EnemyView& view, ULONGLONG now, GameBridge::Log log) {
        if (world_ != world) return 0; // The initial guest scan must establish this world first.
        const auto row = std::ranges::find_if(view.enemies, [](const EnemyVisual& e) { return story_fight(e.mesh); });
        if (row == view.enemies.end() || row->id == finished_challenge_ ||
            (row->health.current == 0 && row->id != challenge_id_)) {
            release_challenge();
            return 0;
        }
        const auto* fight = story_fight(row->mesh);
        if (!fight) return 0;
        const bool victory = row->health.current == 0;
        if (!challenge_ && !victory && visitor_id_ == row->id && now < challenge_check_) return visitor_id_;
        auto* site = !challenge_ && !victory ? find(fight->placement) : nullptr;
        if (!challenge_ && !victory && usable(player) && player->GetWorld()==world &&
            (!usable(site) || site->GetWorld() != world)) {
            auto* pc=object_field(player,L"Controller");
            if (!pc || object_field(pc,L"Pawn")!=player || !locally_controlled(pc) ||
                enemy_flag(pc,L"bIsEventPlay")!=false || !PeerHealthHud::living(player)) return 0;
            if (visitor_id_!=row->id) {
                const auto path=world->GetPathName();
                if (player_campaign(world)!=Campaign::deep || !path.starts_with(MapDirectory) ||
                    travel_level(std::wstring_view(path).substr(0,path.find(L'.')))!=fight->level) return 0;
                if (log) log("Guest joined the host's active boss fight without starting a local quest.");
                visitor_id_=row->id;
            }
            challenge_check_ = now + 100;
            return row->id;
        }
        visitor_id_=0;
        if (challenge_ && !victory && row->id == challenge_id_ && now < challenge_check_ && challenge_->actor.Get()) return challenge_id_;
        if (!challenge_ && (victory || now < challenge_check_)) return 0;
        challenge_check_ = now + 200;
        auto* actor = challenge_ ? static_cast<AActor*>(challenge_->actor.Get()) : local_boss(world,*fight);
        auto* controller = object_field(player, L"Controller");
        const auto hp = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        const auto maximum = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth");
        if (!controller || story_resident(actor,world)!=fight || !enemy_has_no_qte(actor) || !hp || *hp <= 0 ||
            !maximum || *maximum != row->health.maximum || (challenge_ && !still_suspended(Api{}, *challenge_, actor, true)) ||
            enemy_flag(controller, L"bIsEventPlay").value_or(true)) {
            release_challenge();
            return 0;
        }
        if (!challenge_) {
            // Unit 3 pivots continuously. Other bosses can stop and finish moving.
            if (fight->id==1620) {
                if (!interferer_ready(actor, world)) return 0;
            } else if (fight->id!=1650) {
                std::array<float,3> velocity{};
                if (!components(actor,L"/Script/Engine.Actor:GetVelocity",velocity) ||
                    !(std::hypot(velocity[0],velocity[1],velocity[2])<1.f)) return 0;
            }
            if (enemy_flag(actor, L"bIsDisabled").value_or(true)) return 0;
            if (fight->id >= 1660) {
                auto* gear = object_field(holding_manager(actor), L"CurrentHoldingItem");
                if (gear && enemy_flag(gear,L"bIsAttacking")==true) return 0;
                challenge_weapon_ = capture_held_item(actor, nullptr, object_field(actor,L"Mesh"));
            }
            suppress(Api{}, actor, true);
            if (!challenge_) return 0;
            // Use the same native disable state that stock event scripts apply to a resident boss.
            const BoolCall disable(L"/Script/MadeInAbyss.MIACharacterBase:SetDisable", L"bDisable");
            if (!disable(actor, true) || !still_suspended(Api{}, *challenge_, actor, true)) {
                release_challenge();
                return 0;
            }
            if (log) log("Guest bound the host's live challenge to its matching stock resident.");
        }
        challenge_id_ = row->id; // A replacement live host row does not have to wake the local boss.
        if (victory) {
            auto* level = resolve_script_level(world);
            if (!level) return 0;
            finished_challenge_ = challenge_id_;
            release_challenge(); // Consume the binding before dispatch, including reentrant events and repeated rosters.
            if (story_victory(level, level->GetFunctionByNameInChain(L"EnemyDeathEvent"), nullptr, *fight) && log)
                log("Guest dispatched one confirmed challenge result to the stock event level.");
            return 0;
        }
        if (std::abs(*hp - row->health.current) > 0.01f) {
            auto* call = function(L"/Script/MadeInAbyss.MIACharacterBase:SetHealth", 1, sizeof(float));
            auto* value = call ? scalar(call, L"NewHealth", L"FloatProperty", sizeof(float), call->GetParmsSize()) : nullptr;
            if (value && actor->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) {
                float frame{};
                *value->ContainerPtrToValuePtr<float>(&frame) = row->health.current;
                actor->ProcessEvent(call, &frame); // Keep the native gauge current. Zero is never written.
            }
        }
        return challenge_id_;
    }

    const HeldItemAppearance* challenge_weapon(std::uint32_t id) const {
        return id && challenge_ && challenge_id_ == id && challenge_weapon_ ? &*challenge_weapon_ : nullptr;
    }

    bool visiting(std::uint32_t id) const { return id && visitor_id_ == id && !challenge_; }

    void challenge_display_unavailable(ULONGLONG now) {
        release_challenge();
        challenge_check_ = now + 500;
    }

    /// A native BeginPlay can come from a queued spawn timer even with the spawner's tick held.
    void actor_started(AActor* actor) {
        if (!world_ || !usable(actor) || actor->GetWorld() != world_) {
            return;
        }
        auto* enemy = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyBase"));
        if (usable(enemy) && actor->IsA(enemy) && (ordinary_enemy(actor, world_) || view_only_silkfang(actor, world_))) {
            next_scan_ = 0; // Retry on the next pawn tick if its controller is still initializing.
            const Api api;
            suppress(api, actor);
        } else if (guest_paused_spawner(actor, world_)) {
            next_scan_ = 0;
        }
    }

    /// Keeps guest-side native enemies inert while the audited gate observes natural spawn attempts.
    void update(AActor* player, UWorld* world, bool shared_world, bool intercepting_spawns, ULONGLONG now) {
        if (!shared_world || !usable(player) || !usable(world)) {
            clear();
            return;
        }
        if (world_ != world) clear();
        if (now < next_scan_) return;
        const bool first_scan = next_scan_ == 0;
        world_ = world;
        next_scan_ = now + 250;
        // A missing optional wave class must not wake other parked enemies.
        if (!update_spawners(player, world, intercepting_spawns) && !intercepting_spawns) {
            clear();
            return;
        }
        const Api api; // Reflection remains bounded by the low-rate encounter scan.
        std::unordered_set<AActor*> retained; // Only actors that passed every live lease check can skip reclassification.
        retained.reserve(saved_.size());
        std::erase_if(saved_, [&](const Saved& saved) {
            auto* actor = static_cast<AActor*>(saved.actor.Get());
            if (usable(actor) && actor->GetWorld() == world &&
                (ordinary_enemy(actor, world) || view_only_silkfang(actor, world)) && still_suspended(api, saved, actor)) {
                retained.insert(actor);
                return false;
            }
            restore(api, saved);
            return true;
        });

        // Child blockers can finish attaching after the first suspension.
        // Recheck them at the existing census rate, including after handoff.
        static const FName splitjaw(L"BP_1110Benikuchinawa_C", FNAME_Add);
        for (auto& saved : saved_) {
            pause_stinger_return(saved);
            auto* actor = static_cast<AActor*>(saved.actor.Get());
            if (usable(actor) && actor->GetClassPrivate()->GetNamePrivate() == splitjaw)
                splitjaw_blocks(saved, actor);
        }
        if (!for_each_enemy(player, world, [&](AActor* actor) {
            if (retained.contains(actor) || !(ordinary_enemy(actor, world) || view_only_silkfang(actor, world))) return;
            const auto prior = saved_.size();
            suppress(api, actor);
            if (saved_.size() > prior) retained.insert(actor);
            else if (first_scan && enemy_flag(actor, L"bHidden") == false) {
                // A handoff can land between the loop and end of a stock attack. Give the
                // new montage one tick to bind before returning to the normal 250 ms census.
                next_scan_ = now + 1;
            }
        })) clear();
    }

    // A bite can refuse suspension. A saved lease can also lose its pause or controller.
    bool park_flight(AActor* actor) {
        const Api api;
        auto prior = std::ranges::find_if(saved_, [actor](const auto& s) { return s.actor.Get() == actor; });
        if (prior != saved_.end()) {
            if (still_suspended(api, *prior, actor)) return true;
            restore(api, *prior);
            saved_.erase(prior);
            return false; // Recheck ownership on the next census after native callbacks.
        }
        const auto before = saved_.size();
        suppress(api, actor);
        return saved_.size() > before && saved_.back().actor.Get() == actor;
    }

    /// Releases every suspension immediately on lease loss, map travel or leaving multiplayer.
    void clear() {
        transfers_.clear();
        release_challenge();
        challenge_id_ = 0;
        finished_challenge_ = 0;
        challenge_check_ = 0;
        if (!saved_.empty()) {
            const Api api; // The checked engine methods are shared across the restored actors.
            for (const auto& saved : saved_) restore(api, saved);
            saved_.clear();
        }
        for (const auto& saved : spawners_) {
            restore_spawner(saved);
        }
        spawners_.clear();
        world_ = nullptr;
        next_scan_ = 0;
    }

    /// Counts actual native suspension leases and checked stock spawners.
    std::size_t count() const { return saved_.size(); }
    std::size_t spawner_count() const { return spawners_.size(); }

private:
    // BT_1620Interferer3 attacks at AttackTimer <= 0. A positive timer
    // alone cannot exclude an unfinished volley from the previous attack.
    static float attack_timer(AActor* actor) {
        auto* ai = object_field(actor, L"EnemyController");
        auto* query = function(L"/Script/MadeInAbyss.MIAAIBlackboard:GetBlackboardValueAsFloat", 2, 24);
        const FName key(L"AttackTimer", FNAME_Find);
        // The stock getter dereferences its own BlackboardComponent.
        if (!ai || !object_field(ai, L"BlackboardComponent") || object_field(ai, L"Pawn") != actor ||
            object_field(actor, L"Controller") != ai ||
            !query || key == FName{} || !ai->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return 0.f;
        auto* name = scalar(query, L"KeyName", L"NameProperty", sizeof(FName), query->GetParmsSize());
        auto* value = scalar(query, L"ReturnValue", L"FloatProperty", sizeof(float), query->GetParmsSize());
        if (!name || !value) return 0.f;
        alignas(16) std::array<std::byte,24> frame{};
        *name->ContainerPtrToValuePtr<FName>(frame.data()) = key;
        ai->ProcessEvent(query, frame.data());
        return *value->ContainerPtrToValuePtr<float>(frame.data());
    }

    bool interferer_ready(AActor* actor, UWorld* world) {
        const auto age = native_float(actor, L"/Script/Engine.Actor:GetGameTimeSinceCreation");
        if (!age || *age < 0.f) return false;
        if (*age < 1.f) return true; // Before the initial 1–2 s attack countdown expires.
        if (pivot_actor_.Get() != actor) {
            pivot_actor_ = enemy_identity(actor);
            volley_ = {};
        }
        const AnimRow row{actor->GetClassPrivate(), actor};
        auto* tree = object_field(actor, L"BTAsset");
        auto* anim = animation_object(object_field(actor, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        if (pivot_actor_.Get() != actor || !tree || tree->GetPathName() !=
            L"/Game/MadeInAbyss/Enemies/1620Interferer3/AI/BT_1620Interferer3.BT_1620Interferer3" ||
            animation_field<int>(row, L"FallPhase", L"IntProperty") != 0 ||
            animation_field<float>(row, L"Attack1RepeatTime", L"FloatProperty") != .4f ||
            checked_native_bool(anim, L"/Script/Engine.AnimInstance:IsAnyMontagePlaying") != false ||
            checkpoint_player_tag(actor, L"State.Damage") != false ||
            checkpoint_player_tag(actor, L"State.Guard") != false ||
            checkpoint_player_tag(actor, L"State.HitColsOn") != false ||
            checkpoint_player_tag(actor, L"State.Invincible") != false ||
            checkpoint_player_tag(actor, L"State.PausedAI") != false) {
            volley_ = {};
            return false;
        }
        if (!volley_.clear(*age, attack_timer(actor))) return false;
        // FireBall can spawn a delayed VolcanoAttack. Neither is owned by
        // the AI lock. Let existing damage actors finish without touching them.
        for (const auto* name : {L"BP_1620FireBall", L"BP_1620VolcanoAttack", L"BP_1620Attack1", L"BP_1620Attack2"}) {
            const auto path = std::wstring(L"/Game/MadeInAbyss/Enemies/1620Interferer3/Blueprints/") + name + L"." + name + L"_C";
            if (!find(path.c_str())) continue; // An unloaded class has no live instances.
            bool present{};
            if (!for_each_stock_actor(actor, world, path.c_str(), [&](AActor*) { present = true; }) || present) return false;
        }
        return pivot_actor_.Get() == actor;
    }

    static AActor* local_boss(UWorld* world, const StoryFight& fight) {
        auto* spawner = find(fight.placement);
        if (!usable(spawner) || spawner->GetWorld() != world || !spawns_only(spawner, fight.type)) return nullptr;
        const auto* residents = stock_spawned_enemies(spawner);
        return residents && residents->Num() == 1 ? static_cast<AActor*>(*static_cast<UObject* const*>(residents->GetData())) : nullptr;
    }

    void release_challenge() {
        pivot_actor_ = FWeakObjectPtr{};
        volley_ = {};
        visitor_id_=0;
        challenge_weapon_.reset();
        const auto saved = std::exchange(challenge_, std::nullopt);
        if (!saved) return;
        auto* actor = static_cast<AActor*>(saved->actor.Get());
        if (usable(actor) && enemy_flag(actor, L"bIsDisabled").value_or(false)) {
            const BoolCall disable(L"/Script/MadeInAbyss.MIACharacterBase:SetDisable", L"bDisable");
            disable(actor, false);
        }
        restore(Api{}, *saved);
    }

    FWeakObjectPtr pivot_actor_;
    InterfererVolley volley_;
    std::optional<Saved> challenge_;
    std::optional<HeldItemAppearance> challenge_weapon_;
    std::uint32_t challenge_id_{}, finished_challenge_{};
    std::uint32_t visitor_id_{};
    ULONGLONG challenge_check_{};
    std::vector<Saved> saved_; // One restore record per admitted local enemy, independent of the wire roster.
    std::vector<SavedSpawner> spawners_; // One restore record per supported loaded spawner.
    UWorld* world_{}; // Compared by address only when the caller supplies the current world.
    ULONGLONG next_scan_{}; // Next native world scan in monotonic milliseconds.
};
