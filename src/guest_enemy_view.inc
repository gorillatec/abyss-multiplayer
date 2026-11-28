// Matches ordinary roaming enemies to the two audited stock spawner families.
bool ordinary_enemy(AActor* candidate, UWorld* world) {
    if (!usable(candidate) || candidate->GetWorld() != world) return false;
    auto* spawner = object_field(candidate, L"OwnerSpawner");
    auto* type = spawner ? spawner->GetClassPrivate() : nullptr;
    if (!usable(type) || spawner->GetWorld() != world ||
        enemy_flag(candidate, L"bSpawnSequence").value_or(true) ||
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
        std::array<UObject*, 3> components{}; // Mesh, character movement and path following identities.
        std::array<bool, 3> ticks{}; // Original component tick states.
        bool actor_tick{}; // Original enemy actor tick state.
        bool controller_tick{}; // Original enemy controller tick state.
        bool collision{}; // Original actor collision flag. The admitted actor was visible.
    };

    // Reads component links again so no retained raw UObject pointer is dereferenced.
    static std::array<UObject*, 3> components_of(AActor* actor, UObject* controller) {
        return {object_field(actor, L"Mesh"), object_field(actor, L"CharacterMovement"),
                object_field(controller, L"PathFollowingComponent")};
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
            if (current[index] == saved.components[index] && saved.ticks[index]) {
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

    // Waits for a live, idle enemy and confirms its brain paused before making it disappear.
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
            api.montage(anim).value_or(true) ||
            animation_object(anim, L"/Script/Engine.AnimInstance:TryGetPawnOwner") != actor) return;

        saved.actor = enemy_identity(actor);
        if (saved.actor.Get() != actor) return;
        saved.actor_tick = actor->IsActorTickEnabled();
        saved.controller_tick = static_cast<AActor*>(controller)->IsActorTickEnabled();
        saved.collision = *collision;
        for (std::size_t index = 0; index < saved.components.size(); ++index) {
            const auto enabled = api.tick(saved.components[index]); // Reject unknown tick state.
            if (!enabled) return;
            saved.ticks[index] = *enabled;
        }

        api.lock(api.library, anim);
        if (!api.paused(saved.brain).value_or(false)) {
            api.unlock(api.library, anim);
            return;
        }
        for (auto* component : saved.components) api.set_tick(component, false);
        static_cast<AActor*>(controller)->SetActorTickEnabled(false);
        actor->SetActorTickEnabled(false);
        if (actor->IsActorTickEnabled() || static_cast<AActor*>(controller)->IsActorTickEnabled() ||
            std::any_of(saved.components.begin(), saved.components.end(), [&](UObject* component) {
                return api.tick(component).value_or(true);
            })) {
            restore(api, saved);
            return;
        }
        actor->SetActorEnableCollision(false);
        actor->SetActorHiddenInGame(true);
        saved_.push_back(std::move(saved));
    }

    // The host publishes the encounter within 30 meters of their current location.
    static bool in_encounter(AActor* actor, const Pose& host) {
        const auto pose = actor_pose(actor); // Compare the original native actor position with the host's position.
        const auto dx = pose.x - host.x, dy = pose.y - host.y, dz = pose.z - host.z;
        return dx * dx + dy * dy + dz * dz <= 3000.0f * 3000.0f;
    }

public:
    // Runs only after the guest has a fresh same-map host roster and a host position.
    void update(AActor* player, UWorld* world, const Pose* host_origin, ULONGLONG now) {
        if (!host_origin || !usable(player) || !usable(world)) {
            clear();
            return;
        }
        if (world_ != world) clear();
        if (now < next_scan_) return;
        world_ = world;
        next_scan_ = now + 250;
        const Api api; // Reflection remains bounded by the low-rate encounter scan.
        std::erase_if(saved_, [&](const Saved& saved) {
            auto* actor = static_cast<AActor*>(saved.actor.Get());
            if (usable(actor) && actor->GetWorld() == world && in_encounter(actor, *host_origin) &&
                ordinary_enemy(actor, world) && same_controller(saved, actor, object_field(actor, L"Controller")) &&
                api.paused(saved.brain).value_or(false)) return false;
            restore(api, saved);
            return true;
        });

        saved_.reserve(MaxSharedEnemies); // No allocation occurs after taking an AI lock.
        if (!for_each_enemy(player, world, [&](AActor* actor) {
            if (saved_.size() < MaxSharedEnemies && in_encounter(actor, *host_origin) && ordinary_enemy(actor, world) &&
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
        world_ = nullptr;
        next_scan_ = 0;
    }

    // Counts actual native suspension leases.
    std::size_t count() const { return saved_.size(); }

private:
    std::vector<Saved> saved_; // Bounded by the stock enemy roster limit.
    UWorld* world_{}; // Compared by address only when the caller supplies the current world.
    ULONGLONG next_scan_{}; // Next native world scan in monotonic milliseconds.
};
