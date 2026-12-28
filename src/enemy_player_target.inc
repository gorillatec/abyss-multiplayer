// Some 1120 spline starts are over 30 m from their landing zone. This only
// prepares the guest pawn. CheckInStart and the stock tree still gate the dive.
float flight_scan_radius(UObject* actor, float ordinary) {
    static const FName bird(L"BP_1120Madokajaku_C", FNAME_Add);
    return actor->GetClassPrivate()->GetNamePrivate() == bird ? 5000.f : ordinary;
}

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
    if (type == MadokajackClass) {
        auto* tree = object_field(enemy, L"BTAsset");
        return tree && tree == find(L"/Game/MadeInAbyss/Enemies/1120Madokajaku/AI/BT_1120Madokajaku.BT_1120Madokajaku") &&
               enemy_flag(enemy, L"bSetTargetActor") == true;
    }
    if ((type != Hammerbeak && type != Giant) || !enemy_flag(enemy, L"bSetTargetActor").value_or(false)) return false;
    auto* tree = object_field(enemy, L"BTAsset");
    return tree && tree == find(Behavior);
}

/// The raid owns its ground/air admission and lure rules, even when no Party service runs.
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
        // FindMultiRange measures XY. Its optional controller territory gates height.
        const float distance = std::hypot(dx, dy);
        if (!(distance <= length)) return outside;
        const float angle = std::atan2(dy, dx) / DegreesToRadians - from.yaw - direction;
        if (!(std::abs(std::remainder(angle, 360.f)) <= half_angle)) return outside;
        // Spread a group across similarly close players. No bonus can extend its reach.
        return distance + static_cast<float>(engaged) * length * 0.25f;
    }
};

bool party_target_key(UObject* service, UClass* type, const wchar_t* selector_name);
bool controller_combat_keys(UObject* tree);

/// Handles exceptional acquisition mechanics. Ordinary enemies keep their native Party services.
class PlayerZeroEnemyTargets {
    friend class OzenParty;
    friend class EnemyCombatTargets;
    friend class PvpSupporters; // Share the checked, per-controller TargetActor accessors.
    friend class LiveSupport; // Read the loan's combat target before redirecting a follow task.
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
        bool moth{}; // Raid territory instead of spline attack points.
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

    /// Both authored raids and verified one-shot rider sites use the stock territory shape.
    static bool within_moth_territory(AActor* enemy, AActor* target, UWorld* world) {
        constexpr auto Low = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnRaid_ChouW.BP_SpawnRaid_ChouW_C";
        constexpr auto Ground = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnRaid_ChouGW.BP_SpawnRaid_ChouGW_C";
        auto* owner = authoritative_spawn_source(enemy, world);
        if (!usable(owner)) return false;
        const auto type = owner->GetClassPrivate()->GetPathName();
        if (type != Low && type != Ground && !rope_raids.owns(owner)) return false;
        return StockSpawnTerritory{}.contains(owner, actor_pose(target));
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
        const bool flight = bird->GetClassPrivate()->GetPathName() == MadokajackClass;
        for (std::int32_t index = 0; index < points->Num(); ++index) {
            auto* point = entries[index];
            if (!usable(point) || point->GetClassPrivate() != point_class || point->GetWorld() != world) continue;
            const auto radius = animation_field<float>({point->GetClassPrivate(), point}, L"TargetRadius", L"FloatProperty");
            if (!radius || !std::isfinite(*radius) || *radius < 0.f) continue;
            const auto anchor = actor_pose(static_cast<AActor*>(point));
            // Check actual guest distance; the stock CheckInPoint also accepts player-zero overlap.
            if (!(*radius > 0.f && std::hypot(pose.x - anchor.x, pose.y - anchor.y, pose.z - anchor.z) <= *radius)) {
                if (!flight) continue;
                auto* test = function(L"/Script/Engine.Actor:IsOverlappingActor", 2, 16);
                if (!test || actor_predicate(point, test, L"Other", target, L"ReturnValue") != true) continue;
            }
            if (!starting) return true;
            auto* check = point->GetFunctionByNameInChain(L"CheckInStart");
            if (usable(check) && check->GetOuterPrivate() == point_class && check->GetNumParms() == 3 &&
                actor_predicate(point, check, L"TargetActor", bird, L"InPoint").value_or(false)) return true;
        }
        return false;
    }

    /// Accepts a living victim under the enemy's authored approach and attack rules.
    static bool eligible(AActor* bird, UObject* controller, AActor* target, UWorld* world, bool starting,
                         bool moth) {
        constexpr auto health = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
        if (!usable(bird) || !usable(controller) || !usable(target) || target->GetWorld() != world ||
            bird->GetWorld() != world || enemy_flag(target, L"bHidden").value_or(true) ||
            native_float(bird, health).value_or(0.0f) <= 0.0f || native_float(target, health).value_or(0.0f) <= 0.0f) return false;
        if (moth) {
            if (!within_moth_territory(bird, target, world)) return false;
            // The managed BT_1200Chou uses FindTerritoryTarget. BT_1202Chou has its own rules.
            if (stock_strength_sucker_target_candidate(bird)) return true;
            auto* check = function(L"/Script/MadeInAbyss.MIAEnemyBase:CheckSneaking", 2, 24);
            return actor_predicate(bird, check, L"TargetActor", target, L"ReturnValue") == false;
        }
        if (!within_attack_point(bird, target, world, starting)) return false;
        auto* sneak = function(L"/Script/MadeInAbyss.MIAEnemyBase:IsSneaking", 2, 24);
        if (!sneak || !bird->IsA(static_cast<UClass*>(sneak->GetOuterPrivate())) ||
            actor_predicate(bird, sneak, L"TargetActor", target, L"ReturnValue") != false) return false;
        if (bird->GetClassPrivate()->GetPathName() == MadokajackClass) return true; // BTDecorator_CheckInPoint
        auto* sight = function(L"/Script/Engine.Controller:LineOfSightTo", 4, 48);
        return sight && controller->IsA(static_cast<UClass*>(sight->GetOuterPrivate())) &&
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
    }

    /// Measures proximity without running native queries for distant players.
    static float distance(Pose enemy, Pose target) {
        return std::hypot(enemy.x - target.x, enemy.y - target.y, enemy.z - target.z);
    }

    /// Compares the host with the closest eligible guest under the exact stock attack conditions.
    static const Candidate* nearest_guest(AActor* bird, UObject* controller, UWorld* world, bool moth,
                                           AActor* host, Pose host_pose, Pose position,
                                           std::span<const Candidate> guests, const Candidate* current = nullptr) {
        if (const auto rider = moth ? rope_raids.rider(object_field(bird, L"OwnerSpawner")) : 0) {
            // BT_1200Chou (also used by 1201) limits FindTerritoryTarget to 600 cm.
            for (const auto& guest : guests) {
                if (guest.peer != rider) continue;
                const bool in_range = stock_strength_sucker_target_candidate(bird) ?
                    distance(position, guest.pose) <= CandidateRadius :
                    std::hypot(position.x - guest.pose.x, position.y - guest.pose.y) <= 600.f;
                if (in_range && eligible(bird, controller, guest.pawn, world, true, true)) return &guest;
            }
            return nullptr; // A local or unavailable rider leaves this site to stock AI.
        }
        const float limit = flight_scan_radius(bird, CandidateRadius);
        float nearest = current ? distance(position, current->pose) : limit;
        const Candidate* selected = current;
        for (const auto& guest : guests) {
            const auto range = distance(position, guest.pose);
            if (range < nearest && range < limit &&
                eligible(bird, controller, guest.pawn, world, true, moth)) {
                nearest = range;
                selected = &guest;
            }
        }
        if (selected && distance(position, host_pose) <= nearest &&
            eligible(bird, controller, host, world, true, moth)) return nullptr;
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
                enemy_flag(service, L"bUseTarget") != true || enemy_flag(service, L"bPlayerOnly") != false ||
                !party_target_key(service, static_cast<UClass*>(type), L"MatchTarget")) continue;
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
        // CheckSneaking honors CrouchingInvalidRadius, unlike the raw crouch predicate.
        auto* sneak = function(L"/Script/MadeInAbyss.MIAEnemyBase:CheckSneaking", 2, 24);
        auto* sight = function(L"/Script/Engine.Controller:LineOfSightTo", 4, 48);
        const StockSpawnTerritory territory{StockSpawnTerritory::Receiver::controller};
        auto* best = current;
        float score = std::numeric_limits<float>::infinity();
        const auto consider = [&](AActor* pawn) {
            if (pawn == stalled || !usable(pawn) || pawn->GetWorld() != world || !pawn->GetActorEnableCollision()) return;
            const auto busy = std::ranges::count_if(commitments_, [pawn](const auto& c) { return c.target.Get() == pawn; });
            const auto pose = actor_pose(pawn);
            const auto cost = sector.cost(position, pose, static_cast<unsigned>(busy));
            if (!(cost < score) || (sector.require_territory && !territory.contains(controller, pose)) ||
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
    /// Apply FindNearbyEnemy's player tests to this loan's leader. Only real host residents
    /// can fill a missed search. Keep scripted targets and an eligible ongoing fight intact.
    template<class Mirror>
    static std::optional<AActor*> supporter_enemy(AActor* ally, AActor* leader, AActor* host, UWorld* world,
                                                  const Mirror& enemies, AActor* current, AActor* prior = nullptr) {
        if (!usable(world) || !usable(leader) || !usable(ally) || !usable(host) ||
            leader == host || leader == ally || ally == host || !ally->HasAnyFlags(RF_Transient) ||
            leader->GetWorld() != world || ally->GetWorld() != world || host->GetWorld() != world ||
            (current && (!usable(current) || !enemies.live_enemy_id(current)))) return std::nullopt;
        const auto origin = actor_pose(ally), guest = actor_pose(leader), local = actor_pose(host);
        if (!finite(origin) || !finite(guest) || !finite(local)) return std::nullopt;
        constexpr float leash = 1500.f * 1500.f;
        if (loot_distance_squared(origin, guest) >= leash) return nullptr;
        const bool host_near = loot_distance_squared(origin, local) < leash;
        auto* simple = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIASpawnSimple"));
        const StockSpawnTerritory territory;
        if (!usable(simple) || !territory.ready()) return std::nullopt;
        const auto allowed = [&](AActor* source, const Pose& player) {
            if (territory.contains(source, player)) return true;
            if (source->IsA(simple) && animation_field<std::int32_t>(
                {source->GetClassPrivate(), source}, L"RandomGroup", L"IntProperty").value_or(0) >= 0) return false;
            return territory.contains(source, origin, 500.f);
        };
        constexpr float limit = 10000.f * 10000.f;
        AActor *best{}, *spawner{};
        float nearest = limit;
        const auto consider = [&](AActor* enemy) {
            if (best && best == current) return;
            const float range = loot_distance_squared(origin, actor_pose(enemy));
            if (!(range < limit) || (enemy != current && range >= nearest)) return;
            const auto id = animation_field<std::int32_t>({enemy->GetClassPrivate(), enemy}, L"EnemyId", L"IntProperty");
            if (!id || *id == 1080 || enemy_flag(enemy, L"bIsDisabled") != false || !PeerHealthHud::living(enemy)) return;
            auto* source = authoritative_spawn_source(enemy, world);
            if (!source || !enemy_has_no_qte(enemy) || !spawner_tracks_enemy(source, enemy) || !allowed(source, guest)) return;
            best = enemy;
            spawner = source;
            nearest = range;
        };
        if (prior) {
            const auto id = enemies.live_enemy_id(prior);
            if (id && enemies.live_enemy(world, id) == prior && enemy_flag(prior, L"bHidden") == false &&
                prior->GetActorEnableCollision()) consider(prior);
        } else enemies.visit_living(world, consider);
        // If player zero would have qualified too, respect the stock service's empty key.
        if (!current && host_near && usable(spawner) && allowed(spawner, local)) return nullptr;
        return best;
    }

    /// The native BT service can bypass the reflected spawn-manager hook. Reconcile only
    /// its authored TargetActor key, leaving the shared PlayerActor and attack tasks alone.
    template<class Mirror>
    static AActor* reconcile_supporter(AActor* ally, AActor* leader, AActor* host, UWorld* world,
                                       const Mirror& enemies, bool melee_entry = false, AActor* prior = nullptr) {
        auto* controller = object_field(ally, L"Controller");
        auto* tree = object_field(ally, L"BTAsset");
        const auto live_board = [&] {
            auto* board = object_field(controller, L"BlackboardComponent");
            return board ? board : object_field(controller, L"Blackboard");
        };
        auto* board = live_board();
        if (!tree || tree->GetPathName() != L"/Game/MadeInAbyss/Characters/Supporter/AI/BT_AISupporter.BT_AISupporter" ||
            !controller || controller->GetWorld() != world || object_field(controller, L"Pawn") != ally || !board) return nullptr;
        const auto current = blackboard_target(controller);
        if (!current || ((melee_entry || prior) && *current)) return nullptr;
        const auto choice = supporter_enemy(ally, leader, host, world, enemies, *current, prior);
        if (!choice) return nullptr; // Unverified search. Preserve the stock key.
        auto* target = *choice;
        if (target == *current) return target;
        // BT_AISupporterMelee approaches within 300 cm before ComboBase reads its key.
        // Only refill an empty key for a nearby combatant. The task owns reach and damage.
        if (melee_entry && (!usable(target) || enemy_flag(target, L"bHidden") != false ||
            !target->GetActorEnableCollision() ||
            !(loot_distance_squared(actor_pose(ally), actor_pose(target)) <= 300.f * 300.f))) return nullptr;

        // Verify the service and the actual controller's non-synchronized destination.
        auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIABTS_FindNearbyEnemy"));
        auto* services = stock_array_view(object_field(tree, L"RootNode"), L"Services", L"ObjectProperty", sizeof(UObject*), 32);
        if (!usable(type) || !services) return nullptr;
        auto* const* nodes = static_cast<UObject* const*>(services->GetData());
        bool observed = false;
        for (int i = 0; i < services->Num(); ++i) {
            auto* service = nodes[i];
            if (!usable(service) || !service->IsA(type)) continue;
            if (observed || (service->GetOuterPrivate() != tree && object_field(service, L"TreeAsset") != tree) ||
                !party_target_key(service, type, L"Observed")) return nullptr;
            observed = true;
        }
        auto* data = object_field(board, L"BlackboardAsset");
        if (!observed || !data || data != object_field(tree, L"BlackboardAsset") || !controller_combat_keys(tree)) return nullptr;
        static const FName name(L"TargetActor", FNAME_Add);
        const auto unchanged = [&] {
            return object_field(ally, L"Controller") == controller && object_field(controller, L"Pawn") == ally &&
                   live_board() == board && blackboard_target(controller) == current;
        };
        if (!unchanged()) return nullptr;
        // Use UE's setter on this instance. Fall back to the game wrapper only
        // if the key still has exactly its original value after dispatch.
        auto* set = function(L"/Script/AIModule.BlackboardComponent:SetValueAsObject", 2, 16);
        const auto size = set ? set->GetParmsSize() : 0;
        auto* field = set ? scalar(set, L"KeyName", L"NameProperty", sizeof(FName), size) : nullptr;
        auto* value = set ? scalar(set, L"ObjectValue", L"ObjectProperty", sizeof(UObject*), size) : nullptr;
        if (field && value && board->IsA(static_cast<UClass*>(set->GetOuterPrivate()))) {
            alignas(16) std::array<std::byte, 16> frame{};
            *field->ContainerPtrToValuePtr<FName>(frame.data()) = name;
            *value->ContainerPtrToValuePtr<UObject*>(frame.data()) = target;
            board->ProcessEvent(set, frame.data());
            if (!unchanged()) return live_board() == board && blackboard_target(controller) == target ? target : nullptr;
        }
        if (!target || (usable(target) && enemies.live_enemy_id(target))) blackboard_target(controller, target, true);
        return live_board() == board && blackboard_target(controller) == target ? target : nullptr;
    }

    // Stock wall territory has one occupancy bit. The first player to
    // leave would clear it while the other still overlaps the same box.
    template<class Targets>
    static bool keep_wall_occupant(UObject* area, UFunction* event, void* frame, AActor* host,
                                   UWorld* world, MapId map, const Targets& guests) {
        static const FName leave(L"OnActorOverlapEnd", FNAME_Add);
        if (!event || event->GetNamePrivate()!=leave || !frame || !map || !usable(host) ||
            !usable(area) || area->GetWorld()!=world || host->GetWorld()!=world ||
            event!=function(L"/Script/MadeInAbyss.MIAWallTerritory:OnActorOverlapEnd",2,16) ||
            area->GetClassPrivate()->GetPathName()!=
                L"/Game/MadeInAbyss/Core/AI/Spawner/BP_TerritoryWallCrawler.BP_TerritoryWallCrawler_C") return false;
        const auto field = [&](const wchar_t* key) -> UObject* {
            auto* arg=scalar(event,key,L"ObjectProperty",sizeof(UObject*),event->GetParmsSize());
            return arg ? *arg->ContainerPtrToValuePtr<UObject*>(frame) : nullptr;
        };
        auto* departing=field(L"OtherActor");
        auto* box=object_field(area,L"CollisionComponent");
        if (field(L"OverlappedActor")!=area || !departing ||
            (departing!=host && !guests.owns_pawn(departing)) || !box || box->GetOuterPrivate()!=area) return false;
        auto* test=function(L"/Script/Engine.PrimitiveComponent:IsOverlappingActor",2,16);
        if (!test || !box->IsA(static_cast<UClass*>(test->GetOuterPrivate()))) return false;
        const auto present = [&](AActor* actor) {
            return actor!=departing && usable(actor) && actor->GetWorld()==world &&
                   actor->GetActorEnableCollision() && PeerHealthHud::living(actor) &&
                   actor_predicate(box,test,L"Other",actor,L"ReturnValue")==true;
        };
        if (present(host)) return true;
        for (const auto& guest : guests.active_targets())
            if (guest.map==map && present(guest.pawn)) return true;
        return false;
    }

    // Only the positive Frog arrival and inverted Chou departure tests
    // use the first player here. Keep the original result for every other
    // node, including the frog's separate all-party departure condition.
    template<class Targets>
    static bool table_visitor(UObject* node, UObject* behavior, UWorld* world, MapId map, const Targets& guests) {
        if (!map || !usable(world) || !usable(node) || !usable(behavior)) return false;
        auto* tree = object_field(node,L"TreeAsset");
        static const FName frog(L"BT_1190Frog", FNAME_Add), chou(L"BT_1200Chou", FNAME_Add);
        if (!tree || (tree->GetNamePrivate()!=frog && tree->GetNamePrivate()!=chou)) return false;
        const bool arrival = tree->GetNamePrivate()==frog;
        const auto asset = arrival ? L"/Game/MadeInAbyss/Enemies/1190Frog/AI/BT_1190Frog.BT_1190Frog" :
                                     L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BT_1200Chou.BT_1200Chou";
        if (tree->GetPathName()!=asset || node->GetClassPrivate()!=find(L"/Script/MadeInAbyss.MIABTD_PlayerIsInsideTerritory") ||
            enemy_flag(node,L"bPlayerOnly")!=true || enemy_flag(node,L"bInverseCondition")!=!arrival ||
            enemy_flag(node,L"bSkipSneakingCheck")!=!arrival ||
            animation_field<float>({node->GetClassPrivate(),node},L"RadiusOffset",L"FloatProperty")!=0.f) return false;
        auto* ai = object_field(behavior,L"AIOwner");
        auto* enemy = static_cast<AActor*>(object_field(ai,L"Pawn"));
        if (!enemy || enemy->GetWorld()!=world || object_field(ai,L"OwnerPawn")!=enemy ||
            object_field(ai,L"BrainComponent")!=behavior || object_field(enemy,L"Controller")!=ai ||
            object_field(enemy,L"BTAsset")!=tree || !PeerHealthHud::living(enemy) || !enemy_has_no_qte(enemy) ||
            enemy_flag(enemy,L"bSpawnSequence")!=false) return false;
        auto* site = object_field(enemy,L"OwnerSpawner");
        if (!site || site->GetWorld()!=world || !spawner_tracks_enemy(site,enemy)) return false;
        const auto rider = arrival ? PeerId{} : rope_raids.rider(site);
        if (!rider && (!ordinary_spawner(site,world) ||
            !ambient_table_spawner(site,site->GetClassPrivate()->GetSuperClass(),site->GetClassPrivate()->GetPathName())))
            return false;
        const auto id = animation_field<int>({enemy->GetClassPrivate(),enemy}, L"EnemyId",L"IntProperty").value_or(0);
        if (arrival ? (id<1190 || id>1192 || checkpoint_player_tag(enemy,L"State.Sleeping")!=true) :
                      (id!=1200 && id!=1201)) return false;
        const StockSpawnTerritory inside(StockSpawnTerritory::Receiver::controller);
        auto* sneak = arrival ? function(L"/Script/MadeInAbyss.MIAEnemyBase:CheckSneaking",2,24) : nullptr;
        for (const auto& visitor : guests.active_targets()) {
            auto* pawn = visitor.pawn; // active_targets rechecks the exact Party slot
            if ((rider && visitor.peer!=rider) || visitor.map!=map || !visitor.appearance || !visitor.peer || pawn->GetWorld()!=world ||
                !pawn->GetActorEnableCollision() || !PeerHealthHud::living(pawn) || !inside.contains(ai,actor_pose(pawn))) continue;
            if (!arrival || actor_predicate(enemy,sneak,L"TargetActor",pawn,L"ReturnValue")==false) return true;
        }
        return false;
    }

    /// BTTask_Sleeping polls the spawner's original player-zero bit. After
    /// a lottery handoff that spawner can be on the other side of the map.
    /// The task itself owns Loop_Out, target selection and subsequent attacks.
    template<class Targets, class Enemies>
    static bool can_wake(UObject* task, UObject* controller, UWorld* world, AActor* player, MapId map,
                         const Targets& guests, const Enemies& enemies) {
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
        const auto* moved = enemies.transferred_territory(enemy, source);
        if (moved && usable(player) && player->GetWorld() == world && player->GetActorEnableCollision() &&
            PeerHealthHud::living(player) && moved->contains(actor_pose(player)) &&
            actor_predicate(enemy, sneak, L"TargetActor", player, L"ReturnValue") == false) return true;
        for (const auto& guest : guests.active_targets()) {
            if (guest.map != map || guest.pawn->GetWorld() != world || !guest.pawn->GetActorEnableCollision()) continue;
            const auto pose = actor_pose(guest.pawn);
            if (distance(position, pose) <= CandidateRadius && (moved ? moved->contains(pose) : territory.contains(source, pose)) &&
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
                object_field(controller, L"Pawn") != bird || blackboard_target(controller) != guest->pawn) {
                release(lease);
                // The 1200/1201 territory service can clear its own key. Recheck that
                // rider between attacks, never over a lure or scripted selection.
                if (lease.moth && rope_raids.owns(object_field(bird, L"OwnerSpawner"))) lease.enemy = FWeakObjectPtr{};
                else lease.superseded = true;
                continue;
            }
            if (ordinary_enemy(bird, world)) {
                const bool ready = between_attacks(bird);
                if (lease.moth && !ready) continue;
                if (eligible(bird, controller, guest->pawn, world, false, lease.moth) &&
                    (!lease.moth || blackboard_target(controller, nullptr, false, L"TargetFood") == nullptr)) {
                    if (!ready || nearest_guest(bird, controller, world, lease.moth, host, host_pose,
                                                 actor_pose(bird), guests, &*guest) == &*guest) continue;
                }
            }
            release(lease);
            lease.enemy = FWeakObjectPtr{};
        }
        std::erase_if(leases_, [](const Lease& lease) { return !lease.enemy.Get(); });
        if (leases_.size() >= MaxSharedEnemies) return;

        visit([&](AActor* bird) {
            const bool strength_sucker = stock_strength_sucker_target_candidate(bird);
            const bool managed = rope_raids.owns(object_field(bird, L"OwnerSpawner"));
            const bool moth = strength_sucker || managed;
            if (leases_.size() >= MaxSharedEnemies || (!moth && !stock_talon_bird_target_candidate(bird)) ||
                std::any_of(leases_.begin(), leases_.end(), [&](const Lease& lease) { return lease.enemy.Get() == bird; })) return;
            if (managed) {
                auto* tree = object_field(bird, L"BTAsset");
                if (!tree || !controller_combat_keys(tree) || !enemy_has_no_qte(bird) ||
                    (!strength_sucker &&
                     tree->GetPathName() != L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BT_1200Chou.BT_1200Chou")) return;
            }
            const auto position = actor_pose(bird);
            const float limit = flight_scan_radius(bird, CandidateRadius);
            if (!finite(position) || std::none_of(guests.begin(), guests.end(), [&](const Candidate& guest) {
                return distance(position, guest.pose) < limit;
            }) || !ordinary_enemy(bird, world)) return;
            auto* controller = object_field(bird, L"Controller");
            if (!controller || object_field(controller, L"Pawn") != bird) return;
            const auto current = blackboard_target(controller);
            if (!current || (*current != host && !managed)) return;
            // A managed site may switch from a different admitted player, never a scripted target.
            if (*current && *current != host && std::ranges::find(guests, *current, &Candidate::pawn) == guests.end()) return;
            if ((moth && (blackboard_target(controller, nullptr, false, L"PlayerActor") != host ||
                          blackboard_target(controller, nullptr, false, L"TargetFood") != nullptr)) ||
                !between_attacks(bird)) return;
            const auto* guest = nearest_guest(bird, controller, world, moth, host, host_pose, position, guests);
            if (!guest || *current == guest->pawn) return;
            const auto prior = *current ? enemy_identity(*current) : FWeakObjectPtr{};
            const auto enemy = enemy_identity(bird);
            const auto owner = enemy_identity(static_cast<AActor*>(controller));
            const auto victim = enemy_identity(guest->pawn);
            if (prior.Get() != *current || enemy.Get() != bird || owner.Get() != controller || victim.Get() != guest->pawn) return;
            leases_.push_back({enemy, owner, prior, victim, guest->peer, guest->map, guest->appearance, moth});
            if (!blackboard_target(controller, guest->pawn, true) || blackboard_target(controller) != guest->pawn) {
                release(leases_.back());
                leases_.pop_back();
                return;
            }
            if (log && !managed) log(moth ? "Host assigned a stock Strength-sucker attack target to the guest companion." :
                                          "Host assigned a stock bird attack target to the guest companion.");
        });
    }
};
