/// Adapts the verified stock loot actors without running a remote pawn through stock interaction scripts.
class SharedLootNative {
    static constexpr auto GimmickClass = L"/Script/MadeInAbyss.MIAGimmickBase";
    static constexpr auto CorpseClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_DeadEnemy.BP_GM_DeadEnemy_C";
    static constexpr auto CorpseDefaults =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_DeadEnemy.Default__BP_GM_DeadEnemy_C";
    static constexpr std::int32_t CorpseCutting = 1; // The stock BeginInteraction enters this phase.
    static constexpr std::int32_t CorpseFinished = 2; // The stock successful AddItems path enters this phase.
    static constexpr auto GroundClass =
        L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickItemOnMapPickable.BP_GimmickItemOnMapPickable_C";
    static constexpr auto FecalClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_OttobusFecal.BP_GM_OttobusFecal_C";
    static constexpr ULONGLONG SampleInterval = 250;
    static constexpr float ViewRange = LootViewRangeCm;

    /// Keeps the separate native stock records distinct even when they share one display kind.
    enum class SourceKind { corpse, drop, gather, placed, fish, fruit, explorer_pack, ore };

    /// Tracks one authoritative native source and its claim state.
    struct Source {
        FWeakObjectPtr actor; // The authoritative stock actor, not its rendered replica.
        FWeakObjectPtr corpse; // The previously authenticated dead enemy referenced by this carcass.
        SourceKind kind{};
        std::int32_t index{}, item{}; // Live native record keys, checked again on claim.
        LootVisual visual; // Frozen geometry for this published source ID.
        bool consumed{};
        std::optional<std::vector<LootStack>> rolled; // A retry must not reroll materials or other stock rewards.
        ULONGLONG fade_until{}; // Set only after the native enemy's exact fade timeline starts.
        bool fade_only{}; // The native enemy had no published stock loot actor.
        std::int32_t fruit_slot{-1}; // An attached apple always belongs to one native tree socket.
        EffectIdentity sparkle_component{}, sparkle_asset{}; // Keep the authored transform stable until activation changes.
        ULONGLONG next_sparkle_attempt{}; // Let a newly loaded component finish its stock initialization.
        ULONGLONG settle_at{}; ///< Recheck a dying mesh once after the stock death animation settles.
        bool range_checked{};
    };

    /// Saved visibility and collision state for a carcass source mesh.
    struct BodyLease {
        FWeakObjectPtr actor; // The exact dead enemy whose mesh powers carcass overlap.
        bool hidden{};
        bool collision{};
    };

    static constexpr std::array GatherPartFields{L"MeshBefore", L"MeshAfter", L"PS_CollectionPoint"};

    /// Original component visibility on one exact stock gathering actor.
    struct GatherPartLease {
        EffectIdentity identity; // Matches only the live component in the same owned field.
        bool visible{};
    };
    using GatherParts = std::array<std::optional<GatherPartLease>, GatherPartFields.size()>;

    /// Restorable state of one exact stock opacity timeline and its mesh material.
    struct GatherFadeTrack {
        EffectIdentity timeline{}, material{};
        float alpha{}, rate{}, position{};
    };

    /// A single pair of guest-owned visual playback leases for an observed harvest.
    struct GatherFade {
        std::array<GatherFadeTrack, 2> tracks{};
        bool running{true};
    };

    /// Keeps one local plant's original visibility and checked stock placement key.
    struct GatherLease {
        enum class Phase { unseen, available, spent };
        GatherParts parts;
        std::uint64_t placement{};
        std::optional<Pose> anchor{}; // Stationary stock actor origin, expressed in the same map as the host row.
        Phase phase{Phase::unseen};
        std::optional<GatherFade> fade{};
    };

    /// Native actor properties temporarily changed to prevent duplicate loot.
    struct VisibilityLease {
        FWeakObjectPtr actor;
        bool hidden{};
        bool collision{};
        bool interactable{};
        std::optional<BodyLease> body;
        std::optional<GatherLease> gathering{};
    };

    /// Verified stock inventory record for a ground pickup.
    struct Drop {
        UObject* state{}; // A current loaded MIAGimmickState owned by the world.
        std::int32_t index{};
        std::int32_t item{};
    };

    /// Native loot candidate collected during a world scan.
    struct Candidate {
        AActor* actor{};
        AActor* corpse{}; // A ground pickup has no referenced enemy.
        SourceKind kind{};
        std::int32_t index{}, item{}; // Stock save slot and reward for non-carcasses.
        std::uint32_t enemy{}; // Link to an existing enemy display when known.
        Pose pose{}; // Live interaction anchor for range ranking.
        float distance{};
        std::int32_t fruit_slot{-1}; // Authored socket in the verified tree indicated by index.
    };

    std::unordered_map<AActor*, Source> sources_; // Checked weak identities prevent reuse of a recycled actor slot.
    std::set<std::uint16_t> spent_mines_; // Retains observed stock states when their sublevels stream out.
    /// Keeps the native state and optional exact stock appearance of one harvested placement.
    struct SpentGather {
        std::uint64_t placement{};
        std::optional<HarvestedPlant> appearance;
        FWeakObjectPtr live{}; // A pre-harvested plant may stream back without an available pickup.
    };
    std::unordered_map<std::int32_t, SpentGather> spent_gathers_; // Retains state through a sublevel unload.
    std::unordered_map<std::uint16_t, FWeakObjectPtr> host_mines_; // Verified live host mining placements.
    std::unordered_map<std::uint16_t, FWeakObjectPtr> guest_unspent_mines_; // A local transition requires this exact prior witness.
    std::vector<std::uint64_t> guest_spent_gathers_; // Latest host view used by guest discovery and stream-in.
    std::vector<std::uint64_t> guest_harvested_keys_; // Settled host visuals may enter range without a new harvest.
    std::set<std::uint64_t> animated_gathers_; // Native fades temporarily stand in for the host's settled visuals.
    std::vector<MiningCompletion> completed_mines_; // Newly finished stock excavations for the network pump.
    SharedViewDistance range_{LootKeepRangeCm};
    bool host_ranges_{}; // Remember the census even when every mesh was already unlimited.
    SharedGlassRocks glass_rocks_; // Tracks only audited stock breakable barriers.
    std::vector<VisibilityLease> hidden_;
    // A streamed actor can begin play after a retry has collected the old world, before a new pawn tick.
    FWeakObjectPtr host_world_;
    FWeakObjectPtr guest_world_;
    MapId map_{};
    std::uint32_t next_id_{};
    ULONGLONG next_host_sample_{};
    ULONGLONG next_guest_sample_{};

    /// Returns a checked pointer to a native integer property.
    static std::int32_t* stock_integer(UObject* object, const wchar_t* name) {
        if (!usable(object)) return nullptr;
        auto* field = scalar(object, name, L"IntProperty", sizeof(std::int32_t),
                             object->GetClassPrivate()->GetPropertiesSize());
        return field ? field->ContainerPtrToValuePtr<std::int32_t>(object) : nullptr;
    }

    static std::optional<std::int32_t> stock_number(UObject* object, const wchar_t* name) {
        auto* number = stock_integer(object, name);
        return number ? std::optional(*number) : std::nullopt;
    }

    /// Asks the native interaction gate without invoking the pickup or cutting animation.
    static std::optional<bool> stock_interaction(AActor* actor) {
        auto* call = actor->GetFunctionByNameInChain(L"IsInteractable");
        if (!usable(call) || call->GetNumParms() != 2 || call->GetParmsSize() > 8) return std::nullopt;
        auto* input = scalar(call, L"gimmickInput", L"EnumProperty", 1, call->GetParmsSize());
        if (!input) input = scalar(call, L"gimmickInput", L"ByteProperty", 1, call->GetParmsSize());
        auto* result = scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize());
        if (!input || !result) return std::nullopt;
        alignas(16) std::array<std::byte, 8> frame{}; // EGimmickInput::Activate.
        actor->ProcessEvent(call, frame.data());
        return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    /// Stock pickup records are only eligible if their saved slot confirms the same live item.
    static std::optional<std::int32_t> dropped_id(UObject* state, std::int32_t index) {
        auto* query = function(L"/Script/MadeInAbyss.MIAGimmickState:GetDroppedItemState", 6, 64);
        if (!usable(state) || !query || !state->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) {
            return std::nullopt;
        }
        const auto size = query->GetParmsSize();
        auto* in = scalar(query, L"Index", L"IntProperty", sizeof(index), size);
        auto* found = scalar(query, L"bFound", L"BoolProperty", 1, size);
        auto* item = scalar(query, L"ItemId", L"IntProperty", sizeof(std::int32_t), size);
        if (!in || !found || !item) return std::nullopt;
        alignas(16) std::array<std::byte, 64> frame{};
        *in->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = index;
        state->ProcessEvent(query, frame.data());
        return static_cast<FBoolProperty*>(found)->GetPropertyValueInContainer(frame.data()) ?
            *item->ContainerPtrToValuePtr<std::int32_t>(frame.data()) : 0;
    }

public:
    /// Uses the stock database to choose the recipient's ordinary or important bag.
    static std::optional<bool> important_item(std::int32_t id) {
        auto* call = function(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:IsImportantItem", 2, 8, true);
        auto* library = find(L"/Script/MadeInAbyss.Default__MIADatabaseFunctionLibrary");
        if (id <= 0 || !call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate()) {
            return std::nullopt;
        }
        auto* item = scalar(call, L"Id", L"IntProperty", sizeof(id), call->GetParmsSize());
        auto* important = scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize());
        if (!item || !important) return std::nullopt;
        alignas(16) std::array<std::byte, 8> frame{};
        *item->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = id;
        library->ProcessEvent(call, frame.data());
        return static_cast<FBoolProperty*>(important)->GetPropertyValueInContainer(frame.data());
    }

private:
    /// Checks whether an item identifier belongs to the supported stock loot set.
    static bool ordinary_item(std::int32_t id) {
        return important_item(id) == false;
    }

    static std::optional<Drop> ground(AActor* actor, UWorld* world) {
        if (!usable(actor) || !usable(world) || pickup_world(actor) != world) return std::nullopt;
        const auto type = actor->GetClassPrivate()->GetPathName();
        const auto family = floor_family(actor->GetClassPrivate());
        if (type != DroppedAppleClass && family == FloorFamily::none) return std::nullopt;
        if (family == FloorFamily::timed && !available_timed_pickup(actor)) return std::nullopt;
        const bool generated = type == DroppedAppleClass || family == FloorFamily::food;
        if (generated ? !generated_pickup_idle(actor) : enemy_flag(actor, L"bInAdvance").value_or(true)) return std::nullopt;
        const auto item = stock_number(actor, L"ItemId");
        const auto index = stock_number(actor, L"GimmickIndex");
        auto* state = object_field(object_field(world, L"OwningGameInstance"), L"GimmickState");
        if (!item || !important_item(*item) || !index || *index < 0 || (generated && !*index) ||
            dropped_id(state, *index) != item ||
            (family == FloorFamily::food && !registered_food_pickup(actor, world, *item))) return std::nullopt;
        return Drop{state, *index, *item};
    }

    /// The stock corpse holds the native enemy; its own mesh and rewards are not independent.
    static AActor* corpse_enemy(AActor* corpse, UWorld* world) {
        if (corpse->GetClassPrivate()->GetPathName() != CorpseClass) return nullptr;
        auto* enemy = object_field(corpse, L"DeadEnemy");
        auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyBase"));
        if (!usable(type) || !enemy || !enemy->IsA(type) || enemy->GetWorld() != world) return nullptr;
        auto* pawn = static_cast<AActor*>(enemy);
        const auto hp = native_float(enemy, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        return hp && std::isfinite(*hp) && *hp <= 0.0f ? pawn : nullptr;
    }

    /// Reads the shared native busy guard before a remotely requested stock pickup.
    static bool stock_idle(AActor* actor) {
        auto* busy = function(L"/Script/MadeInAbyss.MIAGimmickBase:IsBusy", 1, 8);
        if (!busy || !actor->IsA(static_cast<UClass*>(busy->GetOuterPrivate()))) return false;
        auto* busy_result = scalar(busy, L"ReturnValue", L"BoolProperty", 1, busy->GetParmsSize());
        if (!busy_result) return false;
        alignas(16) std::array<std::byte, 8> frame{};
        actor->ProcessEvent(busy, frame.data());
        return !static_cast<FBoolProperty*>(busy_result)->GetPropertyValueInContainer(frame.data());
    }

    /// The stock carcass has its own Activate path; its default phase precedes any local cut.
    static bool corpse_ready(AActor* corpse) {
        auto* defaults = find(CorpseDefaults);
        if (!usable(defaults) || !defaults->HasAnyFlags(RF_ClassDefaultObject) ||
            defaults->GetClassPrivate() != corpse->GetClassPrivate()) return false;
        const auto idle = stock_number(defaults, L"InteractionPhase");
        return idle && *idle != CorpseCutting && *idle != CorpseFinished &&
               stock_number(corpse, L"InteractionPhase") == idle && !object_field(corpse, L"InteractingCharacter");
    }

    /// Reads only the exact published enemy's stock destruction timeline.
    static std::uint16_t native_corpse_fade(AActor* enemy) {
        if (!usable(enemy)) return 0;
        auto* owner = find(L"/Game/MadeInAbyss/Core/Characters/Enemy/BP_EnemyCoreLogic.BP_EnemyCoreLogic_C");
        auto* field = scalar(enemy, L"TimeLineDeadFadeOut", L"ObjectProperty", sizeof(UObject*),
                             enemy->GetClassPrivate()->GetPropertiesSize());
        if (!usable(owner) || !field || field->GetOwnerVariant().ToUObject() != owner) return 0;
        auto* timeline = *field->ContainerPtrToValuePtr<UObject*>(enemy);
        auto* type = find(L"/Script/Engine.TimelineComponent");
        if (!usable(timeline) || !usable(type) || timeline->GetClassPrivate() != type || timeline->GetOuterPrivate() != enemy) return 0;
        auto* playing = function(L"/Script/Engine.TimelineComponent:IsPlaying", 1, 8);
        auto* result = playing ? scalar(playing, L"ReturnValue", L"BoolProperty", 1, playing->GetParmsSize()) : nullptr;
        if (!result || playing->GetOuterPrivate() != type) return 0;
        alignas(8) std::array<std::byte, 8> frame{};
        timeline->ProcessEvent(playing, frame.data());
        if (!static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data())) return 0;
        const auto length = native_float(timeline, L"/Script/Engine.TimelineComponent:GetTimelineLength");
        const auto elapsed = native_float(timeline, L"/Script/Engine.TimelineComponent:GetPlaybackPosition");
        if (!length || *length != 1.0f || !elapsed || *elapsed < 0.0f || *elapsed >= *length) return 0;
        return static_cast<std::uint16_t>(std::ceil((*length - *elapsed) * MaxCorpseFadeMs));
    }

    /// Latches the final visible body without keeping the native source claimable.
    static void start_corpse_fade(Source& source, AActor* enemy, ULONGLONG now, std::uint16_t remaining) {
        source.consumed = true;
        source.fade_until = now + remaining;
        if (auto* mesh = object_field(enemy, L"Mesh")) {
            if (auto body = corpse_body(enemy, mesh)) source.visual.body = *body;
        }
    }

    /// Reads the stock actor interaction gate without starting the interaction.
    static bool interactable(AActor* actor) {
        return enemy_flag(actor, L"bInteractable").value_or(false) && stock_idle(actor) &&
               stock_interaction(actor).value_or(false);
    }

    /// Copies a canonical mesh object path from a checked component property.
    static std::string mesh_path(UObject* component, const wchar_t* property) {
        auto* mesh = object_field(component, property);
        return mesh ? item_name(mesh->GetPathName()) : std::string{};
    }

    /// Keeps the native component's full transform separate from its interaction anchor.
    static std::optional<LootBodyTransform> corpse_body(AActor* enemy, UObject* mesh,
                                                       const wchar_t* component_class = MeshComponentClass) {
        auto* type = static_cast<UClass*>(find(component_class));
        if (!usable(type) || !usable(mesh) || !mesh->IsA(type) || mesh->GetOuterPrivate() != enemy) return std::nullopt;
        LootBodyTransform transform; // UE4's reflected FRotator stores Pitch, Yaw and Roll in order.
        if (!components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", transform.position) ||
            !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", transform.rotation)) return std::nullopt;
        const auto bounded = [](const auto& values, float limit) {
            return std::all_of(values.begin(), values.end(), [limit](float value) { return std::abs(value) <= limit; });
        };
        if (!bounded(transform.position, 10'000'000.0f) || !bounded(transform.rotation, 360.0f)) return std::nullopt;
        return transform;
    }

    /// Resolves the display mesh used for a stock ground pickup.
    static std::string ground_mesh(AActor* actor) {
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.StaticMeshComponent"));
        if (!usable(type)) return {};
        const auto components = actor->K2_GetComponentsByClass(type);
        if (components.Num() < 0 || components.Num() > 32) return {};
        for (auto* component : components) {
            if (usable(component) && component->IsA(type) && visible_part(component)) {
                if (auto mesh = mesh_path(component, L"StaticMesh"); !mesh.empty()) return mesh;
            }
        }
        return {};
    }

    /// Validates the actor identity and its current native source before reusing a published visual.
    static bool same_source(const Source& source, const Candidate& candidate) {
        return source.actor.Get() == candidate.actor && source.kind == candidate.kind &&
               source.corpse.Get() == candidate.corpse && source.index == candidate.index && source.item == candidate.item &&
               source.fruit_slot == candidate.fruit_slot;
    }

    /// Identifies an exact stock gathering montage pair, including class defaults inherited by an actor.
    static LootKind gather_presentation(AActor* actor) {
        auto* normal = object_field(actor, L"CollectingAnimMontage");
        auto* equipped = object_field(actor, L"CollectingAnimMontageWithBackpack");
        if (!normal || !equipped) return LootKind::gather;
        const auto normal_path = normal->GetPathName();
        const auto equipped_path = equipped->GetPathName();
        constexpr std::wstring_view root = L"/Game/MadeInAbyss/Characters/Seeker/Montages/Default/";
        if (!normal_path.starts_with(root) || !equipped_path.starts_with(root)) return LootKind::gather;
        /// Names the two approved stock assets for one gathering presentation.
        struct MontagePair {
            LootKind kind;
            std::wstring_view normal;
            std::wstring_view equipped;
        };
        constexpr MontagePair pairs[] = {
            {LootKind::gather_pluck, L"AM_Seeker_C_PluckUp.AM_Seeker_C_PluckUp",
                L"AM_Seeker_C_PluckUp_Bkpk.AM_Seeker_C_PluckUp_Bkpk"},
            {LootKind::gather_take_out, L"AM_Seeker_C_Hold_M_TakeOut.AM_Seeker_C_Hold_M_TakeOut",
                L"AM_Seeker_C_Hold_M_TakeOut_Bkpk.AM_Seeker_C_Hold_M_TakeOut_Bkpk"},
            {LootKind::gather_bait, L"AM_Seeker_C_PickUpBait.AM_Seeker_C_PickUpBait",
                L"AM_Seeker_C_PickUpBait_Bkpk.AM_Seeker_C_PickUpBait_Bkpk"},
        };
        const auto normal_name = std::wstring_view(normal_path).substr(root.size());
        const auto equipped_name = std::wstring_view(equipped_path).substr(root.size());
        for (const auto& pair : pairs) {
            if (normal_name == pair.normal && equipped_name == pair.equipped) return pair.kind;
        }
        return LootKind::gather;
    }

    /// Captures the visible authored marker from the host's intact stock deposit.
    static std::optional<GatherSparkle> ore_sparkle(AActor* actor, UObject* rock, UObject* marker) {
        constexpr auto Template =
            L"/Game/MadeInAbyss/Effects/Map/Gimmick/CollectionPoint/PS_Collection_Point_Mining.PS_Collection_Point_Mining";
        auto* asset = object_field(marker, L"Template");
        if (!asset || asset->GetPathName() != Template || !visible_part(marker) ||
            gather_timeline_flag(marker, L"/Script/Engine.ActorComponent:IsActive") != true) return std::nullopt;
        GatherSparkle sparkle;
        sparkle.blueprint = enemy_flag(actor, L"bRareMiningPoint").value_or(false) ? 2 : 1;
        // The guest uses the same stock rock-component scale, so the native relative pose is enough.
        if (!component_offset(marker, rock, FName{}, sparkle)) return std::nullopt;
        return valid_gather_sparkle(sparkle) ? std::optional(sparkle) : std::nullopt;
    }

    /// Samples mesh geometry only when the source first enters the authoritative roster.
    static std::optional<LootVisual> capture_loot_visual(const Candidate& candidate) {
        constexpr auto StaticMeshComponent = L"/Script/Engine.StaticMeshComponent";
        if (candidate.kind == SourceKind::ore) {
            const auto node = mining_node(candidate.actor, pickup_world(candidate.actor));
            if (!node || node->minigame || node->index != candidate.index || node->depleted) return std::nullopt;
            auto mesh = mesh_path(node->rock, L"StaticMesh");
            const auto body = corpse_body(candidate.actor, node->rock, StaticMeshComponent);
            if (!body || mesh.size() > MaxLootMeshPath ||
                !std::string_view(mesh).starts_with("/Game/MadeInAbyss/Maps/Gimmicks/005/")) return std::nullopt;
            LootVisual visual{0, LootKind::ore, 0, std::move(mesh), candidate.pose, body};
            visual.sparkle = ore_sparkle(candidate.actor, node->rock, node->marker);
            return visual;
        }
        if (candidate.kind == SourceKind::explorer_pack) {
            const auto pack = explorer_pack(candidate.actor, pickup_world(candidate.actor), false);
            if (!pack) return std::nullopt;
            auto mesh = mesh_path(pack->mesh, L"StaticMesh");
            if (mesh != StockExplorerPackMesh) return std::nullopt;
            return LootVisual{0, LootKind::explorer_pack, 0, std::move(mesh), candidate.pose,
                              corpse_body(candidate.actor, pack->mesh, StaticMeshComponent)};
        }
        if (candidate.kind == SourceKind::corpse) {
            auto* component = object_field(candidate.corpse, L"Mesh");
            auto mesh = mesh_path(component, L"SkeletalMesh");
            if (!stock_enemy_mesh(mesh) || mesh.size() > MaxLootMeshPath) return std::nullopt;
            return LootVisual{0, LootKind::corpse, candidate.enemy, std::move(mesh), candidate.pose,
                              corpse_body(candidate.corpse, component)};
        }
        if (candidate.kind == SourceKind::fish) {
            auto fish = fish_on_ground(candidate.actor);
            if (!fish || fish->fish != candidate.index) return std::nullopt;
            const auto body = corpse_body(candidate.actor, fish->body);
            if (!body) return std::nullopt;
            return LootVisual{0, LootKind::fish, 0, std::move(fish->mesh), candidate.pose, body};
        }
        const auto actor_class = candidate.actor->GetClassPrivate()->GetPathName();
        if (actor_class == DroppedAppleClass) {
            auto* mesh = object_field(candidate.actor, L"AppleMesh");
            const auto path = mesh_path(mesh, L"SkeletalMesh");
            const auto body = corpse_body(candidate.actor, mesh);
            if (path != StockAppleMesh || !body) return std::nullopt;
            const auto kind = candidate.kind == SourceKind::fruit ? LootKind::fruit : LootKind::ground_skeletal;
            return LootVisual{0, kind, 0, path, candidate.pose, body};
        }
        const bool gathering = candidate.kind == SourceKind::gather;
        auto* component = gathering ? gather_mesh(candidate.actor) : nullptr;
        if (gathering && !component) {
            const auto body = corpse_body(candidate.actor, gather_marker(candidate.actor), GatherMarkerComponent);
            if (!body) return std::nullopt;
            const auto marker = item_name(actor_class) == StockSporeMarker ? StockSporeMarker : StockBaitMarker;
            return LootVisual{0, LootKind::gather_marker, 0, std::string(marker), candidate.pose, body};
        }
        auto mesh = gathering ? mesh_path(component, L"StaticMesh") : ground_mesh(candidate.actor);
        if (mesh.empty() || mesh.size() > MaxLootMeshPath) return std::nullopt;
        // Stock lure and marking pickups use the Hold TakeOut montage family.
        auto kind = gathering ? gather_presentation(candidate.actor) : LootKind::ground;
        if (!gathering) {
            if (actor_class == FecalClass && mesh == StockFecalMesh) kind = LootKind::ground_take_out;
            else if (actor_class == MarkingPickupClass ||
                (candidate.kind == SourceKind::drop && floor_family(candidate.actor->GetClassPrivate()) == FloorFamily::food)) {
                kind = LootKind::ground_lure;
            }
        }
        return LootVisual{0, kind, 0, std::move(mesh), candidate.pose,
                          gathering ? corpse_body(candidate.actor, component, StaticMeshComponent) : std::nullopt};
    }

#include "shared_loot_operations.inc"
#include "shared_loot_resources.inc"
#include "mining_effects.inc"
#include "shared_loot_quest.inc"
#include "shared_pickup_drops.inc"
#include "shared_pickup_fish.inc"
#include "shared_tree_apples.inc"
#include "shared_loot_reach.inc"
#include "shared_routes.inc"

    /// Calls the exact stock cutter's GetItems and copies only its verified inventory fields.
    static std::optional<std::vector<LootStack>> carve_items(AActor* corpse) {
        auto* call = corpse->GetFunctionByNameInChain(L"GetItems");
        if (!usable(call) || call->GetNumParms() != 1 || call->GetParmsSize() > 32 ||
            call->GetOuterPrivate() != corpse->GetClassPrivate()) return std::nullopt;
        auto* out = scalar(call, L"OutItems", L"ArrayProperty", sizeof(FScriptArray), call->GetParmsSize());
        auto* inner = out ? static_cast<FArrayProperty*>(out)->GetInner() : nullptr;
        constexpr std::size_t stride = 16; // Retail FMIAItem includes four bytes of unreflected storage.
        if (!inner || inner->GetClass().GetFName().ToString() != L"StructProperty" ||
            inner->GetElementSize() != stride) return std::nullopt;
        auto* type = static_cast<FStructProperty*>(inner)->GetStruct().Get();
        if (!usable(type) || type->GetPathName() != L"/Script/MadeInAbyss.MIAItem" ||
            type->GetStructureSize() != stride) return std::nullopt;
        auto* id = scalar(type, L"Id", L"IntProperty", sizeof(std::int32_t), stride);
        auto* num = scalar(type, L"Num", L"IntProperty", sizeof(std::int32_t), stride);
        auto* work = scalar(type, L"Work", L"IntProperty", sizeof(std::int32_t), stride);
        if (!id || !num || !work) return std::nullopt;
        alignas(16) std::array<std::byte, 32> frame{};
        corpse->ProcessEvent(call, frame.data());
        const auto release = [](FScriptArray* array) { array->Empty(0, stride, alignof(std::int32_t)); };
        const std::unique_ptr<FScriptArray, decltype(release)> list(out->ContainerPtrToValuePtr<FScriptArray>(frame.data()), release);
        auto* entries = static_cast<std::byte*>(list->GetData());
        if (list->Num() < 0 || list->Num() > static_cast<int>(MaxLootStacks) || (list->Num() && !entries)) {
            return std::nullopt;
        }
        std::vector<LootStack> result;
        for (int index = 0; index < list->Num(); ++index) {
            auto* entry = entries + index * stride;
            const auto item = *id->ContainerPtrToValuePtr<std::int32_t>(entry);
            const auto count = *num->ContainerPtrToValuePtr<std::int32_t>(entry);
            const auto value = *work->ContainerPtrToValuePtr<std::int32_t>(entry);
            /// Stock MakeMIAItem resolves a -1 work parameter to the database default when present.
            if (item <= 0 || count != 1 || value < -1 || !ordinary_item(item)) return std::nullopt;
            result.push_back({static_cast<std::uint32_t>(item), static_cast<std::uint32_t>(count), value});
        }
        return result;
    }

    /// Captures original guest state and uses the same controls for a committed host claim.
    static std::optional<VisibilityLease> hide(AActor* actor, bool check_interaction = true) {
        const auto hidden = enemy_flag(actor, L"bHidden");
        auto* field = scalar(actor, L"bInteractable", L"BoolProperty", 1,
                             actor->GetClassPrivate()->GetPropertiesSize());
        const auto identity = enemy_identity(actor);
        if (!hidden || !field || identity.Get() != actor) return std::nullopt;
        auto* enabled = static_cast<FBoolProperty*>(field);
        const VisibilityLease prior{identity, *hidden, actor->GetActorEnableCollision(),
                                    enabled->GetPropertyValueInContainer(actor), std::nullopt};
        enabled->SetPropertyValueInContainer(actor, false);
        actor->SetActorEnableCollision(false);
        actor->SetActorHiddenInGame(true);
        if (enabled->GetPropertyValueInContainer(actor) || actor->GetActorEnableCollision() ||
            !enemy_flag(actor, L"bHidden").value_or(false) ||
            (check_interaction && stock_interaction(actor).value_or(true))) {
            restore(prior);
            return std::nullopt;
        }
        return prior;
    }

    /// Matches each gathering field to its exact owned stock scene component type.
    static UObject* gather_part(AActor* actor, std::size_t index) {
        auto* component = pickup_scene(actor, GatherPartFields[index]);
        const auto* type = index == 2 ? GatherMarkerComponent : L"/Script/Engine.StaticMeshComponent";
        return component && component->GetClassPrivate() == find(type) ? component : nullptr;
    }

    /// Shows only the stock collected mesh once the host has committed this authored plant.
    static bool display_gather_parts(AActor* actor, GatherParts& parts, bool spent, bool fading = false) {
        auto* after = spent ? gather_part(actor, 1) : nullptr;
        const bool collected_visible = after && object_field(after, L"StaticMesh");
        for (std::size_t index = 0; index < parts.size(); ++index) {
            if (fading && index < 2) continue; // The stock timelines own visibility during the fade.
            auto* component = spent && index == 1 ? after : gather_part(actor, index);
            const auto visible = component ? enemy_flag(component, L"bVisible") : std::nullopt;
            if (!visible) continue;
            auto& part = parts[index];
            if (!part || !part->identity.matches(component)) part = GatherPartLease{EffectIdentity(component), *visible};
            const bool shown = collected_visible && index == 1; // The completed native branch displays MeshAfter alone.
            if (*visible != shown) pickup_visibility(component, shown, false);
        }
        return collected_visible;
    }

    /// Restores visibility only for the exact components still owned by the original stock plant.
    static void restore_gather_parts(AActor* actor, const GatherParts& parts) {
        for (std::size_t index = 0; index < parts.size(); ++index) {
            const auto& part = parts[index];
            if (!part) continue;
            auto* component = gather_part(actor, index);
            if (component && part->identity.matches(component) && enemy_flag(component, L"bVisible") != part->visible) {
                pickup_visibility(component, part->visible, false);
            }
        }
    }

    /// Restores only native actor state captured by the matching lease.
    static void restore(const VisibilityLease& prior) {
        auto* actor = static_cast<AActor*>(prior.actor.Get());
        if (usable(actor)) {
            if (prior.gathering) {
                if (prior.gathering->fade) restore_gather_fade(actor, *prior.gathering->fade);
                restore_gather_parts(actor, prior.gathering->parts);
            }
            auto* field = scalar(actor, L"bInteractable", L"BoolProperty", 1,
                                 actor->GetClassPrivate()->GetPropertiesSize());
            if (field) static_cast<FBoolProperty*>(field)->SetPropertyValueInContainer(actor, prior.interactable);
            actor->SetActorEnableCollision(prior.collision);
            actor->SetActorHiddenInGame(prior.hidden);
        }
        if (prior.body) restore_body(*prior.body);
    }

    /// Restores the carcass mesh state saved before display suppression.
    static void restore_body(const BodyLease& prior) {
        auto* body = static_cast<AActor*>(prior.actor.Get());
        if (!usable(body)) return;
        body->SetActorHiddenInGame(prior.hidden);
        body->SetActorEnableCollision(prior.collision);
    }

    /// Stock carcass prompts register on the enemy mesh, which remains separate from the gimmick actor.
    static bool hide_body(AActor* body, std::optional<BodyLease>& saved) {
        const auto hidden = enemy_flag(body, L"bHidden");
        const auto identity = enemy_identity(body);
        if (!hidden || identity.Get() != body || (saved && saved->actor.Get() != body)) return false;
        const BodyLease prior{identity, *hidden, body->GetActorEnableCollision()};
        if (prior.hidden && !prior.collision) return true; // Another lease may already have hidden it.
        body->SetActorEnableCollision(false);
        body->SetActorHiddenInGame(true);
        if (!enemy_flag(body, L"bHidden").value_or(false) || body->GetActorEnableCollision()) {
            restore_body(prior);
            return false;
        }
        if (!saved) saved = prior;
        return true;
    }

    /// Commits a ground pickup through its verified native inventory record.
    static bool consume_ground(AActor* actor, const Drop& drop) {
        if (const auto marker = consume_marking_drop(actor, drop)) return *marker;
        const auto prior = hide(actor);
        if (!prior) return false;
        const auto visible = pickup_visible_parts(actor);
        if (visible) apply_stock_pickup_visual(actor);
        /// Its own ReceiveDestroyed removes the verified dropped-item record.
        actor->K2_DestroyActor();
        if (dropped_id(drop.state, drop.index) != 0) {
            if (visible && prior->actor.Get() == actor) restore_pickup_parts(actor, *visible);
            restore(*prior);
            return false;
        }
        return true;
    }

    /// Completes a carcass claim through the stock dismantle state path.
    static bool consume_corpse(AActor* corpse, AActor* enemy) {
        auto* call = enemy->GetFunctionByNameInChain(L"EventDestroy");
        auto* expected = find(L"/Game/MadeInAbyss/Core/Characters/Enemy/BP_EnemyCoreLogic.BP_EnemyCoreLogic_C:EventDestroy");
        auto* phase = stock_integer(corpse, L"InteractionPhase");
        if (!usable(call) || call != expected || call->GetNumParms() != 1 || call->GetParmsSize() > 8 ||
            !scalar(call, L"bInstantDeath", L"BoolProperty", 1, call->GetParmsSize()) || !phase ||
            !hide(corpse, false)) return false;
        *phase = CorpseFinished; // Close the native carcass before finalizing its own dead enemy.
        alignas(16) std::array<std::byte, 8> frame{};
        enemy->ProcessEvent(call, frame.data()); // The same finalization used by a successful stock cut.
        return true;
    }

    /// Restores guest-side native loot actors when leaving the shared map.
    void clear_guest() {
        clear_mining();
        glass_rocks_.clear();
        guest_routes_.clear();
        route_changes_.clear();
        guest_unspent_mines_.clear();
        guest_spent_gathers_.clear();
        guest_harvested_keys_.clear();
        animated_gathers_.clear();
        completed_mines_.clear();
        for (const auto& prior : hidden_) restore(prior);
        hidden_.clear();
        guest_world_ = FWeakObjectPtr{};
        next_guest_sample_ = 0;
    }

    /// Holds one reversible visibility lease when the current guest world owns a duplicate.
    void suppress_actor(AActor* actor, UWorld* world, const LootView* view = nullptr) {
        if (!world || world != guest_world_.Get() || !usable(actor) || pickup_world(actor) != world) return;
        auto* dead = corpse_enemy(actor, world);
        const auto state = std::find_if(hidden_.begin(), hidden_.end(), [actor](const auto& prior) {
            return prior.actor.Get() == actor;
        });
        if (state == hidden_.end()) {
            const auto gathering = dead ? std::nullopt : gather(actor, world, false);
            if (dead ? !ordinary_enemy(dead, world) || !corpse_ready(actor) :
                !gathering && !ground(actor, world) && !fish_on_ground(actor, false) &&
                    !quest_pickup(actor, world, false) && !tree_apple(actor, world) &&
                    !explorer_pack(actor, world, false)) return;
            auto prior = hide(actor, !dead);
            if (!prior) return;
            if (gathering) {
                auto& lease = prior->gathering.emplace();
                lease.placement = spent_gather_placement(actor, *gathering);
                if (lease.placement) {
                    const auto pose = actor_pose(actor);
                    if (finite(pose)) lease.anchor = pose;
                }
                show_gather_lease(actor, lease, view);
            }
            if (!dead || hide_body(dead, prior->body)) hidden_.push_back(std::move(*prior));
            else restore(*prior);
            return;
        }
        if (state->body && state->body->actor.Get() != dead) {
            restore(*state);
            hidden_.erase(state);
            return;
        }
        if (dead) hide_body(dead, state->body);
        if (state->gathering) {
            if (actor->GetActorEnableCollision() || enemy_flag(actor, L"bInteractable").value_or(false)) {
                if (!hide(actor, true)) return;
            }
            show_gather_lease(actor, *state->gathering, view);
            return;
        }
        if (!enemy_flag(actor, L"bHidden").value_or(false) || actor->GetActorEnableCollision() ||
            enemy_flag(actor, L"bInteractable").value_or(false)) hide(actor, !dead);
    }

    /// Identifies a previously displayed authoritative plant without relying on the guest's private pickup state.
    static bool host_gather_visible(AActor* actor, const GatherLease& lease, const LootView& view) {
        if (!lease.anchor) return false;
        const auto nearby = [&](const LootVisual& item) {
            return gather_loot(item.kind) && item.kind != LootKind::gather_marker && !item.fade_ms &&
                loot_distance_squared(*lease.anchor, item.pose) <= 1.0f;
        };
        const auto first = std::find_if(view.items.begin(), view.items.end(), nearby);
        if (first == view.items.end()) return false;
        auto* before = gather_part(actor, 0);
        const auto mesh = before ? mesh_path(before, L"StaticMesh") : std::string{};
        return !mesh.empty() && std::count_if(first, view.items.end(), [&](const LootVisual& item) {
            return nearby(item) && item.mesh == mesh;
        }) == 1;
    }

    /// Uses the local actor's original meshes and materials without changing its stock save record.
    void show_gather_lease(AActor* actor, GatherLease& lease, const LootView* view) {
        const bool spent = lease.placement && std::binary_search(guest_spent_gathers_.begin(), guest_spent_gathers_.end(),
                                                                 lease.placement);
        if (!spent) {
            if (lease.fade) {
                restore_gather_fade(actor, *lease.fade);
                lease.fade.reset();
            }
            if (lease.phase == GatherLease::Phase::spent) lease.phase = GatherLease::Phase::unseen;
            if (view && lease.phase == GatherLease::Phase::unseen && host_gather_visible(actor, lease, *view)) {
                lease.phase = GatherLease::Phase::available;
            }
        } else {
            if (lease.phase == GatherLease::Phase::available) lease.fade = start_gather_fade(actor);
            lease.phase = GatherLease::Phase::spent;
        }
        if (lease.fade && lease.fade->running) {
            const auto playing = gather_fade_playing(actor, *lease.fade);
            if (!playing) {
                restore_gather_fade(actor, *lease.fade);
                lease.fade.reset();
            } else {
                lease.fade->running = *playing;
            }
        }
        const bool fading = lease.fade && lease.fade->running;
        if (fading) animated_gathers_.insert(lease.placement);
        else if (lease.placement) animated_gathers_.erase(lease.placement);
        const bool shared_finish = spent && std::binary_search(guest_harvested_keys_.begin(), guest_harvested_keys_.end(),
                                                               lease.placement);
        const bool shown = display_gather_parts(actor, lease.parts, spent && (fading || !shared_finish), fading);
        if (enemy_flag(actor, L"bHidden") == shown) actor->SetActorHiddenInGame(!shown);
    }

public:
    /// Handles only the caller-verified stock death timeline update for this native enemy.
    bool observe_fade(AActor* enemy, std::uint32_t enemy_id, ULONGLONG now) {
        auto* world = static_cast<UWorld*>(host_world_.Get());
        if (!world || !map_ || !usable(enemy) || pickup_world(enemy) != world) return false;
        // OnActivityEnd shares this timeline with death. Never turn a living
        // retirement into a reliable corpse fade on the other machines.
        if (PeerHealthHud::living(enemy) &&
            native_float(enemy, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0.f) > 0.f) return false;
        const auto published = std::find_if(sources_.begin(), sources_.end(), [&](const auto& entry) {
            return entry.second.kind == SourceKind::corpse && entry.second.corpse.Get() == enemy;
        });
        if (published != sources_.end() && published->second.fade_until) return false;
        const auto measured = native_corpse_fade(enemy);
        const auto remaining = measured ? measured : MaxCorpseFadeMs; // The exact authored callback is already verified.
        if (published != sources_.end()) {
            auto& source = published->second;
            if (!source.visual.enemy) source.visual.enemy = enemy_id;
            start_corpse_fade(source, enemy, now, remaining);
        } else {
            if (!enemy_id || sources_.count(enemy) ||
                (!ordinary_enemy(enemy, world) && !view_only_silkfang(enemy, world)) ||
                std::count_if(sources_.begin(), sources_.end(), [](const auto& entry) {
                    return entry.second.fade_only;
                }) >= static_cast<std::ptrdiff_t>(MaxSharedEnemies)) return false;
            auto* mesh = object_field(enemy, L"Mesh");
            auto path = mesh_path(mesh, L"SkeletalMesh");
            const auto pose = actor_pose(enemy);
            const auto identity = enemy_identity(enemy);
            if (identity.Get() != enemy || !finite(pose) || !stock_enemy_mesh(path)) return false;
            if (++next_id_ == 0) ++next_id_;
            auto& row = sources_.emplace(enemy, Source{identity, identity, SourceKind::corpse, 0, 0,
                {next_id_, LootKind::corpse, enemy_id, std::move(path), pose}, true, std::nullopt, 0, true}).first->second;
            row.visual.corpse_skin = stock_material_id(enemy, row.visual.mesh);
            start_corpse_fade(row, enemy, now, remaining);
        }
        next_host_sample_ = 0; // Let the current game-thread tick publish the reliable phase.
        return true;
    }

    bool tracking(UWorld* world, MapId map) const { return world && host_world_.Get() == world && map_ == map; }

    std::optional<LootView> capture(AActor* player, UWorld* world, MapId map,
                                    const std::vector<RemotePlayer>& peers, const EnemyMirror& enemies, ULONGLONG now) {
        if (!usable(world) || !map) return std::nullopt;
        if (!tracking(world, map)) {
            range_.restore();
            host_routes_.clear();
            sources_.clear();
            spent_mines_.clear();
            spent_gathers_.clear();
            host_mines_.clear();
            host_world_ = world;
            map_ = map;
            next_host_sample_ = 0;
        }
        if (now < next_host_sample_) return std::nullopt;
        next_host_sample_ = now + SampleInterval;
        host_ranges_ = true;
        glass_rocks_.capture(world, spent_mines_);
        for (auto& entry : sources_) {
            auto& source = entry.second;
            auto* enemy = static_cast<AActor*>(source.corpse.Get());
            if (source.kind != SourceKind::corpse || source.fade_until || !usable(enemy) || pickup_world(enemy) != world) continue;
            if (const auto remaining = native_corpse_fade(enemy)) {
                start_corpse_fade(source, enemy, now, remaining);
            }
        }
        std::erase_if(sources_, [world, now](const auto& entry) {
            auto* actor = entry.second.actor.Get();
            return entry.second.fade_until <= now && (!usable(actor) || pickup_world(static_cast<AActor*>(actor)) != world);
        });
        const auto local = actor_pose(player);
        const auto distance_to_party = [&](const Pose& pose) {
            auto distance = loot_distance_squared(pose, local);
            for (const auto& peer : peers) {
                if (peer.map == map && finite(peer.pose)) distance = std::min(distance, loot_distance_squared(pose, peer.pose));
            }
            return distance;
        };
        static const FName stone_mine(L"BP_GM_MiningPoint_C", FNAME_Add);
        static const FName crystal_mine(L"BP_GM_MiningPoint_Crystal_C", FNAME_Add);
        static const FName new_mine(L"BP_GM_NewMiningPoint_C", FNAME_Add);
        std::vector<Candidate> candidates;
        std::unordered_map<std::int32_t, AActor*> collecting_slots; // A null owner marks an ambiguous native record.
        struct GatherObservation {
            AActor* actor{};
            std::int32_t slot{};
            std::uint64_t placement{};
            bool depleted{};
        };
        std::vector<GatherObservation> gather_observations;
        // Classify only classes present in this sweep. No global searches for absent pickup types.
        struct PickupClass {
            bool carcass{}, fishing{}, apple{}, backpack{}, gathering{}, supported{};
        };
        std::unordered_map<UClass*, PickupClass> classes;
        RouteScan routes{route_state(world)};
        const bool ok = for_each_stock_actor(player, world, GimmickClass, [&](AActor* actor) {
            if (route_actor(routes, actor)) return;
            auto* type = actor->GetClassPrivate();
            const auto name = type->GetNamePrivate();
            if (name == stone_mine || name == crystal_mine || name == new_mine) {
                if (const auto mine = mining_node(actor, world); mine && mine->index < GlassRockIndexBit) {
                    watch_mine(actor, *mine, player, map);
                    if (!mine->minigame) {
                        const auto prior = sources_.find(actor);
                        const bool known = prior != sources_.end() && prior->second.actor.Get() == actor &&
                            prior->second.kind == SourceKind::ore && prior->second.index == mine->index;
                        const bool busy = known && object_field(actor, L"InteractingCharacter");
                        if (mine->depleted || (!busy && !interactable(actor)) || enemy_flag(actor, L"bHidden").value_or(true) ||
                            enemy_flag(mine->rock, L"bVisible") != true) return;
                        const auto pose = actor_pose(actor);
                        if (!finite(pose)) return;
                        const auto distance = distance_to_party(pose);
                        const bool known_reach = known && valid_loot_reach(prior->second.visual.reach);
                        if (distance <= ViewRange * ViewRange &&
                            (known_reach || stock_loot_reach(actor, SourceKind::ore, nullptr, pose))) {
                            candidates.push_back({actor, nullptr, SourceKind::ore, mine->index, 0, 0, pose, distance});
                        }
                        return;
                    }
                    const auto index = static_cast<std::uint16_t>(mine->index);
                    const auto found = host_mines_.find(index);
                    if (found != host_mines_.end() && usable(found->second.Get()) && found->second.Get() != actor) return;
                    host_mines_.insert_or_assign(index, enemy_identity(actor));
                    if (!mine->depleted) spent_mines_.erase(index);
                    else if (spent_mines_.size() < MaxDepletedMines &&
                        (!mine->minigame || (!object_field(actor, L"InteractingCharacter") && stock_idle(actor)))) {
                        spent_mines_.insert(index);
                    }
                }
                return;
            }
            auto [entry, added] = classes.try_emplace(type);
            if (added) {
                auto& kind = entry->second;
                const auto path = type->GetPathName();
                kind.carcass = path == CorpseClass;
                kind.fishing = path == FilletClass;
                kind.apple = path == DroppedAppleClass;
                kind.backpack = explorer_pack_name(type);
                if (auto* parent = type->GetSuperClass()) {
                    const auto base = parent->GetPathName();
                    kind.gathering = base == GatheringClass || base == BaitGatheringClass;
                }
                kind.supported = kind.carcass || kind.fishing || kind.apple || kind.backpack || kind.gathering ||
                                 floor_family(type) != FloorFamily::none;
            }
            const auto& [carcass, fishing, apple, backpack, gathering, supported] = entry->second;
            if (!supported) return;
            if (backpack || gathering) {
                if (const auto slot = collecting_slot(actor)) {
                    const auto [owner, first] = collecting_slots.try_emplace(*slot, actor);
                    if (!first && owner->second != actor) owner->second = nullptr;
                }
            }
            const auto node = gathering ? gather(actor, world, false) : std::nullopt;
            const auto collected = node ? gathering_state(*node) : std::nullopt;
            if (node && collected) {
                if (const auto placement = spent_gather_placement(actor, *node);
                    placement && (*collected <= 0 || object_field(gather_part(actor, 1), L"StaticMesh"))) {
                    gather_observations.push_back({actor, node->index, placement, *collected > 0});
                }
            }
            const auto published = sources_.find(actor);
            const auto known = published != sources_.end() && published->second.actor.Get() == actor;
            if (fishing && known && published->second.kind == SourceKind::fish) {
                if (stock_number(actor, L"InteractionPhase") == 2) {
                    auto& source = published->second;
                    if (!source.consumed) {
                        source.consumed = true;
                        source.fade_until = now + MaxFishFadeMs;
                    }
                    return;
                }
            }
            if (!carcass) {
                if (!enemy_flag(actor, L"bInteractable").value_or(false) &&
                    !(known && (fishing || gathering || backpack) && object_field(actor, L"InteractingCharacter"))) return;
                // Gathering and tree fruit availability comes from the host's stock records.
                if (!gathering && !apple && enemy_flag(actor, L"bHidden").value_or(true)) return;
                if (!gathering && !fishing && stock_number(actor, L"InteractionPhase") == 2) {
                    auto* scene = pickup_scene(actor, apple ? L"PhysicsCollisionLogic" : L"DefaultSceneRoot");
                    if (scene && enemy_flag(scene, L"bVisible") == false) return;
                }
            }
            const auto pose = actor_pose(actor);
            if (!finite(pose)) return;
            const auto distance = distance_to_party(pose);
            if (distance > ViewRange * ViewRange) return;
            if (carcass) {
                auto* enemy = corpse_enemy(actor, world);
                if (!enemy) return;
                const auto fade_only = sources_.find(enemy);
                if (fade_only != sources_.end() && fade_only->second.fade_only && fade_only->second.corpse.Get() == enemy) return;
                const auto id = enemies.live_enemy_id(enemy);
                const Candidate candidate{actor, enemy, SourceKind::corpse, 0, 0, id, pose, distance};
                const auto source = sources_.find(actor);
                const bool known_body = source != sources_.end() && same_source(source->second, candidate);
                if (known_body ? source->second.consumed : !id && !ordinary_enemy(enemy, world)) return;
                // Keep an already displayed body through the host's stock dismantle animation.
                if (!corpse_ready(actor) && (!known_body || stock_number(actor, L"InteractionPhase") != CorpseCutting)) return;
                candidates.push_back(candidate);
                return;
            }
            if (backpack) {
                const auto pack = explorer_pack(actor, world, !known);
                if (pack && collecting_state(pack->state, pack->map, pack->index).value_or(1) <= 0 &&
                    (interactable(actor) || (known && object_field(actor, L"InteractingCharacter")))) {
                    candidates.push_back({actor, nullptr, SourceKind::explorer_pack, pack->index, 0, 0, pose, distance});
                }
            } else if (fishing) {
                if (const auto fish = fish_on_ground(actor)) {
                    candidates.push_back({actor, nullptr, SourceKind::fish, fish->fish, 0, 0, pose, distance});
                } else if (known && !published->second.consumed && stock_number(actor, L"InteractionPhase") == 1 &&
                           object_field(actor, L"InteractingCharacter")) {
                    candidates.push_back({actor, nullptr, SourceKind::fish, published->second.index, 0, 0, pose, distance});
                }
            } else if (gathering) {
                if (node && collected == 0 &&
                    (interactable(actor) || (known && object_field(actor, L"InteractingCharacter")))) {
                    candidates.push_back({actor, nullptr, SourceKind::gather, node->index, node->item, 0, pose, distance});
                }
            } else if (const auto fruit = tree_apple(actor, world)) {
                const Candidate candidate{actor, nullptr, SourceKind::fruit, fruit->index, AppleItem, 0, pose, distance, fruit->slot};
                const auto source = sources_.find(actor);
                if ((source != sources_.end() && same_source(source->second, candidate)) || saved_apple(*fruit) == true) {
                    candidates.push_back(candidate);
                }
            } else if (const auto drop = ground(actor, world)) {
                candidates.push_back({actor, nullptr, SourceKind::drop, drop->index, drop->item, 0, pose, distance});
            } else if (const auto pickup = quest_pickup(actor, world)) {
                candidates.push_back({actor, nullptr, SourceKind::placed, pickup->index, pickup->item, 0, pose, distance});
            }
        }, pickup_world);
        if (!ok) return std::nullopt;
        for (const auto& observed : gather_observations) {
            const auto owner = collecting_slots.find(observed.slot);
            const bool unique = owner != collecting_slots.end() && owner->second == observed.actor;
            if (!unique || !observed.depleted) {
                spent_gathers_.erase(observed.slot);
                continue;
            }
            auto found = spent_gathers_.find(observed.slot);
            if (found == spent_gathers_.end()) {
                if (spent_gathers_.size() >= MaxDepletedGathers) continue;
                found = spent_gathers_.try_emplace(observed.slot).first;
            }
            auto& state = found->second;
            if (state.placement != observed.placement) state = SpentGather{observed.placement};
            if (state.live.Get() != observed.actor) {
                state.live = enemy_identity(observed.actor);
                range_.pickup(observed.actor);
            }
            if (!state.appearance) {
                const auto source = sources_.find(observed.actor);
                const auto* prior = source != sources_.end() && source->second.actor.Get() == observed.actor &&
                    source->second.kind == SourceKind::gather &&
                    gather_placement_key(source->second.index, source->second.item) == observed.placement
                    ? &source->second.visual : nullptr;
                state.appearance = capture_harvested_plant(observed.actor, state.placement, prior);
            }
        }
        std::stable_sort(candidates.begin(), candidates.end(), [](const auto& left, const auto& right) {
            return left.distance < right.distance;
        });
        LootView view{map, {}};
        capture_routes(player, routes, view);
        view.depleted_mines.assign(spent_mines_.begin(), spent_mines_.end());
        view.depleted_gathers.reserve(spent_gathers_.size());
        for (const auto& entry : spent_gathers_) {
            const auto& state = entry.second;
            view.depleted_gathers.push_back(state.placement);
            if (state.appearance) view.harvested_plants.push_back(*state.appearance);
        }
        std::sort(view.depleted_gathers.begin(), view.depleted_gathers.end());
        std::ranges::sort(view.harvested_plants, {}, &HarvestedPlant::placement);
        for (const auto& entry : sources_) {
            const auto& source = entry.second;
            if (source.fade_until <= now || view.items.size() >= MaxHostLootSources) continue;
            view.items.push_back(source.visual);
            view.items.back().fade_ms = static_cast<std::uint16_t>(source.fade_until - now);
        }
        for (const auto& entry : candidates) {
            if (view.items.size() >= MaxHostLootSources) break;
            if (entry.kind == SourceKind::explorer_pack && collecting_slots[entry.index] != entry.actor) continue;
            auto source = sources_.find(entry.actor);
            if (source == sources_.end() || !same_source(source->second, entry)) {
                auto visual = capture_loot_visual(entry);
                if (!visual) continue;
                if (entry.kind == SourceKind::corpse) visual->corpse_skin = stock_material_id(entry.corpse, visual->mesh);
                visual->reach = stock_loot_reach(entry.actor, entry.kind, entry.corpse, entry.pose).value_or(LootReach{});
                const auto identity = enemy_identity(entry.actor);
                const auto corpse = entry.corpse ? enemy_identity(entry.corpse) : FWeakObjectPtr{};
                if (identity.Get() != entry.actor || corpse.Get() != entry.corpse) continue;
                if (++next_id_ == 0) ++next_id_;
                visual->id = next_id_;
                source = sources_.insert_or_assign(entry.actor, Source{identity, corpse, entry.kind,
                    entry.index, entry.item, std::move(*visual), false, std::nullopt}).first;
                source->second.fruit_slot = entry.fruit_slot;
                if (entry.kind == SourceKind::corpse) source->second.settle_at = now + 1000;
            }
            auto& cached = source->second;
            if (cached.consumed) continue;
            if (!cached.range_checked && entry.kind != SourceKind::corpse) {
                range_.pickup(entry.actor);
                cached.range_checked = true;
            }
            if (entry.kind == SourceKind::gather && cached.visual.kind != LootKind::gather_marker) {
                refresh_gather_sparkle(entry.actor, cached, now);
            }
            if (entry.kind == SourceKind::ore && !cached.visual.sparkle && now >= cached.next_sparkle_attempt) {
                cached.next_sparkle_attempt = now + 1000; // The stock marker may activate after the rock is registered.
                auto* rock = pickup_scene(entry.actor, L"RockStaticMeshLogic");
                auto* marker = pickup_scene(entry.actor, L"PS_CollectionPoint");
                if (rock && marker) cached.visual.sparkle = ore_sparkle(entry.actor, rock, marker);
            }
            if (!cached.visual.enemy) cached.visual.enemy = entry.enemy; // A later identity can complete the handoff.
            const auto& old_pose = cached.visual.pose;
            const bool moved = entry.kind == SourceKind::drop && (old_pose.x != entry.pose.x || old_pose.y != entry.pose.y ||
                old_pose.z != entry.pose.z || old_pose.yaw != entry.pose.yaw);
            if (entry.kind == SourceKind::drop) {
                cached.visual.pose = entry.pose; // Native drops can settle or move before anyone picks them up.
                if (cached.visual.kind == LootKind::ground_skeletal) {
                    if (const auto body = corpse_body(entry.actor, object_field(entry.actor, L"AppleMesh"))) {
                        cached.visual.body = body;
                    }
                }
            }
            if (cached.settle_at && now >= cached.settle_at) {
                cached.settle_at = 0;
                if (const auto body = corpse_body(entry.corpse, object_field(entry.corpse, L"Mesh"))) cached.visual.body = body;
                if (const auto reach = stock_loot_reach(entry.actor, entry.kind, entry.corpse, cached.visual.pose))
                    cached.visual.reach = *reach;
            } else if (moved || !valid_loot_reach(cached.visual.reach)) {
                cached.visual.reach = stock_loot_reach(entry.actor, entry.kind, entry.corpse, cached.visual.pose).value_or(LootReach{});
            }
            view.items.push_back(cached.visual);
        }
        return view;
    }

    /// Commits the reported rock on the host only after checking the actual stock placement and reach.
    bool finish_mining(const GuestMiningCompletion& completed, UWorld* world) {
        if (!tracking(world, completed.node.map)) return false;
        const auto entry = host_mines_.find(completed.node.index);
        if (entry == host_mines_.end()) return false;
        auto* actor = static_cast<AActor*>(entry->second.Get());
        const auto node = mining_node(actor, world);
        if (!node || !node->minigame || node->index != completed.node.index || node->depleted ||
            !close_to_mining(completed.claimant, actor_pose(actor)) || !commit_mining(actor, *node, completed.node.hits)) return false;
        next_host_sample_ = 0;
        return true;
    }

    /// Gives the network pump only local stock completions first seen during this shared visit.
    std::vector<MiningCompletion> take_completed_mines() { return std::exchange(completed_mines_, {}); }

    std::optional<LootGrant> claim(AActor* player, UWorld* world, const GuestLootClaim& claim,
                                   void (*report)(const char*) = nullptr) {
        const auto decline = [report](const char* reason) -> std::optional<LootGrant> {
            if (report) report(reason);
            return std::nullopt;
        };
        if (!usable(player) || player->GetWorld() != world || world != host_world_.Get() || !claim.peer ||
            claim.map != map_ || !claim.id || !claim.appearance || !finite(claim.claimant)) {
            return decline("Host declined shared loot because the current map or claimant changed.");
        }
        const auto found = std::find_if(sources_.begin(), sources_.end(), [&](const auto& entry) {
            return entry.second.visual.id == claim.id && !entry.second.consumed;
        });
        if (found == sources_.end()) return decline("Host declined shared loot because its source had expired.");
        auto& source = found->second;
        auto* actor = static_cast<AActor*>(source.actor.Get());
        if (!usable(actor) || pickup_world(actor) != world) {
            return decline("Host declined shared loot because its native actor was unavailable.");
        }
        if (source.kind != SourceKind::corpse) {
            LootVisual current; // A drop may have moved since the last reliable snapshot.
            current.pose = actor_pose(actor);
            current.kind = source.visual.kind;
            current.reach = stock_loot_reach(actor, source.kind, nullptr, current.pose).value_or(LootReach{});
            if (!close_to_loot(claim.claimant, current))
                return decline("Host declined shared loot because the native source was out of reach.");
        }
        if (source.kind == SourceKind::ore) {
            const auto node = mining_node(actor, world);
            if (!node || node->minigame || node->index != source.index || node->depleted || !interactable(actor) ||
                object_field(actor, L"InteractingCharacter") || !stock_idle(actor) ||
                enemy_flag(actor, L"bHidden").value_or(true) || enemy_flag(node->rock, L"bVisible") != true) {
                return decline("Host declined shared ore because its stock deposit was unavailable or busy.");
            }
            if (!source.rolled) source.rolled = legacy_ore_rewards(actor);
            if (!source.rolled || source.rolled->empty() || !commit_mining(actor, *node)) {
                return decline("Host could not finish the stock excavation.");
            }
            // A shared legacy claim bypasses the rock Blueprint's own PlayAnimation call.
            remember_mine(actor, *node);
            mining_contact(actor, map_, node->index, node->terminal_count);
            show_mining({SceneCueKind::mine, map_, actor_pose(actor), static_cast<std::uint16_t>(node->index),
                         static_cast<std::uint8_t>(node->terminal_count)}, world, game_time_ms());
            source.consumed = true;
            next_host_sample_ = 0;
            if (report) report("Host awarded one shared ore deposit.");
            return LootGrant{claim.peer, claim.map, claim.id, *source.rolled};
        }
        if (source.kind == SourceKind::corpse) {
            auto* enemy = corpse_enemy(actor, world);
            if (!enemy || source.corpse.Get() != enemy || !corpse_ready(actor) || !stock_idle(actor)) {
                return decline("Host declined shared loot because the native carcass was unavailable for cutting.");
            }
            if (!stock_corpse_reachable(enemy, carcass_contacts(player, claim.claimant)))
                return decline("Host declined shared loot because the carcass was out of reach.");
            if (!source.rolled) source.rolled = carve_items(actor);
            if (!source.rolled) return decline("Host declined shared loot because the stock carcass items could not be read.");
            LootGrant grant{claim.peer, claim.map, claim.id, *source.rolled};
            if (!consume_corpse(actor, enemy)) return decline("Host could not finalize the stock carcass.");
            source.consumed = true;
            next_host_sample_ = 0; // Publish witnessed visual retirement before the corresponding grant.
            return grant;
        }
        if (source.kind == SourceKind::fish) {
            const auto fish = fish_on_ground(actor);
            if (!fish || fish->fish != source.index || fish->mesh != source.visual.mesh) {
                return decline("Host declined shared loot because the stock fish was unavailable for cutting.");
            }
            if (!source.rolled) source.rolled = carve_items(actor);
            if (!source.rolled) return decline("Host declined shared loot because the stock fish items could not be read.");
            LootGrant grant{claim.peer, claim.map, claim.id, *source.rolled};
            if (!consume_fish(actor)) return decline("Host could not finalize the stock fish.");
            source.consumed = true;
            source.fade_until = game_time_ms() + MaxFishFadeMs; // Publish the stock fillet tail, without darkening.
            next_host_sample_ = 0;
            return grant;
        }
        if (source.kind == SourceKind::fruit) {
            const auto fruit = tree_apple(actor, world);
            if (!fruit || fruit->index != source.index || fruit->slot != source.fruit_slot || !interactable(actor)) {
                return decline("Host declined shared fruit because the stock tree slot changed or was busy.");
            }
            if (!consume_tree_apple(actor, *fruit)) return decline("Host could not finalize the stock tree fruit.");
            source.consumed = true;
            next_host_sample_ = 0;
            return LootGrant{claim.peer, claim.map, claim.id, {{AppleItem, 1, -1}}, true};
        }
        if (source.kind == SourceKind::explorer_pack) {
            const auto pack = explorer_pack(actor, world);
            if (!pack || pack->index != source.index || !unique_explorer_pickup(player, actor, world, source.index)) {
                return decline("Host declined an unavailable explorer backpack.");
            }
            if (!source.rolled) source.rolled = explorer_rewards(*pack);
            if (!source.rolled || source.rolled->empty() || !consume_explorer_pack(actor, *pack)) {
                return decline("Host could not finalize the stock explorer backpack.");
            }
            source.consumed = true;
            next_host_sample_ = 0;
            return LootGrant{claim.peer, claim.map, claim.id, *source.rolled};
        }
        const auto still_named = [&](const auto& current) {
            return current && current->index == source.index && current->item == source.item;
        };
        if (const auto drop = source.kind == SourceKind::drop ? ground(actor, world) : std::nullopt; still_named(drop)) {
            if (object_field(actor, L"InteractingCharacter") || !interactable(actor)) {
                return decline("Host declined shared loot because the stock drop was busy.");
            }
            const bool survey = actor->GetClassPrivate()->GetPathName() == DroppedAppleClass;
            LootGrant grant{claim.peer, claim.map, claim.id, {{static_cast<std::uint32_t>(drop->item), 1, -1}}, survey};
            if (!consume_ground(actor, *drop)) return decline("Host could not remove the stock drop.");
            source.consumed = true;
            return grant;
        }
        if (const auto node = source.kind == SourceKind::gather ? gather(actor, world) : std::nullopt; still_named(node)) {
            if (!consume_gather(actor, *node)) return decline("Host could not finalize the stock gathering node.");
            source.consumed = true;
            next_host_sample_ = 0; // Publish the collected mesh state with the removal of the pickup.
            return LootGrant{claim.peer, claim.map, claim.id, {{static_cast<std::uint32_t>(node->item), 1, -1}}, node->survey};
        }
        if (const auto pickup = source.kind == SourceKind::placed ? quest_pickup(actor, world) : std::nullopt; still_named(pickup)) {
            if (!consume_quest_pickup(actor, *pickup)) return decline("Host could not finalize the authored floor pickup.");
            source.consumed = true;
            return LootGrant{claim.peer, claim.map, claim.id, {{static_cast<std::uint32_t>(pickup->item), 1, -1}}};
        }
        return decline("Host declined shared loot because its stock pickup state changed.");
    }

    /// Hides locally duplicated loot that is already represented by the host roster.
    void suppress(AActor* player, UWorld* world, const LootView* view, ULONGLONG now) {
        if (!view || !usable(world)) {
            clear_guest();
            return;
        }
        if (guest_world_.Get() != world) {
            clear_guest();
            guest_world_ = world;
        }
        if (guest_spent_gathers_ != view->depleted_gathers) {
            guest_spent_gathers_ = view->depleted_gathers;
            next_guest_sample_ = 0;
        }
        if (!std::ranges::equal(guest_harvested_keys_, view->harvested_plants, {}, std::identity{}, &HarvestedPlant::placement)) {
            guest_harvested_keys_.clear();
            for (const auto& plant : view->harvested_plants) guest_harvested_keys_.push_back(plant.placement);
            next_guest_sample_ = 0;
        }
        if (now < next_guest_sample_) return;
        next_guest_sample_ = now + SampleInterval;
        std::erase_if(hidden_, [this](const VisibilityLease& prior) {
            if (usable(prior.actor.Get())) return false;
            if (prior.gathering) animated_gathers_.erase(prior.gathering->placement);
            restore(prior);
            return true;
        });
        RouteScan routes{route_state(world)};
        const bool scanned = for_each_stock_actor(player, world, GimmickClass, [this, view, player, world, &routes](AActor* actor) {
            if (route_actor(routes, actor)) return;
            if (glass_rocks_.mirror(player, actor, world, view->depleted_mines)) return;
            if (const auto mine = mining_node(actor, world); mine && mine->index < GlassRockIndexBit) {
                watch_mine(actor, *mine, player, view->map);
                if (!mine->minigame) {
                    suppress_legacy_ore(actor, *mine);
                    return;
                }
                const auto index = static_cast<std::uint16_t>(mine->index);
                const auto& spent = view->depleted_mines;
                const bool depleted = std::binary_search(spent.begin(), spent.end(), index);
                const auto prior = guest_unspent_mines_.find(index);
                const bool saw_intact = prior != guest_unspent_mines_.end() && prior->second.Get() == actor;
                if (!depleted && !mine->depleted) {
                    if (prior == guest_unspent_mines_.end() || !usable(prior->second.Get())) {
                        guest_unspent_mines_.insert_or_assign(index, enemy_identity(actor));
                    }
                } else if (depleted) {
                    if (mirror_mining(actor, *mine, true, saw_intact) && saw_intact) guest_unspent_mines_.erase(prior);
                    return;
                } else if (saw_intact && !object_field(actor, L"InteractingCharacter") && stock_idle(actor)) {
                    if (mine->hits > 0 && mine->hits <= 8 && completed_mines_.size() < MaxPendingMining) {
                        completed_mines_.push_back({view->map, index, static_cast<std::uint8_t>(mine->hits)});
                    }
                    guest_unspent_mines_.erase(prior);
                }
                mirror_mining(actor, *mine, false);
            } else {
                suppress_actor(actor, world, view);
            }
        }, pickup_world);
        if (scanned) mirror_routes(player, routes, *view, now);
    }

    /// Lets the stock local fade finish before adding the host's settled plant display.
    bool gathering_animation(std::uint64_t placement) const { return animated_gathers_.contains(placement); }

    /// Clients can roll a different gathering placement. Resolve the shipped template even
    /// when the client's copy of the pickup was never spawned.
    static UObject* bait_marker(std::string_view marker) {
        if (marker == StockSporeMarker) return gather_sparkle_template(load_stock_class(
            L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_ItemCollecting047.BP_GM_ItemCollecting047_C"));
        auto* type = marker == StockBaitMarker ? load_stock_class(BaitGatheringClass) : nullptr;
        auto* emitter = type ? find((type->GetPathName() + L":PS_CollectionPoint_GEN_VARIABLE").c_str()) : nullptr;
        return usable(emitter) && emitter->GetOuterPrivate() == type ? emitter : nullptr;
    }

    /// Identifies a still-selected suppressed local pickup without claiming unrelated stock actions.
    bool suppressed_loot(UObject* actor) const {
        auto* world = guest_world_.Get();
        return world && usable(actor) && actor->GetWorld() == world &&
               std::any_of(hidden_.begin(), hidden_.end(), [actor](const VisibilityLease& prior) {
                   return prior.actor.Get() == actor;
               });
    }

    /// Stock BeginPlay may precede pickup-state registration, so the bounded census retries discovery.
    void actor_started(AActor* actor) {
        auto* world = static_cast<UWorld*>(guest_world_.Get());
        if (!world || !usable(actor) || pickup_world(actor) != world) return;
        if (const auto mine = mining_node(actor, world); mine && !mine->minigame) {
            suppress_legacy_ore(actor, *mine);
        } else {
            suppress_actor(actor, world);
        }
    }

    /// Drop visual overrides when yielding a map, without dropping claims, IDs or saved harvests.
    void release_range() {
        riders_.clear();
        if (!std::exchange(host_ranges_, false)) return;
        range_.restore();
        for (auto& [actor, source] : sources_) source.range_checked = false;
        for (auto& [slot, state] : spent_gathers_) state.live = FWeakObjectPtr{};
        next_host_sample_ = 0;
    }

    /// Restores all temporarily hidden stock loot and clears retained host state.
    void clear() {
        clear_ropes();
        clear_impacts();
        clear_guest();
        range_.restore();
        host_ranges_ = false;
        sources_.clear();
        spent_mines_.clear();
        spent_gathers_.clear();
        host_mines_.clear();
        host_routes_.clear();
        riders_.clear();
        host_world_ = FWeakObjectPtr{};
        map_ = 0;
        next_host_sample_ = 0;
    }
};
