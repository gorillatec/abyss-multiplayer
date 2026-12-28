/// Identifies the exact host-owned pawn for a native enemy hit on this guest.
struct EnemyGuestTarget {
    AActor* pawn{}; // Valid only on the game thread during this Party lease.
    PeerId peer{};
    MapId map{};
    std::uint32_t appearance{}; // Authenticated visit owning the active Party slot.
};

constexpr int StockPartySlots = 5; // The retail GameMode creates five slots, including the local player.
constexpr int MaxSharedPartySlots = StockPartySlots + static_cast<int>(MaxGuests); // Never take a stock supporter's slot.
constexpr std::size_t MaxNativeGuestTargets = MaxGuests;
constexpr auto StockGameModeClass = L"/Script/MadeInAbyss.MIAGameModeBase";

/// Returns the current stock mode through the native world-context getter.
AActor* stock_party_mode(AActor* player, UWorld* world) {
    auto* call = function(L"/Script/Engine.GameplayStatics:GetGameMode", 2, 16, true);
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    auto* type = static_cast<UClass*>(find(StockGameModeClass));
    if (!call || !usable(library) || !usable(type) || call->GetOuterPrivate() != library->GetClassPrivate()) return nullptr;
    auto* in = scalar(call, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
    auto* out = scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
    if (!in || !out) return nullptr;
    alignas(16) std::array<std::byte, 16> frame{}; // Two checked UObject pointers.
    *in->ContainerPtrToValuePtr<UObject*>(frame.data()) = player;
    library->ProcessEvent(call, frame.data());
    auto* mode = *out->ContainerPtrToValuePtr<AActor*>(frame.data());
    return usable(mode) && mode->IsA(type) && mode->GetWorld() == world ? mode : nullptr;
}

/// Reads Party's actual slot indices. The stock GetParty return array is compacted.
FScriptArray* stock_party_slots(AActor* mode) {
    if (!usable(mode)) return nullptr;
    auto* prop = scalar(mode, L"Party", L"ArrayProperty", sizeof(FScriptArray), mode->GetClassPrivate()->GetPropertiesSize());
    auto* values = prop ? static_cast<FArrayProperty*>(prop)->GetInner() : nullptr;
    if (!values || values->GetClass().GetFName().ToString() != L"ObjectProperty" ||
        values->GetElementSize() != sizeof(UObject*) || prop->GetOwnerVariant().ToUObject() != find(StockGameModeClass)) return nullptr;
    auto* slots = prop->ContainerPtrToValuePtr<FScriptArray>(mode);
    return slots->GetData() && slots->Num() >= StockPartySlots && slots->Num() <= MaxSharedPartySlots &&
           slots->Max() >= slots->Num() ? slots : nullptr;
}

/// A game-thread copy of the currently authenticated native companion targets.
struct EnemyGuestTargetList {
    std::array<EnemyGuestTarget, MaxNativeGuestTargets> entries{};
    std::size_t count{};

    const EnemyGuestTarget* begin() const { return entries.data(); }
    const EnemyGuestTarget* end() const { return entries.data() + count; }
    bool empty() const { return !count; }
};

constexpr float GuestThreatRadius = 2000.0f; // Admission prefilter only. The stock tree controls the attack range.

/// Accepts ordinary stock threats and the exact active Deep challenge outside its QTE.
bool stock_ambient_guest_damage_source(AActor* enemy, UWorld* world) {
    auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyBase"));
    return usable(enemy) && usable(base) && enemy->IsA(base) &&
           enemy->GetClassPrivate()->GetPathName().starts_with(L"/Game/MadeInAbyss/Enemies/") &&
           (authoritative_spawn_source(enemy, world) || combat_story(enemy, world));
}

/// A selector is a name plus a resolved key ID. UE owns its type filters and arrays.
struct ActorSelector {
    FName* name{};
    std::uint8_t* id{};
    UClass** type{};
    explicit operator bool() const { return name && id && type; }
};

ActorSelector actor_selector(UObject* node, const wchar_t* field_name, UClass* declared_on = nullptr) {
    auto* field = node->GetPropertyByNameInChain(field_name);
    if (!field || (declared_on && field->GetOwnerVariant().ToUObject() != declared_on) ||
        field->GetClass().GetFName().ToString() != L"StructProperty") return {};
    auto* selector = static_cast<FStructProperty*>(field)->GetStruct().Get();
    if (!usable(selector) || selector->GetPathName() != L"/Script/AIModule.BlackboardKeySelector" ||
        scalar(node, field_name, L"StructProperty", selector->GetStructureSize(), node->GetClassPrivate()->GetPropertiesSize()) != field) return {};
    const auto size = selector->GetStructureSize();
    auto* name = scalar(selector, L"SelectedKeyName", L"NameProperty", sizeof(FName), size);
    auto* id = scalar(selector, L"SelectedKeyID", L"ByteProperty", 1, size);
    auto* type = scalar(selector, L"SelectedKeyType", L"ClassProperty", sizeof(UClass*), size);
    if (!name || !id || !type) return {};
    auto* data = field->ContainerPtrToValuePtr<void>(node);
    return {name->ContainerPtrToValuePtr<FName>(data), id->ContainerPtrToValuePtr<std::uint8_t>(data),
            type->ContainerPtrToValuePtr<UClass*>(data)};
}

bool party_target_key(UObject* service, UClass* type, const wchar_t* selector_name) {
    const auto key = actor_selector(service, selector_name, type);
    static const FName target_actor(L"TargetActor", FNAME_Add);
    return key && *key.name == target_actor;
}

/// Both the authored tree and the world's runtime duplicate have one outer per graph.
template<class Visit>
bool visit_composites(UObject* root, UObject* outer, Visit visit) {
    auto* composite = static_cast<UClass*>(find(L"/Script/AIModule.BTCompositeNode"));
    if (!usable(composite) || !root || !outer) return false;
    std::array<UObject*, 128> pending{root};
    std::size_t count = 1;
    for (std::size_t index = 0; index < count; ++index) {
        auto* node = pending[index];
        if (!usable(node) || !node->IsA(composite) || node->GetOuterPrivate() != outer) return false;
        const auto children = animation_rows({node->GetClassPrivate(), node}, L"Children", L"/Script/AIModule.BTCompositeChild", 64);
        if (!visit(node, children)) return false;
        for (int i = 0; i < children.count; ++i) {
            const auto child = animation_field<UObject*>(children.row(i), L"ChildComposite", L"ObjectProperty");
            if (!child) return false;
            if (*child) {
                if (count == pending.size()) return false;
                pending[count++] = *child;
            }
        }
    }
    return true;
}

/// Accept inherited stock Party services. An output index is never an actor selector.
bool reads_party_target(UObject* tree) {
    auto* territory = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIABTS_FindTerritoryTarget"));
    auto* multi_range = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIABTS_FindMultiRange"));
    bool party_target{};
    const bool valid = visit_composites(object_field(tree, L"RootNode"), tree, [&](UObject* node, const AnimRows&) {
        const auto* services = stock_array_view(node, L"Services", L"ObjectProperty", sizeof(UObject*), 32);
        if (!services) return false;
        auto* entries = static_cast<UObject* const*>(services->GetData());
        for (int i = 0; i < services->Num(); ++i) {
            auto* service = entries[i];
            if (!usable(service) || service->GetOuterPrivate() != tree) continue;
            UClass* service_type{};
            if (usable(territory) && service->IsA(territory)) {
                service_type = territory;
                if (!party_target_key(service, service_type, L"Observed")) continue;
            } else if (usable(multi_range) && service->IsA(multi_range)) {
                service_type = multi_range;
                if (!enemy_flag(service, L"bUseTarget").value_or(false) ||
                    !party_target_key(service, service_type, L"MatchTarget")) continue;
            } else continue;
            if (enemy_flag(service, L"bPlayerOnly").value_or(true)) return false;
            party_target = true;
        }
        return true;
    });
    return valid && party_target;
}

/// Caches the verified capability per loaded stock tree on the game thread.
bool stock_party_target(UObject* enemy) {
    auto* tree = object_field(enemy, L"BTAsset");
    auto* tree_type = static_cast<UClass*>(find(L"/Script/AIModule.BehaviorTree"));
    if (!tree || !usable(tree_type) || !tree->IsA(tree_type)) return false;
    /// Weak handles prevent a new tree from inheriting a previous world's decision.
    struct CacheEntry {
        FWeakObjectPtr tree;
        bool targets_party{};
    };
    static thread_local std::array<CacheEntry, 32> cache{};
    static thread_local std::size_t next{};
    for (auto& entry : cache) if (entry.tree.Get() == tree) return entry.targets_party;
    if (!tree->GetPathName().starts_with(L"/Game/")) return false;
    const auto targets_party = reads_party_target(tree);
    auto& entry = cache[next++ % cache.size()]; // Replace the oldest cached tree at capacity.
    entry.tree = tree;
    entry.targets_party = targets_party;
    return targets_party;
}

constexpr auto OctoliarClass = L"/Game/MadeInAbyss/Enemies/1340Tako/AI/BP_1340Tako.BP_1340Tako_C";
constexpr auto TidalFreezerClass = L"/Game/MadeInAbyss/Enemies/1310LeafySeadragon/AI/BP_1310LeafySeadragon.BP_1310LeafySeadragon_C";

/// Admit a guest near a stock Party target or a verified area attack.
float guest_target_range(UObject* enemy, bool preparing = false) {
    if (!usable(enemy)) return 0.0f;
    const auto type = enemy->GetClassPrivate()->GetPathName(); // Compare the live class, including its cooked package.
    for (const auto& fight : StoryFights) if (type == fight.type) return static_cast<float>(fight.radius);
    if (type == OctoliarClass) return GuestThreatRadius; // Gas uses a sphere, not TargetActor.
    if (stock_man_toyer(enemy)) {
        return preparing ? 1000.0f : 650.0f; // Prepare ahead of the stock 500 cm acquisition radius.
    }
    constexpr std::wstring_view Stinger =
        L"/Game/MadeInAbyss/Enemies/1210Hachidori/AI/BP_1210Hachidori.BP_1210Hachidori_C";
    /// The audited player-zero trees can safely approach this stock companion.
    if (stock_talon_bird_target_candidate(enemy)) return flight_scan_radius(enemy, GuestThreatRadius);
    if (stock_strength_sucker_target_candidate(enemy)) return GuestThreatRadius;
    /// Known Party-aware trees may wait to publish their BTAsset during initialization.
    return type == VineBinderClass || type == TallVineBinderClass || type == Stinger || stock_party_target(enemy) ?
        GuestThreatRadius : 0.0f;
}

/// Confines normal guest combat to numbered gameplay worlds outside host-controlled events.
bool guest_combat_world(AActor* host, UWorld* world) {
    auto* controller = object_field(host, L"Controller");
    if (!controller || !usable(world) || host->GetWorld() != world ||
        enemy_flag(controller, L"bIsEventPlay").value_or(true)) return false;
    const auto path = world->GetPathName();
    const auto dot = path.find(L'.');
    if (dot == std::wstring::npos || !path.starts_with(MapDirectory)) return false;
    const auto package = std::wstring_view(path).substr(0, dot);
    const auto level = travel_level(package);
    return level && level != 60 && package.substr(package.rfind(L'/') + 1) == std::wstring_view(path).substr(dot + 1);
}

/// Reads the persistent world's stock fatal floor without changing any settings.
std::optional<float> stock_kill_z(UWorld* world) {
    auto* level = object_field(world, L"PersistentLevel");
    auto* settings = object_field(level, L"WorldSettings");
    auto* type = static_cast<UClass*>(find(L"/Script/Engine.WorldSettings"));
    if (!settings || !usable(type) || !settings->IsA(type) || settings->GetWorld() != world) return std::nullopt;
    const auto floor = animation_field<float>({settings->GetClassPrivate(), settings}, L"KillZ", L"FloatProperty");
    return floor && std::isfinite(*floor) ? floor : std::nullopt;
}

/// Gives one admitted guest an invisible native target while preserving the real local pawn.
class EnemyGuestTargetLease {
    friend class PvpSupporters; // Reuse native movement isolation on a private target.
    friend class EnemyGuestTargets;
    friend class CorpseWeeperCarry; // Reuse the checked movement ignore for the carrying bird only.
    friend class BirdStrikeIgnore; // The closing talon strike temporarily ignores only its chosen pawn.
    static constexpr auto SequenceClass = L"/Game/MadeInAbyss/Maps/Sequence/Common/BP_Player_Seq.BP_Player_Seq_C";
    static constexpr ULONGLONG MoveInterval = 50; // The independent cosmetic proxy handles rendering at frame rate.
    static constexpr ULONGLONG CensusInterval = 500; // Limits native scans for threat discovery and safe retirement.
    static constexpr ULONGLONG LeaseGrace = 1000; // Preserve the target through a short lunge or a second melee strike.
    static constexpr ULONGLONG RetryDelay = 1000; // Wait after verified cleanup before retrying initialization.
    static constexpr ULONGLONG RecoveryDelay = 150; // Leave time for a pending guest strike to use the replacement.
    static constexpr ULONGLONG AwaitingCleanup = std::numeric_limits<ULONGLONG>::max();
    static constexpr float RetryClearance = 140.0f; // Clears two stock 60 cm capsule half-heights.
    static constexpr float NewPlacementDistance = 100.0f; // Reopen a blocked admission after the guest moves.
    static constexpr float WorldEdge = 1048576.0f; // UE4.25 HALF_WORLD_MAX, before the proxy capsule margin.
    static constexpr float WorldMargin = RetryClearance; // Keep the whole stock capsule above a fatal plane.

    /// Tracks admission and native teardown phases for the temporary Party occupant.
    enum class State { empty, active, retiring, destroying };

    /// Remembers a failed admission for one current appearance of an authenticated guest.
    struct AdmissionFailure {
        PeerId peer;
        MapId map;
        std::uint32_t appearance;
        ULONGLONG retry_at; // Zero refuses further attempts at the current location.
        std::optional<Pose> blocked_at; // A placement rejection can be retried at a different location.
        ULONGLONG delay{RetryDelay};
        bool construction_failed{}; // A replacement gets the same placement retry as a first admission.

        bool matches(PeerId player, MapId world_map, std::uint32_t visit) const {
            return peer == player && map == world_map && appearance == visit;
        }
    };
    using AdmissionFailures = std::vector<AdmissionFailure>;

    FWeakObjectPtr pawn_; // Authenticated guest's exact owned sequence pawn.
    FWeakObjectPtr host_; // Original possessed local pawn in Party slot zero.
    FWeakObjectPtr mode_; // Original native GameMode. Its Party array owns the lease.
    FWeakObjectPtr rope_; // Native teardown owns these independent stock helpers.
    FWeakObjectPtr swing_;
    UObject* host_capsule_{}; // Compared against the original live host's current field before use.
    FWeakObjectPtr threat_; // Live ordinary enemy using stock Party targeting near the guest.
    FUObjectItem* pawn_item_{}; // Releases the exact Party occupant even if it is pending kill.
    bool began_spawn_{}; // Distinguishes a blocked placement from an unsafe partial construction.
    const char* admission_stage_{}; // Last stock check reached before an attempted admission failed.
    const char* last_admission_blocker_{}; // Logs a repeated prerequisite failure once per uninterrupted attempt.
    float minimum_health_{}; // Stops exposing a damaged dummy to the native death path.
    float target_health_{}; // Last measured native HP of the active companion.
    PeerId guest_{};
    MapId map_{};
    std::uint32_t appearance_{};
    int slot_{-1}; // The one previously empty nonzero slot.
    State state_{State::empty};
    bool movement_ignored_{}; // An ignore pair added only for the real host's capsule.
    ULONGLONG next_move_{};
    ULONGLONG next_census_{};
    ULONGLONG lease_until_{}; // Last valid nearby threat or authenticated melee request, plus grace.
    ULONGLONG equip_until_{}; // One native hand change can finish asynchronously.
    ULONGLONG aim_until_{}; // A running task can retain the pawn after TargetActor changes.
    GameBridge::Log log_{};

    /// GetParty calls this stock virtual status check before considering any target.
    static bool living_party_member(AActor* pawn) {
        auto* call = function(L"/Script/MadeInAbyss.MIACharacterBase:GetIsDead", 1, 8);
        auto* result = call ? scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize()) : nullptr;
        if (!usable(pawn) || !result || !pawn->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        alignas(16) std::array<std::byte, 8> frame{}; // Checked return-only native function.
        pawn->ProcessEvent(call, frame.data());
        return !static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    /// Changes one existing slot only when the current occupant matches the expected pointer.
    static bool exchange_slot(AActor* mode, AActor* host, int slot, UObject* expected, UObject* replacement) {
        auto* slots = stock_party_slots(mode);
        auto* call = function(L"/Script/MadeInAbyss.MIAGameModeBase:AddParty", 2, 16);
        if (!call || !slots || slot <= 0 || slot >= slots->Num()) return false;
        auto* entries = static_cast<UObject**>(slots->GetData());
        if ((host && entries[0] != host) || entries[slot] != expected) return false;
        auto* index = scalar(call, L"Index", L"IntProperty", sizeof(std::int32_t), call->GetParmsSize());
        auto* actor = scalar(call, L"Actor", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        if (!index || !actor) return false;
        const auto count = slots->Num(); // Observe all other slots across the original setter.
        std::array<UObject*, MaxSharedPartySlots> before{};
        std::copy_n(entries, count, before.begin());
        before[slot] = replacement;
        alignas(16) std::array<std::byte, 16> frame{};
        *index->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = slot;
        *actor->ContainerPtrToValuePtr<UObject*>(frame.data()) = replacement;
        mode->ProcessEvent(call, frame.data());
        slots = stock_party_slots(mode);
        return slots && slots->GetData() == entries && slots->Num() == count &&
               std::equal(before.begin(), before.begin() + count, entries);
    }

    /// Checks the independent stock stores before Finish and again before Destroy.
    static bool independent_storage(AActor* target, AActor* host, bool initialized) {
        auto* cdo = target->GetClassPrivate()->GetClassDefaultObject().Get();
        if (!usable(cdo) || target == host) return false;
        for (const auto* name : {L"StatusManager", L"BackpackComponent", L"DetrimentalEffectManager", L"ActionHelpComponent"}) {
            auto* field = scalar(target, name, L"ObjectProperty", sizeof(UObject*), target->GetClassPrivate()->GetPropertiesSize());
            if (!field) return false;
            auto* value = *field->ContainerPtrToValuePtr<UObject*>(target);
            if (!value && !initialized) continue;
            if (!usable(value) || value->GetOuterPrivate() != target ||
                (usable(host) && value == object_field(host, name)) ||
                value == object_field(cdo, name)) return false;
        }
        return true;
    }

    /// Leaves input disabled before the native BeginPlay can register a second local pawn.
    static bool disable_possession(AActor* actor) {
        const auto size = actor->GetClassPrivate()->GetPropertiesSize();
        if (enemy_flag(actor, L"bPlayableCharacter").value_or(true)) return false;
        auto* controller = scalar(actor, L"Controller", L"ObjectProperty", sizeof(UObject*), size);
        auto* ai = scalar(actor, L"AIControllerClass", L"ClassProperty", sizeof(UClass*), size);
        if (!controller || *controller->ContainerPtrToValuePtr<UObject*>(actor) || !ai) return false;
        for (const auto* name : {L"AutoPossessPlayer", L"AutoPossessAI", L"AutoReceiveInput"}) {
            auto* property = scalar(actor, name, L"EnumProperty", 1, size);
            if (!property) property = scalar(actor, name, L"ByteProperty", 1, size);
            if (!property) return false;
            auto* value = property->ContainerPtrToValuePtr<std::uint8_t>(actor);
            if (std::wstring_view(name) == L"AutoPossessPlayer" && *value != 0) return false;
            *value = 0; // Disabled in each of the UE4.25 enums.
        }
        *ai->ContainerPtrToValuePtr<UClass*>(actor) = nullptr;
        return true;
    }

    /// Resolves the exact shipped sequence pawn without loading any peer-supplied asset.
    static UClass* sequence_type() { return load_stock_class(SequenceClass); }

    /// Returns only the stock character mesh belonging to this pawn.
    static UObject* stock_player_mesh(AActor* target) {
        auto* mesh = object_field(target, L"Mesh");
        auto* type = find(MeshComponentClass);
        return usable(type) && mesh && mesh->GetClassPrivate() == type && mesh->GetOuterPrivate() == target ? mesh : nullptr;
    }

    /// Reads the native animation metaclass field from the generated Blueprint class object.
    static UObject* animation_target_skeleton(UClass* generated) {
        if (!usable(generated)) return nullptr;
        auto* meta = generated->GetClassPrivate();
        auto* expected = find(L"/Script/Engine.AnimBlueprintGeneratedClass");
        if (!usable(meta) || meta != expected) return nullptr;
        // UE4SS 4 searches a UClass's described instance fields, so look up this field on the metaclass.
        auto* target = scalar(meta, L"TargetSkeleton", L"ObjectProperty", sizeof(UObject*), meta->GetPropertiesSize());
        if (!target || target->GetOwnerVariant().ToUObject() != meta) return nullptr;
        auto* skeleton = *target->ContainerPtrToValuePtr<UObject*>(generated);
        return usable(skeleton) ? skeleton : nullptr;
    }

    /// Uses the active host's normal Seeker animation class, excluding cinematic or modded alternatives.
    static UObject* stock_player_animation(AActor* host) {
        auto* mesh = stock_player_mesh(host);
        auto* anim = animation_object(mesh, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        auto* seeker = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAAnimSeekerBase"));
        auto* skeleton = object_field(object_field(mesh, L"SkeletalMesh"), L"Skeleton");
        if (!anim || !usable(seeker) || !anim->IsA(seeker) || !skeleton ||
            anim->GetClassPrivate()->GetPathName() != L"/Game/MadeInAbyss/Core/Characters/Player/ABP_Player.ABP_Player_C" ||
            animation_target_skeleton(anim->GetClassPrivate()) != skeleton ||
            object_field(anim, L"CurrentSkeleton") != skeleton ||
            animation_object(anim, L"/Script/Engine.AnimInstance:GetOwningComponent") != mesh ||
            animation_object(anim, L"/Script/Engine.AnimInstance:TryGetPawnOwner") != host) return nullptr;
        return anim;
    }

    /// Lets stock damage reaction montages finish on the hidden stock mesh.
    static bool tick_hidden_mesh(UObject* mesh) {
        /// The sequence pawn inherits OnlyTickPoseWhenRendered from the stock player mesh.
        auto* option = scalar(mesh, L"VisibilityBasedAnimTickOption", L"EnumProperty", sizeof(std::uint8_t),
                              mesh->GetClassPrivate()->GetPropertiesSize());
        if (!option || !FProperty::VTableLayoutMap.contains(L"ImportText_Internal")) return false;
        constexpr std::wstring_view label = L"EVisibilityBasedAnimTickOption::AlwaysTickPose";
        std::uint8_t mode{}; // AlwaysTickPose is 1 on UE4.25 and does not refresh hidden bones.
        const auto* end = option->ImportText(label.data(), &mode, 0, mesh, nullptr);
        if (end != label.data() + label.size() || mode != 1) return false;
        *option->ContainerPtrToValuePtr<std::uint8_t>(mesh) = mode;
        return *option->ContainerPtrToValuePtr<std::uint8_t>(mesh) == mode;
    }

    /// Native mantle ticks require MIAAnimSeekerBase rather than the sequence pawn's cinema instance.
    static bool bind_stock_animation(AActor* target, UObject* source) {
        auto* mesh = stock_player_mesh(target);
        auto* skeleton = object_field(source, L"CurrentSkeleton");
        if (!mesh || !skeleton || object_field(object_field(mesh, L"SkeletalMesh"), L"Skeleton") != skeleton) return false;
        auto* call = function(L"/Script/Engine.SkeletalMeshComponent:SetAnimClass", 1, 8);
        auto* value = call && call->GetOuterPrivate() == mesh->GetClassPrivate() ?
            scalar(call, L"NewClass", L"ClassProperty", sizeof(UClass*), call->GetParmsSize()) : nullptr;
        if (!value) return false;
        auto* type = source->GetClassPrivate(); // Checked against the live Seeker class before construction.
        alignas(16) std::array<std::byte, 8> frame{};
        *value->ContainerPtrToValuePtr<UClass*>(frame.data()) = type;
        mesh->ProcessEvent(call, frame.data());
        auto* bound = animation_object(mesh, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        return bound && bound != source && bound->GetClassPrivate() == type &&
               object_field(bound, L"CurrentSkeleton") == skeleton &&
               animation_object(bound, L"/Script/Engine.AnimInstance:GetOwningComponent") == mesh &&
               animation_object(bound, L"/Script/Engine.AnimInstance:TryGetPawnOwner") == target && tick_hidden_mesh(mesh);
    }

    /// Hides the companion's owned visuals independently of the sequence Blueprint's SetVisibility calls.
    static bool hide_visuals(AActor* target) {
        auto* mesh = object_field(target, L"Mesh");
        auto* primitive = static_cast<UClass*>(find(L"/Script/Engine.PrimitiveComponent"));
        auto* call = function(L"/Script/Engine.SceneComponent:SetHiddenInGame", 2, 8);
        if (!usable(mesh) || mesh->GetOuterPrivate() != target || !usable(primitive) || !call) return false;
        auto* hidden = scalar(call, L"NewHidden", L"BoolProperty", 1, call->GetParmsSize());
        auto* propagate = scalar(call, L"bPropagateToChildren", L"BoolProperty", 1, call->GetParmsSize());
        if (!hidden || !propagate) return false;
        const auto parts = target->K2_GetComponentsByClass(primitive); // Includes later modular parts owned by this actor.
        if (parts.Num() <= 0 || parts.Num() > 128) return false;
        const auto* capsule = object_field(target, L"CapsuleComponent"); // Leave the contact component untouched.
        bool stock_body_hidden{}; // The stock body must belong to this same component list.
        for (auto* part : parts) {
            if (!usable(part) || part == capsule) continue;
            if (!part->IsA(primitive) || !part->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
            const auto state = enemy_flag(part, L"bHiddenInGame");
            if (!state) return false;
            if (!*state) {
                alignas(16) std::array<std::byte, 8> frame{}; // Avoid propagating into other actors' attachments.
                static_cast<FBoolProperty*>(hidden)->SetPropertyValueInContainer(frame.data(), true);
                static_cast<FBoolProperty*>(propagate)->SetPropertyValueInContainer(frame.data(), false);
                part->ProcessEvent(call, frame.data());
                if (!enemy_flag(part, L"bHiddenInGame").value_or(false)) return false;
            }
            stock_body_hidden |= part == mesh;
        }
        return stock_body_hidden && !enemy_flag(target, L"bHidden").value_or(true) &&
               !enemy_flag(target, L"bIsHided").value_or(true) && target->GetActorEnableCollision();
    }

    /// Confirms that only the stock pawn capsule provides the live contact shape.
    static UObject* stock_capsule(AActor* actor) {
        auto* capsule = object_field(actor, L"CapsuleComponent");
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.CapsuleComponent"));
        return capsule && usable(type) && capsule->IsA(type) && capsule->GetOuterPrivate() == actor &&
               object_field(actor, L"RootComponent") == capsule ? capsule : nullptr;
    }

    /// Prevents a mirrored transform from placing a combat proxy in Unreal's world-bound death path.
    static bool safe_position(const Pose& pose, float floor) {
        constexpr float limit = WorldEdge - WorldMargin;
        return finite(pose) && std::abs(pose.x) < limit && std::abs(pose.y) < limit && std::abs(pose.z) < limit &&
               pose.z > floor + WorldMargin;
    }

    /// Leaves all native hit shapes and animation intact while position is driven by authenticated poses.
    static bool isolate_movement(AActor* pawn) {
        auto* movement = object_field(pawn, L"CharacterMovement");
        auto* movement_type = static_cast<UClass*>(find(L"/Script/Engine.CharacterMovementComponent"));
        auto* tick = function(L"/Script/Engine.ActorComponent:SetComponentTickEnabled", 1, 8);
        auto* ticking = function(L"/Script/Engine.ActorComponent:IsComponentTickEnabled", 1, 8);
        if (!movement || movement->GetOuterPrivate() != pawn || !usable(movement_type) || !tick || !ticking ||
            !movement->IsA(movement_type) ||
            !movement->IsA(static_cast<UClass*>(tick->GetOuterPrivate())) ||
            tick->GetOuterPrivate() != ticking->GetOuterPrivate()) return false;
        auto* enabled = static_cast<FBoolProperty*>(scalar(tick, L"bEnabled", L"BoolProperty", 1, tick->GetParmsSize()));
        auto* result = static_cast<FBoolProperty*>(scalar(ticking, L"ReturnValue", L"BoolProperty", 1, ticking->GetParmsSize()));
        if (!enabled || !result) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        movement->ProcessEvent(ticking, frame.data());
        if (result->GetPropertyValueInContainer(frame.data())) {
            frame.fill(std::byte{});
            enabled->SetPropertyValueInContainer(frame.data(), false);
            movement->ProcessEvent(tick, frame.data());
            frame.fill(std::byte{});
            movement->ProcessEvent(ticking, frame.data());
        }
        return !result->GetPropertyValueInContainer(frame.data());
    }

    /// A sequence pawn starts with level-one base stats. Match only an exact
    /// retail life row; the player supplies neither damage nor a defense value.
    static bool prepare_proxy_vitals(AActor* target, float maximum) {
        // DT_LvParameter has 99 distinct life values. The index only selects a
        // candidate. The live SDK result must independently match the peer.
        if (!(maximum > 100.f && maximum <= 688.f)) return true;
        const auto level = 1 + static_cast<int>((maximum - 100.f) / 6.f);
        if (maximum != 100.f + 6.f * (level - 1)) return true;
        auto* status = status_manager(target);
        auto* row = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.MIALvParameter"));
        auto* db = find(L"/Script/MadeInAbyss.Default__MIADatabaseFunctionLibrary");
        auto* fn = function(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetLvParameter", 2, 64, true);
        if (!status || status->GetOuterPrivate() != target || !usable(row) || !usable(db) ||
            !fn || fn->GetOuterPrivate() != db->GetClassPrivate()) return true;
        const int size = row->GetStructureSize();
        auto* input = scalar(fn, L"Lv", L"IntProperty", sizeof(int), fn->GetParmsSize());
        auto* result = scalar(fn, L"ReturnValue", L"StructProperty", size, fn->GetParmsSize());
        auto* param = scalar(status, L"Parameter", L"StructProperty", size, status->GetClassPrivate()->GetPropertiesSize());
        auto* life = scalar(row, L"Life", L"FloatProperty", sizeof(float), size);
        auto* defense = scalar(row, L"Defensive", L"FloatProperty", sizeof(float), size);
        auto* offense = scalar(row, L"Offensive", L"FloatProperty", sizeof(float), size);
        if (!input || !result || !param || !life || !defense || !offense ||
            static_cast<FStructProperty*>(result)->GetStruct().Get() != row ||
            static_cast<FStructProperty*>(param)->GetStruct().Get() != row) return true;
        alignas(16) std::array<std::byte, 64> args{};
        *input->ContainerPtrToValuePtr<int>(args.data()) = level;
        db->ProcessEvent(fn, args.data());
        auto* stock = result->ContainerPtrToValuePtr<void>(args.data());
        const float armor = *defense->ContainerPtrToValuePtr<float>(stock);
        const float power = *offense->ContainerPtrToValuePtr<float>(stock);
        if (!(power > 0.f && power <= 1000.f)) return true;
        if (*life->ContainerPtrToValuePtr<float>(stock) != maximum || !(armor >= 0.f && armor <= 1000.f)) return true;
        const auto hp = native_float(target, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        if (!hp || *hp <= 0.f || *hp >= maximum || status_manager(target) != status) return true;
        auto* current = param->ContainerPtrToValuePtr<void>(status);
        auto& cap = *life->ContainerPtrToValuePtr<float>(current);
        auto& base = *defense->ContainerPtrToValuePtr<float>(current);
        // Never alter a partially initialized, modified or already levelled character.
        auto& attack = *offense->ContainerPtrToValuePtr<float>(current);
        if (cap != 100.f || base != 20.f || attack != 50.f || *hp != cap) return true;
        attack = power;
        cap = maximum;
        base = armor;
        if (native_float(target, L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth") != maximum) {
            if (!usable(target) || status_manager(target) != status) return false;
            cap = 100.f;
            base = 20.f;
            attack = 50.f;
            return true;
        }
        // Before Party admission only. A failed native readback retires this private pawn.
        return recover_life(status, maximum - *hp) && usable(target) && status_manager(target) == status &&
               native_float(target, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth") == maximum;
    }

    /// Uses one exact deferred stock construction and rejects occupied placement.
    AActor* spawn(AActor* host, UWorld* world, Pose pose, float floor, float maximum) {
        admission_stage_ = "safe guest position";
        if (!safe_position(pose, floor)) return nullptr;
        admission_stage_ = "stock host animation";
        auto* source_animation = stock_player_animation(host); // Wait for live gameplay animation before constructing a proxy.
        if (!source_animation) return nullptr;
        admission_stage_ = "stock sequence pawn class";
        auto* type = sequence_type();
        auto* base = static_cast<UClass*>(find(PlayerClass));
        auto* cdo = usable(type) ? type->GetClassDefaultObject().Get() : nullptr;
        if (!usable(cdo) || !usable(base) || !cdo->IsA(base)) return nullptr;
        admission_stage_ = "native deferred spawn contract";
        auto* library = find(L"/Script/Engine.Default__GameplayStatics");
        auto* begin = function(L"/Script/Engine.GameplayStatics:BeginDeferredActorSpawnFromClass", 6, 96, true);
        auto* finish = function(L"/Script/Engine.GameplayStatics:FinishSpawningActor", 3, 80, true);
        if (!usable(library) || !begin || !finish ||
            begin->GetOuterPrivate() != library->GetClassPrivate() || finish->GetOuterPrivate() != library->GetClassPrivate()) return nullptr;
        const auto half_yaw = pose.yaw * DegreesToRadians * 0.5f; // UE4.25 float quaternion.
        const FTransform::FTransform_AsPre500 transform{{0, 0, std::sin(half_yaw), std::cos(half_yaw)},
                                                        {pose.x, pose.y, pose.z}, {1, 1, 1}};
        auto* context = scalar(begin, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), begin->GetParmsSize());
        auto* actor_class = scalar(begin, L"ActorClass", L"ClassProperty", sizeof(UClass*), begin->GetParmsSize());
        auto* initial = scalar(begin, L"SpawnTransform", L"StructProperty", sizeof(transform), begin->GetParmsSize());
        auto* collision = scalar(begin, L"CollisionHandlingOverride", L"EnumProperty", 1, begin->GetParmsSize());
        auto* output = scalar(begin, L"ReturnValue", L"ObjectProperty", sizeof(AActor*), begin->GetParmsSize());
        auto* input = scalar(finish, L"Actor", L"ObjectProperty", sizeof(AActor*), finish->GetParmsSize());
        auto* final = scalar(finish, L"SpawnTransform", L"StructProperty", sizeof(transform), finish->GetParmsSize());
        auto* completed = scalar(finish, L"ReturnValue", L"ObjectProperty", sizeof(AActor*), finish->GetParmsSize());
        if (!context || !actor_class || !initial || !collision || !output || !input || !final || !completed) return nullptr;
        alignas(16) std::array<std::byte, 96> opening{};
        *context->ContainerPtrToValuePtr<UObject*>(opening.data()) = host;
        *actor_class->ContainerPtrToValuePtr<UClass*>(opening.data()) = type;
        std::memcpy(initial->ContainerPtrToValuePtr<void>(opening.data()), &transform, sizeof(transform));
        *collision->ContainerPtrToValuePtr<std::uint8_t>(opening.data()) =
            static_cast<std::uint8_t>(ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButDontSpawnIfColliding);
        admission_stage_ = "stock spawn placement";
        library->ProcessEvent(begin, opening.data());
        auto* target = *output->ContainerPtrToValuePtr<AActor*>(opening.data());
        if (!usable(target) || target == host || target->GetClassPrivate() != type || target->GetWorld() != world) return nullptr;
        began_spawn_ = true;
        admission_stage_ = "deferred pawn isolation";
        target->SetFlags(RF_Transient);
        pawn_ = enemy_identity(target);
        if (pawn_.Get() == target) pawn_item_ = target->GetObjectItem();
        if (pawn_.Get() != target || !independent_storage(target, host, false) || !disable_possession(target)) return nullptr;
        alignas(16) std::array<std::byte, 80> closing{};
        *input->ContainerPtrToValuePtr<AActor*>(closing.data()) = target;
        std::memcpy(final->ContainerPtrToValuePtr<void>(closing.data()), &transform, sizeof(transform));
        admission_stage_ = "initialized pawn identity";
        library->ProcessEvent(finish, closing.data());
        const auto* finished = *completed->ContainerPtrToValuePtr<AActor*>(closing.data());
        if (pawn_.Get() != target) {
            // FinishSpawning can destroy a newly constructed pawn when native placement fails.
            // Unreal marks it pending kill after stock destruction and component cleanup are complete.
            if (finished == target && pawn_item_ && pawn_.SerialNumbersMatch(pawn_item_) &&
                pawn_item_->GetUObject() == target && pawn_item_->IsPendingKill()) {
                state_ = State::destroying; // This pawn never reached the Party or the host's movement ignore list.
                admission_stage_ = "stock pawn destroyed during spawn";
            }
            return nullptr;
        }
        if (!usable(target) || target->GetWorld() != world) return nullptr;
        /// BeginPlay may already own helpers even if a separate admission guard below fails.
        rope_ = helper_identity(target, host, L"RopeActor");
        swing_ = helper_identity(target, host, L"RopeSwingHelper");
        if (finished != target) return nullptr;
        admission_stage_ = "rope helper ownership";
        if (object_field(target, L"RopeActor") != rope_.Get() ||
            object_field(target, L"RopeSwingHelper") != swing_.Get()) return nullptr;
        admission_stage_ = "initialized pawn storage";
        if (!independent_storage(target, host, true)) return nullptr;
        admission_stage_ = "unpossessed guest pawn";
        if (object_field(target, L"Controller")) return nullptr;
        admission_stage_ = "private guest stats";
        if (!prepare_proxy_vitals(target, maximum) || !usable(target) || pawn_.Get() != target) return nullptr;
        admission_stage_ = "stock capsule or health";
        const auto hp = native_float(target, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        if (!target->GetActorEnableCollision() || !stock_capsule(target) || !enemy_flag(target, L"bCanBeDamaged").value_or(false) ||
            !hp || *hp <= 0.0f || !living_party_member(target)) return nullptr;
        admission_stage_ = "initial mesh visibility";
        if (!hide_visuals(target)) return nullptr;
        admission_stage_ = "stock Seeker animation";
        if (!bind_stock_animation(target, source_animation)) return nullptr;
        admission_stage_ = "bound mesh visibility";
        if (!hide_visuals(target)) return nullptr;
        admission_stage_ = "isolated combat pawn movement";
        if (!safe_position(actor_pose(target), floor) || !isolate_movement(target)) return nullptr;
        target_health_ = *hp;
        minimum_health_ = std::max(1.0f, *hp * 0.35f);
        return target;
    }

    /// Captures freshly initialized helper identities for the cleanup witness.
    static FWeakObjectPtr helper_identity(AActor* target, AActor* host, const wchar_t* field) {
        auto* helper = static_cast<AActor*>(object_field(target, field));
        const bool rope = std::wstring_view(field) == L"RopeActor";
        auto* type = static_cast<UClass*>(find(rope ? L"/Script/MadeInAbyss.MIARopeBase" :
                                                       L"/Script/MadeInAbyss.MIARopeSwingHelper"));
        if (!helper || !usable(type) || !helper->IsA(type) || helper == object_field(host, field) ||
            helper->GetWorld() != target->GetWorld()) return {};
        auto* owner = animation_object(helper, L"/Script/Engine.Actor:GetOwner");
        if (owner != (rope ? target : nullptr)) return {};
        return enemy_identity(helper);
    }

    /// Equipment is spawned as separate actors, outside the hidden combat pawn's component list.
    static bool hide_owned_items(AActor* target, AActor* host) {
        auto* manager = object_field(target, L"HoldingItemManagerComponent");
        auto* host_manager = object_field(host, L"HoldingItemManagerComponent");
        if (!manager || manager == host_manager || manager->GetOuterPrivate() != target) return false;
        for (const auto* field : {L"CurrentHoldingItem", L"CurrentHeadLightItem", L"CurrentWhistleItem"}) {
            auto* item = static_cast<AActor*>(object_field(manager, field));
            if (!item) continue;
            if (item == object_field(host_manager, field) || item->GetWorld() != target->GetWorld() ||
                object_field(item, L"Owner") != target) return false;
            if (enemy_flag(item, L"bHidden") == false) item->SetActorHiddenInGame(true);
        }
        return true;
    }

    /// Waits for stock AI to relinquish the target before destroying it.
    static bool target_referenced(AActor* context, UWorld* world, AActor* target) {
        auto* call = function(L"/Script/MadeInAbyss.MIAAIBlackboard:GetBlackboardValueAsActor", 2, 24);
        if (!call) return true;
        auto* key = scalar(call, L"KeyName", L"NameProperty", sizeof(FName), call->GetParmsSize());
        auto* out = scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        const FName name(L"TargetActor", FNAME_Find);
        if (!key || !out || !name.GetComparisonIndex()) return true;
        bool referenced = false;
        const bool enumerated = for_each_enemy(context, world, [&](AActor* enemy) {
            auto* controller = object_field(enemy, L"Controller");
            if (referenced || !controller) return;
            if (!controller->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) {
                referenced = authoritative_spawn_source(enemy, world) || story_resident(enemy, world);
                return;
            }
            const auto references = [&](FName actor_key) {
                alignas(16) std::array<std::byte, 24> frame{};
                *key->ContainerPtrToValuePtr<FName>(frame.data()) = actor_key;
                controller->ProcessEvent(call, frame.data());
                return *out->ContainerPtrToValuePtr<UObject*>(frame.data()) == target;
            };
            referenced = references(name);
            if (!referenced && (stock_strength_sucker_target_candidate(enemy) || stock_splitjaw_target_candidate(enemy))) {
                // Older pursuit state may still reference a retiring proxy. Never write the synchronized key.
                const FName player(L"PlayerActor", FNAME_Find);
                referenced = !player.GetComparisonIndex() || references(player);
            }
        });
        return referenced || !enumerated;
    }

    /// Applies the cheap broad-phase distance before reading native encounter state.
    static float threat_distance_squared(Pose pose, Pose guest_pose) {
        const auto dx = pose.x - guest_pose.x;
        const auto dy = pose.y - guest_pose.y;
        const auto dz = pose.z - guest_pose.z;
        return dx * dx + dy * dy + dz * dz;
    }

    /// Reads one stock creature's targeting eligibility for every guest in this census.
    static float threat_radius(AActor* enemy, UWorld* world, bool preparing) {
        if (enemy_flag(enemy, L"bHidden").value_or(true) || !stock_ambient_guest_damage_source(enemy, world)) return 0.0f;
        const auto range = guest_target_range(enemy, preparing);
        if (range <= 0.0f) return 0.0f;
        const auto hp = native_float(enemy, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        return hp && *hp > 0.0f ? range : 0.0f;
    }

    /// Tests the current stock encounter without touching the enemy's targeting logic.
    static bool nearby_threat(AActor* enemy, UWorld* world, Pose guest_pose, bool preparing = false) {
        if (!usable(enemy) || enemy->GetWorld() != world) return false;
        const auto squared = threat_distance_squared(actor_pose(enemy), guest_pose);
        const float limit = flight_scan_radius(enemy, GuestThreatRadius);
        if (!std::isfinite(squared) || squared > limit * limit) return false;
        const auto radius = threat_radius(enemy, world, preparing);
        return radius > 0.0f && squared <= radius * radius;
    }

    /// Finds a supported live threat with one native class census and no spawner writes.
    bool find_threat(AActor* host, UWorld* world, Pose pose, bool preparing = false) {
        threat_ = FWeakObjectPtr{};
        for_each_enemy(host, world, [&](AActor* enemy) {
            if (!threat_.Get() && nearby_threat(enemy, world, pose, preparing)) threat_ = enemy_identity(enemy);
        });
        return threat_.Get() != nullptr;
    }

    /// Reads only the native movement-ignore entry for this one host capsule and pawn.
    static std::optional<bool> ignores_target(UObject* capsule, AActor* target) {
        if (!usable(capsule)) return std::nullopt;
        auto* field = scalar(capsule, L"MoveIgnoreActors", L"ArrayProperty", sizeof(FScriptArray),
                             capsule->GetClassPrivate()->GetPropertiesSize());
        auto* item = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        if (!item || item->GetClass().GetFName().ToString() != L"ObjectProperty" ||
            item->GetElementSize() != sizeof(UObject*)) return std::nullopt;
        auto* list = field->ContainerPtrToValuePtr<FScriptArray>(capsule);
        if (list->Num() == 0) return false;
        const auto* data = static_cast<UObject**>(list->GetData());
        // A bird may temporarily ignore both visual and physical representations of the full party.
        constexpr int MaxMoveIgnores = 128 + MaxPlayers * (3 + 2 * MaxStockCompanions) + 2 * MaxSharedEnemies;
        if (!data || list->Num() < 0 || list->Num() > MaxMoveIgnores) return std::nullopt;
        return std::find(data, data + list->Num(), target) != data + list->Num();
    }

    /// Ignores only this pair for host movement. Enemy collision remains active.
    static bool move_ignore(UObject* capsule, AActor* target, bool ignore) {
        auto* call = function(L"/Script/Engine.PrimitiveComponent:IgnoreActorWhenMoving", 2, 16);
        if (!usable(capsule) || !target || !call ||
            !capsule->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        auto* actor = scalar(call, L"Actor", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        auto* value = scalar(call, L"bShouldIgnore", L"BoolProperty", 1, call->GetParmsSize());
        if (!actor || !value) return false;
        alignas(16) std::array<std::byte, 16> frame{};
        *actor->ContainerPtrToValuePtr<UObject*>(frame.data()) = target;
        static_cast<FBoolProperty*>(value)->SetPropertyValueInContainer(frame.data(), ignore);
        capsule->ProcessEvent(call, frame.data());
        return ignores_target(capsule, target) == ignore;
    }

    /// An interrupted live target can recover after teardown. Repeated short leases back off.
    void refuse_presence(AdmissionFailures& failures, ULONGLONG now, bool retry, std::optional<Pose> blocked_at = {}) {
        const auto prior = std::find_if(failures.begin(), failures.end(), [&](const auto& failure) {
            return failure.matches(guest_, map_, appearance_);
        });
        const bool recover = retry && state_ == State::active;
        const bool construction = retry && !recover;
        if (prior == failures.end()) {
            failures.push_back({guest_, map_, appearance_, retry ? AwaitingCleanup : 0, blocked_at,
                                recover ? RecoveryDelay : RetryDelay, construction});
        } else {
            // A second failed construction or a lost ownership check still closes admission.
            if (recover) prior->delay = now - prior->retry_at >= 2 * LeaseGrace ?
                RecoveryDelay : std::min(2 * prior->delay, 4 * RetryDelay);
            else if (construction) prior->delay = RetryDelay;
            prior->retry_at = recover || (construction && !prior->construction_failed) ? AwaitingCleanup : 0;
            prior->construction_failed = construction;
            prior->blocked_at = blocked_at;
        }
    }

    /// Clears local identities once the owned pawn and native helpers have retired.
    void reset_lease(ULONGLONG now, AdmissionFailures& failures) {
        for (auto& failure : failures) {
            if (failure.retry_at == AwaitingCleanup && failure.matches(guest_, map_, appearance_)) {
                /// Losing a weak handle alone does not prove that the failed pawn was destroyed.
                failure.retry_at = state_ == State::destroying ? now + failure.delay : 0;
                if (failure.retry_at && log_) log_("Host cleaned up the failed guest target and scheduled one retry.");
                break;
            }
        }
        pawn_ = FWeakObjectPtr{};
        host_ = FWeakObjectPtr{};
        mode_ = FWeakObjectPtr{};
        rope_ = FWeakObjectPtr{};
        swing_ = FWeakObjectPtr{};
        threat_ = FWeakObjectPtr{};
        host_capsule_ = nullptr;
        pawn_item_ = nullptr;
        began_spawn_ = false;
        admission_stage_ = nullptr;
        guest_ = map_ = 0;
        appearance_ = 0;
        slot_ = -1;
        movement_ignored_ = false;
        lease_until_ = 0;
        equip_until_ = 0;
        aim_until_ = 0;
        state_ = State::empty;
    }

    /// Releases the Party and movement pair before waiting for stock target references.
    void retire(ULONGLONG now, AdmissionFailures& failures) {
        if (state_ == State::empty) return;
        target_health_ = 0.0f;
        auto* target = static_cast<AActor*>(pawn_.Get());
        auto* mode = static_cast<AActor*>(mode_.Get());
        auto* slot_target = target;
        if (!slot_target && pawn_item_ && pawn_.SerialNumbersMatch(pawn_item_)) {
            slot_target = static_cast<AActor*>(pawn_item_->GetUObject());
        }
        if (state_ != State::destroying && usable(mode) && slot_target) {
            auto* slots = stock_party_slots(mode);
            if (!slots || slot_ <= 0) return;
            auto* entries = static_cast<UObject**>(slots->GetData());
            if (slot_ < slots->Num() && entries[slot_] == slot_target && !exchange_slot(mode, nullptr, slot_, slot_target, nullptr)) return;
            slots = stock_party_slots(mode);
            if (!slots) return;
            entries = static_cast<UObject**>(slots->GetData());
            if (std::find(entries, entries + slots->Num(), slot_target) != entries + slots->Num()) return;
        }
        auto* host = static_cast<AActor*>(host_.Get());
        if (movement_ignored_) {
            auto* capsule = object_field(host, L"CapsuleComponent");
            if (capsule && capsule == host_capsule_ && slot_target && !move_ignore(capsule, slot_target, false)) return;
            movement_ignored_ = false;
        }
        if (!target && !rope_.Get() && !swing_.Get()) {
            if (state_ == State::destroying && log_) log_("Host retired the guest enemy target.");
            reset_lease(now, failures);
            return;
        }
        if (state_ == State::destroying || now < next_census_) return;
        next_census_ = now + CensusInterval;
        if (!usable(target) || !usable(mode) || object_field(target, L"Controller") || target->GetWorld() != mode->GetWorld() ||
            !independent_storage(target, host, true) || !hide_owned_items(target, host) ||
            object_field(target, L"RopeActor") != rope_.Get() ||
            object_field(target, L"RopeSwingHelper") != swing_.Get()) return;
        /// A stock modular load can still finish while the old target is in a Blackboard.
        hide_visuals(target);
        /// After unlease, keep any AI finishing its current action from landing another contact.
        target->SetActorEnableCollision(false);
        if (now < aim_until_ || melee_hit_stops.pending(target->GetWorld(), target) ||
            target_referenced(target, target->GetWorld(), target) || object_field(target, L"Controller")) return;
        state_ = State::destroying;
        target->K2_DestroyActor();
    }

    /// Reports the stock prerequisite without logging on every repeated attempt.
    void report_admission_block(const char* reason) {
        if (!log_ || last_admission_blocker_ == reason) return;
        last_admission_blocker_ = reason;
        char line[112];
        std::snprintf(line, sizeof(line), "Host could not safely admit a native guest target (%s).", reason);
        log_(line);
    }

    /// Uses a vacant nonzero Party slot and preserves all existing stock members.
    void admit(AActor* host, UWorld* world, const RemotePlayer& peer, bool retry_placement, float floor,
               ULONGLONG now, AdmissionFailures& failures) {
        auto* mode = stock_party_mode(host, world);
        if (!mode) return report_admission_block("native game mode");
        auto* slots = stock_party_slots(mode);
        if (!slots) return report_admission_block("native Party layout");
        auto* entries = static_cast<UObject**>(slots->GetData());
        if (entries[0] != host) return report_admission_block("host Party slot");
        const auto* selected = std::find(entries + 1, entries + slots->Num(), nullptr);
        if (selected == entries + slots->Num()) return report_admission_block("no vacant Party slot");
        host_ = enemy_identity(host);
        mode_ = enemy_identity(mode);
        auto* capsule = stock_capsule(host);
        if (host_.Get() != host || mode_.Get() != mode || !capsule) return report_admission_block("host pawn identity or capsule");
        host_capsule_ = capsule;
        guest_ = peer.peer;
        map_ = peer.map;
        appearance_ = peer.appearance;
        slot_ = static_cast<int>(selected - entries);
        state_ = State::retiring; // Retain responsibility for any pawn even if later readiness fails.
        auto placement = peer.pose;
        // Join Fight can land two players and the boss in the same spot.
        // Construct above Ozen's 270 cm capsule, keeping the stock collision
        // test. Only admit the isolated pawn after returning it to the
        // actual guest position, before the first combat or movement tick.
        const bool arena = in_ozen_arena(peer.pose) &&
            world->GetPathName() == L"/Game/MadeInAbyss/Maps/19/Map19.Map19" &&
            GuestEnemyView::active_challenge(world, DeepOzen.level) == DeepOzen.id;
        if (arena) placement.z += 300.f;
        if (retry_placement) placement.z += RetryClearance;
        auto* target = spawn(host, world, placement, floor, peer.combat_maximum);
        if (target) admission_stage_ = "stock item ownership";
        if (target && hide_owned_items(target, host)) {
            admission_stage_ = "host capsule movement ignore";
            const auto existing = ignores_target(capsule, target);
            if (existing && !*existing) {
                movement_ignored_ = true;
                if (move_ignore(capsule, target, true)) {
                    admission_stage_ = "native Party slot";
                    if ((!(arena || retry_placement) || (safe_position(peer.pose, floor) && set_pose(target, peer.pose))) &&
                        exchange_slot(mode, host, slot_, nullptr, target)) {
                        state_ = State::active;
                        lease_until_ = now + LeaseGrace;
                        last_admission_blocker_ = nullptr;
                        if (log_) log_("Host admitted one invisible guest target for native combat.");
                        return;
                    }
                }
            }
        }
        report_admission_block(admission_stage_);
        if (began_spawn_) {
            refuse_presence(failures, now, true, state_ == State::destroying ? std::optional{peer.pose} : std::nullopt);
        } else {
            const bool waiting_for_animation = admission_stage_ && std::string_view(admission_stage_) == "stock host animation";
            // Wait for the next stock animation update, or give a blocked spawn location longer to clear.
            next_census_ = game_time_ms() + (waiting_for_animation ? CensusInterval : 2000);
        }
        clear(now, failures);
    }

public:
    /// Matches only the mod-owned sequence pawn, including native initialization and retirement callbacks.
    bool owns_pawn(UObject* object) const {
        if (state_ == State::empty || !object || !pawn_item_ || !pawn_.SerialNumbersMatch(pawn_item_) ||
            pawn_item_->GetUObject() != object) return false;
        auto* type = sequence_type();
        return usable(type) && object->GetClassPrivate() == type;
    }

    /// Returns the exact live Party recipient for a host damage callback on the game thread.
    std::optional<EnemyGuestTarget> active_target() const {
        if (state_ != State::active) return std::nullopt;
        auto* pawn = static_cast<AActor*>(pawn_.Get());
        auto* host = static_cast<AActor*>(host_.Get());
        auto* mode = static_cast<AActor*>(mode_.Get());
        auto* slots = stock_party_slots(mode);
        if (!usable(pawn) || !usable(host) || !slots || slot_ <= 0 || slot_ >= slots->Num() || object_field(pawn, L"Controller") ||
            pawn->GetWorld() != host->GetWorld() || pawn->GetWorld() != mode->GetWorld()) return std::nullopt;
        const auto* entries = static_cast<UObject**>(slots->GetData());
        return entries[0] == host && entries[slot_] == pawn ? std::optional{EnemyGuestTarget{pawn, guest_, map_, appearance_}} :
                                                            std::nullopt;
    }

    /// Records a native health event only for the currently leased companion.
    float replace_target_health(AActor* pawn, float current) {
        if (!std::isfinite(current) || current < 0.0f) return 0.0f;
        const auto target = active_target();
        return target && target->pawn == pawn ? std::exchange(target_health_, current) : 0.0f;
    }

    /// Drives or safely retires this pawn. Admission is ordered by the pool.
    void update_existing(AActor* host, UWorld* world, MapId map, const std::vector<RemotePlayer>& peers,
                         ULONGLONG now, GameBridge::Log log, std::optional<float> floor, bool competing,
                         std::span<const PeerId> melee_peers, AdmissionFailures& failures) {
        log_ = log;
        if (state_ == State::retiring || state_ == State::destroying) {
            retire(now, failures);
            return;
        }
        if (state_ != State::active) return;
        if (!floor || host_.Get() != host || map_ != map) { clear(now, failures); return; }
        const auto peer = std::find_if(peers.begin(), peers.end(), [&](const auto& entry) {
            return entry.peer == guest_ && entry.appearance == appearance_ && entry.map == map &&
                   entry.combat_alive && safe_position(entry.pose, *floor);
        });
        if (peer == peers.end()) { clear(now, failures); return; }
        if (now < next_move_) return;
        next_move_ = now + MoveInterval;
        const auto interrupt = [&](const char* reason, bool recover = true) {
            if (log_) log_(reason);
            refuse_presence(failures, now, recover);
            clear(now, failures);
        };
        const auto target = active_target();
        if (!target) {
            if (auto* pawn = pawn_.Get(); usable(pawn) && object_field(pawn, L"Controller"))
                return interrupt("Guest combat target gained a controller. Admission blocked.", false);
            clear(now, failures);
            return;
        }
        const auto hp = native_float(target->pawn, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        if (!hp || *hp < minimum_health_ || !living_party_member(target->pawn))
            return interrupt("Guest combat target failed its native health check.");
        if (!target->pawn->GetActorEnableCollision())
            return interrupt("Guest combat target lost collision.");
        // Existing proxies keep their seats while fighting. Quiet seats can serve a waiting guest.
        if (competing) {
            auto threat_nearby = nearby_threat(static_cast<AActor*>(threat_.Get()), world, peer->pose);
            if (!threat_nearby && now >= next_census_) {
                next_census_ = now + CensusInterval;
                threat_nearby = find_threat(host, world, peer->pose);
            }
            if (threat_nearby || std::ranges::find(melee_peers, guest_) != melee_peers.end()) lease_until_ = now + LeaseGrace;
            if (now >= lease_until_) { clear(now, failures); return; }
        } else {
            lease_until_ = now + LeaseGrace;
        }
        // Equipment can finish loading after admission. A swap must not interrupt combat.
        hide_owned_items(target->pawn, host);
        if (!hide_visuals(target->pawn)) return interrupt("Guest combat target lost visual isolation.");
        if (!isolate_movement(target->pawn)) return interrupt("Guest combat target lost movement isolation.");
        if (!set_pose(target->pawn, peer->pose)) {
            // UE may discard a sub-tolerance transform and return false. Only keep a
            // still-owned pawn whose actual position and yaw already match the guest.
            auto* pawn = static_cast<AActor*>(pawn_.Get());
            if (pawn == target->pawn && usable(pawn) && pawn->GetWorld() == world) {
                const auto actual = actor_pose(pawn);
                if (finite(actual) && threat_distance_squared(actual, peer->pose) <= 0.01f * 0.01f &&
                    std::abs(std::remainder(actual.yaw - peer->pose.yaw, 360.f)) <= 0.01f) return;
            }
            interrupt("Guest combat target could not follow its player.");
        }
    }

    /// Unleases on leaving the map or session; subsequent ticks finish retirement.
    void clear(ULONGLONG now, AdmissionFailures& failures) {
        if (state_ == State::active) {
            state_ = State::retiring;
            next_census_ = 0;
            if (log_) log_("Host began retiring the guest combat proxy.");
        }
        retire(now, failures);
    }
};

/// Owns verified native proxies without replacing any stock Party member.
class EnemyGuestTargets {
    using Lease = EnemyGuestTargetLease;
    static constexpr ULONGLONG StrikeAdmissionInterval = 100; // Space constructions when verified melee is already waiting.
    std::array<Lease, MaxNativeGuestTargets> leases_; // Borrow only vacant stock indices.
    Lease::AdmissionFailures failures_; // Blocks repeated admission of the same failed guest across seats.
    struct Arrival {
        PeerId peer{};
        MapId map{};
        std::uint32_t appearance{};
        ULONGLONG until{};
        FWeakObjectPtr spawner;
        bool rider{};
    } arrival_;
    ULONGLONG next_admit_{}; // Keep passive discovery on the ordinary stock census interval.
    ULONGLONG next_strike_admit_{}; // A verified strike can request a pawn sooner without repeating the world census.
    std::size_t next_peer_{}; // Start the admission walk after the last selected peer.
    FWeakObjectPtr expanded_mode_; // Only this verified retail GameMode may have a mod-owned tail.
    int expanded_width_{StockPartySlots}; // Last observed width after our own engine array mutation.

    /// Accepts only a living, authenticated guest in the same safe stock world.
    static bool permitted(const RemotePlayer& peer, MapId map, float floor) {
        return peer.peer && peer.map == map && peer.appearance && peer.combat_alive && Lease::safe_position(peer.pose, floor);
    }

    /// Refuses admission into a Party whose extension was created outside this pool.
    FScriptArray* owned_layout(AActor* mode) const {
        auto* slots = stock_party_slots(mode);
        return slots && (slots->Num() == StockPartySlots ||
            (expanded_mode_.Get() == mode && slots->Num() == expanded_width_)) ? slots : nullptr;
    }

    /// FScriptArray changes Num before its allocator call, so all required engine services must already exist.
    static bool allocator_ready() {
        return GMalloc && *GMalloc && UnrealInitializer::StaticStorage::bVersionedContainerIsInitialized &&
            FMalloc::VTableLayoutMap.contains(L"Realloc") && FMalloc::VTableLayoutMap.contains(L"QuantizeSize");
    }

    /// Checks the exact retail layout before borrowing a new trailing seat.
    bool can_expand(AActor* mode, const FScriptArray* slots) const {
        auto* expanded = expanded_mode_.Get();
        return slots && slots->Num() < MaxSharedPartySlots && (!expanded || expanded == mode) && allocator_ready() &&
               guest_spawn_native::verified_executor().entry;
    }

    /// Appends one zero slot through UE's allocator and verifies every existing occupant.
    bool expand(AActor* mode, FScriptArray* slots) {
        if (!can_expand(mode, slots)) return false;
        const auto identity = enemy_identity(mode);
        if (identity.Get() != mode) return false;
        const auto count = slots->Num();
        const auto* entries = static_cast<UObject* const*>(slots->GetData());
        std::array<UObject*, MaxSharedPartySlots> before{};
        std::copy_n(entries, count, before.begin());
        if (slots->AddZeroed(1, sizeof(UObject*), alignof(UObject*)) != count) return false;
        auto* grown = stock_party_slots(mode);
        if (grown != slots || grown->Num() != count + 1) return false;
        entries = static_cast<UObject* const*>(grown->GetData());
        if (entries[count] || !std::equal(before.begin(), before.begin() + count, entries)) return false;
        expanded_mode_ = identity;
        expanded_width_ = count + 1;
        return true;
    }

    /// Trims only our verified unused tail after its pawns and helper references retire.
    void trim() {
        auto* mode = static_cast<AActor*>(expanded_mode_.Get());
        auto* slots = stock_party_slots(mode);
        if (!mode || (slots && slots->Num() == StockPartySlots)) {
            expanded_mode_ = FWeakObjectPtr{};
            expanded_width_ = StockPartySlots;
            return;
        }
        if (!slots || slots->Num() != expanded_width_ || !allocator_ready() ||
            std::any_of(leases_.begin(), leases_.end(), [&](const Lease& lease) {
            return lease.slot_ >= StockPartySlots && lease.mode_.Get() == mode;
        })) return;
        const auto* entries = static_cast<UObject* const*>(slots->GetData());
        if (std::any_of(entries + StockPartySlots, entries + expanded_width_, [](UObject* actor) { return actor != nullptr; })) return;
        std::array<UObject*, StockPartySlots> before{};
        std::copy_n(entries, StockPartySlots, before.begin());
        slots->Remove(StockPartySlots, expanded_width_ - StockPartySlots, sizeof(UObject*), alignof(UObject*));
        if (const auto* trimmed = stock_party_slots(mode); trimmed && trimmed->Num() == StockPartySlots &&
            std::equal(before.begin(), before.end(), static_cast<UObject* const*>(trimmed->GetData()))) {
            expanded_mode_ = FWeakObjectPtr{};
            expanded_width_ = StockPartySlots;
        }
    }

public:
    bool prepare_melee_hand(AActor* pawn, const GuestEnemyHit& strike, ULONGLONG now, ULONGLONG expires);

    /// Cheap filter for behavior-tree callbacks. Resolve the selected pawn again before use.
    bool has_active_lease() const {
        return std::ranges::any_of(leases_, [](const Lease& lease) { return lease.state_ == Lease::State::active; });
    }

    // A retired target can still own a seat or be referenced by a native hit-stop timer.
    bool retirement_pending() const {
        return std::ranges::any_of(leases_, [](const Lease& lease) { return lease.state_ != Lease::State::empty; });
    }

    /// Copies active, exact Party recipients without allocating.
    EnemyGuestTargetList active_targets() const {
        EnemyGuestTargetList result;
        for (const auto& lease : leases_) {
            if (auto target = lease.active_target()) result.entries[result.count++] = *target;
        }
        return result;
    }

    /// Resolves the currently admitted native pawn for this authenticated peer.
    std::optional<EnemyGuestTarget> active_target(PeerId peer) const {
        for (const auto& lease : leases_) if (peer && lease.guest_ == peer) return lease.active_target();
        return std::nullopt;
    }

    // The table AI tests Party on its first search, before a new resident
    // can be seen by the ordinary threat scan. Keep the stock queue intact
    // until an authenticated occupant is really present in that territory.
    bool ready_for_table(AActor* site, MapId map, const std::vector<RemotePlayer>& peers, PeerId rider = 0) {
        if (!usable(site) || !map) return false;
        auto* type = site->GetClassPrivate();
        if (rider) {
            if (!ambient_raid_spawner(site)) return false;
        } else if (type->GetNamePrivate() != FName(L"BP_SpawnFromTable_C", FNAME_Find) ||
                   !ambient_table_spawner(site,type->GetSuperClass(),type->GetPathName())) return true;
        // A process without a guest at a table never needs this evaluator.
        static const bool gate = guest_spawn_native::install_gate(true);
        if (!gate) return true;
        const StockSpawnTerritory territory;
        const RemotePlayer* first{};
        for (const auto& peer : peers) {
            if (peer.map != map || !peer.peer || !peer.appearance || !peer.combat_alive ||
                (rider ? peer.peer!=rider || !peer.raid_traversal : !territory.contains(site, peer.pose))) continue;
            if (auto target = active_target(peer.peer); target && target->map == map &&
                target->appearance == peer.appearance && target->pawn->GetWorld() == placement_world(site) &&
                PeerHealthHud::living(target->pawn) && (rider || territory.contains(site,actor_pose(target->pawn)))) return true;
            if (!first) first = &peer;
        }
        // Lease expiry belongs to the bridge clock. A driver or platform
        // uptime can use a different epoch, especially after system sleep.
        const auto now = game_time_ms();
        if (first && now >= arrival_.until)
            arrival_ = {first->peer, map, first->appearance, now + Lease::CensusInterval + 100,
                        enemy_identity(site), rider!=0};
        return false;
    }

    /// Resolves the exact currently admitted recipient of a native damage or trap callback.
    std::optional<EnemyGuestTarget> target_for(UObject* pawn) const {
        for (const auto& lease : leases_) if (lease.owns_pawn(pawn)) return lease.active_target();
        return std::nullopt;
    }

    /// Includes callbacks during deferred spawning and retirement, outside the active Party slot.
    bool owns_pawn(UObject* pawn) const {
        return std::any_of(leases_.begin(), leases_.end(), [pawn](const Lease& lease) { return lease.owns_pawn(pawn); });
    }

    /// Tunnels, travel gates and the Amakagame sequence act on player zero.
    /// Filter only owned combat proxies. Real players and enemy attacks still overlap.
    bool owns_local_overlap(UFunction* event, void* frame) const {
        if (!event || !frame) return false;
        static const FName enter(L"OnComponentBeginOverlap_Inner", FNAME_Add);
        static const FName leave(L"OnComponentEndOverlap_Outer", FNAME_Add);
        static const FName gate_enter(L"BndEvt__InteractionCollision_K2Node_ComponentBoundEvent_2_ComponentBeginOverlapSignature__DelegateSignature", FNAME_Add);
        static const FName gate_leave(L"BndEvt__InteractionCollision_K2Node_ComponentBoundEvent_3_ComponentEndOverlapSignature__DelegateSignature", FNAME_Add);
        static const FName flap(L"BndEvt__FlapCollision_K2Node_ComponentBoundEvent_0_ComponentBeginOverlapSignature__DelegateSignature", FNAME_Add);
        const auto name = event->GetNamePrivate();
        if (name == flap) {
            if (event->GetNumParms() != 6 || event->GetOuterPrivate() !=
                find(L"/Game/MadeInAbyss/Maps/Gimmicks/064/BP_AmakagameLogic.BP_AmakagameLogic_C")) return false;
        } else if (name == gate_enter || name == gate_leave) {
            if (event->GetOuterPrivate() != find(L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MapChange.BP_GM_MapChange_C") ||
                event->GetNumParms() != (name == gate_enter ? 6 : 4)) return false;
        } else {
            if (name != enter && name != leave) return false;
            const auto* expected = name == enter
                ? function(L"/Script/MadeInAbyss.MIACrawlArea:OnComponentBeginOverlap_Inner", 6, 256)
                : function(L"/Script/MadeInAbyss.MIACrawlArea:OnComponentEndOverlap_Outer", 4, 32);
            if (event != expected) return false;
        }
        auto* other = scalar(event, L"OtherActor", L"ObjectProperty", sizeof(UObject*), event->GetParmsSize());
        return other && owns_pawn(*other->ContainerPtrToValuePtr<UObject*>(frame));
    }

    /// Both stock Kuwagata aim tasks time out after two seconds. Defer destruction
    /// through that window, but still release Party membership and collision at once.
    void retain_aim_target(AActor* pawn, ULONGLONG now) {
        for (auto& lease : leases_) if (lease.owns_pawn(pawn)) lease.aim_until_ = now + 2000 + Lease::MoveInterval;
    }

    /// Records the native result for this pawn only.
    float replace_target_health(AActor* pawn, float current) {
        for (auto& lease : leases_) if (lease.owns_pawn(pawn)) return lease.replace_target_health(pawn, current);
        return 0.0f;
    }

    /// Advances existing leases and admits at most one native pawn per census.
    void update(AActor* host, UWorld* world, MapId map, const std::vector<RemotePlayer>& peers,
                ULONGLONG now, GameBridge::Log log, ReplicaBudget& budget, std::span<const PeerId> melee_peers = {}) {
        std::erase_if(failures_, [&](const auto& failure) {
            const auto peer = std::find_if(peers.begin(), peers.end(), [&](const auto& row) {
                return failure.matches(row.peer, row.map, row.appearance);
            });
            if (peer == peers.end()) return true;
            if (failure.retry_at || !failure.blocked_at || !finite(peer->pose)) return false;
            const auto& blocked = *failure.blocked_at;
            return std::hypot(peer->pose.x - blocked.x, peer->pose.y - blocked.y, peer->pose.z - blocked.z) >=
                   Lease::NewPlacementDistance;
        });
        const auto floor = map && guest_combat_world(host, world) ? stock_kill_z(world) : std::nullopt;
        auto* mode = floor && !peers.empty() ? stock_party_mode(host, world) : nullptr;
        auto* slots = owned_layout(mode);
        const auto* party = slots ? static_cast<UObject* const*>(slots->GetData()) : nullptr;
        const auto capacity = party && party[0] == host ? std::count_if(party + 1, party + slots->Num(),
            [&](UObject* occupant) { return !occupant || owns_pawn(occupant); }) : 0;
        const auto eligible = floor ? std::count_if(peers.begin(), peers.end(), [&](const RemotePlayer& peer) {
            return permitted(peer, map, *floor);
        }) : 0;
        const bool competing = eligible > capacity && !can_expand(mode, slots);
        for (auto& lease : leases_) {
            lease.update_existing(host, world, map, peers, now, log, floor, competing, melee_peers, failures_);
        }
        if (expanded_width_ > StockPartySlots) trim();
        const bool quiet_census = now >= next_admit_;
        const bool priority = !melee_peers.empty() && now >= next_strike_admit_;
        if (!floor || !eligible || (!quiet_census && !priority)) return;
        const auto vacant = std::find_if(leases_.begin(), leases_.end(), [now](const Lease& lease) {
            return lease.state_ == Lease::State::empty && now >= lease.next_census_;
        });
        if (vacant == leases_.end()) return;
        slots = owned_layout(mode);
        party = slots ? static_cast<UObject* const*>(slots->GetData()) : nullptr;
        if (!party || party[0] != host) return;
        const bool needs_slot = std::find(party + 1, party + slots->Num(), nullptr) == party + slots->Num();
        if (needs_slot && !can_expand(mode, slots)) return;
        if (priority) next_strike_admit_ = now + StrikeAdmissionInterval;
        if (quiet_census) next_admit_ = now + Lease::CensusInterval;

        /// Holds a waiting guest and the first stock threat that can prewarm its pawn.
        struct Candidate {
            const RemotePlayer* peer{};
            bool retry{};
            AActor* threat{};
            bool rider{};
            bool with_supporter{};
        };
        std::vector<Candidate> waiting;
        waiting.reserve(peers.size());
        for (std::size_t offset = 0; offset < peers.size(); ++offset) {
            const auto& peer = peers[(next_peer_ + offset) % peers.size()];
            if (!permitted(peer, map, *floor) || std::any_of(leases_.begin(), leases_.end(), [&](const Lease& lease) {
                return lease.guest_ == peer.peer;
            })) continue;
            const auto failure = std::find_if(failures_.begin(), failures_.end(), [&](const auto& row) {
                return row.matches(peer.peer, peer.map, peer.appearance);
            });
            if (failure != failures_.end() && (!failure->retry_at || now < failure->retry_at)) continue;
            const bool escort = !competing && !peer.raid_traversal && !peer.rope_anchor &&
                std::ranges::any_of(peer.companions, [&](const auto& ally) {
                    return ally.instance && ally.stock_id && ally.assets && ally.capsule &&
                           loot_distance_squared(ally.pose,peer.pose)<1500.f*1500.f;
                });
            waiting.push_back({&peer, failure != failures_.end() && failure->blocked_at.has_value(),nullptr,false,escort});
        }
        if (waiting.empty()) return;
        auto chosen = priority ? std::find_if(waiting.begin(), waiting.end(), [&](const Candidate& row) {
            return std::ranges::find(melee_peers, row.peer->peer) != melee_peers.end();
        }) : waiting.end();
        if (chosen == waiting.end() && quiet_census && arrival_.map == map && now < arrival_.until) {
            auto* site = static_cast<AActor*>(arrival_.spawner.Get());
            chosen = std::find_if(waiting.begin(), waiting.end(), [&](const Candidate& row) {
                return row.peer->peer == arrival_.peer && row.peer->appearance == arrival_.appearance &&
                    usable(site) && placement_world(site)==world &&
                    (arrival_.rider ? row.peer->raid_traversal : StockSpawnTerritory{}.contains(site,row.peer->pose));
            });
            arrival_ = {};
        }
        if (chosen == waiting.end()) {
            if (!quiet_census) return;
            for_each_enemy(host, world, [&](AActor* enemy) {
                // One world scan supplies the prewarm witness for every waiting guest.
                const auto pose = actor_pose(enemy);
                const float limit = flight_scan_radius(enemy, GuestThreatRadius);
                float radius = -1.0f; // Only query the stock creature if someone is within the broad phase.
                std::optional<bool> can_engage;
                for (auto& row : waiting) {
                    if (row.threat && (!row.peer->raid_traversal || row.rider)) continue;
                    const auto squared = Lease::threat_distance_squared(pose, row.peer->pose);
                    if (!std::isfinite(squared) || squared > limit * limit) continue;
                    if (radius < 0.0f) radius = Lease::threat_radius(enemy, world, true);
                    if (!(radius > 0.0f && squared <= radius * radius)) {
                        // A passive animal may still be a valid FindNearbyEnemy
                        // target. Give the guest's supporter its own leader,
                        // without granting the animal a new attack or target.
                        if (radius>0.f || !row.with_supporter || squared>=1500.f*1500.f) continue;
                        if (!can_engage) can_engage = enemy_flag(enemy,L"bHidden")==false &&
                            enemy_has_no_qte(enemy) && authoritative_spawn_source(enemy,world) &&
                            native_float(enemy,L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0.f)>0.f;
                        if (!*can_engage) continue;
                    }
                    row.rider = row.peer->raid_traversal && rope_raids.rider(object_field(enemy, L"OwnerSpawner")) == row.peer->peer;
                    if (!row.threat || row.rider) row.threat = enemy;
                }
            });
            chosen = std::ranges::find(waiting, true, &Candidate::rider);
            if (chosen == waiting.end())
                chosen = std::find_if(waiting.begin(), waiting.end(), [](const Candidate& row) { return row.threat != nullptr; });
        }
        if (chosen == waiting.end()) return;
        if (needs_slot && !expand(mode, slots)) return;
        next_strike_admit_ = now + StrikeAdmissionInterval;
        next_peer_ = (static_cast<std::size_t>(chosen->peer - peers.data()) + 1) % peers.size();
        vacant->threat_ = chosen->threat ? enemy_identity(chosen->threat) : FWeakObjectPtr{};
        // Combat gets first use of the frame. Keep the separate cosmetic body off this tick.
        budget.take(ReplicaBudget::character);
        vacant->admit(host, world, *chosen->peer, chosen->retry, *floor, now, failures_);
    }

    /// Leaves stock-owned seats alone and starts cleanup for each owned pawn.
    void clear() {
        const auto now = game_time_ms();
        for (auto& lease : leases_) lease.clear(now, failures_);
        if (expanded_width_ > StockPartySlots) trim();
        next_admit_ = next_strike_admit_ = 0;
        next_peer_ = 0;
        arrival_ = {};
    }
};
