    /// One ordinary gathering placement owned by the currently loaded game's stock state.
    struct Gather {
        UObject* state{}; // The current game instance owns the stock gathering records.
        std::int32_t map{}, index{}, item{}; // Authored save keys and inventory item.
        bool survey{}; // The stock node counts this successful gather toward a survey.
    };

    /// Uses the same map and index fields as the shipped gathering Blueprint.
    static std::optional<std::int32_t> gathering_state(const Gather& resource, bool consume = false) {
        auto* call = function(consume ? L"/Script/MadeInAbyss.MIAGimmickState:SetCollectingState" :
            L"/Script/MadeInAbyss.MIAGimmickState:GetCollectingState", 3, 16);
        if (!usable(resource.state) || !call || !resource.state->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) {
            return std::nullopt;
        }
        const auto size = call->GetParmsSize();
        auto* map = scalar(call, L"MapNo", L"IntProperty", sizeof(resource.map), size);
        auto* index = scalar(call, L"Index", L"IntProperty", sizeof(resource.index), size);
        auto* value = scalar(call, L"CollectingState", L"IntProperty", sizeof(std::int32_t), size);
        if (!map || !index || !value) return std::nullopt;

        alignas(16) std::array<std::byte, 16> frame{};
        *map->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = resource.map;
        *index->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = resource.index;
        auto* state = value->ContainerPtrToValuePtr<std::int32_t>(frame.data());
        if (consume) *state = 1; // This is the stock completed state.
        resource.state->ProcessEvent(call, frame.data());
        return *state;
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

    /// Matches the regular stock gathering Blueprints and their audited bait-only subclass.
    static bool gathering_class(UClass* type) {
        auto* parent = find(GatheringClass);
        if (!usable(parent) || !usable(type)) return false;
        auto* base = type->GetSuperClass();
        auto* bait = base != parent ? find(BaitGatheringClass) : nullptr;
        if (base != parent && (!usable(bait) || base != bait || base->GetSuperClass() != parent)) return false;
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
        return base == parent || number == L"047" || number == L"067" || number == L"068" || number == L"069";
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
        if (!usable(actor) || !usable(world) || pickup_world(actor) != world ||
            !gathering_class(actor->GetClassPrivate()) || stock_number(actor, L"LureItemID") != 0 ||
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

    /// Resolves a stock visual-only Blueprint entry point with no parameters.
    static UFunction* gather_visual_event(UObject* target, UObject* owner, const wchar_t* path) {
        auto* entry = find(path);
        if (!usable(target) || !usable(owner) || !target->IsA(static_cast<UClass*>(owner)) ||
            !usable(entry) || !entry->IsA<UFunction>()) return nullptr;
        auto* event = static_cast<UFunction*>(entry);
        return event->GetOuterPrivate() == owner && !event->HasAnyFunctionFlags(FUNC_Native | FUNC_Static) &&
            event->GetNumParms() == 0 && event->GetParmsSize() == 0 ? event : nullptr;
    }

    /// Commits the host's native record before awarding the stock base quantity to the guest.
    static bool consume_gather(AActor* actor, const Gather& resource) {
        const auto current = usable(actor) ? gather(actor, pickup_world(actor)) : std::nullopt;
        if (!current || current->state != resource.state || current->map != resource.map ||
            current->index != resource.index || current->item != resource.item || current->survey != resource.survey) return false;
        auto* owner = find(GatheringClass);
        auto* fade_before = gather_visual_event(actor, owner,
            L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickCollecting.BP_GimmickCollecting_C:MeshBeforeFadeOut");
        auto* fade_after = gather_visual_event(actor, owner,
            L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickCollecting.BP_GimmickCollecting_C:MeshAfterFadeIn");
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
        UObject* marker{}; // Optional stock particle marker on a modern rock.
    };

    /// Calls the same native state entry points as each stock mining Blueprint.
    static std::optional<std::pair<std::int32_t, std::int32_t>> mining_record(
        const MiningNode& node, std::optional<std::int32_t> commit = {}) {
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
        if (!usable(actor) || !usable(world) || pickup_world(actor) != world || !actor->HasAnyFlags(RF_WasLoaded) ||
            !actor->GetPathName().starts_with(MapDirectory)) return std::nullopt;
        constexpr std::wstring_view Stone = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MiningPoint.BP_GM_MiningPoint_C";
        constexpr std::wstring_view Crystal = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MiningPoint_Crystal.BP_GM_MiningPoint_Crystal_C";
        constexpr std::wstring_view Minigame = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_NewMiningPoint.BP_GM_NewMiningPoint_C";
        auto* type = actor->GetClassPrivate();
        const auto path = type->GetPathName();
        const bool minigame = path == Minigame;
        const bool crystal = path == Crystal;
        if (!minigame && !crystal && path != Stone) return std::nullopt;
        auto* parent = find(minigame ?
            L"/Game/MadeInAbyss/Maps/Gimmicks/005/Blueprints/BP_NewMiningPoint_Logic.BP_NewMiningPoint_Logic_C" :
            L"/Game/MadeInAbyss/Maps/Gimmicks/005/Blueprints/BP_GM_MiningPoint_Logic.BP_GM_MiningPoint_Logic_C");
        if (!usable(parent) || type->GetSuperClass() != parent) return std::nullopt;

        const auto index = stock_number(actor, L"MiningPointIndex");
        const auto life = minigame ? 3 : stock_number(actor, L"RockLife").value_or(0); // The stock minigame has three trial meshes.
        auto* rock = object_field(actor, L"RockStaticMeshLogic");
        auto* interaction = object_field(actor, L"InteractionCollisionLogic");
        auto* array = scalar(actor, L"RockStaticMeshes", L"ArrayProperty", sizeof(FScriptArray), type->GetPropertiesSize());
        auto* inner = array ? static_cast<FArrayProperty*>(array)->GetInner() : nullptr;
        auto* static_component = static_cast<UClass*>(find(L"/Script/Engine.StaticMeshComponent"));
        auto* primitive = static_cast<UClass*>(find(L"/Script/Engine.PrimitiveComponent"));
        if (!index || *index <= 0 || life <= 0 || !rock || !interaction ||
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
        MiningNode node{*index, map, 0, 0, life, false, minigame, crystal,
                        object_field(game, L"GimmickState"), rock, interaction, stages};
        auto* marker = minigame ? object_field(actor, L"PS_CollectionPoint") : nullptr;
        auto* marker_type = static_cast<UClass*>(find(GatherMarkerComponent));
        if (marker && usable(marker_type) && marker->IsA(marker_type) && marker->GetOuterPrivate() == actor) node.marker = marker;
        const auto record = mining_record(node);
        if (!record || record->first < 0 || (minigame && record->first > life) || !mining_stage(node, life)) return std::nullopt;
        node.hits = record->first;
        node.item = record->second;
        node.depleted = minigame ? node.hits > 0 : node.hits >= life;
        return node;
    }

    /// Saves local gameplay appearance so a host mirror can be undone after leaving.
    struct MiningLease {
        FWeakObjectPtr actor;
        std::string mesh; // Original typed stock mesh path, reloaded if the guest rock was redrawn.
        std::uint8_t rock_collision{}, interaction_collision{};
        bool enabled{}; // Original bInteractable.
        bool redrawn{}; // A host depletion changed this locally unspent rock.
        std::optional<bool> marker_visible{}; // Original visibility of the exact stock particle component.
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

    /// Hides or restores only the verified stock mining indicator.
    static void mining_marker_visibility(UObject* marker, bool visible) {
        auto* change = function(L"/Script/Engine.SceneComponent:SetVisibility", 2, 8);
        if (!usable(marker) || !change || !marker->IsA(static_cast<UClass*>(change->GetOuterPrivate()))) return;
        auto* field = scalar(change, L"bNewVisibility", L"BoolProperty", 1, change->GetParmsSize());
        if (!field) return;
        alignas(8) std::array<std::byte, 8> frame{};
        static_cast<FBoolProperty*>(field)->SetPropertyValueInContainer(frame.data(), visible);
        marker->ProcessEvent(change, frame.data());
    }

    /// Projects the stock terminal mesh and collision controls without awarding an item.
    static bool finish_mining_visual(AActor* actor, const MiningNode& node, UObject* mesh, FBoolProperty* enabled) {
        if (object_field(node.rock, L"StaticMesh") != mesh && !bind_item_static_mesh(node.rock, mesh)) return false;
        const auto disabled = std::uint8_t{0};
        if (mining_collision(node.interaction) != disabled) mining_collision(node.interaction, disabled);
        if (!node.minigame && mining_collision(node.rock) != disabled) mining_collision(node.rock, disabled);
        enabled->SetPropertyValueInContainer(actor, false);
        if (node.marker) mining_marker_visibility(node.marker, false);
        auto* owner = find(L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickInteractable.BP_GimmickInteractable_C");
        if (auto* hide = gather_visual_event(actor, owner,
                L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickInteractable.BP_GimmickInteractable_C:HideActionHelp")) {
            actor->ProcessEvent(hide, nullptr);
        }
        return true;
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
        if (!mesh || !enabled || !count || !mining_record(*current, completed)) return false;
        if (mining_record(*current) != std::pair{completed, current->item}) return false;
        *count->ContainerPtrToValuePtr<std::int32_t>(actor) = completed;
        finish_mining_visual(actor, *current, *mesh, static_cast<FBoolProperty*>(enabled));
        return true; // The persistent native state controls the award even if a visual component disappears.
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
        restore_mining_rock(node, lease);
        enabled->SetPropertyValueInContainer(actor, lease.enabled);
        mining_collision(node.interaction, lease.interaction_collision);
        if (lease.marker_visible && node.marker) mining_marker_visibility(node.marker, *lease.marker_visible);
    }

    /// Keeps unspent rocks playable and applies a reversible terminal presentation for a spent host rock.
    void mirror_mining(AActor* actor, const MiningNode& node, bool depleted) {
        if (!usable(actor)) return;
        auto* field = scalar(actor, L"bInteractable", L"BoolProperty", 1, actor->GetClassPrivate()->GetPropertiesSize());
        if (!field) return;
        auto* enabled = static_cast<FBoolProperty*>(field);
        auto lease = mining_leases_.find(node.index);
        if (lease != mining_leases_.end() && !usable(lease->second.actor.Get())) {
            mining_leases_.erase(lease);
            lease = mining_leases_.end();
        }
        /// Two live placements must not borrow one another's state.
        if (lease != mining_leases_.end() && lease->second.actor.Get() != actor) return;
        if (!depleted) {
            if (lease != mining_leases_.end()) {
                restore_mining(actor, node, lease->second, enabled);
                mining_leases_.erase(lease);
            }
            return;
        }
        if (node.depleted || !stock_idle(actor) || object_field(actor, L"InteractingCharacter")) return;
        if (lease == mining_leases_.end()) {
            const auto identity = enemy_identity(actor);
            const auto rock = mining_collision(node.rock);
            const auto interaction = mining_collision(node.interaction);
            const auto mesh = mesh_path(node.rock, L"StaticMesh");
            if (identity.Get() != actor || !rock || !interaction ||
                !std::string_view(mesh).starts_with("/Game/MadeInAbyss/Maps/Gimmicks/005/")) return;
            lease = mining_leases_.emplace(node.index,
                MiningLease{identity, mesh, *rock, *interaction, enabled->GetPropertyValueInContainer(actor), false,
                            node.marker ? enemy_flag(node.marker, L"bVisible") : std::nullopt}).first;
        }

        if (lease->second.redrawn) return;
        if (const auto mesh = mining_stage(node, node.terminal_count);
            mesh && finish_mining_visual(actor, node, *mesh, enabled)) {
            lease->second.redrawn = true;
        }
    }

    /// Restores only the original controls and appearance of the verified leased actor.
    void clear_mining() {
        for (auto& [index, lease] : mining_leases_) {
            auto* actor = static_cast<AActor*>(lease.actor.Get());
            const auto node = usable(actor) ? mining_node(actor, pickup_world(actor)) : std::nullopt;
            if (!node || node->index != index || node->depleted) continue;
            auto* field = scalar(actor, L"bInteractable", L"BoolProperty", 1, actor->GetClassPrivate()->GetPropertiesSize());
            if (field) restore_mining(actor, *node, lease, static_cast<FBoolProperty*>(field));
        }
        mining_leases_.clear();
    }

    std::unordered_map<std::int32_t, MiningLease> mining_leases_; // Current map's local presentation and interaction leases.
