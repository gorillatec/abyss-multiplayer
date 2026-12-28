// Included after bird_handoff.inc. Only the map owner's game thread creates,
// services and clears these one-slot sites. The manager owns their lifetime.
bool rope_raid_authorized(AActor* site);
bool enemy_has_no_qte(AActor* actor);
std::optional<float> stock_kill_z(UWorld* world);

class RopeRaidSite {
    static constexpr auto Simple = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnSimple.BP_SpawnSimple_C";
    FWeakObjectPtr site_, target_;
    std::wstring enemy_;
    mutable bool spent_{};

    static bool chou_class(UClass* type) {
        if (!usable(type)) return false;
        const auto path = type->GetPathName();
        return path == L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BP_1201Chou.BP_1201Chou_C" ||
               path == L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BP_1202Chou.BP_1202Chou_C" ||
               path == L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BP_1200Chou.BP_1200Chou_C";
    }

    // Check the actual class capsule at the proposed target, including KillZ.
    // The helper actors have no pawn collision. The stock site creates the AI.
    static bool clear_target(UWorld* world, UClass* type, Pose at, float* lift = nullptr) {
        auto* defaults = type->GetClassDefaultObject().Get();
        auto* capsule = object_field(defaults, L"CapsuleComponent");
        if (!capsule || capsule != object_field(defaults, L"RootComponent")) return false;
        const auto radius = native_float(capsule, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleRadius");
        const auto half = native_float(capsule, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
        const auto kill = stock_kill_z(world);
        if (!radius || !half || !kill || !finite(at) || !std::isfinite(*half) ||
            !(*radius > 0 && *half >= *radius)) return false;
        // Simple spawns lift their target by the capsule half-height. Initial
        // placement supplies a pawn centre, the later queue check a target.
        if (lift) *lift = *half;
        else at.z += *half;
        if (at.z - *half <= *kill) return false;

        auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
        auto* query = function(L"/Script/Engine.KismetSystemLibrary:CapsuleTraceSingleByProfile", 15, 512, true);
        auto* hit = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
        if (!usable(library) || !query || query->GetOuterPrivate() != library->GetClassPrivate() || !usable(hit)) return false;
        using V = std::array<float, 3>;
        const auto size = query->GetParmsSize();
        auto* context = scalar(query, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
        auto* from = scalar(query, L"Start", L"StructProperty", sizeof(V), size);
        auto* to = scalar(query, L"End", L"StructProperty", sizeof(V), size);
        auto* r = scalar(query, L"Radius", L"FloatProperty", sizeof(float), size);
        auto* h = scalar(query, L"HalfHeight", L"FloatProperty", sizeof(float), size);
        auto* profile = scalar(query, L"ProfileName", L"NameProperty", sizeof(FName), size);
        auto* result = scalar(query, L"ReturnValue", L"BoolProperty", 1, size);
        static const FName pawn(L"Pawn", FNAME_Find);
        if (!context || !from || !to || !r || !h || !profile || !result || pawn == FName{} ||
            !enemy_hit_result(query, L"OutHit", hit)) return false;
        alignas(16) std::array<std::byte, 512> frame{};
        *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = world;
        *from->ContainerPtrToValuePtr<V>(frame.data()) = {at.x, at.y, at.z};
        *to->ContainerPtrToValuePtr<V>(frame.data()) = {at.x, at.y, at.z + 1.f};
        *r->ContainerPtrToValuePtr<float>(frame.data()) = *radius;
        *h->ContainerPtrToValuePtr<float>(frame.data()) = *half;
        *profile->ContainerPtrToValuePtr<FName>(frame.data()) = pawn;
        library->ProcessEvent(query, frame.data());
        return !static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    static bool single(AActor* source) {
        if (!usable(source) || !source->HasAnyFlags(RF_Transient) || source->HasAnyFlags(RF_WasLoaded) ||
            source->GetClassPrivate()->GetPathName() != Simple) return false;
        const AnimRow row{source->GetClassPrivate(), source};
        auto* native = find(L"/Script/MadeInAbyss.MIASpawnSimple");
        return usable(native) && source->GetClassPrivate()->GetSuperClass() == native &&
            animation_field<std::int32_t>(row,L"StartInhabitNum",L"IntProperty") == 1 &&
            animation_field<std::int32_t>(row,L"RandomGroup",L"IntProperty") == -1 &&
            enemy_flag(source,L"bInfiniteSpawn") == false && enemy_flag(source,L"bRandomSpawnLocation") == false &&
            enemy_flag(source,L"bInvokeEvent") == false && enemy_flag(source,L"bEventBattle") == false &&
            enemy_flag(source,L"bCheckCharacter") == true && simple_spawner_without_qte(source, native);
    }

    AActor* member(AActor* source) const {
        const auto* list = source ? stock_spawned_enemies(source) : nullptr;
        if (!list || !list->Num()) return nullptr;
        spent_ = true; // A retired or defeated member never reopens the slot.
        if (list->Num() != 1) return nullptr;
        auto* actor = *static_cast<AActor* const*>(list->GetData());
        return usable(actor) && actor->GetWorld() == placement_world(source) &&
            actor->GetClassPrivate()->GetPathName() == enemy_ && object_field(actor,L"OwnerSpawner") == source
            ? actor : nullptr;
    }

public:
    AActor* site() const {
        auto* actor = static_cast<AActor*>(site_.Get());
        return usable(actor) && actor->HasAnyFlags(RF_Transient) ? actor : nullptr;
    }

    AActor* resident() const {
        auto* actor = member(site());
        return actor && enemy_flag(actor,L"bSpawnSequence") == false && enemy_has_no_qte(actor) ? actor : nullptr;
    }

    bool pending() const {
        auto* source = site();
        if (!source || spent_) return false;
        const auto* list = stock_spawned_enemies(source);
        if (!list) return false;
        if (list->Num()) spent_ = true;
        return !spent_ && spawns_only(source, enemy_);
    }

    // Recheck the local target immediately before consuming the stock queue.
    static bool eligible(AActor* source, UWorld* world, UClass* type) {
        if (!single(source) || !chou_class(type) || !spawns_only(source, type->GetPathName()) ||
            !usable(world) || placement_world(source) != world || player_campaign(world) != Campaign::deep) return false;
        const auto* targets = stock_array_view(source,L"SpawnTargets",L"ObjectProperty",sizeof(AActor*),1);
        if (!targets || targets->Num() != 1) return false;
        auto* target = *static_cast<AActor* const*>(targets->GetData());
        return usable(target) && target->HasAnyFlags(RF_Transient) && target->GetWorld() == world &&
            target->GetClassPrivate() == find(L"/Script/Engine.TargetPoint") &&
            clear_target(world, type, actor_pose(target));
    }

    bool start(UWorld* world, AActor* stock_raid, UClass* actual_enemy, Pose at) {
        if (!enemy_.empty() || !usable(world) || !usable(stock_raid) || placement_world(stock_raid) != world ||
            player_campaign(world) != Campaign::deep || !ambient_raid_spawner(stock_raid) ||
            !ordinary_spawner(stock_raid, world) || !chou_class(actual_enemy) ||
            !spawns_only(stock_raid, actual_enemy->GetPathName())) return false;
        const auto raid = stock_raid->GetClassPrivate()->GetPathName();
        const bool aerial = raid == L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnRaid_ChouW.BP_SpawnRaid_ChouW_C";
        if ((!aerial && raid != L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnRaid_ChouGW.BP_SpawnRaid_ChouGW_C") ||
            aerial == std::wstring_view(actual_enemy->GetPathName()).ends_with(L".BP_1200Chou_C")) return false;

        const AnimRow row{stock_raid->GetClassPrivate(), stock_raid};
        const auto status = spawn_status(stock_raid);
        const auto radius = animation_field<float>(row,L"TerritoryRadius",L"FloatProperty");
        const auto height = animation_field<float>(row,L"TerritoryHeight",L"FloatProperty");
        auto* target = static_cast<UClass*>(find(L"/Script/Engine.TargetPoint"));
        auto* simple = load_stock_class(Simple);
        float lift{};
        if (!status || !radius || !height || !std::isfinite(*height) || !std::isfinite(*radius) ||
            !(*height > 0 && *radius > 0) || !usable(target) || !simple ||
            simple->GetSuperClass() != find(L"/Script/MadeInAbyss.MIASpawnSimple") ||
            !clear_target(world, actual_enemy, at, &lift)) return false;

        enemy_ = actual_enemy->GetPathName();
        auto floor = at;
        floor.z -= lift;
        auto* point = spawn_actor(world, target, floor);
        if (!point) { clear(); return false; }
        target_ = enemy_identity(point);
        if (target_.Get() != point) { BirdHandoff::retire(point); clear(); return false; }
        auto center = at;
        center.z -= *height * .5f; // Stock territory extends upward from its base.
        const auto configure = [&](AActor* source) {
            const auto size = simple->GetPropertiesSize();
            // Registration can create a resident immediately. Copy only the local
            // raid's override into our new site before FinishSpawningActor.
            auto* status_field = scalar(source,L"StatusID",L"IntProperty",sizeof(std::int32_t),size);
            if (!status_field) return false;
            *status_field->ContainerPtrToValuePtr<std::int32_t>(source) = *status;
            for (auto name : {L"bCheckNavMesh", L"bSleeping", L"bRandomSpawnLocation", L"bCheckCharacter", L"bCheckStopRandomSpawn"}) {
                auto* field = scalar(source,name,L"BoolProperty",1,size);
                if (!field) return false;
                static_cast<FBoolProperty*>(field)->SetPropertyValueInContainer(source, std::wstring_view(name) == L"bCheckCharacter");
            }
            if (!single(source) || !BirdHandoff::dimension(source,L"TerritoryRadius",*radius) ||
                !BirdHandoff::dimension(source,L"TerritoryHeight",*height) ||
                !BirdHandoff::assign(source,L"SpawnEnemies",L"ClassProperty",std::array<UObject*,1>{actual_enemy}) ||
                !BirdHandoff::assign(source,L"SpawnTargets",L"ObjectProperty",std::array<UObject*,1>{point})) return false;
            site_ = enemy_identity(source);
            return site_.Get() == source && rope_raid_authorized(source);
        };
        auto* source = spawn_actor(world, simple, center, false, nullptr, configure);
        if (!source || site() != source || !single(source) || !spawns_only(source,enemy_)) {
            clear();
            return false;
        }
        // The per-rider manager retires this site. A distant player zero must
        // not cause a second retirement while its rider is still present.
        source->SetActorTickEnabled(false);
        if (source->IsActorTickEnabled()) { clear(); return false; }
        return true;
    }

    void clear() {
        auto* source = site();
        spent_ = true;
        if (auto* actor = member(source)) actor->K2_DestroyActor();
        BirdHandoff::retire(source);
        BirdHandoff::retire(static_cast<AActor*>(target_.Get()));
        site_ = FWeakObjectPtr{};
        target_ = FWeakObjectPtr{};
        enemy_.clear();
        spent_ = false;
    }
};
