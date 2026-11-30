    /// Resolves an owned SceneComponent used by the stock pickup visual path.
    static UObject* pickup_scene(AActor* actor, const wchar_t* property) {
        auto* scene = static_cast<UClass*>(find(L"/Script/Engine.SceneComponent"));
        auto* component = object_field(actor, property);
        return usable(scene) && component && component->GetOuterPrivate() == actor && component->IsA(scene) ? component : nullptr;
    }

    /// Uses stock component visibility without executing the actor's reward graph.
    static void pickup_visibility(UObject* component, bool visible, bool propagate) {
        auto* call = function(L"/Script/Engine.SceneComponent:SetVisibility", 2, 8);
        if (!component || !call || !component->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return;
        auto* visibility = scalar(call, L"bNewVisibility", L"BoolProperty", 1, call->GetParmsSize());
        auto* children = scalar(call, L"bPropagateToChildren", L"BoolProperty", 1, call->GetParmsSize());
        if (!visibility || !children) return;
        alignas(8) std::array<std::byte, 8> frame{};
        static_cast<FBoolProperty*>(visibility)->SetPropertyValueInContainer(frame.data(), visible);
        static_cast<FBoolProperty*>(children)->SetPropertyValueInContainer(frame.data(), propagate);
        component->ProcessEvent(call, frame.data());
    }

    /// Uses the exact cooked hide operation for a loose or attached apple, or the shared floor OnPick.
    static void apply_stock_pickup_visual(AActor* actor) {
        if (!usable(actor)) return;
        if (actor->GetClassPrivate()->GetPathName() == DroppedAppleClass) {
            pickup_visibility(pickup_scene(actor, L"PhysicsCollisionLogic"), false, true);
            return;
        }
        if (!pickup_scene(actor, L"DefaultSceneRoot")) return;
        auto* call = actor->GetFunctionByNameInChain(L"OnPick");
        auto* owner = find(GroundClass);
        auto* expected = find(L"/Game/MadeInAbyss/Core/Gimmicks/"
                              L"BP_GimmickItemOnMapPickable.BP_GimmickItemOnMapPickable_C:OnPick");
        if (!usable(call) || call != expected || !usable(owner) || call->GetOuterPrivate() != owner ||
            call->GetNumParms() != 0 || call->GetParmsSize() != 0 ||
            call->HasAnyFunctionFlags(FUNC_Native) || call->HasAnyFunctionFlags(FUNC_Static)) return;
        alignas(8) std::array<std::byte, 8> frame{}; // No arguments. OnPick only hides the scene root.
        actor->ProcessEvent(call, frame.data());
    }

    /// Records currently visible owned parts in case native drop destruction leaves its actor intact.
    static std::optional<std::vector<UObject*>> pickup_visible_parts(AActor* actor) {
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.SceneComponent"));
        if (!usable(type)) return std::nullopt;
        const auto components = actor->K2_GetComponentsByClass(type);
        if (components.Num() <= 0 || components.Num() > 32) return std::nullopt;
        std::vector<UObject*> shown;
        shown.reserve(components.Num());
        for (auto* component : components) {
            if (!usable(component) || !component->IsA(type) || component->GetOuterPrivate() != actor) continue;
            const auto visible = enemy_flag(component, L"bVisible");
            if (!visible) return std::nullopt;
            if (*visible) shown.push_back(component);
        }
        return shown;
    }

    /// Restores only components that were visible before an uncommitted native pickup.
    static void restore_pickup_parts(AActor* actor, const std::vector<UObject*>& parts) {
        for (auto* component : parts) {
            if (usable(component) && component->GetOuterPrivate() == actor && enemy_flag(component, L"bVisible") == false) {
                pickup_visibility(component, true, false);
            }
        }
    }
