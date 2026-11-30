    static constexpr auto AppleTreeClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_AppleTree.BP_GM_AppleTree_C";
    static constexpr auto AppleTreeLogic =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_AppleTree_Logic.BP_GM_AppleTree_Logic_C";
    static constexpr std::int32_t AppleItem = 3901; // Cooked BP_GM_Apple_Logic ItemId.
    static constexpr int AppleSockets = 5; // SocketApple1 through SocketApple5 on the stock tree.

    /// A living attached apple occupies one exact slot in a stock placed tree and its save record.
    struct TreeApple {
        AActor* tree{};
        UObject* state{};
        std::int32_t map_no{}, index{}, slot{};
    };

    /// Resolves only the loaded object in the original soft tree reference.
    static AActor* apple_tree(AActor* apple) {
        auto* property = apple->GetPropertyByNameInChain(L"ParentTree");
        auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
        auto* query = function(L"/Script/Engine.KismetSystemLibrary:Conv_SoftObjectReferenceToObject", 2, 96, true);
        if (!property || !usable(library) || !query || query->GetOuterPrivate() != library->GetClassPrivate()) return nullptr;
        const auto width = property->GetElementSize();
        if (width <= 0 || width > 64 || scalar(apple, L"ParentTree", L"SoftObjectProperty", width,
                                                apple->GetClassPrivate()->GetPropertiesSize()) != property) return nullptr;
        const auto size = query->GetParmsSize();
        auto* reference = scalar(query, L"SoftObject", L"SoftObjectProperty", width, size);
        auto* result = scalar(query, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        if (!reference || !result) return nullptr;
        alignas(16) std::array<std::byte, 96> frame{};
        reference->InitializeValue_InContainer(frame.data());
        reference->CopyCompleteValue(reference->ContainerPtrToValuePtr<void>(frame.data()),
                                     property->ContainerPtrToValuePtr<void>(apple));
        library->ProcessEvent(query, frame.data());
        auto* tree = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        reference->DestroyValue_InContainer(frame.data());
        return usable(tree) && tree->GetClassPrivate()->GetPathName() == AppleTreeClass ? static_cast<AActor*>(tree) : nullptr;
    }

    /// Reads the same five-slot native apple array used by SpawnApple and RemoveApple.
    static UObject* const* apple_slots(AActor* tree) {
        auto* owner = find(AppleTreeLogic);
        auto* array = scalar(tree, L"Apples", L"ArrayProperty", sizeof(FScriptArray),
                             tree->GetClassPrivate()->GetPropertiesSize());
        auto* element = array ? static_cast<FArrayProperty*>(array)->GetInner() : nullptr;
        if (!usable(owner) || !element || array->GetOwnerVariant().ToUObject() != owner ||
            element->GetClass().GetFName().ToString() != L"ObjectProperty" ||
            element->GetElementSize() != sizeof(UObject*) || element->GetArrayDim() != 1) return nullptr;
        const auto* slots = array->ContainerPtrToValuePtr<FScriptArray>(tree);
        return slots->Num() == AppleSockets && slots->Max() >= AppleSockets ?
            static_cast<UObject* const*>(slots->GetData()) : nullptr;
    }

    /// Distinguishes one idle, generated fruit from floor drops or scripted reward actors.
    static std::optional<TreeApple> tree_apple(AActor* apple, UWorld* world) {
        if (!usable(apple) || pickup_world(apple) != world || apple->HasAnyFlags(RF_WasLoaded) ||
            apple->GetClassPrivate()->GetPathName() != DroppedAppleClass || stock_number(apple, L"ItemId") != AppleItem ||
            stock_number(apple, L"GimmickIndex") != 0 || stock_number(apple, L"InteractionPhase") != 0 ||
            object_field(apple, L"InteractingCharacter") || !stock_idle(apple)) return std::nullopt;
        auto* tree = apple_tree(apple);
        if (!tree || pickup_world(tree) != world || !tree->HasAnyFlags(RF_WasLoaded)) return std::nullopt;
        const auto world_path = world->GetPathName();
        const auto parent = world_path.rfind(L'/');
        const auto path = tree->GetPathName();
        if (!world_path.starts_with(MapDirectory) || parent == std::wstring::npos ||
            !path.starts_with(std::wstring_view(world_path).substr(0, parent + 1)) ||
            path.find(L":PersistentLevel.") == std::wstring::npos) return std::nullopt;
        const auto* slots = apple_slots(tree);
        if (!slots) return std::nullopt;
        const auto* end = slots + AppleSockets;
        const auto* found = std::find(slots, end, apple);
        if (found == end || std::find(found + 1, end, apple) != end) return std::nullopt;
        auto* game = object_field(world, L"OwningGameInstance");
        auto* state = object_field(game, L"GimmickState");
        const auto index = stock_number(tree, L"GimmickIndex");
        const auto map = stock_number(game, L"PlayMapNo");
        if (!index || *index < 0 || !map || *map <= 0 || !state) return std::nullopt;
        return TreeApple{tree, state, *map, *index, static_cast<std::int32_t>(found - slots)};
    }

    /// Reads the stock persistent slot to verify both availability and the completed native commit.
    static std::optional<bool> saved_apple(const TreeApple& apple) {
        auto* call = function(L"/Script/MadeInAbyss.MIAGimmickState:GetAppleTreeState", 4, 48);
        if (!usable(apple.state) || !call || !apple.state->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return std::nullopt;
        const auto size = call->GetParmsSize();
        auto* map = scalar(call, L"MapNo", L"IntProperty", sizeof(apple.map_no), size);
        auto* index = scalar(call, L"Index", L"IntProperty", sizeof(apple.index), size);
        auto* found = static_cast<FBoolProperty*>(scalar(call, L"bFound", L"BoolProperty", 1, size));
        auto* exists = scalar(call, L"AppleExists", L"ArrayProperty", sizeof(FScriptArray), size);
        auto* item = exists ? static_cast<FArrayProperty*>(exists)->GetInner() : nullptr;
        if (!map || !index || !found || !item || item->GetClass().GetFName().ToString() != L"BoolProperty" ||
            item->GetElementSize() != 1 || item->GetArrayDim() != 1) return std::nullopt;
        alignas(16) std::array<std::byte, 48> frame{};
        *map->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = apple.map_no;
        *index->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = apple.index;
        exists->InitializeValue_InContainer(frame.data());
        apple.state->ProcessEvent(call, frame.data());
        auto* list = exists->ContainerPtrToValuePtr<FScriptArray>(frame.data());
        const auto* values = static_cast<const std::byte*>(list->GetData());
        std::optional<bool> result;
        if (found->GetPropertyValueInContainer(frame.data()) && values && list->Num() == AppleSockets &&
            list->Max() >= AppleSockets && apple.slot >= 0 && apple.slot < AppleSockets) {
            result = static_cast<FBoolProperty*>(item)->GetPropertyValue(values + apple.slot);
        }
        exists->DestroyValue_InContainer(frame.data());
        return result;
    }

    /// Finalizes only the stock tree slot. The existing grant path gives the claimant the apple.
    static bool consume_tree_apple(AActor* apple, const TreeApple& state) {
        auto* detach = apple->GetFunctionByNameInChain(L"DetachFromTree");
        auto* expected = find(L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Apple_Logic.BP_GM_Apple_Logic_C:DetachFromTree");
        if (!usable(detach) || detach != expected || detach->GetNumParms() != 1 || detach->GetParmsSize() > 8 ||
            saved_apple(state) != true) return false;
        auto* result = static_cast<FBoolProperty*>(scalar(detach, L"Detached", L"BoolProperty", 1, detach->GetParmsSize()));
        if (!result) return false;
        const auto prior = hide(apple);
        if (!prior) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        apple->ProcessEvent(detach, frame.data());
        const auto* slots = usable(state.tree) ? apple_slots(state.tree) : nullptr;
        if (!result->GetPropertyValueInContainer(frame.data()) || !slots || slots[state.slot] ||
            !apple_detached(apple) || saved_apple(state) != false) {
            restore(*prior);
            return false;
        }
        apply_stock_pickup_visual(apple);
        apple->K2_DestroyActor(); // Index zero is the attached-apple path and owns no dropped-item record.
        return true;
    }
