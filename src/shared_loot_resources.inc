    /// One ordinary gathering placement owned by the currently loaded game's stock state.
    struct Gather {
        UObject* state{}; // The current game instance owns the stock gathering records.
        std::int32_t map{}, index{}, item{}; // Authored save keys and inventory item.
        bool survey{}; // The stock node counts this successful gather toward a survey.
    };

    /// Uses the same map and index fields as the shipped gathering Blueprint.
    static std::optional<std::int32_t> collecting_state(UObject* owner, std::int32_t map_no, std::int32_t placement,
                                                       bool consume = false) {
        auto* call = function(consume ? L"/Script/MadeInAbyss.MIAGimmickState:SetCollectingState" :
            L"/Script/MadeInAbyss.MIAGimmickState:GetCollectingState", 3, 16);
        if (!usable(owner) || !call || !owner->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) {
            return std::nullopt;
        }
        const auto size = call->GetParmsSize();
        auto* map = scalar(call, L"MapNo", L"IntProperty", sizeof(map_no), size);
        auto* index = scalar(call, L"Index", L"IntProperty", sizeof(placement), size);
        auto* value = scalar(call, L"CollectingState", L"IntProperty", sizeof(std::int32_t), size);
        if (!map || !index || !value) return std::nullopt;

        alignas(16) std::array<std::byte, 16> frame{};
        *map->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = map_no;
        *index->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = placement;
        auto* state = value->ContainerPtrToValuePtr<std::int32_t>(frame.data());
        if (consume) *state = 1; // This is the stock completed state.
        owner->ProcessEvent(call, frame.data());
        return *state;
    }

    /// Uses the shared stock collecting record for a regular gather site.
    static std::optional<std::int32_t> gathering_state(const Gather& resource, bool consume = false) {
        return collecting_state(resource.state, resource.map, resource.index, consume);
    }

    static constexpr auto ExplorerPackClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_BackpackOfExplorer.BP_GM_BackpackOfExplorer_C";
    static constexpr auto ExplorerPackLogic =
        L"/Game/MadeInAbyss/Maps/Gimmicks/041/Blueprints/BP_BackpackOfExplorerLogic.BP_BackpackOfExplorerLogic_C";

    /// Classifies loaded actors without searching for a Blueprint that may be absent from this map.
    static bool explorer_pack_name(UClass* type) {
        static const FName pack_name(L"BP_GM_BackpackOfExplorer_C", FNAME_Add);
        return type && type->GetNamePrivate() == pack_name;
    }

    /// A verified authored explorer bag and its current native reward and interaction data.
    struct ExplorerPack {
        UObject* state{}; // The host game's native CollectingState owner.
        std::int32_t map{}, index{}, floor{}, count{}; // Persisted placement and stock reward arguments.
        UObject* mesh{}; // Owned BackpackMeshLogic of the exact cooked bag.
        UObject* interaction{}; // Owned stock sphere used to measure the pickup's reach.
    };

    /// Recognizes a numbered stock gimmick placement with the expected actor name.
    static bool stock_gimmick_placement(std::wstring_view path, std::int32_t map, std::wstring_view name,
                                        bool numbered_name = false) {
        if (map < 1 || map > 99 || !path.starts_with(MapDirectory)) return false;
        const auto tail = path.substr(std::wstring_view(MapDirectory).size());
        const wchar_t tens = L'0' + static_cast<wchar_t>(map / 10);
        const wchar_t ones = L'0' + static_cast<wchar_t>(map % 10);
        if (tail.size() < 20 || tail[0] != tens || tail[1] != ones || tail[2] != L'/' ||
            tail[3] != L'M' || tail[4] != tens || tail[5] != ones) return false;
        const auto dot = tail.find(L'.', 6);
        constexpr std::wstring_view Level = L":PersistentLevel.";
        const auto level = tail.find(Level, 6);
        if (dot == std::wstring_view::npos || level == std::wstring_view::npos || dot >= level) return false;
        const auto package = tail.substr(3, dot - 3);
        const auto package_suffix = package.substr(3);
        const bool gimmick = package_suffix == L"_Gimmick" ||
            (package_suffix.size() == 9 && package_suffix[0] >= L'A' && package_suffix[0] <= L'Z' &&
             package_suffix.substr(1) == L"_Gimmick");
        const auto actor = tail.substr(level + Level.size());
        if (!actor.starts_with(name)) return false;
        const auto instance = actor.substr(name.size());
        if (numbered_name && (instance.empty() || instance.front() < L'0' || instance.front() > L'9')) return false;
        const auto suffix = instance.find_first_not_of(L"0123456789");
        const bool numbered = suffix == std::wstring_view::npos ||
            (instance[suffix] == L'_' && suffix + 1 < instance.size() &&
             instance.substr(suffix + 1).find_first_not_of(L"0123456789") == std::wstring_view::npos);
        return gimmick && numbered && tail.substr(dot + 1, level - dot - 1) == package;
    }

    /// Resolves stock authored bag geometry and the reward arguments without opening the backpack.
    static std::optional<ExplorerPack> explorer_pack(AActor* actor, UWorld* world, bool require_available = true) {
        if (!usable(actor)) return std::nullopt;
        auto* type = actor->GetClassPrivate();
        if (!explorer_pack_name(type) || type->GetPathName() != ExplorerPackClass) return std::nullopt;
        auto* parent = type->GetSuperClass();
        if (!usable(world) || pickup_world(actor) != world || !actor->HasAnyFlags(RF_WasLoaded) ||
            !usable(parent) || parent->GetPathName() != ExplorerPackLogic) {
            return std::nullopt;
        }
        auto* game = object_field(world, L"OwningGameInstance");
        const auto map = stock_number(game, L"PlayMapNo");
        if (!map || !stock_gimmick_placement(actor->GetPathName(), *map, L"BP_GM_BackpackOfExplorer") ||
            stock_number(actor, L"GimmickId") != 41) return std::nullopt;
        const auto index = stock_number(actor, L"GimmickIndex");
        const auto count = stock_number(actor, L"ItemNum");
        auto* reward = scalar(actor, L"RewardKind", L"EnumProperty", 1, actor->GetClassPrivate()->GetPropertiesSize());
        if (!reward) reward = scalar(actor, L"RewardKind", L"ByteProperty", 1, actor->GetClassPrivate()->GetPropertiesSize());
        constexpr std::uint8_t ExplorerReward = 1; // Stock EDefeatRewardKind::DRK_Explorer.
        if (!index || *index <= 0 || !count || *count <= 0 || *count > static_cast<int>(MaxLootStacks) || !reward ||
            *reward->ContainerPtrToValuePtr<std::uint8_t>(actor) != ExplorerReward) return std::nullopt;
        auto* mesh = object_field(actor, L"BackpackMeshLogic");
        auto* collision = object_field(actor, L"InteractionCollisionLogic");
        auto* mesh_type = static_cast<UClass*>(find(L"/Script/Engine.StaticMeshComponent"));
        auto* collision_type = static_cast<UClass*>(find(L"/Script/Engine.SphereComponent"));
        if (!usable(mesh_type) || !mesh || !mesh->IsA(mesh_type) || mesh->GetOuterPrivate() != actor ||
            mesh_path(mesh, L"StaticMesh") != StockExplorerPackMesh || !usable(collision_type) || !collision ||
            !collision->IsA(collision_type) || collision->GetOuterPrivate() != actor) return std::nullopt;
        auto* state = object_field(game, L"GimmickState");
        auto* stage = function(L"/Script/MadeInAbyss.MIAGameInstance:GetStageFloorNo", 1, 8);
        auto* result = stage ? scalar(stage, L"ReturnValue", L"IntProperty", sizeof(std::int32_t), stage->GetParmsSize()) : nullptr;
        if (!state || !result || !game->IsA(static_cast<UClass*>(stage->GetOuterPrivate()))) return std::nullopt;
        alignas(8) std::array<std::byte, 8> floor_frame{};
        game->ProcessEvent(stage, floor_frame.data());
        const auto floor = *result->ContainerPtrToValuePtr<std::int32_t>(floor_frame.data());
        const auto prior = collecting_state(state, *map, *index);
        if (floor < 0 || floor > 10 || !prior || *prior < -1 ||
            (require_available && (*prior > 0 || !stock_idle(actor) || object_field(actor, L"InteractingCharacter") ||
                                   !interactable(actor) || !visible_part(mesh)))) return std::nullopt;
        return ExplorerPack{state, *map, *index, floor, *count, mesh, collision};
    }

    /// Includes other stock collecting actors that can own the same native record as an explorer bag.
    static std::optional<std::int32_t> collecting_slot(AActor* actor) {
        auto* type = actor->GetClassPrivate();
        if (!(explorer_pack_name(type) && type->GetPathName() == ExplorerPackClass) && !gathering_class(type)) return std::nullopt;
        const auto slot = stock_number(actor, L"GimmickIndex");
        return slot && *slot > 0 ? slot : std::nullopt;
    }

    /// Refuses to commit an explorer record claimed by a second loaded stock collecting actor.
    static bool unique_explorer_pickup(AActor* player, AActor* bag, UWorld* world, std::int32_t index) {
        bool unique = true;
        const bool checked = for_each_stock_actor(player, world, GimmickClass, [&](AActor* actor) {
            if (unique && actor != bag && collecting_slot(actor) == index) unique = false;
        }, pickup_world);
        return checked && unique;
    }

    /// Rolls exactly the stock explorer reward on the host. The caller keeps this result across claim retries.
    static std::optional<std::vector<LootStack>> explorer_rewards(const ExplorerPack& pack) {
        auto* library = find(L"/Script/MadeInAbyss.Default__MIADatabaseFunctionLibrary");
        auto* call = function(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetDefeatRewardItemList", 4, 32, true);
        if (!usable(library) || !call || call->GetOuterPrivate() != library->GetClassPrivate()) return std::nullopt;
        const auto size = call->GetParmsSize();
        auto* kind = scalar(call, L"Kind", L"EnumProperty", 1, size);
        if (!kind) kind = scalar(call, L"Kind", L"ByteProperty", 1, size);
        auto* floor = scalar(call, L"Floor", L"IntProperty", sizeof(pack.floor), size);
        auto* count = scalar(call, L"Num", L"IntProperty", sizeof(pack.count), size);
        auto* out = scalar(call, L"ReturnValue", L"ArrayProperty", sizeof(FScriptArray), size);
        auto* inner = out ? static_cast<FArrayProperty*>(out)->GetInner() : nullptr;
        constexpr std::size_t ItemStride = 16; // Installed FMIAItem has Id, Num, Work and private padding.
        if (!kind || !floor || !count || !inner || inner->GetClass().GetFName().ToString() != L"StructProperty" ||
            inner->GetElementSize() != ItemStride) return std::nullopt;
        auto* item = static_cast<FStructProperty*>(inner)->GetStruct().Get();
        if (!usable(item) || item->GetPathName() != L"/Script/MadeInAbyss.MIAItem" || item->GetStructureSize() != ItemStride) {
            return std::nullopt;
        }
        auto* id = scalar(item, L"Id", L"IntProperty", 4, ItemStride);
        auto* quantity = scalar(item, L"Num", L"IntProperty", 4, ItemStride);
        auto* work = scalar(item, L"Work", L"IntProperty", 4, ItemStride);
        if (!id || !quantity || !work) return std::nullopt;
        alignas(16) std::array<std::byte, 32> frame{};
        *kind->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 1; // DRK_Explorer.
        *floor->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = pack.floor;
        *count->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = pack.count;
        library->ProcessEvent(call, frame.data());
        const auto clear = [](FScriptArray* array) { array->Empty(0, ItemStride, alignof(std::int32_t)); };
        const std::unique_ptr<FScriptArray, decltype(clear)> items(out->ContainerPtrToValuePtr<FScriptArray>(frame.data()), clear);
        auto* entries = static_cast<std::byte*>(items->GetData());
        if (!entries || items->Num() <= 0 || items->Num() > static_cast<int>(MaxLootStacks)) return std::nullopt;
        std::vector<LootStack> reward;
        reward.reserve(items->Num());
        for (int index = 0; index < items->Num(); ++index) {
            auto* entry = entries + index * ItemStride;
            const auto item_id = *id->ContainerPtrToValuePtr<std::int32_t>(entry);
            const auto amount = *quantity->ContainerPtrToValuePtr<std::int32_t>(entry);
            const auto uses = *work->ContainerPtrToValuePtr<std::int32_t>(entry);
            if (!ordinary_item(item_id) || amount <= 0 || amount > 1000 || uses < -1) return std::nullopt;
            reward.push_back({static_cast<std::uint32_t>(item_id), static_cast<std::uint32_t>(amount), uses});
        }
        return reward;
    }

    /// Commits the stock collecting flag and starts the bag's visual-only retirement.
    static bool consume_explorer_pack(AActor* actor, const ExplorerPack& pack) {
        const auto current = usable(actor) ? explorer_pack(actor, pickup_world(actor)) : std::nullopt;
        if (!current || current->state != pack.state || current->map != pack.map || current->index != pack.index ||
            current->floor != pack.floor || current->count != pack.count || current->mesh != pack.mesh ||
            current->interaction != pack.interaction) return false;
        auto* enabled = static_cast<FBoolProperty*>(scalar(actor, L"bInteractable", L"BoolProperty", 1,
            actor->GetClassPrivate()->GetPropertiesSize()));
        if (!enabled || !collecting_state(pack.state, pack.map, pack.index, true) ||
            collecting_state(pack.state, pack.map, pack.index) != 1) return false;
        enabled->SetPropertyValueInContainer(actor, false);
        actor->SetActorEnableCollision(false);
        auto* timeline = object_field(actor, L"Timeline_FadeOut");
        auto* play = function(L"/Script/Engine.TimelineComponent:PlayFromStart", 0, 0);
        if (timeline && timeline->GetOuterPrivate() == actor && play && timeline->IsA(static_cast<UClass*>(play->GetOuterPrivate())) &&
            object_field(actor, L"MackpackMeshMaterial") && object_field(actor, L"MackpackMeshMaterial1") &&
            object_field(actor, L"MackpackMeshMaterial2")) {
            timeline->ProcessEvent(play, nullptr); // Timeline callbacks affect materials and then destroy, never award items.
        } else {
            actor->SetActorHiddenInGame(true);
            actor->K2_DestroyActor();
        }
        return true;
    }

    /// Returns the authored visible gathering mesh rather than an arbitrary component.
    static UObject* gather_mesh(AActor* actor) {
        auto* mesh = object_field(actor, L"MeshBefore");
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.StaticMeshComponent"));
        return mesh && usable(type) && mesh->IsA(type) && object_field(mesh, L"StaticMesh") ? mesh : nullptr;
    }

    static constexpr auto GatheringClass = L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickCollecting.BP_GimmickCollecting_C";
    static constexpr auto BaitGatheringClass =
        L"/Game/MadeInAbyss/Core/Gimmicks/BP_GM_ItemCollectingBaitBase.BP_GM_ItemCollectingBaitBase_C";
    static constexpr auto GatherMarkerComponent = L"/Script/Engine.ParticleSystemComponent";

public:
    /// Matches the regular stock gathering Blueprints and their audited bait-only subclass.
    static bool gathering_class(UClass* type) {
        if (!type) return false;
        auto* base = type->GetSuperClass();
        if (!base) return false;
        static const FName gather_name(L"BP_GimmickCollecting_C", FNAME_Add);
        static const FName bait_name(L"BP_GM_ItemCollectingBaitBase_C", FNAME_Add);
        const auto base_name = base->GetNamePrivate();
        const bool regular = base_name == gather_name;
        if (!regular && base_name != bait_name) return false;
        if (!usable(type) || !usable(base)) return false;
        if (regular) {
            if (base->GetPathName() != GatheringClass) return false;
        } else {
            auto* parent = base->GetSuperClass();
            if (base->GetPathName() != BaitGatheringClass || !usable(parent) || parent->GetPathName() != GatheringClass) return false;
        }
        constexpr std::wstring_view Prefix = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_ItemCollecting";
        const auto path = type->GetPathName();
        const std::wstring_view exact = path;
        if (!exact.starts_with(Prefix)) return false;
        const auto suffix = exact.substr(Prefix.size());
        constexpr std::wstring_view ClassPrefix = L".BP_GM_ItemCollecting";
        if (suffix.size() != 3 + ClassPrefix.size() + 3 + 2 || suffix.substr(3, ClassPrefix.size()) != ClassPrefix ||
            suffix.substr(0, 3).find_first_not_of(L"0123456789") != std::wstring_view::npos ||
            suffix.substr(3 + ClassPrefix.size(), 3) != suffix.substr(0, 3) || !suffix.ends_with(L"_C")) return false;
        const auto number = suffix.substr(0, 3);
        return regular || number == L"047" || number == L"067" || number == L"068" || number == L"069";
    }

    /// Uses the most-derived authored collection marker, with the base template inherited when absent.
    static UObject* gather_sparkle_template(UClass* type) {
        auto* component_type = find(GatherMarkerComponent);
        if (!usable(component_type) || !gathering_class(type)) return nullptr;
        for (int depth = 0; depth < 3 && usable(type); ++depth, type = type->GetSuperClass()) {
            const auto path = type->GetPathName();
            auto* marker = find((path + L":PS_CollectionPoint_GEN_VARIABLE").c_str());
            if (marker) {
                return usable(marker) && marker->GetOuterPrivate() == type && marker->GetClassPrivate() == component_type
                    ? marker : nullptr;
            }
            if (path == GatheringClass) break;
        }
        return nullptr;
    }

private:
    /// Accepts a live marker only when its class template reproduces its real stock Cascade parameters.
    static bool stock_gather_sparkle_parameters(AActor* actor, UObject* marker, UObject* asset) {
        auto* type = marker->GetClassPrivate();
        if (asset->GetClassPrivate() != find(L"/Script/Engine.ParticleSystem")) return false;
        const auto path = item_name(asset->GetPathName());
        constexpr std::string_view Directory = "/Game/MadeInAbyss/Effects/Map/Gimmick/CollectionPoint/";
        if (!path.starts_with(Directory)) return false;
        const auto leaf = std::string_view(path).substr(Directory.size());
        if (leaf != "PS_Collection_Point.PS_Collection_Point" && leaf != "PS_Collection_PointGrass.PS_Collection_PointGrass" &&
            path != StockBaitMarker) return false;
        auto* stock = gather_sparkle_template(actor->GetClassPrivate());
        if (!stock || object_field(stock, L"Template") != asset) return false;
        auto* parameters = scalar(marker, L"InstanceParameters", L"ArrayProperty", sizeof(FScriptArray), type->GetPropertiesSize());
        auto* inner = parameters ? static_cast<FArrayProperty*>(parameters)->GetInner() : nullptr;
        auto* row = inner && inner->GetClass().GetFName().ToString() == L"StructProperty" ?
            static_cast<FStructProperty*>(inner)->GetStruct().Get() : nullptr;
        if (!usable(row) || row->GetPathName() != L"/Script/Engine.ParticleSysParam" ||
            parameters->GetOwnerVariant().ToUObject() != type) return false;
        auto* cull = scalar(marker, L"LDMaxDrawDistance", L"FloatProperty", sizeof(float), type->GetPropertiesSize());
        if (!cull || !FProperty::VTableLayoutMap.contains(L"Identical") ||
            !cull->Identical_InContainer(marker, stock)) return false;
        const auto* values = parameters->ContainerPtrToValuePtr<FScriptArray>(marker);
        return values->Num() > 0 && values->Num() <= 32 && values->Max() >= values->Num() && values->GetData() &&
            parameters->Identical_InContainer(marker, stock);
    }

    /// Captures one stable marker attachment relative to the unit-scale stock mesh replica.
    static void refresh_gather_sparkle(AActor* actor, Source& source, ULONGLONG now) {
        auto* marker = gather_part(actor, 2);
        auto* asset = object_field(marker, L"Template");
        if (!marker || !asset || enemy_flag(actor, L"bHidden") != false || !visible_part(marker) ||
            gather_timeline_flag(marker, L"/Script/Engine.ActorComponent:IsActive") != true) {
            source.visual.sparkle.reset();
            source.sparkle_component = {};
            source.sparkle_asset = {};
            source.next_sparkle_attempt = 0;
            return;
        }
        if (source.sparkle_component.matches(marker) && source.sparkle_asset.matches(asset) &&
            (source.visual.sparkle || now < source.next_sparkle_attempt)) return;
        source.sparkle_component = EffectIdentity(marker);
        source.sparkle_asset = EffectIdentity(asset);
        source.visual.sparkle.reset();
        source.next_sparkle_attempt = now + 1000;
        if (!stock_gather_sparkle_parameters(actor, marker, asset)) return;

        auto* mesh = gather_part(actor, 0);
        if (!mesh || !object_field(mesh, L"StaticMesh")) return; // Particle-only bait keeps its own roster kind.
        const auto name = actor->GetClassPrivate()->GetNamePrivate().ToString();
        constexpr std::wstring_view Stem = L"BP_GM_ItemCollecting";
        GatherSparkle sparkle;
        for (const auto digit : std::wstring_view(name).substr(Stem.size(), 3)) {
            sparkle.blueprint = static_cast<std::uint16_t>(sparkle.blueprint * 10 + (digit - L'0'));
        }
        std::array<float, 3> mesh_scale{};
        if (!component_offset(marker, mesh, FName{}, sparkle) ||
            !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentScale", mesh_scale)) return;
        for (std::size_t axis = 0; axis < mesh_scale.size(); ++axis) {
            sparkle.location[axis] *= mesh_scale[axis];
            sparkle.scale[axis] *= mesh_scale[axis];
        }
        if (valid_gather_sparkle(sparkle)) source.visual.sparkle = sparkle;
    }

    /// Some stock bait nodes are visible only through their authored collection-point emitter.
    static UObject* gather_marker(AActor* actor) {
        auto* bait = find(BaitGatheringClass);
        auto* type = actor->GetClassPrivate();
        if (!usable(bait) || type->GetSuperClass() != bait || !gathering_class(type)) return nullptr;
        auto* component = object_field(actor, L"PS_CollectionPoint");
        auto* component_type = static_cast<UClass*>(find(GatherMarkerComponent));
        auto* particle = object_field(component, L"Template");
        return usable(component_type) && component && component->IsA(component_type) &&
            component->GetOuterPrivate() == actor && particle &&
            item_name(particle->GetPathName()) == StockBaitMarker ? component : nullptr;
    }

    /// Uses only the stock game instance that owns this world's survey counters.
    static UFunction* stock_survey_method(UObject* game) {
        auto* call = function(L"/Script/MadeInAbyss.MIAGameInstance:SetQuestSurveyCountup", 0, 8);
        return call && usable(game) && game->IsA(static_cast<UClass*>(call->GetOuterPrivate())) ? call : nullptr;
    }

    /// Keeps important rewards and dynamic scripted lookalikes outside the ordinary resource path.
    static std::optional<Gather> gather(AActor* actor, UWorld* world, bool require_available = true) {
        if (!usable(actor) || !gathering_class(actor->GetClassPrivate()) || !usable(world) || pickup_world(actor) != world ||
            stock_number(actor, L"LureItemID") != 0 ||
            stock_number(actor, L"EventNo") != 0 || !enemy_flag(actor, L"bAddible").value_or(false)) return std::nullopt;
        const auto survey = enemy_flag(actor, L"bSurveyCountup");
        if (!survey || (*survey && (!actor->HasAnyFlags(RF_WasLoaded) ||
                                    !actor->GetPathName().starts_with(MapDirectory)))) return std::nullopt;
        auto* game = object_field(world, L"OwningGameInstance");
        auto* state = object_field(game, L"GimmickState");
        auto* state_type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAGimmickState"));
        const auto map = stock_number(game, L"PlayMapNo");
        const auto index = stock_number(actor, L"GimmickIndex");
        const auto item = stock_number(actor, L"ItemId");
        auto* visual = gather_mesh(actor);
        if (!visual) visual = gather_marker(actor);
        if (!state || !usable(state_type) || !state->IsA(state_type) || !map || *map <= 0 ||
            !index || *index <= 0 || !item || !ordinary_item(*item) || !visual) return std::nullopt;

        const Gather resource{state, *map, *index, *item, *survey};
        if (require_available) {
            const auto collected = gathering_state(resource);
            // The stock manager uses -1 for an unselected placement and positive values for consumption.
            if (collected != 0 || object_field(actor, L"InteractingCharacter") ||
                !interactable(actor)) return std::nullopt;
        }
        return resource;
    }

    /// The audited bait subclasses also use collecting records, even without an after mesh.
    static std::uint64_t spent_gather_placement(AActor* actor, const Gather& node) {
        if (!actor->HasAnyFlags(RF_WasLoaded) || !gathering_class(actor->GetClassPrivate())) return 0;
        // The map editor renumbers authored copies independently of the concrete stock class suffix.
        return stock_gimmick_placement(actor->GetPathName(), node.map, L"BP_GM_ItemCollecting", true)
            ? gather_placement_key(node.index, node.item) : 0;
    }

    /// Resolves a stock visual-only Blueprint entry point with no parameters.
    static UFunction* gather_visual_event(UObject* target, UObject* owner, const wchar_t* path) {
        auto* entry = find(path);
        if (!usable(target) || !usable(owner) || !target->IsA(static_cast<UClass*>(owner)) ||
            !usable(entry) || !entry->IsA<UFunction>()) return nullptr;
        auto* event = static_cast<UFunction*>(entry);
        return event->GetOuterPrivate() == owner && !event->HasAnyFunctionFlags(FUNC_Native | FUNC_Static) &&
            event->GetNumParms() == 0 && event->GetParmsSize() == 0 ? event : nullptr;
    }

    /// Resolves the same two visual-only stock calls for local presentation and host commits.
    static std::array<UFunction*, 2> gather_fade_events(AActor* actor) {
        auto* owner = find(GatheringClass);
        return {
            gather_visual_event(actor, owner,
                L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickCollecting.BP_GimmickCollecting_C:MeshBeforeFadeOut"),
            gather_visual_event(actor, owner,
                L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickCollecting.BP_GimmickCollecting_C:MeshAfterFadeIn")
        };
    }

    /// Commits the host's native record before awarding the stock base quantity to the guest.
    static bool consume_gather(AActor* actor, const Gather& resource) {
        const auto current = usable(actor) ? gather(actor, pickup_world(actor)) : std::nullopt;
        if (!current || current->state != resource.state || current->map != resource.map ||
            current->index != resource.index || current->item != resource.item || current->survey != resource.survey) return false;
        const auto [fade_before, fade_after] = gather_fade_events(actor);
        auto* enabled = scalar(actor, L"bInteractable", L"BoolProperty", 1, actor->GetClassPrivate()->GetPropertiesSize());
        if (!fade_before || !fade_after || !enabled || !gathering_state(resource, true) || gathering_state(resource) != 1) return false;
        static_cast<FBoolProperty*>(enabled)->SetPropertyValueInContainer(actor, false);
        actor->ProcessEvent(fade_before, nullptr);
        actor->ProcessEvent(fade_after, nullptr);
        auto* help = object_field(actor, L"ActionHelp");
        auto* help_type = find(L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickActionHelpComponent.BP_GimmickActionHelpComponent_C");
        if (auto* hide_help = gather_visual_event(help, help_type,
                L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickActionHelpComponent.BP_GimmickActionHelpComponent_C:HideHelp");
            hide_help && help->GetOuterPrivate() == actor) {
            help->ProcessEvent(hide_help, nullptr);
        }
        auto* collision = object_field(actor, L"InteractionCollision");
        if (auto* disable = function(L"/Script/Engine.PrimitiveComponent:SetCollisionEnabled", 1, 8);
            collision && disable && collision->IsA(static_cast<UClass*>(disable->GetOuterPrivate()))) {
            const auto size = disable->GetParmsSize();
            if (scalar(disable, L"NewType", L"EnumProperty", 1, size) ||
                scalar(disable, L"NewType", L"ByteProperty", 1, size)) {
                alignas(16) std::array<std::byte, 8> frame{}; // NoCollision, as in the completed Blueprint.
                collision->ProcessEvent(disable, frame.data());
            }
        }
        auto* marker = scalar(actor, L"PS_CollectionPoint", L"ObjectProperty", sizeof(UObject*),
                              actor->GetClassPrivate()->GetPropertiesSize());
        auto** marker_slot = marker ? marker->ContainerPtrToValuePtr<UObject*>(actor) : nullptr;
        auto* particles = marker_slot ? *marker_slot : nullptr;
        if (auto* stop = function(L"/Script/Engine.ActorComponent:Deactivate", 0, 8);
            usable(particles) && stop && particles->GetOuterPrivate() == actor &&
            particles->IsA(static_cast<UClass*>(stop->GetOuterPrivate()))) {
            particles->ProcessEvent(stop, nullptr);
            if (*marker_slot == particles) *marker_slot = nullptr;
        }
        return true;
    }

public:
    /// Applies one verified remote gathering completion on the collecting player's stock journal.
    static bool gather_survey_receipt(AActor* player, bool apply) {
        if (!usable(player)) return false;
        auto* controller = object_field(player, L"Controller");
        if (!controller || object_field(controller, L"Pawn") != player || !locally_controlled(controller)) return false;
        auto* game = object_field(player->GetWorld(), L"OwningGameInstance");
        auto* survey = stock_survey_method(game);
        if (!survey) return false;
        if (apply) game->ProcessEvent(survey, nullptr);
        return true;
    }

private:
    /// A stock mining node is addressed by its authored current-map index.
    struct MiningNode {
        std::int32_t index{}, map{}; // Stable stock placement index and owning save map.
        std::int32_t hits{}, item{}, terminal_count{}; // Exact saved state and authored final stage.
        bool depleted{}; // Read from the native persistent hit count, never inferred from motion.
        bool minigame{}; // The newer stock Blueprint uses an explicit save map.
        bool crystal{}; // The exact legacy crystal authors null entries as broken stages.
        UObject* state{}; // Native state owned by the current game instance.
        UObject* rock{}; // Stock mesh component altered by a completed mining interaction.
        UObject* interaction{}; // Stock collision component used to enter mining.
        const FScriptArray* stages{}; // Authored mesh stages for this game-thread operation.
        UObject* marker{}; // Optional stock particle marker owned by the rock.
        bool local_slot{}; // This placement has no exclusive native mining record.
    };

    static constexpr int VisitMineBit = 0x4000; // Above every retail deposit ID, below the glass mask.

    /// Water Crystals 2 A leaves 43 MiningPointIndex values unset. Goblets B shares index 7
    /// with its common level. Give these actors a distinct presentation key for this visit only.
    static int local_mine_slot(AActor* actor, UWorld* world, int index) {
        if ((index != 0 && index != 7) || !native_server_save.active()) return 0;
        auto* game = object_field(world, L"OwningGameInstance");
        if (!game || game != native_server_save.instance() || player_campaign(world) != Campaign::deep) return 0;
        const auto key = stock_number(actor, L"GimmickIndex").value_or(0);
        const auto path = actor->GetPathName();
        const bool unassigned = !index && key >= 59 && key <= 184 && stock_number(game, L"PlayMapNo") == 43 &&
            path.starts_with(L"/Game/MadeInAbyss/Maps/43/M43A_Gimmick.M43A_Gimmick:PersistentLevel.BP_GM_MiningPoint");
        const bool shared = index == 7 && stock_number(game, L"PlayMapNo") == 30 &&
            ((key == 588 && path == L"/Game/MadeInAbyss/Maps/30/M30B_Gimmick.M30B_Gimmick:PersistentLevel.BP_GM_MiningPoint88") ||
             (key == 410 && native_server_save.routes().lots[0] == 2 &&
              path == L"/Game/MadeInAbyss/Maps/30/M30_Gimmick.M30_Gimmick:PersistentLevel.BP_GM_MiningPoint5_2"));
        return unassigned || shared ? VisitMineBit | key : 0;
    }

    /// Calls the same native state entry points as each stock mining Blueprint.
    static std::optional<std::pair<std::int32_t, std::int32_t>> mining_record(
        const MiningNode& node, std::optional<std::int32_t> commit = {}) {
        if (node.local_slot || node.index <= 0 || node.index >= VisitMineBit) return std::nullopt;
        auto* call = function(node.minigame ?
            (commit ? L"/Script/MadeInAbyss.MIAGimmickState:SetMiningPointState" :
                      L"/Script/MadeInAbyss.MIAGimmickState:GetMiningPointState") :
            (commit ? L"/Script/MadeInAbyss.MIAGimmickState:SetMiningPointStateCurrentMap" :
                      L"/Script/MadeInAbyss.MIAGimmickState:GetMiningPointStateCurrentMap"), node.minigame ? 4u : 3u, 16);
        if (!usable(node.state) || !call || !node.state->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return std::nullopt;
        const auto size = call->GetParmsSize();
        auto* key = scalar(call, L"Index", L"IntProperty", sizeof(node.index), size);
        auto* map = node.minigame ? scalar(call, L"MapNo", L"IntProperty", sizeof(node.map), size) : nullptr;
        auto* hits = scalar(call, L"PickelCount", L"IntProperty", sizeof(node.hits), size);
        auto* item = scalar(call, L"ItemId", L"IntProperty", sizeof(node.item), size);
        if (!key || (node.minigame && !map) || !hits || !item) return std::nullopt;
        alignas(16) std::array<std::byte, 16> frame{};
        *key->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = node.index;
        if (map) *map->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = node.map;
        auto* native_hits = hits->ContainerPtrToValuePtr<std::int32_t>(frame.data());
        auto* native_item = item->ContainerPtrToValuePtr<std::int32_t>(frame.data());
        if (commit) {
            *native_hits = *commit;
            *native_item = node.item;
        }
        node.state->ProcessEvent(call, frame.data());
        return std::pair{*native_hits, *native_item};
    }

    /// Validates the authored rock mesh for a positive stock hit count.
    static std::optional<UObject*> mining_stage(const MiningNode& node, std::int32_t hits) {
        if (!node.stages || hits <= 0 || hits > node.terminal_count || hits > node.stages->Num()) return std::nullopt;
        const auto* stages = static_cast<UObject* const*>(node.stages->GetData());
        if (!stages) return std::nullopt;
        auto* asset = stages[hits - 1];
        if (!asset && node.crystal && hits > 1) return asset;
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.StaticMesh"));
        if (!usable(asset) || !usable(type) || !asset->IsA(type) ||
            !asset->GetPathName().starts_with(L"/Game/MadeInAbyss/Maps/Gimmicks/005/")) return std::nullopt;
        return asset;
    }

    /// Restricts the read to the three stock mining classes and their authored map placements.
    static std::optional<MiningNode> mining_node(AActor* actor, UWorld* world) {
        if (!usable(actor)) return std::nullopt;
        static const FName stone_name(L"BP_GM_MiningPoint_C", FNAME_Add);
        static const FName crystal_name(L"BP_GM_MiningPoint_Crystal_C", FNAME_Add);
        static const FName minigame_name(L"BP_GM_NewMiningPoint_C", FNAME_Add);
        auto* type = actor->GetClassPrivate();
        const auto name = type->GetNamePrivate();
        const bool minigame = name == minigame_name;
        const bool crystal = name == crystal_name;
        if (!minigame && !crystal && name != stone_name) return std::nullopt;
        if (!world || pickup_world(actor) != world || !usable(world) || !actor->HasAnyFlags(RF_WasLoaded) ||
            !actor->GetPathName().starts_with(MapDirectory)) return std::nullopt;
        constexpr std::wstring_view Stone = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MiningPoint.BP_GM_MiningPoint_C";
        constexpr std::wstring_view Crystal = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MiningPoint_Crystal.BP_GM_MiningPoint_Crystal_C";
        constexpr std::wstring_view Minigame = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_NewMiningPoint.BP_GM_NewMiningPoint_C";
        if (type->GetPathName() != (minigame ? Minigame : crystal ? Crystal : Stone)) return std::nullopt;
        auto* parent = type->GetSuperClass();
        if (!usable(parent) || parent->GetPathName() != (minigame ?
            L"/Game/MadeInAbyss/Maps/Gimmicks/005/Blueprints/BP_NewMiningPoint_Logic.BP_NewMiningPoint_Logic_C" :
            L"/Game/MadeInAbyss/Maps/Gimmicks/005/Blueprints/BP_GM_MiningPoint_Logic.BP_GM_MiningPoint_Logic_C")) return std::nullopt;

        const auto index = stock_number(actor, L"MiningPointIndex");
        const int local = index && !crystal && !minigame ? local_mine_slot(actor, world, *index) : 0;
        const auto life = minigame ? 3 : stock_number(actor, L"RockLife").value_or(0); // The stock minigame has three trial meshes.
        auto* rock = object_field(actor, L"RockStaticMeshLogic");
        auto* interaction = object_field(actor, L"InteractionCollisionLogic");
        auto* array = scalar(actor, L"RockStaticMeshes", L"ArrayProperty", sizeof(FScriptArray), type->GetPropertiesSize());
        auto* inner = array ? static_cast<FArrayProperty*>(array)->GetInner() : nullptr;
        auto* static_component = static_cast<UClass*>(find(L"/Script/Engine.StaticMeshComponent"));
        auto* primitive = static_cast<UClass*>(find(L"/Script/Engine.PrimitiveComponent"));
        if (!index || (*index <= 0 && !local) || life <= 0 || !rock || !interaction ||
            !usable(static_component) || !usable(primitive) ||
            !rock->IsA(static_component) || !interaction->IsA(primitive) || !inner ||
            inner->GetClass().GetFName().ToString() != L"ObjectProperty" || inner->GetElementSize() != sizeof(UObject*)) {
            return std::nullopt;
        }
        const auto* stages = array->ContainerPtrToValuePtr<FScriptArray>(actor);
        if (stages->Num() < life || stages->Num() > 8 || (minigame && stages->Num() != life) ||
            stages->Max() < stages->Num() || !stages->GetData()) return std::nullopt;
        auto* game = object_field(world, L"OwningGameInstance");
        const auto map = stock_number(game, L"PlayMapNo").value_or(0);
        if (map <= 0) return std::nullopt;
        MiningNode node{local ? local : *index, map, 0, 0, life, false, minigame, crystal,
                        object_field(game, L"GimmickState"), rock, interaction, stages};
        node.local_slot = local != 0;
        auto* marker = object_field(actor, L"PS_CollectionPoint");
        auto* marker_type = static_cast<UClass*>(find(GatherMarkerComponent));
        if (marker && usable(marker_type) && marker->IsA(marker_type) && marker->GetOuterPrivate() == actor) node.marker = marker;
        const auto record = local ? std::optional{std::pair{stock_number(actor, L"PickelCount").value_or(-1), 0}} :
                                    mining_record(node);
        if (!record || record->first < 0 || (minigame && record->first > life) || !mining_stage(node, life)) return std::nullopt;
        node.hits = record->first;
        node.item = record->second;
        node.depleted = minigame ? node.hits > 0 : node.hits >= life;
        return node;
    }

    /// Uses only the legacy stock Blueprint's weighted item roll, with no inventory side effects.
    static std::optional<std::vector<LootStack>> legacy_ore_rewards(AActor* actor) {
        if (!usable(actor)) return std::nullopt;
        const auto node = mining_node(actor, pickup_world(actor));
        if (!node || node->minigame || node->depleted) return std::nullopt;
        auto* call = actor->GetFunctionByNameInChain(L"GetItemId");
        auto* expected = find(L"/Game/MadeInAbyss/Maps/Gimmicks/005/Blueprints/"
                              L"BP_GM_MiningPoint_Logic.BP_GM_MiningPoint_Logic_C:GetItemId");
        if (!usable(call) || call != expected || call->GetNumParms() != 1 || call->GetParmsSize() != 4 ||
            call->HasAnyFunctionFlags(FUNC_Native | FUNC_Static) ||
            !call->HasAnyFunctionFlags(FUNC_BlueprintPure)) return std::nullopt;
        auto* item = scalar(call, L"ItemId", L"IntProperty", 4, call->GetParmsSize());
        if (!item) return std::nullopt;
        alignas(8) std::array<std::byte, 4> frame{};
        actor->ProcessEvent(call, frame.data());
        const auto id = *item->ContainerPtrToValuePtr<std::int32_t>(frame.data());
        if (!ordinary_item(id)) return std::nullopt;
        return std::vector<LootStack>{{static_cast<std::uint32_t>(id), 1, -1}};
    }

    /// Suppresses the guest's local ore while preserving its exact original actor state for F8.
    bool suppress_legacy_ore(AActor* actor, const MiningNode& node) {
        auto* world = guest_world_.Get();
        if (!world || !usable(actor) || node.minigame || pickup_world(actor) != world) return false;
        const auto prior = std::find_if(hidden_.begin(), hidden_.end(), [actor](const VisibilityLease& lease) {
            return lease.actor.Get() == actor;
        });
        if (prior != hidden_.end() && enemy_flag(actor, L"bHidden") == true && !actor->GetActorEnableCollision() &&
            enemy_flag(actor, L"bInteractable") == false) return true;
        if (!stock_idle(actor) || object_field(actor, L"InteractingCharacter")) return false;
        auto saved = hide(actor);
        if (!saved) return false;
        if (prior == hidden_.end()) hidden_.push_back(std::move(*saved));
        auto* owner = find(L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickInteractable.BP_GimmickInteractable_C");
        if (auto* hide_help = gather_visual_event(actor, owner,
                L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickInteractable.BP_GimmickInteractable_C:HideActionHelp")) {
            actor->ProcessEvent(hide_help, nullptr);
        }
        return true;
    }

    /// Saves local gameplay appearance so a host mirror can be undone after leaving.
    struct MiningLease {
        FWeakObjectPtr actor;
        std::string mesh; // Original typed stock mesh path, reloaded if the guest rock was redrawn.
        std::uint8_t rock_collision{}, interaction_collision{};
        bool enabled{}; // Original bInteractable.
        bool redrawn{}; // A host depletion changed this locally unspent rock.
        std::optional<bool> marker_visible{}; // Original visibility of the exact stock particle component.
        std::optional<bool> rock_visible{}; // Original visibility if the drained host rock is hidden.
        EffectIdentity fade_material{}; // Matched against the actor's live stock material field.
        std::optional<float> fade_alpha{}; // Prior Alpha for deterministic restoration on leave.
        bool created_fade_material{}; // The old slot and Blueprint material field were both null.
        bool presented{}; // The host's terminal state has been fully applied.
    };

    /// Reads or applies only the audited primitive's native collision enum.
    static std::optional<std::uint8_t> mining_collision(UObject* component, std::optional<std::uint8_t> set = {}) {
        auto* call = function(set ? L"/Script/Engine.PrimitiveComponent:SetCollisionEnabled" :
            L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled", 1, 8);
        if (!component || !call || !component->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return std::nullopt;
        const auto* parameter = set ? L"NewType" : L"ReturnValue";
        auto* field = scalar(call, parameter, L"EnumProperty", 1, call->GetParmsSize());
        if (!field) field = scalar(call, parameter, L"ByteProperty", 1, call->GetParmsSize());
        if (!field) return std::nullopt;
        alignas(16) std::array<std::byte, 8> frame{};
        auto* value = field->ContainerPtrToValuePtr<std::uint8_t>(frame.data());
        if (set) *value = *set;
        component->ProcessEvent(call, frame.data());
        return *value <= 3 ? std::optional(*value) : std::nullopt;
    }

    /// Hides or restores a known mining component without changing its ownership.
    static bool set_mining_visibility(UObject* component, bool visible) {
        auto* change = function(L"/Script/Engine.SceneComponent:SetVisibility", 2, 8);
        if (!usable(component) || !change || !component->IsA(static_cast<UClass*>(change->GetOuterPrivate()))) return false;
        auto* field = scalar(change, L"bNewVisibility", L"BoolProperty", 1, change->GetParmsSize());
        if (!field) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        static_cast<FBoolProperty*>(field)->SetPropertyValueInContainer(frame.data(), visible);
        component->ProcessEvent(change, frame.data());
        return enemy_flag(component, L"bVisible") == visible;
    }

    /// Calls only the audited stock timeline whose finished event has no side effects.
    static bool mining_fade_timeline(AActor* actor, bool start) {
        auto* timeline = object_field(actor, L"\u30bf\u30a4\u30e0\u30e9\u30a4\u30f3_0");
        auto* type = find(L"/Script/Engine.TimelineComponent");
        auto* call = function(start ? L"/Script/Engine.TimelineComponent:PlayFromStart" :
                                     L"/Script/Engine.TimelineComponent:Stop", 0, 0);
        if (!timeline || !usable(type) || !call || timeline->GetClassPrivate() != type || call->GetOuterPrivate() != type ||
            timeline->GetOuterPrivate() != actor || native_float(timeline, L"/Script/Engine.TimelineComponent:GetTimelineLength") != 1.0f) {
            return false;
        }
        timeline->ProcessEvent(call, nullptr);
        return true;
    }

public:
    /// Reads or restores the exact Alpha value used by the stock timeline.
    static std::optional<float> stock_fade_alpha(UObject* material, std::optional<float> restore = {}) {
        auto* call = function(restore ? L"/Script/Engine.MaterialInstanceDynamic:SetScalarParameterValue" :
                                       L"/Script/Engine.MaterialInstanceDynamic:K2_GetScalarParameterValue", 2, 16);
        if (!usable(material) || !call || material->GetClassPrivate() != call->GetOuterPrivate()) return std::nullopt;
        auto* key = scalar(call, L"ParameterName", L"NameProperty", sizeof(FName), call->GetParmsSize());
        auto* value = scalar(call, restore ? L"Value" : L"ReturnValue", L"FloatProperty", sizeof(float), call->GetParmsSize());
        if (!key || !value) return std::nullopt;
        alignas(8) std::array<std::byte, 16> frame{};
        static const FName alpha(L"Alpha", FNAME_Add);
        *key->ContainerPtrToValuePtr<FName>(frame.data()) = alpha;
        auto* result = value->ContainerPtrToValuePtr<float>(frame.data());
        if (restore) *result = *restore;
        material->ProcessEvent(call, frame.data());
        return std::isfinite(*result) && *result >= 0.0f && *result <= 1.0f ? std::optional(*result) : std::nullopt;
    }

    /// Reads only the mesh's first material override, where the stock fade writes its MID.
    static std::optional<UObject*> first_material_override(UObject* mesh) {
        auto* owner = find(L"/Script/Engine.MeshComponent");
        auto* field = scalar(mesh, L"OverrideMaterials", L"ArrayProperty", sizeof(FScriptArray),
                             mesh->GetClassPrivate()->GetPropertiesSize());
        auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        if (!usable(owner) || !inner || field->GetOwnerVariant().ToUObject() != owner ||
            inner->GetClass().GetFName().ToString() != L"ObjectProperty" || inner->GetElementSize() != sizeof(UObject*)) {
            return std::nullopt;
        }
        auto* materials = field->ContainerPtrToValuePtr<FScriptArray>(mesh);
        auto* entries = static_cast<UObject* const*>(materials->GetData());
        if (materials->Num() < 0 || materials->Max() < materials->Num() || (materials->Num() && !entries)) return std::nullopt;
        return materials->Num() ? entries[0] : nullptr;
    }

    /// Reads an owned plant mesh's authored material, omitting a verified mesh default when requested.
    static std::optional<std::string> harvest_slot_material(UObject* mesh, UObject* asset, std::string_view directory_mesh,
                                                           bool omit_default = false) {
        auto* mesh_type = find(L"/Script/Engine.StaticMesh");
        if (!asset || !usable(mesh_type) || asset->GetClassPrivate() != mesh_type) return std::nullopt;
        const auto override = first_material_override(mesh);
        if (!override) return std::nullopt;
        auto* material = *override;
        if (!material) return std::string{};
        if (!usable(material)) return std::nullopt;
        if (material->GetClassPrivate() == find(L"/Script/Engine.MaterialInstanceDynamic")) {
            if (material->GetOuterPrivate() != mesh) return std::nullopt;
            material = object_field(material, L"Parent"); // A stock fade MID belongs to its component, not the package.
            if (!material) return std::nullopt;
        }
        auto path = material->GetClassPrivate() == find(L"/Script/Engine.MaterialInstanceConstant") ?
            item_name(material->GetPathName()) : std::string{};
        const bool can_send = !path.empty() && valid_harvested_plant_assets(directory_mesh, path);
        if (can_send && !omit_default) return path;

        auto* get = function(L"/Script/Engine.StaticMesh:GetMaterial", 2, 16);
        auto* output = get ? scalar(get, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), get->GetParmsSize()) : nullptr;
        if (output && get->GetOuterPrivate() == mesh_type &&
            scalar(get, L"MaterialIndex", L"IntProperty", sizeof(std::int32_t), get->GetParmsSize())) {
            alignas(8) std::array<std::byte, 16> frame{}; // A zero MaterialIndex reads the cooked slot zero.
            asset->ProcessEvent(get, frame.data());
            if (*output->ContainerPtrToValuePtr<UObject*>(frame.data()) == material) return std::string{};
        }
        return can_send ? std::optional(std::move(path)) : std::nullopt;
    }

    /// Records a transition only for the exact earlier display and the live stock fade timelines.
    static void capture_harvest_fade(AActor* actor, HarvestedPlant& plant, const LootVisual* prior) {
        if (!prior || !prior->id || !gather_loot(prior->kind) || prior->kind == LootKind::gather_marker) return;
        auto* before = gather_part(actor, 0);
        auto* asset = object_field(before, L"StaticMesh");
        if (!asset || mesh_path(before, L"StaticMesh") != prior->mesh || !valid_harvested_plant_assets(prior->mesh, {})) return;
        auto material = harvest_slot_material(before, asset, plant.mesh, true);
        if (!material) return;
        if (!material->empty()) {
            const auto slash = material->find_last_of('/');
            const auto dot = material->find('.', slash);
            *material = material->substr(slash + 1, dot - slash - 1);
            if (!valid_harvest_material_leaf(*material)) return;
        }

        auto* field = scalar(actor, L"FadeOutTime", L"FloatProperty", sizeof(float), actor->GetClassPrivate()->GetPropertiesSize());
        const auto time = field ? *field->ContainerPtrToValuePtr<float>(actor) : 0.0f;
        if (!std::isfinite(time) || time <= 0.0f) return;
        // Cooked MeshBeforeFadeOut uses 2/Time; MeshAfterFadeIn uses Time/2 on its own timeline.
        const std::array rates{2.0f / time, time / 2.0f};
        std::array<std::uint16_t, 2> duration{};
        for (std::size_t index = 0; index < duration.size(); ++index) {
            auto* timeline = gather_timeline(actor, index);
            if (!timeline || native_float(timeline, L"/Script/Engine.TimelineComponent:GetTimelineLength") != 0.5f) return;
            const auto rate = native_float(timeline, L"/Script/Engine.TimelineComponent:GetPlayRate");
            if (!rate || !std::isfinite(*rate) || *rate <= 0.0f || std::abs(*rate - rates[index]) > 0.001f) return;
            const auto ms = 500.0f / *rate;
            if (!std::isfinite(ms) || ms < 1.0f || ms > MaxHarvestFadeMs) return;
            duration[index] = static_cast<std::uint16_t>(std::lround(ms));
        }
        plant.source_id = prior->id;
        plant.before_material = std::move(*material);
        plant.before_ms = duration[0];
        plant.after_ms = duration[1];
    }

    /// Copies the verified stock after mesh, material and actual world component transform.
    static std::optional<HarvestedPlant> capture_harvested_plant(AActor* actor, std::uint64_t placement,
                                                                const LootVisual* prior = nullptr) {
        auto* mesh = gather_part(actor, 1);
        auto* asset = object_field(mesh, L"StaticMesh");
        auto path = mesh_path(mesh, L"StaticMesh");
        if (!valid_gather_placement_key(placement) || !asset || !valid_harvested_plant_assets(path, {})) return std::nullopt;
        const auto body = corpse_body(actor, mesh, L"/Script/Engine.StaticMeshComponent");
        auto material = harvest_slot_material(mesh, asset, path);
        if (!body || !material) return std::nullopt;
        HarvestedPlant plant{placement, std::move(path), std::move(*material), *body};
        capture_harvest_fade(actor, plant, prior);
        return plant;
    }

private:
    /// Finds the two authored TimelineComponents on the verified stock plant.
    static UObject* gather_timeline(AActor* actor, std::size_t index) {
        auto* timeline = object_field(actor, index == 0 ? L"FadeOut" : L"Fade2In");
        return timeline && timeline->GetOuterPrivate() == actor &&
            timeline->GetClassPrivate() == find(L"/Script/Engine.TimelineComponent") ? timeline : nullptr;
    }

    /// Confirms the real stock MID is still the first material on the corresponding native mesh.
    static UObject* gather_fade_material(AActor* actor, std::size_t index) {
        auto* mesh = gather_part(actor, index);
        auto* material = object_field(actor, index == 0 ? L"MaterialInstance0" : L"MaterialInstance1");
        return mesh && material && material->GetOuterPrivate() == mesh && first_material_override(mesh) == material
            ? material : nullptr;
    }

    /// Checks one native TimelineComponent or ActorComponent flag.
    static std::optional<bool> gather_timeline_flag(UObject* timeline, const wchar_t* path) {
        auto* call = function(path, 1, 8);
        auto* output = call ? scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize()) : nullptr;
        if (!output || !timeline->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return std::nullopt;
        alignas(8) std::array<std::byte, 8> frame{};
        timeline->ProcessEvent(call, frame.data());
        return static_cast<FBoolProperty*>(output)->GetPropertyValueInContainer(frame.data());
    }

    /// Validates or restores the idle stock place in a timeline without firing its notifies.
    static bool gather_timeline_reset(UObject* timeline, const GatherFadeTrack& previous, bool restore) {
        auto* stop = function(L"/Script/Engine.TimelineComponent:Stop", 0, 0);
        auto* deactivate = function(L"/Script/Engine.ActorComponent:Deactivate", 0, 0);
        auto* rate = function(L"/Script/Engine.TimelineComponent:SetPlayRate", 1, 8);
        auto* seek = function(L"/Script/Engine.TimelineComponent:SetPlaybackPosition", 3, 8);
        auto* rate_value = rate ? scalar(rate, L"NewRate", L"FloatProperty", 4, rate->GetParmsSize()) : nullptr;
        auto* position = seek ? scalar(seek, L"NewPosition", L"FloatProperty", 4, seek->GetParmsSize()) : nullptr;
        auto* type = timeline->GetClassPrivate();
        if (!stop || !deactivate || !rate_value || !position || stop->GetOuterPrivate() != type ||
            rate->GetOuterPrivate() != type || seek->GetOuterPrivate() != type ||
            !timeline->IsA(static_cast<UClass*>(deactivate->GetOuterPrivate())) ||
            !scalar(seek, L"bFireEvents", L"BoolProperty", 1, seek->GetParmsSize()) ||
            !scalar(seek, L"bFireUpdate", L"BoolProperty", 1, seek->GetParmsSize())) return false;
        if (!restore) return true;
        timeline->ProcessEvent(stop, nullptr);
        timeline->ProcessEvent(deactivate, nullptr);
        alignas(8) std::array<std::byte, 8> frame{};
        *rate_value->ContainerPtrToValuePtr<float>(frame.data()) = previous.rate;
        timeline->ProcessEvent(rate, frame.data());
        frame = {};
        *position->ContainerPtrToValuePtr<float>(frame.data()) = previous.position;
        timeline->ProcessEvent(seek, frame.data()); // bFireEvents and bFireUpdate stay false.
        return true;
    }

    /// Starts the native opacity transition only after both original tracks can be restored.
    static std::optional<GatherFade> start_gather_fade(AActor* actor) {
        if (!stock_idle(actor) || object_field(actor, L"InteractingCharacter")) return std::nullopt;
        const auto [fade_before, fade_after] = gather_fade_events(actor);
        auto* before = gather_part(actor, 0);
        if (!fade_before || !fade_after || !before) return std::nullopt;
        GatherFade fade;
        for (std::size_t index = 0; index < fade.tracks.size(); ++index) {
            auto* timeline = gather_timeline(actor, index);
            auto* material = gather_fade_material(actor, index);
            if (!timeline || !material || !object_field(gather_part(actor, index), L"StaticMesh") ||
                native_float(timeline, L"/Script/Engine.TimelineComponent:GetTimelineLength") != 0.5f ||
                gather_timeline_flag(timeline, L"/Script/Engine.TimelineComponent:IsPlaying") != false ||
                gather_timeline_flag(timeline, L"/Script/Engine.TimelineComponent:IsReversing") != false ||
                gather_timeline_flag(timeline, L"/Script/Engine.ActorComponent:IsActive") != false) return std::nullopt;
            const auto rate = native_float(timeline, L"/Script/Engine.TimelineComponent:GetPlayRate");
            const auto position = native_float(timeline, L"/Script/Engine.TimelineComponent:GetPlaybackPosition");
            const auto alpha = stock_fade_alpha(material);
            if (!rate || !std::isfinite(*rate) || *rate <= 0.0f || !position || !std::isfinite(*position) ||
                *position < 0.0f || *position > 0.5f || !alpha) return std::nullopt;
            auto& previous = fade.tracks[index];
            previous = {EffectIdentity(timeline), EffectIdentity(material), *alpha, *rate, *position};
            if (!gather_timeline_reset(timeline, previous, false)) return std::nullopt;
        }
        pickup_visibility(before, true, false);
        actor->SetActorHiddenInGame(false);
        actor->ProcessEvent(fade_before, nullptr);
        actor->ProcessEvent(fade_after, nullptr);
        return fade;
    }

    /// Keeps the stock callbacks in charge until both exact timelines have stopped.
    static std::optional<bool> gather_fade_playing(AActor* actor, const GatherFade& fade) {
        bool playing{};
        for (std::size_t index = 0; index < fade.tracks.size(); ++index) {
            auto* timeline = gather_timeline(actor, index);
            auto* material = gather_fade_material(actor, index);
            const auto& saved = fade.tracks[index];
            if (!timeline || !material || !saved.timeline.matches(timeline) || !saved.material.matches(material)) {
                return std::nullopt;
            }
            const auto running = gather_timeline_flag(timeline, L"/Script/Engine.TimelineComponent:IsPlaying");
            if (!running) return std::nullopt;
            playing |= *running;
        }
        return playing;
    }

    /// Stops only this lease's verified tracks and restores their own original opacity and position.
    static void restore_gather_fade(AActor* actor, const GatherFade& fade) {
        for (std::size_t index = 0; index < fade.tracks.size(); ++index) {
            auto* timeline = gather_timeline(actor, index);
            auto* material = gather_fade_material(actor, index);
            const auto& saved = fade.tracks[index];
            if (timeline && saved.timeline.matches(timeline)) gather_timeline_reset(timeline, saved, true);
            if (material && saved.material.matches(material)) stock_fade_alpha(material, saved.alpha);
        }
    }

    /// Validates the native setter used to restore the stock asset's own default slot.
    static UFunction* mining_material_setter(UObject* rock) {
        auto* call = function(L"/Script/Engine.PrimitiveComponent:SetMaterial", 2, 16);
        return call && rock->IsA(static_cast<UClass*>(call->GetOuterPrivate())) &&
            scalar(call, L"ElementIndex", L"IntProperty", sizeof(std::int32_t), call->GetParmsSize()) &&
            scalar(call, L"Material", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize()) ? call : nullptr;
    }

    /// Plays the verified visual-only stock graph after the broken rock mesh has been installed.
    static bool start_legacy_mining_fade(AActor* actor) {
        auto* owner = actor->GetClassPrivate()->GetSuperClass();
        auto* fade = gather_visual_event(actor, owner,
            L"/Game/MadeInAbyss/Maps/Gimmicks/005/Blueprints/BP_GM_MiningPoint_Logic.BP_GM_MiningPoint_Logic_C:FadeOutEffect");
        if (!fade) return false;
        actor->ProcessEvent(fade, nullptr);
        return true;
    }

    /// Starts the observer fade only when its original stock material can be restored.
    static bool animate_mining_lease(AActor* actor, const MiningNode& node, MiningLease& lease) {
        auto* field = scalar(actor, L"RockMeshMaterial", L"ObjectProperty", sizeof(UObject*),
                             actor->GetClassPrivate()->GetPropertiesSize());
        const auto original = first_material_override(node.rock);
        if (!field || !original) return false;
        auto* material = *field->ContainerPtrToValuePtr<UObject*>(actor);
        if (!material && !*original && mining_material_setter(node.rock) && start_legacy_mining_fade(actor)) {
            auto* created = object_field(actor, L"RockMeshMaterial");
            if (created && created->GetOuterPrivate() == node.rock && first_material_override(node.rock) == created) {
                lease.fade_material = EffectIdentity(created);
                lease.created_fade_material = true;
                return true;
            }
            return false;
        }
        if (!usable(material) || *original != material || material->GetOuterPrivate() != node.rock) return false;
        const auto alpha = stock_fade_alpha(material);
        if (!alpha || !mining_fade_timeline(actor, true)) return false;
        lease.fade_material = EffectIdentity(material);
        lease.fade_alpha = alpha;
        return true;
    }

    /// Projects the stock terminal mesh and collision controls without awarding an item.
    static bool finish_mining_visual(AActor* actor, const MiningNode& node, UObject* mesh, FBoolProperty* enabled) {
        const auto disabled = std::uint8_t{0};
        if (mining_collision(node.interaction) != disabled) mining_collision(node.interaction, disabled);
        if (!node.minigame && mining_collision(node.rock) != disabled) mining_collision(node.rock, disabled);
        enabled->SetPropertyValueInContainer(actor, false);
        if (node.marker) set_mining_visibility(node.marker, false);
        const bool mesh_applied = object_field(node.rock, L"StaticMesh") == mesh || bind_item_static_mesh(node.rock, mesh);
        auto* owner = find(L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickInteractable.BP_GimmickInteractable_C");
        if (auto* hide = gather_visual_event(actor, owner,
                L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickInteractable.BP_GimmickInteractable_C:HideActionHelp")) {
            actor->ProcessEvent(hide, nullptr);
        }
        return mesh_applied;
    }

    /// Commits a completed guest strike count to the host's exact native record.
    static bool commit_mining(AActor* actor, const MiningNode& prior, std::optional<std::int32_t> strikes = {}) {
        const auto current = usable(actor) ? mining_node(actor, pickup_world(actor)) : std::nullopt;
        if (!current || current->depleted || current->state != prior.state || current->map != prior.map ||
            current->index != prior.index || current->minigame != prior.minigame || current->terminal_count != prior.terminal_count ||
            !interactable(actor) || object_field(actor, L"InteractingCharacter")) return false;
        const auto completed = strikes.value_or(current->terminal_count);
        if (completed <= current->hits || (!current->minigame && completed != current->terminal_count)) return false;
        const auto mesh = mining_stage(*current, completed);
        const auto extent = actor->GetClassPrivate()->GetPropertiesSize();
        auto* enabled = scalar(actor, L"bInteractable", L"BoolProperty", 1, extent);
        auto* count = scalar(actor, L"PickelCount", L"IntProperty", sizeof(completed), extent);
        if (!mesh || !enabled || !count) return false;
        if (!current->local_slot && (!mining_record(*current, completed) ||
            mining_record(*current) != std::pair{completed, current->item})) return false;
        *count->ContainerPtrToValuePtr<std::int32_t>(actor) = completed;
        const bool mesh_applied = finish_mining_visual(actor, *current, *mesh, static_cast<FBoolProperty*>(enabled));
        if (!current->minigame && (!mesh_applied || (*mesh && !start_legacy_mining_fade(actor)))) {
            set_mining_visibility(current->rock, false);
        }
        return true; // The committed stock count controls the award even if a visual component disappears.
    }

    /// Restores the intact stock mesh only if the guest did not independently finish before authority began.
    static void restore_mining_rock(const MiningNode& node, MiningLease& lease) {
        if (!lease.redrawn || node.depleted) return;
        auto* mesh = load_typed_asset(lease.mesh, L"/Script/Engine.StaticMesh", L"StaticMesh");
        if (!mesh || (object_field(node.rock, L"StaticMesh") != mesh && !bind_item_static_mesh(node.rock, mesh))) return;
        mining_collision(node.rock, lease.rock_collision);
        lease.redrawn = false;
    }

    /// Restores native interaction and graphics for a lease, without rewriting the stock save.
    static void restore_mining(AActor* actor, const MiningNode& node, MiningLease& lease, FBoolProperty* enabled) {
        if (node.depleted) return;
        auto* material = object_field(actor, L"RockMeshMaterial");
        if (material && material->GetOuterPrivate() == node.rock && lease.fade_material.matches(material)) {
            mining_fade_timeline(actor, false);
            if (lease.fade_alpha) stock_fade_alpha(material, *lease.fade_alpha);
            if (lease.created_fade_material && first_material_override(node.rock) == material) {
                auto* clear = mining_material_setter(node.rock);
                auto* field = scalar(actor, L"RockMeshMaterial", L"ObjectProperty", sizeof(UObject*),
                                     actor->GetClassPrivate()->GetPropertiesSize());
                if (clear && field) {
                    alignas(8) std::array<std::byte, 16> frame{}; // Slot zero, null override restores the mesh default.
                    node.rock->ProcessEvent(clear, frame.data());
                    if (first_material_override(node.rock) == nullptr) *field->ContainerPtrToValuePtr<UObject*>(actor) = nullptr;
                }
            }
        }
        restore_mining_rock(node, lease);
        enabled->SetPropertyValueInContainer(actor, lease.enabled);
        mining_collision(node.interaction, lease.interaction_collision);
        if (lease.marker_visible && node.marker) set_mining_visibility(node.marker, *lease.marker_visible);
        if (lease.rock_visible) set_mining_visibility(node.rock, *lease.rock_visible);
    }

    /// Keeps unspent rocks playable and applies a reversible terminal presentation for a spent host rock.
    bool mirror_mining(AActor* actor, const MiningNode& node, bool depleted, bool animate = false) {
        if (!usable(actor)) return false;
        auto* field = scalar(actor, L"bInteractable", L"BoolProperty", 1, actor->GetClassPrivate()->GetPropertiesSize());
        if (!field) return false;
        auto* enabled = static_cast<FBoolProperty*>(field);
        auto lease = mining_leases_.find(node.index);
        if (lease != mining_leases_.end() && !usable(lease->second.actor.Get())) {
            mining_leases_.erase(lease);
            lease = mining_leases_.end();
        }
        /// Two live placements must not borrow one another's state.
        if (lease != mining_leases_.end() && lease->second.actor.Get() != actor) return false;
        if (!depleted) {
            if (lease != mining_leases_.end()) {
                restore_mining(actor, node, lease->second, enabled);
                mining_leases_.erase(lease);
            }
            return true;
        }
        if (node.depleted) return true;
        if (!stock_idle(actor) || object_field(actor, L"InteractingCharacter")) return false;
        if (lease == mining_leases_.end()) {
            const auto identity = enemy_identity(actor);
            const auto rock = mining_collision(node.rock);
            const auto interaction = mining_collision(node.interaction);
            const auto mesh = mesh_path(node.rock, L"StaticMesh");
            if (identity.Get() != actor || !rock || !interaction ||
                !std::string_view(mesh).starts_with("/Game/MadeInAbyss/Maps/Gimmicks/005/")) return false;
            lease = mining_leases_.emplace(node.index,
                MiningLease{identity, mesh, *rock, *interaction, enabled->GetPropertyValueInContainer(actor), false,
                            node.marker ? enemy_flag(node.marker, L"bVisible") : std::nullopt}).first;
        }

        auto& prior = lease->second;
        if (prior.presented) return true;
        const auto mesh = mining_stage(node, node.terminal_count);
        if (!mesh) return false;
        if (!prior.redrawn) {
            if (!finish_mining_visual(actor, node, *mesh, enabled)) return false;
            prior.redrawn = true;
        }
        if (*mesh && !node.minigame && (!animate || !animate_mining_lease(actor, node, prior))) {
            if (!prior.rock_visible) prior.rock_visible = enemy_flag(node.rock, L"bVisible");
            if (!prior.rock_visible || !set_mining_visibility(node.rock, false)) return false;
        }
        prior.presented = true;
        return true;
    }

    /// Restores only the original controls and appearance of the verified leased actor.
    void clear_mining(AActor* player) {
        for (auto& [index, lease] : mining_leases_) {
            auto* actor = static_cast<AActor*>(lease.actor.Get());
            const auto node = usable(actor) ? mining_node(actor, pickup_world(actor)) : std::nullopt;
            if (!node || node->index != index || node->depleted) continue;
            auto* field = scalar(actor, L"bInteractable", L"BoolProperty", 1, actor->GetClassPrivate()->GetPropertiesSize());
            if (field) {
                restore_mining(actor, *node, lease, static_cast<FBoolProperty*>(field));
                if (player && lease.enabled) restore_prompt(player, actor);
            }
        }
        mining_leases_.clear();
    }

    std::unordered_map<std::int32_t, MiningLease> mining_leases_; // Current map's local presentation and interaction leases.
