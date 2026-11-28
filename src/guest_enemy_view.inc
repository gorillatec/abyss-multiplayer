// Admits the stock spawners whose ordinary gameplay can be held during a shared map.
bool ordinary_spawner(UObject* spawner, UWorld* world) {
    auto* type = spawner ? spawner->GetClassPrivate() : nullptr;
    if (!usable(type) || spawner->GetWorld() != world ||
        enemy_flag(spawner, L"bInvokeEvent").value_or(true) ||
        enemy_flag(spawner, L"bEventBattle").value_or(true)) {
        return false;
    }
    const auto path = type->GetPathName();
    const auto size = type->GetPropertiesSize();
    if (path == L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnReinforce.BP_SpawnReinforce_C" &&
        type->GetSuperClass() == find(L"/Script/MadeInAbyss.MIASpawnReinforce")) {
        // Ordinary reinforcement placements have no scripted refill condition or quota.
        auto* condition = scalar(spawner, L"RefillConditions", L"IntProperty", sizeof(std::int32_t), size);
        auto* count = scalar(spawner, L"RefillNum", L"IntProperty", sizeof(std::int32_t), size);
        return condition && count && *condition->ContainerPtrToValuePtr<std::int32_t>(spawner) == 0 &&
               *count->ContainerPtrToValuePtr<std::int32_t>(spawner) == 0;
    }
    if (path != L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnSimple.BP_SpawnSimple_C" ||
        type->GetSuperClass() != find(L"/Script/MadeInAbyss.MIASpawnSimple")) {
        return false;
    }
    // All three QTE actor pointers on the simple spawner must be present and unset.
    for (const auto* name : {L"QTE_PlayLocation", L"QTE_PlayerLocation", L"QTE_EnemyLocation"}) {
        auto* field = scalar(spawner, name, L"ObjectProperty", sizeof(UObject*), size);
        if (!field || *field->ContainerPtrToValuePtr<UObject*>(spawner)) return false;
    }
    auto* supporters = scalar(spawner, L"QTE_SupporterLocations", L"ArrayProperty", sizeof(FScriptArray), size);
    return supporters && supporters->ContainerPtrToValuePtr<FScriptArray>(spawner)->Num() == 0;
}

// Matches an existing enemy to a current ordinary spawner rather than its species alone.
bool ordinary_enemy(AActor* candidate, UWorld* world) {
    return usable(candidate) && candidate->GetWorld() == world &&
           !enemy_flag(candidate, L"bSpawnSequence").value_or(true) &&
           ordinary_spawner(object_field(candidate, L"OwnerSpawner"), world);
}

// Disables a guest's eligible stock enemies until the authenticated host view expires or leaves.
class GuestEnemyView {
    // A bound bool function uses Unreal's reflected parameter layout for both reads and writes.
    struct BoolCall {
        UFunction* call{}; // Checked native function.
        FBoolProperty* field{}; // Validated input or return field.

        BoolCall(const wchar_t* path, const wchar_t* parameter)
            : call(function(path, 1, 8)), field(call ? static_cast<FBoolProperty*>(
                scalar(call, parameter, L"BoolProperty", 1, call->GetParmsSize())) : nullptr) {}

        // A missing or mismatched function leaves the caller's state untouched.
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

    // UE4.25 exposes native behavior-tree pause/resume through its animation AI resource API.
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

        // Uses the exact engine helper class default object.
        bool ready(UObject* library) const {
            return usable(library) && anim && movement && logic && call->GetOuterPrivate() == library->GetClassPrivate();
        }

        // Pauses or resumes logic while preserving the existing branch and blackboard.
        void operator()(UObject* library, UObject* instance) const {
            alignas(16) std::array<std::byte, 24> frame{}; // Zero is the false movement parameter.
            *anim->ContainerPtrToValuePtr<UObject*>(frame.data()) = instance;
            movement->SetPropertyValueInContainer(frame.data(), false);
            logic->SetPropertyValueInContainer(frame.data(), true);
            library->ProcessEvent(call, frame.data());
        }
    };

    // Holds the checked engine entry points for one maintenance pass.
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

    // Saves flags for the same native actor and only accesses component addresses through live owner fields.
    struct Saved {
        FWeakObjectPtr actor; // Rejects recycled actor slots on restore.
        UObject* controller{}; // Saved identity compared with the actor's current controller.
        UObject* brain{}; // Saved identity compared with the live controller's current brain.
        std::array<UObject*, 5> components{}; // Mesh, movement, path following, engine brain and game tree.
        std::array<bool, 5> ticks{}; // Original component tick states.
        bool actor_tick{}; // Original enemy actor tick state.
        bool controller_tick{}; // Original enemy controller tick state.
        bool collision{}; // Original actor collision flag. The admitted actor was visible.
    };

    // Retains the exact native spawner and its pre-session ticking state.
    struct SavedSpawner {
        FWeakObjectPtr actor;
        bool tick{};
    };

    // Reads component links again so no retained raw UObject pointer is dereferenced.
    static std::array<UObject*, 5> components_of(AActor* actor, UObject* controller) {
        auto* brain = object_field(controller, L"BrainComponent");
        auto* behavior = object_field(controller, L"BehaviorTreeComponent");
        return {object_field(actor, L"Mesh"), object_field(actor, L"CharacterMovement"),
                object_field(controller, L"PathFollowingComponent"), brain, behavior != brain ? behavior : nullptr};
    }

    // Checks the retained stock possession before unlocking logic or restoring a controller flag.
    static bool same_controller(const Saved& saved, AActor* actor, UObject* controller) {
        return controller && controller == saved.controller && object_field(controller, L"Pawn") == actor &&
               object_field(controller, L"BrainComponent") == saved.brain;
    }

    // Restores visibility and gameplay flags before allowing the original AI to resume.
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
            auto* instance = animation_object(current[0], L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
            if (instance && api.unlock.ready(api.library) &&
                animation_object(instance, L"/Script/Engine.AnimInstance:TryGetPawnOwner") == actor) {
                api.unlock(api.library, instance);
            }
        }
    }

    // The exact stock Vine-binder sleep montage and its sequence have no gameplay notifies.
    static bool safe_pose(const Api& api, AActor* actor, UObject* anim) {
        if (!api.montage(anim).value_or(true)) {
            return true;
        }
        if (actor->GetClassPrivate()->GetPathName() !=
            L"/Game/MadeInAbyss/Enemies/1400Tsurufurisou/AI/BP_1400Tsurufurisou.BP_1400Tsurufurisou_C") {
            return false;
        }
        auto* active = animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
        return active && active->GetPathName() ==
            L"/Game/MadeInAbyss/Enemies/1400Tsurufurisou/Montages/AM_1400_Sleep.AM_1400_Sleep";
    }

    // Waits for an idle or passive stock sleep pose and verifies that native AI paused.
    void suppress(const Api& api, AActor* actor) {
        auto* controller = object_field(actor, L"Controller");
        auto* controller_type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyAIController"));
        if (!controller || !usable(controller_type) || !controller->IsA(controller_type) ||
            object_field(controller, L"Pawn") != actor || enemy_flag(actor, L"bHidden").value_or(true)) return;

        Saved saved; // Preserve the original flags before the first engine mutation.
        saved.controller = controller;
        saved.brain = object_field(controller, L"BrainComponent");
        saved.components = components_of(actor, controller);
        auto* anim = animation_object(saved.components[0], L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        const auto health = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        const auto collision = api.collision(actor);
        if (!health || *health <= 0.0f || !collision ||
            !api.lock.ready(api.library) || !api.unlock.ready(api.library) || !api.set_tick.field ||
            !api.running(saved.brain).value_or(false) || api.paused(saved.brain).value_or(true) ||
            !safe_pose(api, actor, anim) ||
            animation_object(anim, L"/Script/Engine.AnimInstance:TryGetPawnOwner") != actor) return;

        saved.actor = enemy_identity(actor);
        if (saved.actor.Get() != actor) return;
        saved.actor_tick = actor->IsActorTickEnabled();
        saved.controller_tick = static_cast<AActor*>(controller)->IsActorTickEnabled();
        saved.collision = *collision;
        for (std::size_t index = 0; index < saved.components.size(); ++index) {
            if (index == saved.components.size() - 1 && !saved.components[index]) {
                continue; // The game tree can alias the engine brain.
            }
            const auto enabled = api.tick(saved.components[index]); // Reject unknown tick state.
            if (!enabled) return;
            saved.ticks[index] = *enabled;
        }

        saved_.push_back(saved); // Keep a restore record before changing any native state.
        api.lock(api.library, anim);
        if (!api.paused(saved.brain).value_or(false)) {
            api.unlock(api.library, anim);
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
        if (actor->IsActorTickEnabled() || static_cast<AActor*>(controller)->IsActorTickEnabled() ||
            std::any_of(saved.components.begin(), saved.components.end(), [&](UObject* component) {
                return component && api.tick(component).value_or(true);
            })) {
            restore(api, saved);
            saved_.pop_back();
            return;
        }
        actor->SetActorEnableCollision(false);
        actor->SetActorHiddenInGame(true);
    }

    // Releases the tick lease for a live spawner without changing its spawn stack or timers.
    static void restore_spawner(const SavedSpawner& saved) {
        if (auto* actor = static_cast<AActor*>(saved.actor.Get()); usable(actor)) {
            actor->SetActorTickEnabled(saved.tick);
        }
    }

    // Stops ordinary spawners before inspecting any local enemies they already created.
    bool update_spawners(AActor* player, UWorld* world) {
        std::erase_if(spawners_, [world](const SavedSpawner& saved) {
            auto* actor = static_cast<AActor*>(saved.actor.Get());
            if (usable(actor) && ordinary_spawner(actor, world)) {
                if (actor->IsActorTickEnabled()) {
                    actor->SetActorTickEnabled(false);
                }
                return false;
            }
            restore_spawner(saved);
            return true;
        });
        return for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIASpawnBase", [&](AActor* actor) {
            if (!ordinary_spawner(actor, world) || std::any_of(spawners_.begin(), spawners_.end(),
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
    // The stock executor checks this result before consuming a queued ambient spawn.
    bool block_spawn(UObject* spawner, UFunction* event, void* frame) const {
        if (!world_ || !event || !frame) {
            return false;
        }
        static const FName match(L"IsConditionMatch", FNAME_Add);
        if (event->GetNamePrivate() != match || !usable(spawner) || event->GetNumParms() != 1 ||
            event->GetParmsSize() > 8 || !ordinary_spawner(spawner, world_) ||
            spawner->GetFunctionByNameInChain(L"IsConditionMatch") != event) {
            return false;
        }
        auto* result = static_cast<FBoolProperty*>(scalar(event, L"ReturnValue", L"BoolProperty", 1, event->GetParmsSize()));
        if (!result || !result->GetPropertyValueInContainer(frame)) {
            return false;
        }
        result->SetPropertyValueInContainer(frame, false);
        return true;
    }

    // A native BeginPlay can come from a queued spawn timer even with the spawner's tick held.
    void actor_started(AActor* actor) {
        if (!world_ || !usable(actor) || actor->GetWorld() != world_) {
            return;
        }
        auto* enemy = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyBase"));
        if (usable(enemy) && actor->IsA(enemy) && ordinary_enemy(actor, world_)) {
            next_scan_ = 0; // Retry on the next pawn tick if its controller is still initializing.
            const Api api;
            suppress(api, actor);
        } else if (ordinary_spawner(actor, world_)) {
            next_scan_ = 0;
        }
    }

    // Holds ordinary local AI and spawners during the authenticated same-map host lease.
    void update(AActor* player, UWorld* world, bool shared_world, ULONGLONG now) {
        if (!shared_world || !usable(player) || !usable(world)) {
            clear();
            return;
        }
        if (world_ != world) clear();
        if (now < next_scan_) return;
        world_ = world;
        next_scan_ = now + 250;
        if (!update_spawners(player, world)) {
            clear();
            return;
        }
        const Api api; // Reflection remains bounded by the low-rate encounter scan.
        std::erase_if(saved_, [&](const Saved& saved) {
            auto* actor = static_cast<AActor*>(saved.actor.Get());
            if (usable(actor) && actor->GetWorld() == world &&
                ordinary_enemy(actor, world) && same_controller(saved, actor, object_field(actor, L"Controller")) &&
                api.paused(saved.brain).value_or(false)) return false;
            restore(api, saved);
            return true;
        });

        if (!for_each_enemy(player, world, [&](AActor* actor) {
            if (ordinary_enemy(actor, world) &&
                std::none_of(saved_.begin(), saved_.end(), [&](const Saved& saved) { return saved.actor.Get() == actor; })) {
                suppress(api, actor);
            }
        })) clear();
    }

    // Releases every suspension immediately on lease loss, map travel or leaving multiplayer.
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

    // Counts actual native suspension leases and checked stock spawners.
    std::size_t count() const { return saved_.size(); }
    std::size_t spawner_count() const { return spawners_.size(); }

private:
    std::vector<Saved> saved_; // One restore record per admitted local enemy, independent of the wire roster.
    std::vector<SavedSpawner> spawners_; // One restore record per supported loaded spawner.
    UWorld* world_{}; // Compared by address only when the caller supplies the current world.
    ULONGLONG next_scan_{}; // Next native world scan in monotonic milliseconds.
};
