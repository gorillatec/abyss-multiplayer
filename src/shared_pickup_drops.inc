    /// The stock apple uses a separate class and native drop-state path from bait items.
    static constexpr auto DroppedAppleClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Apple.BP_GM_Apple_C";

    static constexpr std::wstring_view PickupDirectory = L"/Game/MadeInAbyss/Placeables/Gimmicks/";
    static constexpr std::wstring_view LureBase =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_LureItemBase.BP_GM_LureItemBase_C";
    static constexpr std::wstring_view TimedBase =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/SmokeCandleTorch/BP_GM_SmokeCandleTorchBase.BP_GM_SmokeCandleTorchBase_C";

    /// The pickup family determines which native data and interaction checks are required.
    enum class FloorFamily { none, ordinary, food, timed };

    /// Recognizes the exact authored package shape and the stock pickup parent classes.
    static FloorFamily floor_family(UClass* type) {
        const auto path = type->GetPathName();
        if (path == GroundClass || path == FecalClass || path == MarkingPickupClass) return FloorFamily::ordinary;
        const std::wstring_view full = path;
        if (!full.starts_with(PickupDirectory)) return FloorFamily::none;
        const auto relative = full.substr(PickupDirectory.size());
        const auto dot = relative.find(L'.');
        if (dot == std::wstring_view::npos) return FloorFamily::none;
        const auto package = relative.substr(0, dot);
        const auto slash = package.find(L'/');
        const auto leaf = slash == std::wstring_view::npos ? package : package.substr(slash + 1);
        const auto object = relative.substr(dot + 1);
        if (!leaf.starts_with(L"BP_GM_") || !object.starts_with(leaf) || object.substr(leaf.size()) != L"_C") {
            return FloorFamily::none;
        }
        auto* parent = type->GetSuperClass();
        if (!usable(parent)) return FloorFamily::none;
        const auto parent_path = parent->GetPathName();
        if (slash == std::wstring_view::npos && (path == LureBase || parent_path == LureBase)) return FloorFamily::food;

        constexpr std::wstring_view LightBallBase =
            L"/Game/MadeInAbyss/Placeables/Gimmicks/LightBall/BP_GM_LightBallBase.BP_GM_LightBallBase_C";
        constexpr std::wstring_view SmokeBase =
            L"/Game/MadeInAbyss/Placeables/Gimmicks/SmokeCandleTorch/BP_GM_SmokeCandleBase.BP_GM_SmokeCandleBase_C";
        constexpr std::wstring_view TorchBase =
            L"/Game/MadeInAbyss/Placeables/Gimmicks/SmokeCandleTorch/BP_GM_TorchBase.BP_GM_TorchBase_C";
        const auto directory = package.substr(0, slash);
        if (!(directory == L"LightBall" && parent_path == LightBallBase) &&
            !(directory == L"SmokeCandleTorch" && (parent_path == SmokeBase || parent_path == TorchBase))) {
            return FloorFamily::none;
        }
        auto* timed = parent->GetSuperClass();
        auto* ground = usable(timed) ? timed->GetSuperClass() : nullptr;
        return usable(ground) && timed->GetPathName() == TimedBase && ground->GetPathName() == GroundClass
            ? FloorFamily::timed : FloorFamily::none;
    }

    /// Verifies an exact soft class without resolving or loading the asset.
    static bool names_pickup_class(const FSoftObjectPtr& reference, std::wstring_view path) {
        const auto& asset = reference.ToSoftObjectPath();
        return asset.IsAsset() && asset.GetAssetPathName().ToString() == path;
    }

    /// Matches a live timed item to its exact native item-to-gimmick table row.
    static bool registered_timed_pickup(std::int32_t item, std::wstring_view path) {
        static std::unordered_map<std::int32_t, std::wstring> classes; // Copy class paths from the immutable stock table.
        static ULONGLONG next_lookup{};
        if (classes.empty()) {
            const auto now = game_time_ms();
            if (now < next_lookup) return false;
            next_lookup = now + 1000; // Retry a missing asset sparingly while the stock database starts.
            auto* object = find(L"/Game/MadeInAbyss/Core/Database/DT_GimmickItemBPInfo.DT_GimmickItemBPInfo");
            if (!usable(object) || object->GetClassPrivate()->GetPathName() != L"/Script/Engine.DataTable") return false;
            const auto* table = static_cast<UDataTable*>(object);
            auto* row_type = table->GetRowStruct().Get();
            if (!usable(row_type) || row_type->GetPathName() != L"/Script/MadeInAbyss.MIAGimmickItemBPInfo") return false;
            const auto width = row_type->GetStructureSize();
            auto* id = scalar(row_type, L"Id", L"IntProperty", sizeof(item), width);
            auto* blueprint = scalar(row_type, L"BP", L"SoftClassProperty", FSoftObjectPtr::StaticSize(), width);
            const auto& rows = table->GetRowMap();
            if (!id || !blueprint || rows.Num() <= 0 || rows.Num() > 256) return false;
            for (const auto& row : rows) {
                if (!row.Value) continue;
                const auto key = *id->ContainerPtrToValuePtr<std::int32_t>(row.Value);
                const auto& asset = blueprint->ContainerPtrToValuePtr<FSoftObjectPtr>(row.Value)->ToSoftObjectPath();
                if (key > 0 && row.Key.ToString() == L"ItemGimmickBP_" + std::to_wstring(key) && asset.IsAsset()) {
                    classes.try_emplace(key, asset.GetAssetPathName().ToString());
                }
            }
        }
        const auto registered = classes.find(item);
        return registered != classes.end() && registered->second == path;
    }

    /// Keeps active timed devices and their local stock effects out of the shareable floor path.
    static bool available_timed_pickup(AActor* actor) {
        const auto item = stock_number(actor, L"ItemId");
        if (!item || *item <= 0 || !stock_idle(actor) ||
            object_field(actor, L"InteractingCharacter") ||
            !registered_timed_pickup(*item, actor->GetClassPrivate()->GetPathName())) return false;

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

    /// Uses the stock game instance's food registry and the class defaults selected by that registry.
    static bool registered_food_pickup(AActor* actor, UWorld* world, std::int32_t item) {
        auto* type = actor->GetClassPrivate();
        const auto path = type->GetPathName();
        auto* defaults = type->GetClassDefaultObject().Get();
        if (!usable(defaults) || stock_number(defaults, L"LureItemID") != item ||
            stock_number(actor, L"LureItemID") != item || !ordinary_item(item)) return false;
        if (path == LureBase) return item == 3902; // Stock generic bait uses the first meat item's defaults.
        auto* game = object_field(world, L"OwningGameInstance");
        if (!game || game->GetClassPrivate()->GetPathName() !=
            L"/Game/MadeInAbyss/Core/GameModes/BP_MIAGameInstance.BP_MIAGameInstance_C") return false;
        auto* field = scalar(game, L"LureItemClasses", L"ArrayProperty", sizeof(FScriptArray),
                             game->GetClassPrivate()->GetPropertiesSize());
        auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        const auto stride = FSoftObjectPtr::StaticSize();
        if (!inner || stride <= 0 || inner->GetElementSize() != stride ||
            inner->GetClass().GetFName().ToString() != L"SoftClassProperty") return false;
        const auto* values = field->ContainerPtrToValuePtr<FScriptArray>(game);
        const auto* data = static_cast<const std::byte*>(values->GetData());
        if (!data || values->Num() <= 0 || values->Num() > 64) return false;
        for (int index = 0; index < values->Num(); ++index) {
            const auto* value = reinterpret_cast<const FSoftObjectPtr*>(data + index * stride);
            if (names_pickup_class(*value, path)) return true;
        }
        return false;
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
        if (object_field(actor, L"InteractingCharacter") || !stock_idle(actor)) return false;
        if (actor->GetClassPrivate()->GetPathName() == DroppedAppleClass) {
            auto* parent = actor->GetClassPrivate()->GetSuperClass();
            return usable(parent) && parent->GetPathName() ==
                L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Apple_Logic.BP_GM_Apple_Logic_C" &&
                stock_number(actor, L"ItemId") == 3901 && stock_number(actor, L"InteractionPhase") == 0 && apple_detached(actor);
        }
        return !enemy_flag(actor, L"bInAdvance").value_or(true);
    }
