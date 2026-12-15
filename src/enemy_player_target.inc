/// Identifies stock birds whose ordinary swoop uses the same attack-point and blackboard contract.
bool stock_talon_bird_target_candidate(UObject* enemy) {
    if (!usable(enemy)) return false;
    constexpr auto Hammerbeak = L"/Game/MadeInAbyss/Enemies/1160Onituchibashi/AI/BP_1050Tuchibashi.BP_1050Tuchibashi_C";
    constexpr auto Giant = L"/Game/MadeInAbyss/Enemies/1160Onituchibashi/AI/BP_1160Onituchibashi.BP_1160Onituchibashi_C";
    constexpr auto Behavior = L"/Game/MadeInAbyss/Enemies/1160Onituchibashi/AI/BT_1160Onituchibashi.BT_1160Onituchibashi";
    const auto type = enemy->GetClassPrivate()->GetPathName();
    if (type == L"/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C") {
        auto* tree = object_field(enemy, L"BTAsset");
        return tree && tree == find(L"/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BT_1100Nakikabane.BT_1100Nakikabane");
    }
    if ((type != Hammerbeak && type != Giant) || !enemy_flag(enemy, L"bSetTargetActor").value_or(false)) return false;
    auto* tree = object_field(enemy, L"BTAsset");
    return tree && tree == find(Behavior);
}

/// Identifies the stock Strength-sucker whose approach and attack start from player zero.
bool stock_strength_sucker_target_candidate(UObject* enemy) {
    constexpr auto Type = L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BP_1202Chou.BP_1202Chou_C";
    constexpr auto Behavior = L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BT_1202Chou.BT_1202Chou";
    if (!usable(enemy) || enemy->GetClassPrivate()->GetPathName() != Type ||
        !enemy_flag(enemy, L"bSetTargetActor").value_or(false)) return false;
    auto* tree = object_field(enemy, L"BTAsset");
    return tree && tree == find(Behavior);
}

/// The ordinary Splitjaw uses TargetActor for Party selection and PlayerActor for pursuit and attack cones.
bool stock_splitjaw_target_candidate(UObject* enemy) {
    if (!usable(enemy) || enemy->GetClassPrivate()->GetPathName() != SplitjawClass) return false;
    auto* tree = object_field(enemy, L"BTAsset");
    auto* board = object_field(enemy, L"BBAsset");
    return tree && board &&
           tree->GetPathName() == L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/AI/BT_1110Benikuchinawa.BT_1110Benikuchinawa" &&
           board->GetPathName() == L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/AI/BB_1110Benikuchinawa.BB_1110Benikuchinawa";
}

/// The three ranges are read from the live FindMultiRange service. Use the sector
/// the stock tree chose, so a frontal attack can never be redirected behind it.
struct RockSector {
    float length{}, direction{}, half_angle{};
    bool require_territory{true};

    float cost(Pose from, Pose target, unsigned engaged) const {
        constexpr auto outside = std::numeric_limits<float>::infinity();
        if (!(length > 0.f && length <= 2000.f && half_angle > 0.f && half_angle <= 180.f) ||
            !std::isfinite(direction)) return outside;
        const float dx = target.x - from.x, dy = target.y - from.y;
        const float distance = std::hypot(dx, dy, target.z - from.z);
        if (!(distance <= length)) return outside;
        const float angle = std::atan2(dy, dx) / DegreesToRadians - from.yaw - direction;
        if (!(std::abs(std::remainder(angle, 360.f)) <= half_angle)) return outside;
        // Spread a group across similarly close players. No bonus can extend its reach.
        return distance + static_cast<float>(engaged) * length * 0.25f;
    }
};

bool party_target_key(UObject* service, UClass* type, const wchar_t* selector_name);

/// Lends audited player-zero enemies the authenticated stock guest pawn as an attack target.
class PlayerZeroEnemyTargets {
    friend class PvpSupporters; // Share the checked, per-controller TargetActor accessors.
    friend class CompanionCapture; // Release a stale local supporter key using the same checked accessor.
    static constexpr auto Board = L"/Script/MadeInAbyss.MIAAIBlackboard";
    static constexpr float CandidateRadius = 2000.0f; // Broad phase only. Stock attack rules still apply.
    static constexpr auto Checkpoint =
        L"/Game/MadeInAbyss/Enemies/1160Onituchibashi/Blueprints/TP_AttackPoint.TP_AttackPoint_C";

    /// Records an enemy's original player and gives later stock targets priority.
    struct Lease {
        FWeakObjectPtr enemy; // The stock enemy whose blackboard was changed.
        FWeakObjectPtr controller; // The verified possession when we acquired it.
        FWeakObjectPtr prior; // The native target to restore if the lease still owns the key.
        FWeakObjectPtr guest; // The exact companion written by this enemy's lease.
        PeerId peer{};
        MapId map{};
        std::uint32_t appearance{};
        bool strength_sucker{}; // This tree also approaches PlayerActor before combat.
        bool superseded{}; // Keep stock's new target for the rest of this guest admission.
    };

    /// One admitted companion and its current transform for this target scan.
    struct Candidate {
        AActor* pawn{};
        PeerId peer{};
        MapId map{};
        std::uint32_t appearance{};
        Pose pose{};
    };

    std::vector<Lease> leases_; // Bounded by the shared enemy roster limit.
    ULONGLONG next_scan_{}; // Candidate checks need not follow transform ticks.

    /// Calls the stock actor blackboard getter or setter for an authored key.
    static std::optional<AActor*> blackboard_target(UObject* controller, AActor* value = nullptr, bool write = false,
                                                    const wchar_t* field = L"TargetActor") {
        auto* type = static_cast<UClass*>(find(Board));
        auto* call = function(write ? L"/Script/MadeInAbyss.MIAAIBlackboard:SetBlackboardValueAsActor" :
            L"/Script/MadeInAbyss.MIAAIBlackboard:GetBlackboardValueAsActor", 2, 24);
        const FName key(field, FNAME_Find);
        if (!usable(controller) || !usable(type) || !controller->IsA(type) || !call ||
            call->GetOuterPrivate() != type || key == FName{}) return std::nullopt;
        const auto size = call->GetParmsSize();
        auto* name = scalar(call, L"KeyName", L"NameProperty", sizeof(FName), size);
        auto* target = scalar(call, write ? L"Value" : L"ReturnValue", L"ObjectProperty", sizeof(AActor*), size);
        if (!name || !target) return std::nullopt;
        alignas(16) std::array<std::byte, 24> frame{};
        *name->ContainerPtrToValuePtr<FName>(frame.data()) = key;
        if (write) *target->ContainerPtrToValuePtr<AActor*>(frame.data()) = value;
        controller->ProcessEvent(call, frame.data());
        return *target->ContainerPtrToValuePtr<AActor*>(frame.data());
    }

    /// Uses the actual ordinary raid's stock territory calculation, including its vertical and box rules.
    static bool within_strength_sucker_territory(AActor* enemy, AActor* target, UWorld* world) {
        constexpr auto Low = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnRaid_ChouW.BP_SpawnRaid_ChouW_C";
        constexpr auto Ground = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnRaid_ChouGW.BP_SpawnRaid_ChouGW_C";
        auto* owner = authoritative_spawn_source(enemy, world);
        if (!usable(owner)) return false;
        const auto type = owner->GetClassPrivate()->GetPathName();
        if (type != Low && type != Ground) return false;
        auto* call = function(L"/Script/MadeInAbyss.MIASpawnBase:IsTerritoryInside", 3, 24);
        if (!call || !owner->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        const auto size = call->GetParmsSize();
        using Point = std::array<float, 3>; // UE4.25 FVector.
        auto* location = scalar(call, L"TargetLocation", L"StructProperty", sizeof(Point), size);
        auto* offset = scalar(call, L"Offset", L"FloatProperty", sizeof(float), size);
        auto* result = static_cast<FBoolProperty*>(scalar(call, L"ReturnValue", L"BoolProperty", 1, size));
        const auto pose = actor_pose(target);
        if (!location || !offset || !result || !finite(pose)) return false;
        alignas(16) std::array<std::byte, 24> frame{}; // Stock TargetActor decorator's RadiusOffset is zero.
        *location->ContainerPtrToValuePtr<Point>(frame.data()) = {pose.x, pose.y, pose.z};
        owner->ProcessEvent(call, frame.data());
        return result->GetPropertyValueInContainer(frame.data());
    }

    /// Reads one checked actor input / bool output query without triggering an attack or notify.
    static std::optional<bool> actor_predicate(UObject* context, UFunction* call, const wchar_t* input_name,
                                              AActor* actor, const wchar_t* result_name) {
        if (!usable(context) || !call) return std::nullopt;
        const auto size = call->GetParmsSize();
        auto* input = scalar(call, input_name, L"ObjectProperty", sizeof(AActor*), size);
        auto* result = scalar(call, result_name, L"BoolProperty", 1, size);
        if (!input || !result || size > 48) return std::nullopt;
        alignas(16) std::array<std::byte, 48> frame{};
        *input->ContainerPtrToValuePtr<AActor*>(frame.data()) = actor;
        context->ProcessEvent(call, frame.data());
        return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    /// Uses only the world spawn placement's authored attack zones and its native spline-start check.
    static bool within_attack_point(AActor* bird, AActor* target, UWorld* world, bool starting) {
        auto* owner = authoritative_spawn_source(bird, world);
        auto* base = find(L"/Script/MadeInAbyss.MIASpawnBase");
        auto* point_class = find(Checkpoint);
        if (!owner || !usable(base) || !usable(point_class) ||
            !shared_resident_source(owner, bird, world)) return false;
        auto* field = scalar(owner, L"CheckPoints", L"ArrayProperty", sizeof(FScriptArray), owner->GetClassPrivate()->GetPropertiesSize());
        auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        if (!inner || field->GetOwnerVariant().ToUObject() != base || inner->GetArrayDim() != 1 ||
            inner->GetElementSize() != sizeof(UObject*) || inner->GetClass().GetFName().ToString() != L"ObjectProperty") return false;
        const auto* points = field->ContainerPtrToValuePtr<FScriptArray>(owner);
        const auto* entries = static_cast<UObject* const*>(points->GetData());
        if (!entries || points->Num() <= 0 || points->Num() > 64 || points->Max() < points->Num()) return false;

        const auto pose = actor_pose(target);
        if (!finite(pose)) return false;
        for (std::int32_t index = 0; index < points->Num(); ++index) {
            auto* point = entries[index];
            if (!usable(point) || point->GetClassPrivate() != point_class || point->GetWorld() != world) continue;
            const auto radius = animation_field<float>({point->GetClassPrivate(), point}, L"TargetRadius", L"FloatProperty");
            if (!radius || !std::isfinite(*radius) || *radius <= 0.0f) continue;
            const auto anchor = actor_pose(static_cast<AActor*>(point));
            // Check actual guest distance; the stock CheckInPoint also accepts player-zero overlap.
            if (std::hypot(pose.x - anchor.x, pose.y - anchor.y, pose.z - anchor.z) > *radius) continue;
            if (!starting) return true;
            auto* check = point->GetFunctionByNameInChain(L"CheckInStart");
            if (usable(check) && check->GetOuterPrivate() == point_class && check->GetNumParms() == 3 &&
                actor_predicate(point, check, L"TargetActor", bird, L"InPoint").value_or(false)) return true;
        }
        return false;
    }

    /// Accepts a living victim under the enemy's authored approach and attack rules.
    static bool eligible(AActor* bird, UObject* controller, AActor* target, UWorld* world, bool starting,
                         bool strength_sucker) {
        constexpr auto health = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
        if (!usable(bird) || !usable(controller) || !usable(target) || target->GetWorld() != world ||
            bird->GetWorld() != world || enemy_flag(target, L"bHidden").value_or(true) ||
            native_float(bird, health).value_or(0.0f) <= 0.0f || native_float(target, health).value_or(0.0f) <= 0.0f) return false;
        if (strength_sucker) return within_strength_sucker_territory(bird, target, world);
        if (!within_attack_point(bird, target, world, starting)) return false;
        auto* sneak = function(L"/Script/MadeInAbyss.MIAEnemyBase:IsSneaking", 2, 24);
        auto* sight = function(L"/Script/Engine.Controller:LineOfSightTo", 4, 48);
        return sneak && bird->IsA(static_cast<UClass*>(sneak->GetOuterPrivate())) &&
               !actor_predicate(bird, sneak, L"TargetActor", target, L"ReturnValue").value_or(true) &&
               sight && controller->IsA(static_cast<UClass*>(sight->GetOuterPrivate())) &&
               actor_predicate(controller, sight, L"Other", target, L"ReturnValue").value_or(false);
    }

    /// Changes target only between attacks. The stock behavior tree still decides how to approach and strike.
    static bool between_attacks(AActor* bird) {
        auto* anim = animation_object(object_field(bird, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        auto* query = function(L"/Script/Engine.AnimInstance:IsAnyMontagePlaying", 1, 8);
        if (!anim || !query) return false;
        auto* value = scalar(query, L"ReturnValue", L"BoolProperty", 1, query->GetParmsSize());
        if (!value) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        anim->ProcessEvent(query, frame.data());
        return !static_cast<FBoolProperty*>(value)->GetPropertyValueInContainer(frame.data());
    }

    /// Returns each still-owned actor key independently and keeps any replacement chosen by stock.
    static void release(const Lease& lease) {
        auto* bird = static_cast<AActor*>(lease.enemy.Get());
        auto* controller = lease.controller.Get();
        auto* guest = static_cast<AActor*>(lease.guest.Get());
        if (lease.superseded || !usable(bird) || !usable(controller) || !usable(guest) ||
            object_field(bird, L"Controller") != controller || object_field(controller, L"Pawn") != bird) return;
        auto* prior = static_cast<AActor*>(lease.prior.Get());
        auto* target = usable(prior) && prior->GetWorld() == bird->GetWorld() ? prior : nullptr;
        if (blackboard_target(controller) == guest) blackboard_target(controller, target, true);
        if (lease.strength_sucker && blackboard_target(controller, nullptr, false, L"PlayerActor") == guest) {
            blackboard_target(controller, target, true, L"PlayerActor");
        }
    }

    /// Measures proximity without running native queries for distant players.
    static float distance(Pose enemy, Pose target) {
        return std::hypot(enemy.x - target.x, enemy.y - target.y, enemy.z - target.z);
    }

    /// Compares the host with the closest eligible guest under the exact stock attack conditions.
    static const Candidate* nearest_guest(AActor* bird, UObject* controller, UWorld* world, bool strength_sucker,
                                           AActor* host, Pose host_pose, Pose position,
                                           std::span<const Candidate> guests, const Candidate* current = nullptr) {
        float nearest = current ? distance(position, current->pose) : CandidateRadius;
        const Candidate* selected = current;
        for (const auto& guest : guests) {
            const auto range = distance(position, guest.pose);
            if (range < nearest && range < CandidateRadius &&
                eligible(bird, controller, guest.pawn, world, true, strength_sucker)) {
                nearest = range;
                selected = &guest;
            }
        }
        if (selected && distance(position, host_pose) <= nearest &&
            eligible(bird, controller, host, world, true, strength_sucker)) return nullptr;
        return selected;
    }

    // A short memory of other decisions keeps an entire pack from choosing slot zero.
    struct Commitment {
        FWeakObjectPtr enemy, target;
        ULONGLONG at{};
        float x{}, y{};
        const UObject* pursuit{}; // Compared with the executing task only, never dereferenced.
    };
    std::vector<Commitment> commitments_; // At most one choice per Rock-walker, on the game thread.

    static RockSector rock_sector(UObject* enemy, int index) {
        auto* tree = object_field(enemy, L"BTAsset");
        if (!tree || tree != find(L"/Game/MadeInAbyss/Enemies/1240Kuwagata/AI/BT_1240Kuwagata2.BT_1240Kuwagata2")) return {};
        auto* root = object_field(tree, L"RootNode");
        const auto* services = stock_array_view(root, L"Services", L"ObjectProperty", sizeof(UObject*));
        auto* type = find(L"/Script/MadeInAbyss.MIABTS_FindMultiRange");
        if (!services || !usable(type)) return {};
        auto* entries = static_cast<UObject* const*>(services->GetData());
        for (int i = 0; i < services->Num(); ++i) {
            auto* service = entries[i];
            if (!usable(service) || service->GetClassPrivate() != type || service->GetOuterPrivate() != tree ||
                enemy_flag(service, L"bUseTarget") != true || enemy_flag(service, L"bPlayerOnly") != false) continue;
            const auto ranges = animation_rows({service->GetClassPrivate(), service}, L"RangeInfos",
                                               L"/Script/MadeInAbyss.MIADecoratorRangeInfo", 3);
            if (ranges.count != 3) return {};
            const auto row = ranges.row(index);
            return {animation_field<float>(row, L"Length", L"FloatProperty").value_or(0.f),
                    animation_field<float>(row, L"Direction", L"FloatProperty").value_or(std::numeric_limits<float>::quiet_NaN()),
                    animation_field<float>(row, L"HalfAngle", L"FloatProperty").value_or(0.f),
                    enemy_flag(service, L"bTerritoryInside").value_or(true)};
        }
        return {};
    }

    template<class Targets>
    AActor* choose_rock_target(AActor* enemy, UObject* controller, AActor* host, UWorld* world, MapId map,
                               const Targets& guests, AActor* current, int index, UObject* pursuit = nullptr,
                               bool restarting = false) {
        const auto sector = rock_sector(enemy, index);
        if (sector.length <= 0.f) return current;
        const auto now = game_time_ms();
        const auto position = actor_pose(enemy);
        UObject* stalled = nullptr;
        std::erase_if(commitments_, [&](const Commitment& c) {
            auto* prior = c.enemy.Get();
            if (!prior || !c.target.Get() || now - c.at >= 1500) return true;
            if (prior != enemy) return false;
            // A fresh NavSetup before the next stock service tick, with no progress,
            // should try another reachable target instead of repeating the same path.
            if (restarting && c.pursuit == pursuit && now - c.at < 250 &&
                std::hypot(position.x - c.x, position.y - c.y) < 1.f) stalled = c.target.Get();
            return true;
        });
        auto* sneak = function(L"/Script/MadeInAbyss.MIAEnemyBase:IsSneaking", 2, 24);
        auto* sight = function(L"/Script/Engine.Controller:LineOfSightTo", 4, 48);
        const StockSpawnTerritory territory;
        auto* spawner = ordinary_enemy_spawner(enemy, world);
        auto* best = current;
        float score = std::numeric_limits<float>::infinity();
        const auto consider = [&](AActor* pawn) {
            if (pawn == stalled || !usable(pawn) || pawn->GetWorld() != world || !pawn->GetActorEnableCollision()) return;
            const auto busy = std::ranges::count_if(commitments_, [pawn](const auto& c) { return c.target.Get() == pawn; });
            const auto pose = actor_pose(pawn);
            const auto cost = sector.cost(position, pose, static_cast<unsigned>(busy));
            if (!(cost < score) || (sector.require_territory && !territory.contains(spawner, pose)) ||
                native_float(pawn, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) <= 0 ||
                actor_predicate(enemy, sneak, L"TargetActor", pawn, L"ReturnValue").value_or(true) ||
                !actor_predicate(controller, sight, L"Other", pawn, L"ReturnValue").value_or(false)) return;
            best = pawn;
            score = cost;
        };
        consider(current); // Keep the game's choice on a tie.
        if (host != current) consider(host);
        for (const auto& guest : guests.active_targets()) {
            if (guest.map == map && guest.pawn != current) consider(guest.pawn);
        }
        if (std::isfinite(score) && commitments_.size() < MaxSharedEnemies)
            commitments_.push_back({enemy_identity(enemy), enemy_identity(best), now, position.x, position.y, pursuit});
        return best;
    }

public:
    /// The stock sleeping task waits on a player-zero query before its Party service can run.
    /// Admit a live visitor to that query only. The Blueprint owns Loop_Out and attack selection.
    template<class Targets>
    static bool guest_can_wake(UObject* task, UObject* controller, UWorld* world, MapId map, const Targets& guests) {
        static const FName sleeping(L"BTTask_Sleeping_C", FNAME_Add);
        if (!usable(task) || task->GetClassPrivate()->GetNamePrivate() != sleeping ||
            task->GetClassPrivate() != find(L"/Game/MadeInAbyss/Core/AI/Tasks/BTTask_Sleeping.BTTask_Sleeping_C") ||
            enemy_flag(task, L"bWeakeUp") != false || object_field(task, L"EnemyAIController") != controller) return false;
        auto* enemy = static_cast<AActor*>(object_field(task, L"RefEnemyBase"));
        if (!enemy || object_field(controller, L"Pawn") != enemy || object_field(enemy, L"Controller") != controller ||
            !enemy_has_no_qte(enemy) || !PeerHealthHud::living(enemy)) return false;
        auto* source = ordinary_enemy_spawner(enemy, world);
        if (!source) return false;
        const auto position = actor_pose(enemy);
        const StockSpawnTerritory territory;
        auto* sneak = function(L"/Script/MadeInAbyss.MIAEnemyBase:IsSneaking", 2, 24);
        for (const auto& guest : guests.active_targets()) {
            if (guest.map != map || guest.pawn->GetWorld() != world || !guest.pawn->GetActorEnableCollision()) continue;
            const auto pose = actor_pose(guest.pawn);
            if (distance(position, pose) <= CandidateRadius && territory.contains(source, pose) &&
                !actor_predicate(enemy, sneak, L"TargetActor", guest.pawn, L"ReturnValue").value_or(true)) return true;
        }
        return false;
    }

    /// The pursuit task reads TargetActor at NavSetup and the service can replace it during a turn.
    /// Attacks cache their own target, and the rear task initially copies the shared PlayerActor.
    template<class Targets>
    void aim_rock_walker(UObject* task, UFunction* event, void* frame, AActor* host, UWorld* world,
                         MapId map, Targets& guests, bool finished, bool moving) {
        static const FName move(L"BTTask_SmoothWalkMovement_C", FNAME_Add);
        if (moving) {
            if (commitments_.empty() || !usable(task) || !usable(task->GetClassPrivate()) ||
                task->GetClassPrivate()->GetNamePrivate() != move) return;
            const auto entry = std::ranges::find(commitments_, task, &Commitment::pursuit);
            if (entry == commitments_.end() || game_time_ms() - entry->at < 200) return;
            auto* enemy = entry->enemy.Get();
            if (!usable(enemy) || object_field(task, L"RefAICharacterBase") != enemy) return;
            auto* controller = object_field(task, L"RefAIController");
            if (!controller || blackboard_target(controller) == entry->target.Get()) return;
        }
        if (!usable(task)) return;
        auto* type = task->GetClassPrivate();
        if (!usable(type) || event->GetOuterPrivate() != type ||
            task->HasAnyFlags(static_cast<EObjectFlags>(RF_ClassDefaultObject | RF_ArchetypeObject)) ||
            !usable(host) || !usable(world) || host->GetWorld() != world || !map ||
            event->GetNumParms() != (moving ? 3 : 2)) return;
        static const FName front(L"BTTask_KuwagataAttack_C", FNAME_Add);
        static const FName back(L"BTTask_KuwagataBa\uff43\uff4bAttack_C", FNAME_Add);
        const auto key = type->GetNamePrivate();
        if (finished ? (key != front && key != back) : key != move) return;
        const auto path = type->GetPathName();
        const bool pursuit = path == L"/Game/MadeInAbyss/Core/AI/Tasks/BTTask_SmoothWalkMovement.BTTask_SmoothWalkMovement_C";
        if (finished == pursuit) return;
        // Retail uses full-width c and k in the rear task's package.
        const bool rear = path == L"/Game/MadeInAbyss/Enemies/1240Kuwagata/AI/BTTask_KuwagataBa\uff43\uff4bAttack.BTTask_KuwagataBa\uff43\uff4bAttack_C";
        if (!pursuit && !rear && path != L"/Game/MadeInAbyss/Enemies/1240Kuwagata/AI/BTTask_KuwagataAttack.BTTask_KuwagataAttack_C") return;
        const auto bytes = event->GetParmsSize();
        auto* pawn = scalar(event, L"ControlledPawn", L"ObjectProperty", sizeof(AActor*), bytes);
        auto* owner = scalar(event, L"OwnerController", L"ObjectProperty", sizeof(UObject*), bytes);
        if (!pawn || !owner) return;
        auto* enemy = *pawn->ContainerPtrToValuePtr<AActor*>(frame);
        auto* controller = *owner->ContainerPtrToValuePtr<UObject*>(frame);
        if (!usable(enemy) || !usable(controller) || (!pursuit && object_field(task, L"RefEnemyBase") != enemy) ||
            object_field(enemy, L"Controller") != controller || object_field(controller, L"Pawn") != enemy ||
            enemy->GetClassPrivate()->GetPathName() != L"/Game/MadeInAbyss/Enemies/1240Kuwagata/AI/BP_1240Kuwagata2.BP_1240Kuwagata2_C" ||
            !ordinary_enemy(enemy, world) || !enemy_has_no_qte(enemy)) return;
        auto* outer = task->GetOuterPrivate();
        if (!usable(outer) || (outer != controller && outer != object_field(controller, L"BehaviorTreeComponent") &&
                               outer != object_field(controller, L"BrainComponent"))) return;
        auto* current = blackboard_target(controller).value_or(nullptr);
        if (!current || (current != host && !guests.target_for(current)) ||
            blackboard_target(controller, nullptr, false, L"TargetFood") != nullptr) return;
        if (pursuit) {
            if (!party_target_key(task, type, L"MoveTarget")) return;
            auto* chosen = choose_rock_target(enemy, controller, host, world, map, guests, current, 2, task, !moving);
            if (chosen != current) blackboard_target(controller, chosen, true);
            return;
        }
        auto* field = scalar(task, L"RefTargetActor", L"ObjectProperty", sizeof(AActor*), type->GetPropertiesSize());
        if (!field || field->GetOwnerVariant().ToUObject() != type) return;
        auto& cached = *field->ContainerPtrToValuePtr<AActor*>(task);
        if (cached != host && cached != current) return;
        cached = choose_rock_target(enemy, controller, host, world, map, guests, current, rear ? 1 : 0);
        if (cached != host) guests.retain_aim_target(cached, game_time_ms());
    }

    /// Finish a long passive patrol turn after a confirmed guest hit. PlayerActor is shared by
    /// unrelated blackboards. The native Party service and the per-enemy TargetActor own combat.
    static void alert_splitjaw(AActor* enemy, AActor* guest, UWorld* world) {
        if (!usable(guest) || !stock_splitjaw_target_candidate(enemy) ||
            !ordinary_enemy(enemy, world) || !enemy_has_no_qte(enemy) ||
            native_float(enemy, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) <= 0) return;
        auto* controller = object_field(enemy, L"Controller");
        if (!controller || object_field(controller, L"Pawn") != enemy ||
            blackboard_target(controller, nullptr, false, L"EatTarget") != nullptr) return;
        const auto target = blackboard_target(controller);
        if (!target || (*target && *target != guest)) return;
        auto* anim = animation_object(object_field(enemy, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        auto* clip = animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
        if (!clip || !splitjaw_patrol(clip->GetPathName())) return;
        // The stock AI waits for the montage's end notification. Cancelling it strands the task.
        auto* speed = function(L"/Script/Engine.AnimInstance:Montage_SetPlayRate", 2, 16);
        if (!speed || !anim->IsA(static_cast<UClass*>(speed->GetOuterPrivate()))) return;
        auto* field = scalar(speed, L"Montage", L"ObjectProperty", sizeof(clip), speed->GetParmsSize());
        auto* rate = scalar(speed, L"NewPlayRate", L"FloatProperty", sizeof(float), speed->GetParmsSize());
        if (!field || !rate) return;
        alignas(16) std::array<std::byte, 16> frame{};
        *field->ContainerPtrToValuePtr<UObject*>(frame.data()) = clip;
        *rate->ContainerPtrToValuePtr<float>(frame.data()) = 3.f;
        anim->ProcessEvent(speed, frame.data());
    }

    /// Avoids reading every native pawn between blackboard scans.
    bool needs_scan(ULONGLONG now) const { return now >= next_scan_; }

    /// Clears owned native substitutions before leaving the current world.
    void clear() {
        for (const auto& lease : leases_) release(lease);
        leases_.clear();
        commitments_.clear();
        next_scan_ = 0;
    }

    /// Maintains an independent nearest eligible target for each audited stock enemy.
    template<class Targets, class Visit>
    void update(AActor* host, UWorld* world, const Targets& targets, ULONGLONG now, GameBridge::Log log, Visit visit) {
        constexpr auto GuestClass = L"/Game/MadeInAbyss/Maps/Sequence/Common/BP_Player_Seq.BP_Player_Seq_C";
        auto* host_controller = object_field(host, L"Controller");
        if (!usable(host) || !usable(world) || targets.empty() || host->GetWorld() != world || !host_controller ||
            enemy_flag(host_controller, L"bIsEventPlay").value_or(true)) {
            clear();
            return;
        }
        if (now < next_scan_) return;
        next_scan_ = now + 200;

        std::array<Candidate, MaxGuests> candidates{}; // Bounded scratch space for the current party scan.
        std::size_t count{}; // Number of candidates that passed native and map validation.
        for (const auto& target : targets) {
            auto* guest = target.pawn;
            if (count == candidates.size()) break;
            if (!target.peer || !target.map || !target.appearance || !usable(guest) || guest == host ||
                guest->GetWorld() != world || guest->GetClassPrivate()->GetPathName() != GuestClass ||
                object_field(guest, L"Controller") || enemy_flag(guest, L"bPlayableCharacter").value_or(true) ||
                !enemy_flag(guest, L"bCanBeDamaged").value_or(false)) continue;
            const auto pose = actor_pose(guest);
            if (finite(pose)) candidates[count++] = {guest, target.peer, target.map, target.appearance, pose};
        }
        const std::span<const Candidate> guests{candidates.data(), count}; // Only validated candidates enter stock targeting.
        if (guests.empty()) {
            clear();
            return;
        }
        const auto host_pose = actor_pose(host);
        for (auto& lease : leases_) {
            auto* bird = static_cast<AActor*>(lease.enemy.Get());
            if (!usable(bird) || bird->GetWorld() != world) {
                lease.enemy = FWeakObjectPtr{};
                continue;
            }
            const auto guest = std::find_if(guests.begin(), guests.end(), [&](const Candidate& candidate) {
                return lease.guest.Get() == candidate.pawn && lease.peer == candidate.peer &&
                       lease.map == candidate.map && lease.appearance == candidate.appearance;
            });
            if (guest == guests.end()) {
                release(lease);
                lease.enemy = FWeakObjectPtr{};
                continue;
            }
            if (lease.superseded) continue;
            auto* controller = lease.controller.Get();
            if (!usable(controller) || object_field(bird, L"Controller") != controller ||
                object_field(controller, L"Pawn") != bird || blackboard_target(controller) != guest->pawn ||
                (lease.strength_sucker && blackboard_target(controller, nullptr, false, L"PlayerActor") != guest->pawn)) {
                release(lease);
                lease.superseded = true;
                continue;
            }
            if (ordinary_enemy(bird, world)) {
                const bool ready = between_attacks(bird);
                if (lease.strength_sucker && !ready) continue;
                if (eligible(bird, controller, guest->pawn, world, false, lease.strength_sucker) &&
                    (!lease.strength_sucker || blackboard_target(controller, nullptr, false, L"TargetFood") == nullptr)) {
                    if (!ready || nearest_guest(bird, controller, world, lease.strength_sucker, host, host_pose,
                                                 actor_pose(bird), guests, &*guest) == &*guest) continue;
                }
            }
            release(lease);
            lease.enemy = FWeakObjectPtr{};
        }
        std::erase_if(leases_, [](const Lease& lease) { return !lease.enemy.Get(); });
        if (leases_.size() >= MaxSharedEnemies) return;

        const auto prior = enemy_identity(host);
        if (prior.Get() != host) return;
        visit([&](AActor* bird) {
            const bool strength_sucker = stock_strength_sucker_target_candidate(bird);
            if (leases_.size() >= MaxSharedEnemies || (!strength_sucker && !stock_talon_bird_target_candidate(bird)) ||
                std::any_of(leases_.begin(), leases_.end(), [&](const Lease& lease) { return lease.enemy.Get() == bird; })) return;
            const auto position = actor_pose(bird);
            // The broad phase only avoids querying stock attack points on distant birds.
            if (!finite(position) || std::none_of(guests.begin(), guests.end(), [&](const Candidate& guest) {
                return distance(position, guest.pose) < CandidateRadius;
            }) || !ordinary_enemy(bird, world)) return;
            auto* controller = object_field(bird, L"Controller");
            if (!controller || object_field(controller, L"Pawn") != bird) return;
            if (blackboard_target(controller) != host ||
                (strength_sucker && (blackboard_target(controller, nullptr, false, L"PlayerActor") != host ||
                                     blackboard_target(controller, nullptr, false, L"TargetFood") != nullptr)) ||
                !between_attacks(bird)) return;
            const auto* guest = nearest_guest(bird, controller, world, strength_sucker, host, host_pose, position, guests);
            if (!guest) return;
            const auto enemy = enemy_identity(bird);
            const auto owner = enemy_identity(static_cast<AActor*>(controller));
            const auto victim = enemy_identity(guest->pawn);
            if (enemy.Get() != bird || owner.Get() != controller || victim.Get() != guest->pawn) return;
            leases_.push_back({enemy, owner, prior, victim, guest->peer, guest->map, guest->appearance, strength_sucker});
            if (!blackboard_target(controller, guest->pawn, true) || blackboard_target(controller) != guest->pawn ||
                (strength_sucker && (!blackboard_target(controller, guest->pawn, true, L"PlayerActor") ||
                                     blackboard_target(controller, nullptr, false, L"PlayerActor") != guest->pawn))) {
                release(leases_.back());
                leases_.pop_back();
                return;
            }
            if (log) log(strength_sucker ? "Host assigned a stock Strength-sucker attack target to the guest companion." :
                                          "Host assigned a stock bird attack target to the guest companion.");
        });
    }
};
