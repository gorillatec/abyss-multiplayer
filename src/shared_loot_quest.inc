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
            !physical_pickup_class(actor->GetClassPrivate()->GetPathName()) || !actor->HasAnyFlags(RF_WasLoaded) ||
            !actor->GetPathName().starts_with(MapDirectory) || !enemy_flag(actor, L"bInAdvance").value_or(false) ||
            !available_light_ball_pickup(actor)) {
            return std::nullopt;
        }
        auto* instance = object_field(world, L"OwningGameInstance");
        auto* state = object_field(instance, L"GimmickState");
        const auto map = stock_number(instance, L"PlayMapNo");
        const auto index = stock_number(actor, L"GimmickIndex");
        const auto item = stock_number(actor, L"ItemId");
        // Retail GetPlacedItemState and SetPlacedItemState both reject index zero.
        if (!state || !map || *map <= 0 || !index || *index <= 0 || !item || *item <= 0) return std::nullopt;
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

public:
    /// Mirrors the stock item-obtained event after a verified grant to the possessed recipient.
    static bool apply_quest_receipt(AActor* player, std::uint32_t item) {
        if (!usable(player) || !item || item > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max())) return false;
        auto* controller = object_field(player, L"Controller");
        auto* instance = object_field(player->GetWorld(), L"OwningGameInstance");
        if (!instance || !controller || object_field(controller, L"Pawn") != player || !locally_controlled(controller)) return false;
        auto* get = function(L"/Script/Engine.SubsystemBlueprintLibrary:GetGameInstanceSubsystem", 3, 32, true);
        auto* library = find(L"/Script/Engine.Default__SubsystemBlueprintLibrary");
        auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAFlagManagerSubsystem"));
        auto* obtain = function(L"/Script/MadeInAbyss.MIAFlagManagerSubsystem:ObtainItemFlagOn", 1, 8);
        if (!get || !usable(library) || get->GetOuterPrivate() != library->GetClassPrivate() ||
            !usable(type) || !obtain || obtain->GetOuterPrivate() != type) return false;
        const auto size = get->GetParmsSize();
        auto* context = scalar(get, L"ContextObject", L"ObjectProperty", sizeof(UObject*), size);
        auto* requested = scalar(get, L"Class", L"ClassProperty", sizeof(UClass*), size);
        auto* result = scalar(get, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        auto* id = scalar(obtain, L"Id", L"IntProperty", sizeof(std::int32_t), obtain->GetParmsSize());
        if (!context || !requested || !result || !id) return false;
        alignas(16) std::array<std::byte, 32> frame{};
        *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = player;
        *requested->ContainerPtrToValuePtr<UClass*>(frame.data()) = type;
        library->ProcessEvent(get, frame.data());
        auto* flags = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        if (!usable(flags) || !flags->IsA(type) || flags->GetOuterPrivate() != instance) return false;
        alignas(16) std::array<std::byte, 8> receipt{};
        *id->ContainerPtrToValuePtr<std::int32_t>(receipt.data()) = static_cast<std::int32_t>(item);
        flags->ProcessEvent(obtain, receipt.data());
        return true;
    }

private:
    static constexpr std::wstring_view MarkingPickupClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MarkingItem.BP_GM_MarkingItem_C";

    /// Matches stock floor classes whose pickup and persistence paths were checked.
    static bool physical_pickup_class(std::wstring_view path) {
        if (path == GroundClass || path == FecalClass || path == MarkingPickupClass) return true;
        constexpr std::wstring_view root = L"/Game/MadeInAbyss/Placeables/Gimmicks/";
        if (!path.starts_with(root)) return false;
        const auto relative = path.substr(root.size());
        const auto dot = relative.find(L'.');
        if (dot == std::wstring_view::npos) return false;
        const auto package = relative.substr(0, dot);
        const auto slash = package.find_last_of(L'/');
        const auto leaf = slash == std::wstring_view::npos ? package : package.substr(slash + 1);
        const auto object = relative.substr(dot + 1);
        if (!object.starts_with(leaf) || object.substr(leaf.size()) != L"_C") return false;
        constexpr std::wstring_view allowed[] = {
            L"BP_GM_LureItemBase", L"BP_GM_BeastMeat", L"BP_GM_ChickenMeat", L"BP_GM_FishGut", L"BP_GM_FishMeat",
            L"BP_GM_HardMeat", L"BP_GM_InsectBody", L"BP_GM_LobsterMeat", L"BP_GM_SoftMeat", L"BP_GM_TailMeat",
            L"LightBall/BP_GM_3001LightBall", L"LightBall/BP_GM_3005LightBall", L"LightBall/BP_GM_3007LightBall",
            L"LightBall/BP_GM_3008LightBall", L"LightBall/BP_GM_3009LightBall",
            L"SmokeCandleTorch/BP_GM_4362SmokeCandle", L"SmokeCandleTorch/BP_GM_4363SmokeCandle",
            L"SmokeCandleTorch/BP_GM_4364Torch", L"SmokeCandleTorch/BP_GM_4365Torch",
        };
        return std::find(std::begin(allowed), std::end(allowed), package) != std::end(allowed);
    }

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
