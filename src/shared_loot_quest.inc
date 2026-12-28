    /// Identifies one stock authored pickup in the host's native map state.
    struct QuestPickup {
        UObject* state{}; // GimmickState from this loaded world's game instance.
        std::int32_t map{}; // The game's own map number, not the network map key.
        std::int32_t index{}; // Native placed-item slot for this exact actor.
        std::int32_t item{}; // Award selected from the stock host actor.
    };

    /// Reads the stock placed-item flag, or enters its normal picked state on the host.
    static std::optional<bool> placed_pickup_flag(const QuestPickup& pickup, bool pick = false) {
        auto* call = function(pick ? L"/Script/MadeInAbyss.MIAGimmickState:SetPlacedItemState" :
                                     L"/Script/MadeInAbyss.MIAGimmickState:GetPlacedItemState", 3, 16);
        if (!call || !usable(pickup.state) || !pickup.state->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) {
            return std::nullopt;
        }
        const auto size = call->GetParmsSize(); // The native frame contains two ints and a bool.
        auto* map = scalar(call, L"MapNo", L"IntProperty", sizeof(pickup.map), size);
        auto* index = scalar(call, L"Index", L"IntProperty", sizeof(pickup.index), size);
        auto* picked = scalar(call, L"bPicked", L"BoolProperty", 1, size);
        if (!map || !index || !picked) return std::nullopt;
        alignas(16) std::array<std::byte, 16> frame{};
        *map->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = pickup.map;
        *index->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = pickup.index;
        auto* flag = static_cast<FBoolProperty*>(picked);
        if (pick) flag->SetPropertyValueInContainer(frame.data(), true);
        pickup.state->ProcessEvent(call, frame.data());
        return flag->GetPropertyValueInContainer(frame.data());
    }

    /// Accepts a verified floor pickup loaded from a stock placed map package.
    static std::optional<QuestPickup> quest_pickup(AActor* actor, UWorld* world, bool require_available = true) {
        if (!usable(actor) || !usable(world) || pickup_world(actor) != world ||
            !actor->HasAnyFlags(RF_WasLoaded) || !actor->GetPathName().starts_with(MapDirectory) ||
            !enemy_flag(actor, L"bInAdvance").value_or(false)) {
            return std::nullopt;
        }
        const auto family = floor_family(actor->GetClassPrivate());
        if (family == FloorFamily::none || (family == FloorFamily::timed && !available_timed_pickup(actor))) return std::nullopt;
        auto* instance = object_field(world, L"OwningGameInstance");
        auto* state = object_field(instance, L"GimmickState");
        const auto map = stock_number(instance, L"PlayMapNo");
        const auto index = stock_number(actor, L"GimmickIndex");
        const auto item = stock_number(actor, L"ItemId");
        // Retail GetPlacedItemState and SetPlacedItemState both reject index zero.
        if (!state || !map || *map <= 0 || !index || *index <= 0 || !item || *item <= 0 ||
            (family == FloorFamily::food && !registered_food_pickup(actor, world, *item))) return std::nullopt;
        const QuestPickup pickup{state, *map, *index, *item};
        const auto picked = placed_pickup_flag(pickup);
        return picked && (!require_available || !*picked) ? std::optional{pickup} : std::nullopt;
    }

    /// Completes one real host pickup without running its local inventory or equip animation.
    static bool consume_quest_pickup(AActor* actor, const QuestPickup& pickup) {
        if (!usable(actor) || object_field(actor, L"InteractingCharacter") || !interactable(actor)) return false;
        const auto current = quest_pickup(actor, pickup_world(actor));
        if (!current || current->state != pickup.state || current->map != pickup.map ||
            current->index != pickup.index || current->item != pickup.item) return false;
        const auto prior = hide(actor); // Reserve against the host's own stock interaction while changing state.
        if (!prior) return false;
        if (!placed_pickup_flag(pickup, true).value_or(false) || !placed_pickup_flag(pickup).value_or(false)) {
            restore(*prior);
            return false;
        }
        apply_stock_pickup_visual(actor);
        actor->K2_DestroyActor(); // Stock fixed placements retain the picked marker after destruction.
        return true;
    }

    static constexpr std::wstring_view MarkingPickupClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MarkingItem.BP_GM_MarkingItem_C";

    /// Stock markers omit the parent destruction callback that normally removes a dropped record.
    static std::optional<bool> consume_marking_drop(AActor* actor, const Drop& drop) {
        if (!usable(actor) || actor->GetClassPrivate()->GetPathName() != MarkingPickupClass) return std::nullopt;
        const auto current = ground(actor, pickup_world(actor));
        if (!current || current->state != drop.state || current->index != drop.index || current->item != drop.item) return false;
        auto* remove = function(L"/Script/MadeInAbyss.MIAGimmickState:RemoveDroppedItemState", 1, 8);
        auto* index = remove ? scalar(remove, L"Index", L"IntProperty", sizeof(drop.index), remove->GetParmsSize()) : nullptr;
        if (!index || !drop.state->IsA(static_cast<UClass*>(remove->GetOuterPrivate()))) return false;
        const auto prior = hide(actor);
        if (!prior) return false;
        alignas(16) std::array<std::byte, 8> frame{};
        *index->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = drop.index;
        drop.state->ProcessEvent(remove, frame.data());
        if (dropped_id(drop.state, drop.index) != 0) {
            restore(*prior);
            return false;
        }
        apply_stock_pickup_visual(actor);
        actor->K2_DestroyActor();
        return true;
    }
