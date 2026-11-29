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
        if (!usable(actor) || !usable(world) || actor->GetWorld() != world ||
            !gathering_class(actor->GetClassPrivate()) || stock_number(actor, L"LureItemID") != 0 ||
            !enemy_flag(actor, L"bAddible").value_or(false)) return std::nullopt;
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
            // The stock initialization treats only a positive state as consumed.
            if (!collected || *collected > 0 || object_field(actor, L"InteractingCharacter") ||
                !interactable(actor) || !visible_part(visual)) return std::nullopt;
        }
        return resource;
    }

    /// Changes only the stock component visibility requested by the completed gathering state.
    static void gather_visibility(UObject* component, bool show) {
        auto* call = function(L"/Script/Engine.SceneComponent:SetVisibility", 2, 8);
        if (!component || !call || !component->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return;
        auto* visibility = scalar(call, L"bNewVisibility", L"BoolProperty", 1, call->GetParmsSize());
        if (!visibility) return;
        alignas(16) std::array<std::byte, 8> frame{};
        static_cast<FBoolProperty*>(visibility)->SetPropertyValueInContainer(frame.data(), show);
        component->ProcessEvent(call, frame.data());
    }

    /// Commits the host's native record before awarding the stock base quantity to the guest.
    static bool consume_gather(AActor* actor, const Gather& resource) {
        const auto current = usable(actor) ? gather(actor, actor->GetWorld()) : std::nullopt;
        if (!current || current->state != resource.state || current->map != resource.map ||
            current->index != resource.index || current->item != resource.item || current->survey != resource.survey) return false;
        auto* enabled = scalar(actor, L"bInteractable", L"BoolProperty", 1, actor->GetClassPrivate()->GetPropertiesSize());
        if (!enabled || !gathering_state(resource, true) || gathering_state(resource) != 1) return false;
        static_cast<FBoolProperty*>(enabled)->SetPropertyValueInContainer(actor, false);
        gather_visibility(gather_mesh(actor), false);
        gather_visibility(object_field(actor, L"MeshAfter"), true);
        gather_visibility(object_field(actor, L"ActionHelp"), false);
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
        auto* particles = object_field(actor, L"PS_CollectionPoint");
        if (auto* stop = function(L"/Script/Engine.ActorComponent:Deactivate", 0, 8);
            particles && stop && particles->IsA(static_cast<UClass*>(stop->GetOuterPrivate()))) {
            particles->ProcessEvent(stop, nullptr);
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
        std::int32_t index{};
        bool depleted{}; // Read from the native persistent hit count, never inferred from motion.
        UObject* rock{}; // Stock mesh component altered by a completed mining interaction.
        UObject* interaction{}; // Stock collision component used to enter mining.
        UObject* terminal{}; // The stock mesh at RockLife - 1.
    };

    /// Uses the stock native getter also called when the mining Blueprint loads.
    static std::optional<std::int32_t> mining_hits(UObject* state, std::int32_t index) {
        auto* get = function(L"/Script/MadeInAbyss.MIAGimmickState:GetMiningPointStateCurrentMap", 3, 16);
        if (!state || !get || !state->IsA(static_cast<UClass*>(get->GetOuterPrivate()))) return std::nullopt;
        const auto size = get->GetParmsSize();
        auto* key = scalar(get, L"Index", L"IntProperty", sizeof(index), size);
        auto* hits = scalar(get, L"PickelCount", L"IntProperty", sizeof(std::int32_t), size);
        if (!key || !hits || !scalar(get, L"ItemId", L"IntProperty", sizeof(std::int32_t), size)) return std::nullopt;
        alignas(16) std::array<std::byte, 16> frame{};
        *key->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = index;
        state->ProcessEvent(get, frame.data());
        return *hits->ContainerPtrToValuePtr<std::int32_t>(frame.data());
    }

    /// Restricts the read to the effective retail stone and crystal placements using the legacy logic.
    static std::optional<MiningNode> mining_node(AActor* actor, UWorld* world) {
        if (!usable(actor) || actor->GetWorld() != world) return std::nullopt;
        constexpr std::wstring_view Stone = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MiningPoint.BP_GM_MiningPoint_C";
        constexpr std::wstring_view Crystal = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MiningPoint_Crystal.BP_GM_MiningPoint_Crystal_C";
        auto* type = actor->GetClassPrivate();
        const auto path = type->GetPathName();
        auto* parent = find(L"/Game/MadeInAbyss/Maps/Gimmicks/005/Blueprints/BP_GM_MiningPoint_Logic.BP_GM_MiningPoint_Logic_C");
        if ((path != Stone && path != Crystal) || !usable(parent) || type->GetSuperClass() != parent) return std::nullopt;

        const auto index = stock_number(actor, L"MiningPointIndex");
        const auto life = stock_number(actor, L"RockLife");
        auto* rock = object_field(actor, L"RockStaticMeshLogic");
        auto* interaction = object_field(actor, L"InteractionCollisionLogic");
        auto* array = scalar(actor, L"RockStaticMeshes", L"ArrayProperty", sizeof(FScriptArray), type->GetPropertiesSize());
        auto* inner = array ? static_cast<FArrayProperty*>(array)->GetInner() : nullptr;
        auto* static_component = static_cast<UClass*>(find(L"/Script/Engine.StaticMeshComponent"));
        auto* primitive = static_cast<UClass*>(find(L"/Script/Engine.PrimitiveComponent"));
        auto* static_mesh = static_cast<UClass*>(find(L"/Script/Engine.StaticMesh"));
        if (!index || *index <= 0 || !life || *life <= 0 || !rock || !interaction ||
            !usable(static_component) || !usable(primitive) || !usable(static_mesh) ||
            !rock->IsA(static_component) || !interaction->IsA(primitive) || !inner ||
            inner->GetClass().GetFName().ToString() != L"ObjectProperty" || inner->GetElementSize() != sizeof(UObject*)) {
            return std::nullopt;
        }
        const auto* stages = array->ContainerPtrToValuePtr<FScriptArray>(actor);
        const auto* assets = static_cast<UObject* const*>(stages->GetData());
        if (stages->Num() < *life || stages->Num() > 8 || stages->Max() < stages->Num() || !assets) return std::nullopt;
        auto* terminal = assets[*life - 1];
        if (!usable(terminal) || !terminal->IsA(static_mesh)) return std::nullopt;
        auto* game = object_field(world, L"OwningGameInstance");
        if (stock_number(game, L"PlayMapNo").value_or(0) <= 0) return std::nullopt;
        auto* state = object_field(game, L"GimmickState");
        const auto hits = mining_hits(state, *index);
        if (!hits || *hits < 0) return std::nullopt;
        return MiningNode{*index, *hits >= *life, rock, interaction, terminal};
    }

    /// Saves local gameplay appearance so a host mirror can be undone after leaving.
    struct MiningLease {
        FWeakObjectPtr actor;
        std::string mesh; // Original typed stock mesh path, reloaded if the guest rock was redrawn.
        std::uint8_t rock_collision{}, interaction_collision{};
        bool enabled{}; // Original bInteractable.
        bool redrawn{}; // A host depletion changed this locally unspent rock.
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

    /// Restores the intact stock mesh only if the guest did not independently finish before authority began.
    static void restore_mining_rock(const MiningNode& node, MiningLease& lease) {
        if (!lease.redrawn || node.depleted) return;
        auto* mesh = load_typed_asset(lease.mesh, L"/Script/Engine.StaticMesh", L"StaticMesh");
        if (!mesh || (object_field(node.rock, L"StaticMesh") != mesh && !bind_item_static_mesh(node.rock, mesh))) return;
        mining_collision(node.rock, lease.rock_collision);
        lease.redrawn = false;
    }

    /// Leaves the guest's stock save untouched and suppresses new local mining interactions.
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
        if (lease == mining_leases_.end()) {
            if (node.depleted || !stock_idle(actor) || object_field(actor, L"InteractingCharacter")) return;
            const auto identity = enemy_identity(actor);
            const auto rock = mining_collision(node.rock);
            const auto interaction = mining_collision(node.interaction);
            const auto mesh = mesh_path(node.rock, L"StaticMesh");
            if (identity.Get() != actor || !rock || !interaction ||
                !std::string_view(mesh).starts_with("/Game/MadeInAbyss/Maps/Gimmicks/005/")) return;
            lease = mining_leases_.emplace(node.index,
                MiningLease{identity, mesh, *rock, *interaction, enabled->GetPropertyValueInContainer(actor), false}).first;
        }

        enabled->SetPropertyValueInContainer(actor, false);
        if (mining_collision(node.interaction) != 0) mining_collision(node.interaction, std::uint8_t{0});
        auto& prior = lease->second;
        if (depleted && !node.depleted) {
            if (object_field(node.rock, L"StaticMesh") == node.terminal || bind_item_static_mesh(node.rock, node.terminal)) {
                if (mining_collision(node.rock) != 0) mining_collision(node.rock, std::uint8_t{0});
                prior.redrawn = true;
            }
        } else {
            restore_mining_rock(node, prior);
        }
    }

    /// Restores only the original controls and appearance of the verified leased actor.
    void clear_mining() {
        for (auto& [index, lease] : mining_leases_) {
            auto* actor = static_cast<AActor*>(lease.actor.Get());
            const auto node = usable(actor) ? mining_node(actor, actor->GetWorld()) : std::nullopt;
            if (!node || node->index != index || node->depleted) continue;
            restore_mining_rock(*node, lease);
            auto* field = scalar(actor, L"bInteractable", L"BoolProperty", 1, actor->GetClassPrivate()->GetPropertiesSize());
            if (field) static_cast<FBoolProperty*>(field)->SetPropertyValueInContainer(actor, lease.enabled);
            mining_collision(node->interaction, lease.interaction_collision);
        }
        mining_leases_.clear();
    }

    std::unordered_map<std::int32_t, MiningLease> mining_leases_; // Current map's local presentation and interaction leases.
