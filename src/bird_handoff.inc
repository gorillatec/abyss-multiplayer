/// DeepEvent10 suppresses the Forest lottery for early characters. Only an imported
/// live survivor can use this one-shot site. It never changes the player's scenario.
class ForestBirdHandoff {
    friend class RopeRaidSite; // Shares only the transient setup and cleanup helpers.
    FWeakObjectPtr site_;
    std::array<FWeakObjectPtr, 4> points_{};
    std::wstring placement_;
    bool attempted_{};

    static void retire(AActor* actor) {
        if (usable(actor) && actor->HasAnyFlags(RF_Transient)) actor->K2_DestroyActor();
    }

    /// Set only reflected float fields on a new transient instance before BeginPlay.
    static bool dimension(AActor* actor, const wchar_t* name, float value) {
        auto* field = scalar(actor, name, L"FloatProperty", sizeof(value), actor->GetClassPrivate()->GetPropertiesSize());
        if (!field) return false;
        *field->ContainerPtrToValuePtr<float>(actor) = value;
        return true;
    }

    /// Populate only initially empty stock object arrays. The spawner owns the arrays.
    static bool assign(AActor* actor, const wchar_t* name, std::wstring_view kind, std::span<UObject* const> entries) {
        auto* field = scalar(actor, name, L"ArrayProperty", sizeof(FScriptArray), actor->GetClassPrivate()->GetPropertiesSize());
        auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        if (!inner || inner->GetElementSize() != sizeof(UObject*) || inner->GetArrayDim() != 1 ||
            inner->GetClass().GetFName().ToString() != kind) return false;
        auto* array = field->ContainerPtrToValuePtr<FScriptArray>(actor);
        if (array->Num() || entries.empty() || entries.size() > 4) return false;
        array->Add(static_cast<int>(entries.size()), sizeof(UObject*), alignof(UObject*));
        std::copy(entries.begin(), entries.end(), static_cast<UObject**>(array->GetData()));
        return true;
    }

    /// Release only this assignment's actors, including partial setup on a failed attempt.
    void release() {
        auto* site = static_cast<AActor*>(site_.Get());
        if (usable(site) && site->HasAnyFlags(RF_Transient)) {
            const auto* list = stock_spawned_enemies(site);
            auto* actor = list && list->Num() == 1 ? static_cast<AActor* const*>(list->GetData())[0] : nullptr;
            if (usable(actor) && object_field(actor, L"OwnerSpawner") == site) actor->K2_DestroyActor();
            retire(site);
        }
        for (auto& point : points_) {
            retire(static_cast<AActor*>(point.Get()));
            point = FWeakObjectPtr{};
        }
        site_ = FWeakObjectPtr{};
        placement_.clear();
    }

public:
    bool owns(UObject* site) const { return site && site_.Get() == site; }

    /// Only the original authored placement is published, never a transient object name.
    std::wstring placement(UObject* site) const {
        return owns(site) ? placement_ : site->GetPathName();
    }

    void clear() {
        release();
        attempted_ = false;
    }

    bool resume(UWorld* world, AActor* script, const EnemyRetryRecord& saved) {
        if (attempted_ || !usable(world) || world->GetPathName() != L"/Game/MadeInAbyss/Maps/10/Map10.Map10" ||
            player_campaign(world) != Campaign::deep || !finite(saved.actor_pose)) return false;
        // The lottery destroys its attack points but leaves its original target in the streamed level.
        const auto name = std::wstring(L"/Game/MadeInAbyss/Maps/10/Enemies/M10_Enemies_D.M10_Enemies_D:PersistentLevel.TP_Nakikabane_") +
                          saved.placement.back() + L'1';
        auto* origin = find(name.c_str());
        auto* target = static_cast<UClass*>(find(L"/Script/Engine.TargetPoint"));
        if (!usable(origin) || !usable(target) || origin->GetWorld() != world || origin->GetPathName() != name ||
            !origin->IsA(target) || !origin->HasAnyFlags(RF_WasLoaded)) return false;
        auto* site = load_stock_class(L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnSimple.BP_SpawnSimple_C");
        auto* attack = load_stock_class(L"/Game/MadeInAbyss/Enemies/1160Onituchibashi/Blueprints/TP_AttackPoint.TP_AttackPoint_C");
        auto* type = load_stock_class(ForestCorpseWeeperClass.data());
        auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyBase"));
        if (!site || !attack || !type || !usable(base) || !type->IsChildOf(base) || attack->GetSuperClass() != target ||
            site->GetSuperClass() != find(L"/Script/MadeInAbyss.MIASpawnSimple")) return false;
        bool occupied{};
        if (!for_each_stock_actor(script, world, ForestCorpseWeeperClass.data(), [&](AActor*) { occupied = true; }) ||
            occupied) return false;

        attempted_ = true;
        // Stock M10_Enemies_D gives each bird four attack points and a 17 m territory.
        // Keep that territory on the transferred encounter, even after a long pursuit.
        const auto at = saved.actor_pose;
        const auto setup_point = [](AActor* point) {
            return dimension(point, L"StartRadius", 400.f) && dimension(point, L"TargetRadius", 900.f);
        };
        std::array<UObject*, 4> route{};
        for (std::size_t i = 0; i < route.size(); ++i) {
            auto* point = spawn_actor(world, attack, at, false, nullptr, setup_point);
            if (!point) { release(); return false; }
            points_[i] = enemy_identity(point);
            route[i] = point;
        }
        const auto setup_site = [&](AActor* spawner) {
            const auto size = site->GetPropertiesSize();
            for (const auto* field : {L"bCheckNavMesh", L"bCheckCharacter", L"bSleeping"}) {
                auto* prop = scalar(spawner, field, L"BoolProperty", 1, size);
                if (!prop) return false;
                static_cast<FBoolProperty*>(prop)->SetPropertyValueInContainer(spawner, false);
            }
            return dimension(spawner, L"TerritoryRadius", 1700.f) && dimension(spawner, L"TerritoryHeight", 1200.f) &&
                assign(spawner, L"SpawnEnemies", L"ClassProperty", std::array<UObject*, 1>{type}) &&
                assign(spawner, L"SpawnTargets", L"ObjectProperty", std::array<UObject*, 1>{origin}) &&
                assign(spawner, L"CheckPoints", L"ObjectProperty", route) &&
                enemy_flag(spawner, L"bInfiniteSpawn") == false && enemy_flag(spawner, L"bEventBattle") == false &&
                enemy_flag(spawner, L"bInvokeEvent") == false;
        };
        auto* actor = spawn_actor(world, site, at, false, nullptr, setup_site);
        if (!actor) { release(); return false; }
        site_ = enemy_identity(actor);
        placement_ = saved.placement;
        return true;
    }
};

/// One local gameplay world on the game thread, independent of the number of peers.
thread_local ForestBirdHandoff forest_handoff;
