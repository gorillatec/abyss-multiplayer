/// Drives one ordinary Corpse-Weeper and the locally possessed captive using their stock components.
class CorpseWeeperCarry {
public:
    /// One validated same-map target, with its real or replicated capsule and local visual actor.
    struct Candidate {
        BirdCarry target{};
        Pose center{};
        float radius{}, half_height{};
        AActor* actor{};
    };

private:
    static constexpr auto BirdClass =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C";
    static constexpr auto Strike =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Talons_Attack.AM_1100_Talons_Attack";
    static constexpr auto Windup =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Talons_Start.AM_1100_Talons_Start";
    static constexpr auto StrikeClip =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Animations/A_1100_Attack_Talons_Attack.A_1100_Attack_Talons_Attack";
    static constexpr auto Ascent =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Move_GoUp.AM_1100_Move_GoUp";
    /// Leases a stock pawn's AI logic without changing its navigation resource or resetting its tree.
    struct LogicLock {
        FWeakObjectPtr pawn, brain, anim;

        bool acquire(AActor* actor, bool allow_idle = false) {
            auto* controller = object_field(actor, L"Controller");
            auto* logic = object_field(controller, L"BrainComponent");
            auto* graph = animation_object(object_field(actor, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
            const GuestEnemyView::Api api;
            if (!logic || !graph || !api.lock.ready(api.library) || !api.unlock.ready(api.library) ||
                animation_object(graph, L"/Script/Engine.AnimInstance:TryGetPawnOwner") != actor) return false;
            const auto running = api.running(logic), paused = api.paused(logic);
            if (!running || !paused) return false;
            if (!*running || *paused) return allow_idle; // A passive companion needs no additional brain lock.
            api.lock(api.library, graph);
            if (!api.paused(logic).value_or(false)) {
                api.unlock(api.library, graph);
                return false;
            }
            pawn = actor;
            brain = logic;
            anim = graph;
            return true;
        }

        void release() {
            auto* actor = pawn.Get();
            auto* graph = anim.Get();
            auto* logic = brain.Get();
            pawn = brain = anim = FWeakObjectPtr{};
            if (!usable(actor) || !usable(graph) || !usable(logic) ||
                object_field(object_field(actor, L"Controller"), L"BrainComponent") != logic ||
                animation_object(graph, L"/Script/Engine.AnimInstance:TryGetPawnOwner") != actor) return;
            const GuestEnemyView::AiLock unlock{L"/Script/AIModule.AIBlueprintHelperLibrary:UnlockAIResourcesWithAnimation",
                                                L"bUnlockMovement", L"UnlockAILogic"};
            auto* library = find(L"/Script/AIModule.Default__AIBlueprintHelperLibrary");
            if (unlock.ready(library)) unlock(library, graph);
        }
    };
    LogicLock flight_logic_, companion_logic_;
    BirdCarry approach_target_{}; ///< Target of the optional stock windup, before a talon contact exists.
    ULONGLONG approach_until_{}, strike_until_{}; ///< A missed swoop always returns control to the stock tree.
    ULONGLONG next_sight_{}; ///< Rechecks native sight and territory as a moving target leaves cover.
    FWeakObjectPtr bird_track_; ///< Only the approach or lift montage actually started here.
    Pose destination_; ///< The ordinary flight controller steers toward this world-space location.
    ULONGLONG close_until_{}, flight_end_{}, progress_at_{}, next_grab_{}; ///< Claw closure, flight, progress and rearming.
    float progress_z_{}; ///< Last verified ascent on the real enemy pawn.
    FWeakObjectPtr captive_, carried_by_; ///< Actors participating in the local movement override.
    FWeakObjectPtr held_movement_, victim_capsule_, bird_capsule_; ///< Exact native components whose state we own.
    bool ignore_bird_{}, ignore_victim_{}; ///< Only movement-ignore entries actually added by this carry.
    bool locked_movement_{}; ///< The mod successfully put this particular captive into MOVE_None.
    float half_height_{}; ///< Captive's scaled stock capsule half-height.
    float pickup_z_{}; ///< The initial claw closure cannot push a grounded captive into the floor.
    Pose pickup_offset_{}; ///< Initial capsule-to-grip displacement blended out as the talons close.
    FWeakObjectPtr pose_graph_, pose_montage_; ///< The airborne reaction owned by this carry.
    ULONGLONG pickup_at_{}, victim_end_{}; ///< Duration of the closure blend and the local release watchdog.

    /// Finds both authored talons on the live native body or its skeletal replica.
    static bool talons(AActor* bird, std::array<Pose, 2>& feet) {
        auto* body = object_field(bird, L"Mesh");
        if (!body) body = object_field(bird, L"SkeletalMeshComponent");
        if (!body) return false;
        static const std::array<FName, 2> sockets{
            FName(L"base-BD_L_leg_Finger_Xtra0", FNAME_Add), FName(L"base-BD_R_leg_Finger_Xtra0", FNAME_Add)};
        for (std::size_t i = 0; i < sockets.size(); ++i) {
            ItemTransform transform{};
            if (!has_item_socket(body, sockets[i]) || !item_world_transform(body, sockets[i], transform)) return false;
            const auto& location = transform.Translation;
            feet[i] = {location.X, location.Y, location.Z};
            if (!finite(feet[i])) return false;
        }
        return true;
    }

    /// Uses the native UE movement-mode argument and verifies the mode on the same component.
    static std::optional<std::uint8_t> movement_mode(UObject* movement, std::optional<std::uint8_t> wanted = {}) {
        if (!usable(movement)) return {};
        const auto field = [](UObject* object, const wchar_t* name, std::size_t extent) {
            auto* value = scalar(object, name, L"ByteProperty", 1, extent);
            return value ? value : scalar(object, name, L"EnumProperty", 1, extent);
        };
        auto* current = field(movement, L"MovementMode", movement->GetClassPrivate()->GetPropertiesSize());
        if (!current) return {};
        if (wanted) {
            auto* call = function(L"/Script/Engine.CharacterMovementComponent:SetMovementMode", 2, 8);
            if (!call || !movement->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return {};
            auto* mode = field(call, L"NewMovementMode", call->GetParmsSize());
            if (!mode || !field(call, L"NewCustomMode", call->GetParmsSize())) return {};
            alignas(8) std::array<std::byte, 8> frame{};
            *mode->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = *wanted;
            movement->ProcessEvent(call, frame.data());
        }
        return *current->ContainerPtrToValuePtr<std::uint8_t>(movement);
    }

    /// Issues the same three-dimensional motion request as the stock BTTask_FlyingMoveTo tick.
    bool steer(AActor* bird) const {
        auto* controller = object_field(bird, L"Controller");
        auto* call = function(L"/Script/MadeInAbyss.MIAAIControllerBase:FlyMoveTo", 4, 32);
        if (!call || !controller || !controller->IsA(static_cast<UClass*>(call->GetOuterPrivate())) ||
            object_field(controller, L"Pawn") != bird) return false;
        const auto size = call->GetParmsSize();
        auto* goal = scalar(call, L"TargetLoc", L"StructProperty", 3 * sizeof(float), size);
        auto* radius = scalar(call, L"GoalRadius", L"FloatProperty", sizeof(float), size);
        if (!goal || !radius || !scalar(call, L"bMove2D", L"BoolProperty", 1, size) ||
            !scalar(call, L"ReturnValue", L"BoolProperty", 1, size)) return false;
        alignas(16) std::array<std::byte, 32> frame{};
        const std::array point{destination_.x, destination_.y, destination_.z};
        std::memcpy(goal->ContainerPtrToValuePtr<void>(frame.data()), point.data(), sizeof(point));
        *radius->ContainerPtrToValuePtr<float>(frame.data()) = 40.0f;
        controller->ProcessEvent(call, frame.data());
        return true;
    }

    /// Uses the normal bird montage so Unreal samples its real animation, slots and attack notifies.
    bool bird_montage(AActor* bird, const wchar_t* path) {
        auto* montage = find(path);
        auto* call = function(L"/Script/Engine.Character:PlayAnimMontage", 4, 48);
        if (!usable(montage) || !call || !bird->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        auto* asset = scalar(call, L"AnimMontage", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        auto* rate = scalar(call, L"InPlayRate", L"FloatProperty", sizeof(float), call->GetParmsSize());
        auto* duration = scalar(call, L"ReturnValue", L"FloatProperty", sizeof(float), call->GetParmsSize());
        if (!asset || !rate || !duration) return false;
        alignas(16) std::array<std::byte, 48> frame{};
        *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = montage;
        *rate->ContainerPtrToValuePtr<float>(frame.data()) = 1.0f;
        bird->ProcessEvent(call, frame.data());
        if (*duration->ContainerPtrToValuePtr<float>(frame.data()) <= 0) return false;
        bird_track_ = montage;
        return true;
    }

    /// An approach requires a native same-world target visible from the possessing enemy controller.
    static bool can_see(AActor* bird, const Candidate& target) {
        auto* controller = object_field(bird, L"Controller");
        auto* call = function(L"/Script/Engine.Controller:LineOfSightTo", 4, 48);
        if (!controller || !usable(target.actor) || target.actor->GetWorld() != bird->GetWorld() || !call ||
            !controller->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        auto* other = scalar(call, L"Other", L"ObjectProperty", sizeof(AActor*), call->GetParmsSize());
        auto* result = static_cast<FBoolProperty*>(scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize()));
        if (!other || !result) return false;
        alignas(16) std::array<std::byte, 48> frame{};
        *other->ContainerPtrToValuePtr<AActor*>(frame.data()) = target.actor;
        controller->ProcessEvent(call, frame.data());
        return result->GetPropertyValueInContainer(frame.data());
    }

public:
    bool has_victim() const { return victim_end_ != 0; }

    /// Resolves the scaled collision capsule of the local player or an actual owned stock Party member.
    static std::optional<Candidate> capsule_target(AActor* pawn, BirdCarry target) {
        auto* capsule = object_field(pawn, L"CapsuleComponent");
        const auto radius = native_float(capsule, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleRadius");
        const auto height = native_float(capsule, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
        if (!radius || !height || *radius <= 0 || *height < *radius || *height > 200 ||
            native_float(pawn, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) <= 0) return {};
        auto center = actor_pose(pawn);
        std::array<float,3> point{};
        if (components(capsule, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point))
            center = {point[0], point[1], point[2]};
        return finite(center) ? std::optional(Candidate{target, center, *radius, *height, pawn}) : std::nullopt;
    }

    /// A missing target, failed steering, or missed strike releases the AI lease.
    void cancel_approach() {
        if (approach_target_.victim) end_flight();
    }

    void expire_approach(ULONGLONG now) {
        if (approach_target_.victim && (!flight_logic_.pawn.Get() || now >= approach_until_ ||
            (strike_until_ && now >= strike_until_))) cancel_approach();
    }

    /// Drives one ordinary sighted swoop, then requires genuine talon contact during its stock strike clip.
    std::optional<BirdCarry> contact(AActor* bird, std::span<const Candidate> targets, ULONGLONG now) {
        if (!usable(bird) || targets.empty() || now < next_grab_ || bird->GetClassPrivate()->GetPathName() != BirdClass ||
            (flight_logic_.pawn.Get() && (!approach_target_.victim || flight_logic_.pawn.Get() != bird))) return {};
        const auto action = capture_action(bird);
        const auto montage = action && action->montage ? action->montage->GetPathName() : std::wstring{};
        const bool striking = montage == Strike && action->sequence && action->sequence->GetPathName() == StrikeClip;
        std::array<Pose, 2> feet{};
        if (!talons(bird, feet)) return {};
        const Candidate* touched{};
        float nearest = std::numeric_limits<float>::max();
        for (const auto& target : targets) {
            if (!target.target.victim || !finite(target.center) || !(target.radius > 0 && target.radius <= target.half_height &&
                target.half_height <= 200)) continue;
            for (const auto& claw : feet) {
                const float gap = bird_talon_gap_squared(claw, target.center, target.radius, target.half_height);
                const float reach = target.radius + 18.0f;
                if (striking && gap <= reach * reach && gap < nearest) { nearest = gap; touched = &target; }
            }
        }
        if (touched) return touched->target;
        if (striking && !approach_target_.victim) return {};

        const auto at = actor_pose(bird);
        constexpr auto Move = L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Move_";
        const Candidate* target{};
        if (approach_target_.victim) {
            const auto found = std::ranges::find(targets, approach_target_, &Candidate::target);
            if (found == targets.end() || (!montage.empty() && montage != Windup && montage != Strike &&
                !montage.starts_with(Move))) { cancel_approach(); return {}; }
            target = &*found;
            if (now >= next_sight_) {
                next_sight_ = now + 200;
                auto* source = authoritative_spawn_source(bird, bird->GetWorld());
                if (!source || !stock_spawn_territory_contains(source, target->center) || !can_see(bird, *target)) {
                    cancel_approach();
                    return {};
                }
            }
        } else {
            if (!montage.empty() && !montage.starts_with(Move)) return {};
            auto* source = authoritative_spawn_source(bird, bird->GetWorld());
            if (!source) return {};
            float best = 1600.0f * 1600.0f;
            for (const auto& candidate : targets) {
                const auto gap = loot_distance_squared(at, candidate.center);
                if (candidate.target.victim && candidate.center.z < at.z && gap < best &&
                    stock_spawn_territory_contains(source, candidate.center) && can_see(bird, candidate)) {
                    best = gap;
                    target = &candidate;
                }
            }
            if (!target || !flight_logic_.acquire(bird)) return {};
            approach_target_ = target->target;
            approach_until_ = now + 3500;
            next_sight_ = now + 200;
            if (!bird_montage(bird, Windup)) { cancel_approach(); return {}; }
        }
        // Steer the toes to the target's upper capsule. Native bird movement retains terrain collision.
        const Pose claw{(feet[0].x + feet[1].x) * 0.5f, (feet[0].y + feet[1].y) * 0.5f,
                       (feet[0].z + feet[1].z) * 0.5f};
        destination_ = {at.x + target->center.x - claw.x, at.y + target->center.y - claw.y,
                        at.z + target->center.z + 0.6f * target->half_height - claw.z};
        if (!steer(bird)) { cancel_approach(); return {}; }
        if (!strike_until_ && loot_distance_squared(claw, target->center) < 220.0f * 220.0f) {
            if (!bird_montage(bird, Strike)) { cancel_approach(); return {}; }
            strike_until_ = now + 1300;
        }
        return {};
    }

    /// Locks only the bird's running combat logic while its stock flight controller climbs.
    bool start_flight(AActor* bird, ULONGLONG now) {
        if (!usable(bird) || bird->GetClassPrivate()->GetPathName() != BirdClass) return false;
        const auto start = actor_pose(bird);
        if (!finite(start)) return false;
        if (approach_target_.victim ? flight_logic_.pawn.Get() != bird : !flight_logic_.acquire(bird)) return false;
        approach_target_ = {};
        approach_until_ = strike_until_ = 0;
        destination_ = start; // The normal strike can finish closing its talons before ascent begins.
        if (!steer(bird)) { end_flight(); return false; }
        destination_ = {start.x + 600 * std::cos(start.yaw * DegreesToRadians),
                        start.y + 600 * std::sin(start.yaw * DegreesToRadians), start.z + 1600};
        progress_z_ = start.z;
        close_until_ = progress_at_ = now + 250;
        flight_end_ = now + 8000;
        return true;
    }

    /// Continues a bounded stock ascent, releasing on arrival, loss, or a blocked path.
    bool flight_active(ULONGLONG now) {
        auto* bird = static_cast<AActor*>(flight_logic_.pawn.Get());
        if (!usable(bird) || now >= flight_end_ ||
            native_float(bird, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) <= 0) return false;
        if (close_until_) {
            if (now < close_until_) return true;
            close_until_ = 0;
            bird_montage(bird, Ascent);
        }
        const auto at = actor_pose(bird);
        if (!finite(at) || at.z >= destination_.z - 50.0f) return false;
        if (at.z > progress_z_ + 10.0f) { progress_z_ = at.z; progress_at_ = now; }
        return now < progress_at_ + 1200 && steer(bird);
    }

    /// Returns the bird's stock behavior tree to its original control.
    void end_flight() {
        close_until_ = approach_until_ = strike_until_ = 0;
        approach_target_ = {};
        stop_montage(flight_logic_.anim.Get(), bird_track_.Get());
        bird_track_ = FWeakObjectPtr{};
        flight_logic_.release();
        next_grab_ = game_time_ms() + 1800;
    }

private:
    /// Plays the shipped hanging-in-air loop on the captive's existing animation graph.
    /// The stock jump montage supplies its gameplay slot. Only compatible human skeletons use this reaction.
    void start_victim_pose(AActor* victim) {
        constexpr std::string_view Suspended =
            "/Game/MadeInAbyss/Characters/Seeker/Animations/RopeAccess/A_Seeker_C_RopeAccess_Air_Idle.A_Seeker_C_RopeAccess_Air_Idle";
        constexpr std::string_view Jump =
            "/Game/MadeInAbyss/Characters/Seeker/Montages/Default/AM_Seeker_C_Jump_Loop.AM_Seeker_C_Jump_Loop";
        auto* body = object_field(victim, L"Mesh");
        auto* skeleton = object_field(object_field(body, L"SkeletalMesh"), L"Skeleton");
        auto* graph = animation_object(body, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        auto* clip = load_typed_asset(Suspended, L"/Script/Engine.AnimSequence", L"AnimSequence");
        if (!skeleton || !graph || !clip || object_field(clip, L"Skeleton") != skeleton ||
            enemy_flag(clip, L"bEnableRootMotion").value_or(true) || !action_length(clip)) return;
        auto* jump = load_typed_asset(Jump, L"/Script/Engine.AnimMontage", L"AnimMontage");
        if (!jump) return;
        const auto tracks = animation_rows({jump->GetClassPrivate(), jump}, L"SlotAnimTracks",
                                           L"/Script/Engine.SlotAnimationTrack", 8);
        if (!tracks.count) return;
        const auto slot = animation_field<FName>(tracks.row(0), L"SlotName", L"NameProperty");
        auto* call = function(L"/Script/Engine.AnimInstance:PlaySlotAnimationAsDynamicMontage", 9, 48);
        if (!slot || !call || !graph->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return;
        const auto size = call->GetParmsSize();
        alignas(16) std::array<std::byte, 48> frame{};
        const auto set = [&]<class T>(const wchar_t* name, const wchar_t* kind, T value) {
            auto* field = scalar(call, name, kind, sizeof(T), size);
            if (field) *field->ContainerPtrToValuePtr<T>(frame.data()) = value;
            return field != nullptr;
        };
        auto* result = scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        if (!result || !set(L"Asset", L"ObjectProperty", clip) || !set(L"SlotNodeName", L"NameProperty", *slot) ||
            !set(L"BlendInTime", L"FloatProperty", 0.2f) || !set(L"BlendOutTime", L"FloatProperty", 0.15f) ||
            !set(L"InPlayRate", L"FloatProperty", 1.0f) || !set(L"LoopCount", L"IntProperty", std::int32_t{4}) ||
            !set(L"BlendOutTriggerTime", L"FloatProperty", -1.0f)) return;
        graph->ProcessEvent(call, frame.data());
        if (auto* montage = *result->ContainerPtrToValuePtr<UObject*>(frame.data()); usable(montage)) {
            pose_graph_ = graph;
            pose_montage_ = montage;
        }
    }

    /// Stops only the dynamic reaction belonging to this grip, leaving stock fall and curse montages available.
    static void stop_montage(UObject* graph, UObject* montage) {
        if (!usable(graph) || !usable(montage)) return;
        auto* call = function(L"/Script/Engine.AnimInstance:Montage_Stop", 2, 16);
        if (!call || !graph->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return;
        auto* asset = scalar(call, L"Montage", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        auto* fade = scalar(call, L"InBlendOutTime", L"FloatProperty", sizeof(float), call->GetParmsSize());
        if (!asset || !fade) return;
        alignas(16) std::array<std::byte, 16> frame{};
        *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = montage;
        *fade->ContainerPtrToValuePtr<float>(frame.data()) = 0.15f;
        graph->ProcessEvent(call, frame.data());
    }

public:
    /// Sweeps the real captive capsule under the feet. The local stock player tick observes the ascent.
    bool follow(AActor* victim, AActor* bird, ULONGLONG now, bool owned_companion = false) {
        if (!usable(victim) || !usable(bird) || !usable(victim->GetWorld()) || bird->GetWorld() != victim->GetWorld() ||
            native_float(victim, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) <= 0) return false;
        auto* controller = object_field(victim, L"Controller");
        if (!controller || object_field(controller, L"Pawn") != victim) return false;
        if (owned_companion) {
            auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAAISupporterBase"));
            if (!usable(type) || !victim->IsA(type)) return false;
        } else if (!locally_controlled(controller)) return false;
        std::array<Pose, 2> feet{};
        if (!talons(bird, feet)) return false;
        auto* movement = object_field(victim, L"CharacterMovement");
        const auto mode = movement_mode(movement);
        if (!mode) return false;
        const auto prior = actor_pose(victim);
        const bool first = !victim_end_;
        if (first) {
            if (*mode < 1 || *mode > 3) return false; // Walking, nav-walking, or already in free fall.
            auto* capsule = object_field(victim, L"CapsuleComponent");
            const auto height = native_float(capsule, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
            const auto ignores = EnemyGuestTargetLease::ignores_target(capsule, bird);
            if (!height || *height <= 0 || *height > 200 || !ignores) return false;
            half_height_ = *height;
            pickup_z_ = prior.z;
            captive_ = victim;
            carried_by_ = bird;
            held_movement_ = movement;
            victim_capsule_ = capsule;
            pickup_at_ = now;
            victim_end_ = now + 10000;
            if (owned_companion && !companion_logic_.acquire(victim, true)) return false;
            if (!*ignores) {
                ignore_bird_ = EnemyGuestTargetLease::move_ignore(capsule, bird, true);
                if (!ignore_bird_) return false;
            }
            if (auto* other = object_field(bird, L"CapsuleComponent")) {
                bird_capsule_ = other;
                const auto paired = EnemyGuestTargetLease::ignores_target(other, victim);
                if (!paired) return false;
                if (!*paired) {
                    ignore_victim_ = EnemyGuestTargetLease::move_ignore(other, victim, true);
                    if (!ignore_victim_) return false;
                }
            }
            locked_movement_ = movement_mode(movement, std::uint8_t{0}) == 0;
            if (!locked_movement_) return false;
        } else if (captive_.Get() != victim || carried_by_.Get() != bird || held_movement_.Get() != movement ||
                   *mode != 0 || now >= victim_end_) {
            return false;
        }
        Pose grip{(feet[0].x + feet[1].x) * 0.5f, (feet[0].y + feet[1].y) * 0.5f,
                  (feet[0].z + feet[1].z) * 0.5f - half_height_ + 12.0f};
        if (first) {
            if (loot_distance_squared(grip, prior) > 350.0f * 350.0f) return false;
            pickup_offset_ = {prior.x - grip.x, prior.y - grip.y, prior.z - grip.z};
            start_victim_pose(victim);
        }
        const float settle = 1.0f - std::min(1.0f, static_cast<float>(now - pickup_at_) / 250.0f);
        grip.x += pickup_offset_.x * settle;
        grip.y += pickup_offset_.y * settle;
        grip.z += pickup_offset_.z * settle;
        grip.z = std::max(grip.z, pickup_z_);
        if (!finite(grip) || loot_distance_squared(grip, prior) > 350.0f * 350.0f) return false;
        if (loot_distance_squared(grip, prior) < 0.25f) return true;
        FHitResult hit{};
        victim->K2_SetActorLocation({grip.x, grip.y, grip.z}, true, hit, false);
        return loot_distance_squared(actor_pose(victim), grip) <= 8.0f * 8.0f;
    }

    /// Restores only owned collision ignores and lets CharacterMovement begin its native fall.
    void release_victim() {
        auto* victim = static_cast<AActor*>(captive_.Get());
        auto* bird = static_cast<AActor*>(carried_by_.Get());
        captive_ = carried_by_ = FWeakObjectPtr{};
        victim_end_ = 0;
        stop_montage(pose_graph_.Get(), pose_montage_.Get());
        pose_graph_ = pose_montage_ = FWeakObjectPtr{};
        const bool ignored_bird = std::exchange(ignore_bird_, false);
        const bool ignored_victim = std::exchange(ignore_victim_, false);
        if (ignored_bird && usable(bird)) EnemyGuestTargetLease::move_ignore(victim_capsule_.Get(), bird, false);
        if (ignored_victim && usable(victim)) EnemyGuestTargetLease::move_ignore(bird_capsule_.Get(), victim, false);
        if (std::exchange(locked_movement_, false) && usable(victim) &&
            native_float(victim, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) > 0) {
            auto* movement = held_movement_.Get();
            if (movement && object_field(victim, L"CharacterMovement") == movement && movement_mode(movement) == 0)
                movement_mode(movement, std::uint8_t{3}); // MOVE_Falling starts at the actual release height.
        }
        held_movement_ = victim_capsule_ = bird_capsule_ = FWeakObjectPtr{};
        companion_logic_.release();
    }
};
