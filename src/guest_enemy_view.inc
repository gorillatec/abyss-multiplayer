/// Recognizes the roaming raids audited in the stock enemy sublevels.
bool ambient_raid_spawner(UObject* spawner) {
    constexpr std::wstring_view placements[] = {
        L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.SpawnRaid_FuchiitachiG",
        L"/Game/MadeInAbyss/Maps/04/Enemies/M04_Enemies.M04_Enemies:PersistentLevel.SpawnRaid_ChouW",
        L"/Game/MadeInAbyss/Maps/04/Enemies/M04_Enemies.M04_Enemies:PersistentLevel.SpawnRaid_FuchiitachiG",
        L"/Game/MadeInAbyss/Maps/07/Enemies/M07_Enemies.M07_Enemies:PersistentLevel.SpawnRaid_ChouW",
        L"/Game/MadeInAbyss/Maps/07/Enemies/M07_Enemies.M07_Enemies:PersistentLevel.SpawnRaid_HachidoriG",
    };
    auto* raid = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIASpawnRaidEnemy"));
    if (!usable(raid) || !spawner->IsA(raid)) return false;
    const auto path = spawner->GetPathName(); // Compare the authored placement, not just the enemy species.
    return std::find(std::begin(placements), std::end(placements), path) != std::end(placements);
}

/// Classifies the stock placement from its serialized encounter settings.
bool ordinary_spawner_definition(UObject* spawner) {
    auto* type = spawner ? spawner->GetClassPrivate() : nullptr;
    if (!usable(type) ||
        enemy_flag(spawner, L"bInvokeEvent").value_or(true) ||
        enemy_flag(spawner, L"bEventBattle").value_or(true)) {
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
    if (path != L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnSimple.BP_SpawnSimple_C" ||
        type->GetSuperClass() != find(L"/Script/MadeInAbyss.MIASpawnSimple")) {
        return ambient_raid_spawner(spawner);
    }
    /// All three QTE actor pointers on the simple spawner must be present and unset.
    for (const auto* name : {L"QTE_PlayLocation", L"QTE_PlayerLocation", L"QTE_EnemyLocation"}) {
        auto* field = scalar(spawner, name, L"ObjectProperty", sizeof(UObject*), size);
        if (!field || *field->ContainerPtrToValuePtr<UObject*>(spawner)) return false;
    }
    auto* supporters = scalar(spawner, L"QTE_SupporterLocations", L"ArrayProperty", sizeof(FScriptArray), size);
    auto* inner = supporters ? static_cast<FArrayProperty*>(supporters)->GetInner() : nullptr;
    if (!inner || supporters->GetOwnerVariant().ToUObject() != type->GetSuperClass() ||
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

/// Only a placement belonging to this gameplay world may join the live ambient roster.
bool ordinary_spawner(UObject* spawner, UWorld* world) {
    return ordinary_spawner_definition(spawner) && spawner->GetWorld() == world;
}

constexpr std::wstring_view SilkfangClass =
    L"/Game/MadeInAbyss/Enemies/1070Gokouge/AI/BP_1070Gokouge.BP_1070Gokouge_C";

/// Keys a world encounter by its exact authored placement, excluding Map03's D200420 story encounter.
struct SilkfangPlacement {
    std::wstring_view world;
    const wchar_t* spawner;
};
constexpr SilkfangPlacement SilkfangPlacements[] = {
    {L"/Game/MadeInAbyss/Maps/03/Map03.Map03",
     L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.Spawn_Gokouge_A"},
    {L"/Game/MadeInAbyss/Maps/03/Map03.Map03",
     L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.Spawn_Gokouge_B"},
    {L"/Game/MadeInAbyss/Maps/04/Map04.Map04",
     L"/Game/MadeInAbyss/Maps/04/Enemies/M04_Enemies.M04_Enemies:PersistentLevel.Spawn_Gokouge"},
    {L"/Game/MadeInAbyss/Maps/07/Map07.Map07",
     L"/Game/MadeInAbyss/Maps/07/Enemies/M07_Enemies.M07_Enemies:PersistentLevel.BP_SpawnGokouge"},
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
    if (!item || item->GetElementSize() != sizeof(UObject*) || item->GetClass().GetFName().ToString() != L"ObjectProperty") return nullptr;
    const auto* spawned = field->ContainerPtrToValuePtr<FScriptArray>(spawner);
    return spawned->Num() >= 0 && spawned->Num() <= 8 && spawned->Max() >= spawned->Num() &&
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
bool silkfang_has_no_qte(AActor* actor) {
    auto* sequence = scalar(actor, L"QteSequencePlayer", L"ObjectProperty", sizeof(UObject*),
                            actor->GetClassPrivate()->GetPropertiesSize());
    return sequence && !*sequence->ContainerPtrToValuePtr<UObject*>(actor);
}

/// Allows a local Silkfang to be suspended only outside its live stock QTE.
bool view_only_silkfang(AActor* actor, UWorld* world) {
    return shared_silkfang(actor, world) && silkfang_has_no_qte(actor);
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

/// Lets the guest pause the exact shared spawn without interrupting an in-progress local stock QTE.
bool guest_paused_spawner(AActor* spawner, UWorld* world) {
    return ordinary_spawner(spawner, world) ||
           (shared_silkfang_spawner(spawner, world) && !silkfang_qte_in_progress(spawner));
}

constexpr std::wstring_view VineBinderClass =
    L"/Game/MadeInAbyss/Enemies/1400Tsurufurisou/AI/BP_1400Tsurufurisou.BP_1400Tsurufurisou_C";
constexpr std::wstring_view TallVineBinderClass =
    L"/Game/MadeInAbyss/Enemies/1400Tsurufurisou/AI/BP_1410Tsurufurisou.BP_1410Tsurufurisou_C";
constexpr std::wstring_view ManToyerWorldClass =
    L"/Game/MadeInAbyss/Enemies/1180Fuchiitachi/AI/BP_1180Fuchiitachi.BP_1180Fuchiitachi_C";

/// Binds each exact stock plant to its own passive sleep montage.
const wchar_t* stock_vine_sleep(AActor* actor) {
    const auto type = actor->GetClassPrivate()->GetPathName();
    if (type == VineBinderClass) {
        return L"/Game/MadeInAbyss/Enemies/1400Tsurufurisou/Montages/AM_1400_Sleep.AM_1400_Sleep";
    }
    return type == TallVineBinderClass ?
        L"/Game/MadeInAbyss/Enemies/1410Tsurufurisou/Montages/AM_1410_Sleep.AM_1410_Sleep" : nullptr;
}

/// Recovers ownership only when the exact cooked placement tracks this native enemy.
AActor* placed_ordinary_spawner(AActor* candidate, UWorld* world) {
    constexpr std::wstring_view map03 = L"/Game/MadeInAbyss/Maps/03/Map03.Map03";
    constexpr std::wstring_view map04 = L"/Game/MadeInAbyss/Maps/04/Map04.Map04";
    constexpr std::wstring_view map07 = L"/Game/MadeInAbyss/Maps/07/Map07.Map07";
    /// Associates a cooked enemy placement with its world and expected class.
    struct Placement {
        std::wstring_view world;
        std::wstring_view enemy_class;
        const wchar_t* spawner;
    };
    constexpr Placement placements[] = {
        {map03, ManToyerWorldClass, L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.Spawn_Fuchiitachi_A"},
        {map03, ManToyerWorldClass, L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.Spawn_Fuchiitachi_B"},
        {map03, ManToyerWorldClass, L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.Spawn_Fuchiitachi_C"},
        {map03, ManToyerWorldClass, L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.Spawn_Fuchiitachi_D"},
        {map03, ManToyerWorldClass, L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.Spawn_Fuchiitachi_E"},
        {map03, ManToyerWorldClass, L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.Spawn_Fuchiitachi_F"},
        {map03, ManToyerWorldClass, L"/Game/MadeInAbyss/Maps/03/Enemies/M03_Enemies.M03_Enemies:PersistentLevel.SpawnRaid_FuchiitachiG"},
        {map04, VineBinderClass, L"/Game/MadeInAbyss/Maps/04/Enemies/M04_Enemies.M04_Enemies:PersistentLevel.Spawn_Tsurufuri1"},
        {map04, VineBinderClass, L"/Game/MadeInAbyss/Maps/04/Enemies/M04_Enemies.M04_Enemies:PersistentLevel.Spawn_Tsurufuri2"},
        {map04, VineBinderClass, L"/Game/MadeInAbyss/Maps/04/Enemies/M04_Enemies.M04_Enemies:PersistentLevel.Spawn_Tsurufuri3"},
        {map07, TallVineBinderClass, L"/Game/MadeInAbyss/Maps/07/Enemies/M07_Enemies.M07_Enemies:PersistentLevel.Spawn_TsurufuriTate_A"},
        {map07, VineBinderClass, L"/Game/MadeInAbyss/Maps/07/Enemies/M07_Enemies.M07_Enemies:PersistentLevel.Spawn_TsurufuriTate_B"},
    };
    const auto type = candidate->GetClassPrivate()->GetPathName();
    if (type != ManToyerWorldClass && type != VineBinderClass && type != TallVineBinderClass) return nullptr;
    const auto world_path = world->GetPathName();
    for (const auto& placement : placements) {
        if (placement.world != world_path || placement.enemy_class != type) continue;
        auto* spawner = find(placement.spawner);
        if (usable(spawner) && ordinary_spawner(spawner, world) && spawner_tracks_enemy(spawner, candidate)) {
            return static_cast<AActor*>(spawner);
        }
    }
    return nullptr;
}

/// A non-ordinary explicit owner remains authoritative and cannot be replaced by a fallback.
AActor* ordinary_enemy_spawner(AActor* candidate, UWorld* world) {
    if (!usable(candidate) || !usable(world) || candidate->GetWorld() != world ||
        enemy_flag(candidate, L"bSpawnSequence").value_or(true)) return nullptr;
    static const FName silkfang(L"BP_1070Gokouge_C", FNAME_Add);
    if (candidate->GetClassPrivate()->GetNamePrivate() == silkfang) return nullptr;
    auto* owner = object_field(candidate, L"OwnerSpawner");
    if (owner) return ordinary_spawner(owner, world) ? static_cast<AActor*>(owner) : nullptr;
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
    return silkfang && silkfang_has_no_qte(enemy) ? silkfang : nullptr;
}

/// Disables a guest's eligible stock enemies until the authenticated host view expires or leaves.
class GuestEnemyView {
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
        UObject* controller{}; // Saved identity compared with the actor's current controller.
        UObject* brain{}; // Saved identity compared with the live controller's current brain.
        std::array<UObject*, 5> components{}; // Mesh, movement, path following, engine brain and game tree.
        std::array<bool, 5> ticks{}; // Original component tick states.
        bool actor_tick{}; // Original enemy actor tick state.
        bool controller_tick{}; // Original enemy controller tick state.
        bool collision{}; // Original actor collision flag. The admitted actor was visible.
        bool brain_locked{}; // Only the engine lock this view acquired may be released.
        bool vine{}; // This admitted plant can have a dormant or game-owned tree.
    };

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
        return controller && controller == saved.controller && object_field(controller, L"Pawn") == actor &&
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
    static bool ticks_stopped(const Api& api, const Saved& saved, AActor* actor, AActor* controller) {
        const auto stopped = [&](AActor* entry) {
            return !entry->IsActorTickEnabled() ||
                   (saved.vine && !can_tick(entry, L"PrimaryActorTick", L"/Script/Engine.ActorTickFunction"));
        };
        return stopped(actor) && stopped(controller) && std::all_of(saved.components.begin(), saved.components.end(),
            [&](UObject* component) {
                return !component || !api.tick(component).value_or(true) ||
                       (saved.vine && !can_tick(component, L"PrimaryComponentTick", L"/Script/Engine.ActorComponentTickFunction"));
            });
    }

    /// Restores visibility and gameplay flags before allowing the original AI to resume.
    static void restore(const Api& api, const Saved& saved) {
        auto* actor = static_cast<AActor*>(saved.actor.Get());
        if (!usable(actor)) return;
        auto* controller = object_field(actor, L"Controller");
        const bool same = same_controller(saved, actor, controller);
        const auto current = components_of(actor, same ? controller : nullptr);
        for (std::size_t index = 0; index < current.size(); ++index) {
            if (current[index] && current[index] == saved.components[index] && saved.ticks[index]) {
                api.set_tick(current[index], true);
            }
        }
        actor->SetActorHiddenInGame(false);
        actor->SetActorEnableCollision(saved.collision);
        actor->SetActorTickEnabled(saved.actor_tick);
        if (same) {
            static_cast<AActor*>(controller)->SetActorTickEnabled(saved.controller_tick);
            auto* instance = saved.brain_locked ?
                animation_object(current[0], L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance") : nullptr;
            if (instance && api.unlock.ready(api.library) &&
                animation_object(instance, L"/Script/Engine.AnimInstance:TryGetPawnOwner") == actor) {
                api.unlock(api.library, instance);
            }
        }
    }

    /// A verified stock plant may be asleep, provided no active notify is still running.
    static bool safe_pose(const Api& api, const wchar_t* sleep, UObject* anim) {
        if (!api.montage(anim).value_or(true)) {
            return true;
        }
        if (!sleep || !usable(anim)) return false;
        auto* active = animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
        if (!active || active->GetPathName() != sleep) return false;
        /// A combat notify from a preceding blended-out montage must already have ended.
        auto* notifies = scalar(anim, L"ActiveAnimNotifyState", L"ArrayProperty", sizeof(FScriptArray),
                               anim->GetClassPrivate()->GetPropertiesSize());
        return notifies && notifies->ContainerPtrToValuePtr<FScriptArray>(anim)->Num() == 0;
    }

    /// Waits for an idle or passive stock sleep pose and verifies that native AI paused.
    void suppress(const Api& api, AActor* actor) {
        auto* controller = object_field(actor, L"Controller");
        auto* controller_type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyAIController"));
        if (!controller || !usable(controller_type) || !controller->IsA(controller_type) ||
            object_field(controller, L"Pawn") != actor || enemy_flag(actor, L"bHidden").value_or(true)) return;

        Saved saved; // Preserve the original flags before the first engine mutation.
        saved.controller = controller;
        saved.brain = object_field(controller, L"BrainComponent");
        saved.components = components_of(actor, controller);
        const auto* sleep = stock_vine_sleep(actor);
        saved.vine = sleep != nullptr;
        auto* anim = animation_object(saved.components[0], L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        const auto health = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        const auto collision = api.collision(actor);
        if (!health || *health <= 0.0f || !collision || !api.set_tick.field || !safe_pose(api, sleep, anim) ||
            animation_object(anim, L"/Script/Engine.AnimInstance:TryGetPawnOwner") != actor) return;

        const auto running = api.running(saved.brain);
        const auto paused = api.paused(saved.brain);
        saved.brain_locked = running.value_or(false) && !paused.value_or(true);
        if (saved.brain_locked) {
            if (!api.lock.ready(api.library) || !api.unlock.ready(api.library)) return;
        } else {
            /// The checked plant may sleep with only its game-owned tree or with an already dormant engine brain.
            auto* tree = saved.components[4] ? saved.components[4] : saved.brain;
            auto* type = static_cast<UClass*>(find(L"/Script/AIModule.BehaviorTreeComponent"));
            if (!saved.vine || !usable(type) || !tree || !tree->IsA(type) ||
                (saved.brain && (!running || !paused || *running))) return;
        }

        saved.actor = enemy_identity(actor);
        if (saved.actor.Get() != actor) return;
        saved.actor_tick = actor->IsActorTickEnabled();
        saved.controller_tick = static_cast<AActor*>(controller)->IsActorTickEnabled();
        saved.collision = *collision;
        for (std::size_t index = 0; index < saved.components.size(); ++index) {
            if (!saved.components[index] && (index == 4 || (index == 3 && saved.vine))) {
                continue; // The game tree can alias or replace the engine brain.
            }
            const auto enabled = api.tick(saved.components[index]); // Reject unknown tick state.
            if (!enabled) return;
            saved.ticks[index] = *enabled;
        }

        saved_.push_back(saved); // Keep a restore record before changing any native state.
        if (saved.brain_locked) {
            api.lock(api.library, anim);
            if (!api.paused(saved.brain).value_or(false)) {
                api.unlock(api.library, anim);
                saved_.pop_back();
                return;
            }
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
        actor->SetActorHiddenInGame(true);
        if (!enemy_flag(actor, L"bHidden").value_or(false)) {
            restore(api, saved);
            saved_.pop_back();
            return;
        }
        notice_existing_guest_spawn(actor);
    }

    /// Releases the tick lease for a live spawner without changing its spawn stack or timers.
    static void restore_spawner(const SavedSpawner& saved) {
        if (auto* actor = static_cast<AActor*>(saved.actor.Get()); usable(actor)) {
            actor->SetActorTickEnabled(saved.tick);
        }
    }

    /// Stops ordinary spawners before inspecting any local enemies they already created.
    bool update_spawners(AActor* player, UWorld* world) {
        std::erase_if(spawners_, [world](const SavedSpawner& saved) {
            auto* actor = static_cast<AActor*>(saved.actor.Get());
            if (usable(actor) && guest_paused_spawner(actor, world)) {
                if (actor->IsActorTickEnabled()) {
                    actor->SetActorTickEnabled(false);
                }
                return false;
            }
            restore_spawner(saved);
            return true;
        });
        return for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIASpawnBase", [&](AActor* actor) {
            if (!guest_paused_spawner(actor, world) || std::any_of(spawners_.begin(), spawners_.end(),
                [actor](const SavedSpawner& saved) { return saved.actor.Get() == actor; })) {
                return;
            }
            const auto identity = enemy_identity(actor); // Uses the stock weak reference allocator.
            if (identity.Get() == actor) {
                spawners_.push_back({identity, actor->IsActorTickEnabled()});
                actor->SetActorTickEnabled(false);
            }
        });
    }

public:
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
        world_ = world;
        next_scan_ = now + 250;
        if (intercepting_spawns) {
            // A live gate blocks creation but lets stock spawner logic decide when to request it.
            for (const auto& saved : spawners_) restore_spawner(saved);
            spawners_.clear();
        } else if (!update_spawners(player, world)) {
            clear();
            return;
        }
        const Api api; // Reflection remains bounded by the low-rate encounter scan.
        std::erase_if(saved_, [&](const Saved& saved) {
            auto* actor = static_cast<AActor*>(saved.actor.Get());
            auto* controller = object_field(actor, L"Controller");
            if (usable(actor) && actor->GetWorld() == world &&
                (ordinary_enemy(actor, world) || view_only_silkfang(actor, world)) && same_controller(saved, actor, controller) &&
                (!saved.brain_locked || api.paused(saved.brain).value_or(false)) &&
                (!saved.vine || (components_of(actor, controller) == saved.components &&
                    ticks_stopped(api, saved, actor, static_cast<AActor*>(controller)) &&
                    enemy_flag(actor, L"bHidden").value_or(false) && !api.collision(actor).value_or(true)))) return false;
            restore(api, saved);
            return true;
        });

        if (!for_each_enemy(player, world, [&](AActor* actor) {
            if ((ordinary_enemy(actor, world) || view_only_silkfang(actor, world)) &&
                std::none_of(saved_.begin(), saved_.end(), [&](const Saved& saved) { return saved.actor.Get() == actor; })) {
                suppress(api, actor);
            }
        })) clear();
    }

    /// Releases every suspension immediately on lease loss, map travel or leaving multiplayer.
    void clear() {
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
    std::vector<Saved> saved_; // One restore record per admitted local enemy, independent of the wire roster.
    std::vector<SavedSpawner> spawners_; // One restore record per supported loaded spawner.
    UWorld* world_{}; // Compared by address only when the caller supplies the current world.
    ULONGLONG next_scan_{}; // Next native world scan in monotonic milliseconds.
};
