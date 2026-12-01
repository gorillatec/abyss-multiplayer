    /// The stock apple uses a separate class and native drop-state path from bait items.
    static constexpr auto DroppedAppleClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Apple.BP_GM_Apple_C";

    /// Keeps lit Light Balls and their active stock effect under the original local game.
    static bool available_light_ball_pickup(AActor* actor) {
        if (!usable(actor)) return false;
        const auto path = actor->GetClassPrivate()->GetPathName();
        constexpr std::wstring_view Directory = L"/Game/MadeInAbyss/Placeables/Gimmicks/LightBall/";
        if (!path.starts_with(Directory)) return true; // The floor pickup allowlist checks exact classes separately.

        auto* base = find(L"/Game/MadeInAbyss/Placeables/Gimmicks/LightBall/BP_GM_LightBallBase.BP_GM_LightBallBase_C");
        const auto item = stock_number(actor, L"ItemId");
        if (!usable(base) || actor->GetClassPrivate()->GetSuperClass() != base ||
            !item || *item <= 0 || item != stock_number(actor, L"LureItemID") ||
            !stock_idle(actor) || object_field(actor, L"InteractingCharacter")) return false;

        auto* device = object_field(actor, L"MIATimedDevice");
        auto* active = function(L"/Script/MadeInAbyss.MIATimedDeviceComponent:IsActivated", 1, 8);
        if (!device || !active || device->GetClassPrivate() != active->GetOuterPrivate() ||
            device->GetOuterPrivate() != actor) return false;
        auto* result = scalar(active, L"ReturnValue", L"BoolProperty", 1, active->GetParmsSize());
        if (!result) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        device->ProcessEvent(active, frame.data());
        return !static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    /// Recognizes the retail single-item pickup actors that share ordinary dropped records.
    static bool generated_pickup_class(AActor* actor) {
        if (!usable(actor)) return false;
        auto* type = actor->GetClassPrivate();
        const auto path = type->GetPathName();
        if (path == DroppedAppleClass) {
            auto* parent = find(L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Apple_Logic.BP_GM_Apple_Logic_C");
            return usable(parent) && type->GetSuperClass() == parent && stock_number(actor, L"ItemId") == 3901;
        }

        constexpr auto LureBase = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_LureItemBase.BP_GM_LureItemBase_C";
        auto* parent = find(LureBase);
        if (!usable(parent) || (type != parent && type->GetSuperClass() != parent)) return false;
        // These exact stock subclasses inherit pickup and destruction from the base Pickable Blueprint.
        constexpr std::pair<std::wstring_view, std::int32_t> kinds[] = {
            {LureBase, 3902},
            {L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_BeastMeat.BP_GM_BeastMeat_C", 3902},
            {L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_SoftMeat.BP_GM_SoftMeat_C", 3903},
            {L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_HardMeat.BP_GM_HardMeat_C", 3904},
            {L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_TailMeat.BP_GM_TailMeat_C", 3905},
            {L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_ChickenMeat.BP_GM_ChickenMeat_C", 3906},
            {L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_FishMeat.BP_GM_FishMeat_C", 3908},
            {L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_FishGut.BP_GM_FishGut_C", 3909},
            {L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_LobsterMeat.BP_GM_LobsterMeat_C", 3910},
            {L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_InsectBody.BP_GM_InsectBody_C", 3915},
        };
        const auto match = std::find_if(std::begin(kinds), std::end(kinds), [&](const auto& kind) { return kind.first == path; });
        return match != std::end(kinds) && stock_number(actor, L"ItemId") == match->second &&
               stock_number(actor, L"LureItemID") == match->second;
    }

    /// Asks the same stock soft reference check as the apple Blueprint, including unloaded trees.
    static bool apple_detached(AActor* actor) {
        auto* type = actor->GetClassPrivate();
        auto* source = type->GetPropertyByNameInChain(L"ParentTree");
        auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
        auto* call = function(L"/Script/Engine.KismetSystemLibrary:IsValidSoftObjectReference", 2, 96, true);
        if (!source || !usable(library) || !call || call->GetOuterPrivate() != library->GetClassPrivate()) return false;
        const auto width = source->GetElementSize();
        if (width <= 0 || width > 64 || scalar(actor, L"ParentTree", L"SoftObjectProperty", width,
                                               type->GetPropertiesSize()) != source) return false;
        const auto size = call->GetParmsSize();
        auto* reference = scalar(call, L"SoftObjectReference", L"SoftObjectProperty", width, size);
        auto* result = scalar(call, L"ReturnValue", L"BoolProperty", 1, size);
        if (!reference || !result) return false;
        alignas(16) std::array<std::byte, 96> frame{};
        reference->InitializeValue_InContainer(frame.data());
        reference->CopyCompleteValue(reference->ContainerPtrToValuePtr<void>(frame.data()),
                                     source->ContainerPtrToValuePtr<void>(actor));
        library->ProcessEvent(call, frame.data());
        const auto attached = static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
        reference->DestroyValue_InContainer(frame.data());
        return !attached;
    }

    /// Distinguishes idle generated items from authored or already-started native interactions.
    static bool generated_pickup_idle(AActor* actor) {
        if (!generated_pickup_class(actor) || object_field(actor, L"InteractingCharacter") || !stock_idle(actor)) return false;
        if (actor->GetClassPrivate()->GetPathName() == DroppedAppleClass) {
            return stock_number(actor, L"InteractionPhase") == 0 && apple_detached(actor);
        }
        return !enemy_flag(actor, L"bInAdvance").value_or(true);
    }
