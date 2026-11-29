/// Identifies the two stock birds that initialize TargetActor with player zero.
bool stock_hammerbeak_target_candidate(UObject* enemy) {
    if (!usable(enemy)) return false;
    constexpr auto Hammerbeak = L"/Game/MadeInAbyss/Enemies/1160Onituchibashi/AI/BP_1050Tuchibashi.BP_1050Tuchibashi_C";
    constexpr auto Giant = L"/Game/MadeInAbyss/Enemies/1160Onituchibashi/AI/BP_1160Onituchibashi.BP_1160Onituchibashi_C";
    constexpr auto Behavior = L"/Game/MadeInAbyss/Enemies/1160Onituchibashi/AI/BT_1160Onituchibashi.BT_1160Onituchibashi";
    const auto type = enemy->GetClassPrivate()->GetPathName();
    if ((type != Hammerbeak && type != Giant) || !enemy_flag(enemy, L"bSetTargetActor").value_or(false)) return false;
    auto* tree = object_field(enemy, L"BTAsset");
    return tree && tree == find(Behavior);
}

/// Lends ordinary Hammerbeaks the authenticated stock guest pawn as an attack target.
class HammerbeakGuestTarget {
    static constexpr auto Board = L"/Script/MadeInAbyss.MIAAIBlackboard";
    static constexpr auto Checkpoint =
        L"/Game/MadeInAbyss/Enemies/1160Onituchibashi/Blueprints/TP_AttackPoint.TP_AttackPoint_C";

    /// Records a bird's original target and gives a later stock target priority.
    struct Lease {
        FWeakObjectPtr enemy; // The stock bird whose blackboard was changed.
        FWeakObjectPtr controller; // The verified possession when we acquired it.
        FWeakObjectPtr prior; // The native target to restore if the lease still owns the key.
        bool superseded{}; // Keep stock's new target for the rest of this guest admission.
    };

    std::vector<Lease> leases_; // Bounded by the shared enemy roster limit.
    FWeakObjectPtr guest_; // The exact BP_Player_Seq active in the native party.
    ULONGLONG next_scan_{}; // Candidate checks need not follow transform ticks.

    /// Calls the stock actor blackboard getter or setter for TargetActor only.
    static std::optional<AActor*> blackboard_target(UObject* controller, AActor* value = nullptr, bool write = false) {
        auto* type = static_cast<UClass*>(find(Board));
        auto* call = function(write ? L"/Script/MadeInAbyss.MIAAIBlackboard:SetBlackboardValueAsActor" :
            L"/Script/MadeInAbyss.MIAAIBlackboard:GetBlackboardValueAsActor", 2, 24);
        const FName key(L"TargetActor", FNAME_Find);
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
        if (!ordinary_spawner(owner, world) || !usable(base) || !usable(point_class)) return false;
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

    /// Accepts a living actor in a real attack zone only if the bird can see it and stock sneak rules permit it.
    static bool eligible(AActor* bird, UObject* controller, AActor* target, UWorld* world, bool starting) {
        constexpr auto health = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
        if (!usable(bird) || !usable(controller) || !usable(target) || target->GetWorld() != world ||
            bird->GetWorld() != world || enemy_flag(target, L"bHidden").value_or(true) ||
            native_float(bird, health).value_or(0.0f) <= 0.0f || native_float(target, health).value_or(0.0f) <= 0.0f ||
            !within_attack_point(bird, target, world, starting)) return false;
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

    /// Returns control to stock only if this lease still owns the exact controller and target.
    static void release(const Lease& lease, AActor* guest) {
        auto* bird = static_cast<AActor*>(lease.enemy.Get());
        auto* controller = lease.controller.Get();
        if (!lease.superseded && usable(bird) && usable(controller) && usable(guest) &&
            object_field(bird, L"Controller") == controller && object_field(controller, L"Pawn") == bird &&
            blackboard_target(controller) == guest) {
            auto* prior = static_cast<AActor*>(lease.prior.Get());
            blackboard_target(controller, usable(prior) && prior->GetWorld() == bird->GetWorld() ? prior : nullptr, true);
        }
    }

public:
    /// Clears this guest's native substitutions before leaving its world or Party slot.
    void clear() {
        auto* guest = static_cast<AActor*>(guest_.Get());
        for (const auto& lease : leases_) release(lease, guest);
        leases_.clear();
        guest_ = FWeakObjectPtr{};
        next_scan_ = 0;
    }

    /// Maintains independent native leases for eligible stock birds against the same admitted pawn.
    template<class Visit>
    void update(AActor* host, UWorld* world, AActor* guest, ULONGLONG now, GameBridge::Log log, Visit visit) {
        constexpr auto GuestClass = L"/Game/MadeInAbyss/Maps/Sequence/Common/BP_Player_Seq.BP_Player_Seq_C";
        auto* host_controller = object_field(host, L"Controller");
        if (!usable(host) || !usable(world) || !usable(guest) || host == guest || host->GetWorld() != world ||
            guest->GetWorld() != world || guest->GetClassPrivate()->GetPathName() != GuestClass ||
            object_field(guest, L"Controller") || enemy_flag(guest, L"bPlayableCharacter").value_or(true) ||
            !enemy_flag(guest, L"bCanBeDamaged").value_or(false) || !host_controller ||
            enemy_flag(host_controller, L"bIsEventPlay").value_or(true)) {
            clear();
            return;
        }
        if (guest_.Get() != guest) {
            clear();
            guest_ = enemy_identity(guest);
            if (guest_.Get() != guest) return;
        }
        if (now < next_scan_) return;
        next_scan_ = now + 200;
        for (auto& lease : leases_) {
            auto* bird = static_cast<AActor*>(lease.enemy.Get());
            if (!usable(bird) || bird->GetWorld() != world) {
                lease.enemy = FWeakObjectPtr{};
                continue;
            }
            if (lease.superseded) continue;
            auto* controller = lease.controller.Get();
            if (!usable(controller) || object_field(bird, L"Controller") != controller ||
                object_field(controller, L"Pawn") != bird || blackboard_target(controller) != guest) {
                lease.superseded = true;
                continue;
            }
            if (ordinary_enemy(bird, world) && eligible(bird, controller, guest, world, false)) continue;
            release(lease, guest);
            lease.enemy = FWeakObjectPtr{};
        }
        std::erase_if(leases_, [](const Lease& lease) { return !lease.enemy.Get(); });
        if (leases_.size() >= MaxSharedEnemies) return;

        const auto guest_pose = actor_pose(guest);
        const auto host_pose = actor_pose(host);
        const auto prior = enemy_identity(host);
        if (prior.Get() != host) return;
        visit([&](AActor* bird) {
            if (leases_.size() >= MaxSharedEnemies || !stock_hammerbeak_target_candidate(bird) ||
                std::any_of(leases_.begin(), leases_.end(), [&](const Lease& lease) { return lease.enemy.Get() == bird; })) return;
            const auto position = actor_pose(bird);
            const auto distance = std::hypot(position.x - guest_pose.x, position.y - guest_pose.y, position.z - guest_pose.z);
            // The broad phase only avoids querying stock attack points on distant birds.
            if (!std::isfinite(distance) || distance >= 2000.0f || !ordinary_enemy(bird, world)) return;
            auto* controller = object_field(bird, L"Controller");
            if (!controller || object_field(controller, L"Pawn") != bird || blackboard_target(controller) != host ||
                !between_attacks(bird) || !eligible(bird, controller, guest, world, true)) return;
            const auto host_distance = std::hypot(position.x - host_pose.x, position.y - host_pose.y, position.z - host_pose.z);
            if (host_distance <= distance && eligible(bird, controller, host, world, true)) return;
            const auto enemy = enemy_identity(bird);
            const auto owner = enemy_identity(static_cast<AActor*>(controller));
            if (enemy.Get() != bird || owner.Get() != controller) return;
            leases_.push_back({enemy, owner, prior});
            if (!blackboard_target(controller, guest, true) || blackboard_target(controller) != guest) {
                release(leases_.back(), guest);
                leases_.pop_back();
                return;
            }
            if (log) log("Host assigned a stock Hammerbeak attack target to the guest companion.");
        });
    }
};
