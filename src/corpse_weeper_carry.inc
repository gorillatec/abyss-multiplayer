/// Drives one ordinary Corpse-Weeper and the locally possessed captive using their stock components.
class CorpseWeeperCarry {
    friend struct RescuePose; // Share the checked stock montage start and stop operations.
    friend class BirdRagdoll; // The cosmetic constraint uses the same two stock talon bones.
public:
    /// One validated same-map target, with its real or replicated capsule and local visual actor.
    struct Candidate {
        BirdCarry target{};
        Pose center{};
        float radius{}, half_height{};
        AActor* actor{}; ///< Actual pawn or visible replica used by stock sight checks.
        AActor* contact_pawn{}; ///< Genuine target pawn or its authenticated native combat proxy, if present.
        AActor* blocker{}; ///< Separate query-only player or companion movement capsule, if present.
    };

private:
    static constexpr auto BirdClass =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C";
    static constexpr auto Strike =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Talons_Attack.AM_1100_Talons_Attack";
    static constexpr auto Forward =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Move_Fwd.AM_1100_Move_Fwd";
    static constexpr auto HoverAttack =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Hover_Attack.AM_1100_Hover_Attack";
    static constexpr auto StrikeClip =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Animations/A_1100_Attack_Talons_Attack.A_1100_Attack_Talons_Attack";
    static constexpr auto Dive =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Dive_Start.AM_1100_Dive_Start";
    static constexpr auto Pullout =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Dive_End.AM_1100_Dive_End";
    static constexpr auto Glide =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Move_Glide.AM_1100_Move_Glide";
    static constexpr ULONGLONG ApproachMs = 8000;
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
    /// FlyMoveTo feeds stock pawn movement input. Scale only the two limits used by flying physics.
    struct FlightSpeed {
        FWeakObjectPtr movement; ///< Exact native component holding these per-instance overrides.
        float previous_speed{}, previous_acceleration{};

        static float* limit(UObject* component, const wchar_t* name) {
            auto* field = scalar(component, name, L"FloatProperty", sizeof(float), component->GetClassPrivate()->GetPropertiesSize());
            return field ? field->ContainerPtrToValuePtr<float>(component) : nullptr;
        }

        /// Restore the stock limits before returning this bird to its behavior tree.
        void release() {
            auto* component = movement.Get();
            if (usable(component)) {
                if (auto* speed = limit(component, L"MaxFlySpeed")) *speed = previous_speed;
                if (auto* acceleration = limit(component, L"MaxAcceleration")) *acceleration = previous_acceleration;
            }
            movement = FWeakObjectPtr{};
        }

        /// Confirm that this pawn's native getters use these fields before applying the pursuit multiplier.
        void acquire(AActor* bird) {
            release();
            auto* component = object_field(bird, L"CharacterMovement");
            if (!component || component->GetOuterPrivate() != bird || movement_mode(component) != 5) return; // MOVE_Flying.
            auto* speed = limit(component, L"MaxFlySpeed");
            auto* acceleration = limit(component, L"MaxAcceleration");
            constexpr float PursuitScale = 1.7f;
            if (!speed || !acceleration || !(*speed > 0 && *acceleration > 0) ||
                !std::isfinite(*speed * PursuitScale) || !std::isfinite(*acceleration * PursuitScale)) return;
            const auto effective = [&] {
                return native_float(component, L"/Script/Engine.MovementComponent:GetMaxSpeed") == *speed &&
                       native_float(component, L"/Script/Engine.CharacterMovementComponent:GetMaxAcceleration") == *acceleration;
            };
            if (!effective()) return;
            movement = component;
            if (movement.Get() != component) { movement = FWeakObjectPtr{}; return; }
            previous_speed = *speed;
            previous_acceleration = *acceleration;
            *speed *= PursuitScale;
            *acceleration *= PursuitScale;
            if (!effective()) release();
        }
    };
    FlightSpeed flight_speed_;
    BirdCarry approach_target_{}; ///< Target of the active run-in before talon contact.
    ULONGLONG pursuit_until_{}, approach_until_{}, strike_until_{}; ///< Bound each attempt before returning control to stock AI.
    ULONGLONG next_sight_{}, next_search_{}, next_course_{}; ///< Bound sight scans and pursuit course updates.
    bool pursuing_{}; ///< Closing the distance before the short talon run-in.
    bool lane_ready_{}, replanned_{}; ///< One alternate route is allowed within the same attempt.
    unsigned first_lane_{}; ///< Failed attempts start with a different checked entry.
    EffectIdentity bird_track_; ///< Only the approach or lift montage actually started here.
    Pose destination_; ///< The ordinary flight controller steers toward this world-space location.
    Pose patrol_, run_in_; ///< Pre-dive patrol point and the high end of the sloping attack path.
    Pose course_target_, target_center_; ///< Last course sample and the real target for retry decisions.
    float run_length_{}, flight_yaw_{}; ///< The movement capsule stays upright; the stock dive animation supplies the lean.
    BirdFlightProgress progress_;
    BirdCarryCourse carry_course_; ///< Planned only on the map owner during a grip.
    BirdStrikeIgnore strike_ignore_; ///< Ignore just the struck pawn through claw closure and lift.
    FWeakObjectPtr natural_striker_; ///< Stock may start its own talon montage before the mod selects a run-in.
    ULONGLONG natural_close_until_{};
    std::array<FWeakObjectPtr, 3> pass_actors_{}; ///< Exact target representations for native clearance queries.
    ULONGLONG next_clearance_{}, next_diagnostic_{};
    Pose checked_goal_{};
    GameBridge::Log diagnostic_{};
    BirdRetryHistory retry_history_; ///< Progressively yields failed targets to other eligible party members.
    ULONGLONG steering_at_{}, returning_until_{};
    bool lining_up_{}, diving_{}, pulling_out_{};
    ULONGLONG close_until_{}, flight_end_{}, progress_at_{}, next_grab_{}; ///< Claw closure, flight, progress and rearming.
    float progress_z_{}; ///< Last verified ascent on the real enemy pawn.
    float return_range_{}; ///< Best remaining path length seen during the current return pass.
    FWeakObjectPtr captive_, carried_by_; ///< Actors participating in the local movement override.
    FWeakObjectPtr held_movement_, victim_capsule_, bird_capsule_; ///< Exact native components whose state we own.
    bool ignore_bird_{}, ignore_victim_{}; ///< Only movement-ignore entries actually added by this carry.
    bool locked_movement_{}; ///< The mod successfully put this particular captive into MOVE_None.
    float half_height_{}; ///< Captive's scaled stock capsule half-height.
    Pose pickup_pose_{}; ///< Capsule position at contact, before the stock hit reaction moves the feet.
    unsigned relocks_{}; ///< Bounded reacquisition during stock hit recovery.
    BirdStrikeIgnore companion_owner_ignore_; ///< Keep the supporter from snagging on its owner during the lift.
    std::optional<BirdCurseLayer> curse_layer_; ///< Stock threshold for the captive's current layer.
    RemoteEffectSlot companion_symptom_; ///< The one timed particle owned by this grip.
    ULONGLONG symptom_end_{}; ///< A nonzero deadline also prevents a second reaction on the same climb.
    EffectIdentity caught_pose_; ///< The stock damage montage started by this grip.
    EffectIdentity mount_; ///< Exact carrier component. A later stock attachment belongs to the game.
    ULONGLONG pickup_at_{}, victim_end_{}; ///< Duration of the closure blend and the local release watchdog.
    ULONGLONG blocked_since_{}; ///< First frame the captive's swept capsule lagged behind the moving grip.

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

    /// Captures the real patrol point and pose before taking movement control from the behavior tree.
    void begin_steering(AActor* bird, ULONGLONG now) {
        flight_speed_.acquire(bird);
        patrol_ = actor_pose(bird);
        flight_yaw_ = patrol_.yaw;
        steering_at_ = now;
        reset_leg();
    }

    /// A new leg requires its own clearance and forward-progress samples.
    void reset_leg() { next_clearance_ = 0; progress_.reset(); }

    static std::array<AActor*, 3> exclusions(const Candidate& c) { return {c.actor, c.contact_pawn, c.blocker}; }

    void remember_target(const Candidate& c) {
        target_center_ = c.center;
        const auto actors = exclusions(c);
        for (std::size_t i = 0; i < actors.size(); ++i) pass_actors_[i] = actors[i];
    }

    std::array<AActor*, 3> current_exclusions() const {
        std::array<AActor*, 3> actors{};
        for (std::size_t i = 0; i < actors.size(); ++i) actors[i] = static_cast<AActor*>(pass_actors_[i].Get());
        return actors;
    }

    /// Read the stock hit volume attached to base-Pelvis. The finger sockets are the anchors for a held captive.
    static std::optional<BirdTalonVolume> attack_volume(AActor* bird) {
        auto* shape = object_field(bird, L"TalonsAttackCapsule");
        if (!shape || shape->GetOuterPrivate() != bird || object_field(shape, L"AttachParent") != object_field(bird, L"Mesh")) return {};
        const auto radius = native_float(shape, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleRadius");
        const auto height = native_float(shape, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
        std::array<float, 3> point{};
        if (!radius || !height || !(*radius > 0 && std::abs(*height - *radius) < 0.1f) ||
            !components(shape, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point)) return {};
        const Pose center{point[0], point[1], point[2]};
        return finite(center) ? std::optional(BirdTalonVolume{center, *radius}) : std::nullopt;
    }

    void note(ULONGLONG now, const char* message) {
        if (diagnostic_ && now >= next_diagnostic_) { diagnostic_(message); next_diagnostic_ = now + 2500; }
    }

    /// After a blocked or stalled leg, try one new checked entry before punting to stock AI.
    void retry_approach(ULONGLONG now) {
        if (!strike_until_ && !replanned_) {
            replanned_ = true;
            ++first_lane_;
            lane_ready_ = lining_up_ = diving_ = false;
            next_course_ = 0;
            reset_leg();
            return;
        }
        abandon_approach(now);
    }

    /// Only a failed attack on this target affects its next opportunity.
    void abandon_approach(ULONGLONG now) {
        if (approach_target_.victim) retry_history_.fail(approach_target_, target_center_, now);
        cancel_approach();
        next_grab_ = now + 250; // An exposed alternate can enter before the failed target's cooldown ends.
    }

    /// Remove residual flying velocity when the bird reaches its goal or pauses to pivot.
    static void brake_bird(AActor* bird) {
        std::array<float, 3> velocity{};
        if (!components(bird, L"/Script/Engine.Actor:GetVelocity", velocity) ||
            !(std::hypot(velocity[0], velocity[1], velocity[2]) > 1.0f)) return;
        auto* movement = object_field(bird, L"CharacterMovement");
        auto* stop = function(L"/Script/Engine.MovementComponent:StopMovementImmediately", 0, 1);
        if (movement && stop && movement->IsA(static_cast<UClass*>(stop->GetOuterPrivate()))) movement->ProcessEvent(stop, nullptr);
    }

    /// Feed the stock movement component analog input near the waypoint to reduce final overshoot.
    static bool slow_approach(AActor* bird, const std::array<float, 3>& direction, float strength) {
        auto* input = function(L"/Script/Engine.Pawn:AddMovementInput", 3, 32);
        if (!input || !bird->IsA(static_cast<UClass*>(input->GetOuterPrivate()))) return false;
        const auto size = input->GetParmsSize();
        auto* world_direction = scalar(input, L"WorldDirection", L"StructProperty", sizeof(direction), size);
        auto* scale = scalar(input, L"ScaleValue", L"FloatProperty", sizeof(float), size);
        if (!world_direction || !scale || !scalar(input, L"bForce", L"BoolProperty", 1, size)) return false;
        alignas(16) std::array<std::byte, 32> frame{};
        *world_direction->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = direction;
        *scale->ContainerPtrToValuePtr<float>(frame.data()) = strength;
        bird->ProcessEvent(input, frame.data());
        return true;
    }

    /// Brake only the bird we are actively steering before relinquishing an obstructed pass to the stock AI.
    bool break_off(AActor* bird, ULONGLONG now, const char* message) {
        brake_bird(bird);
        const char* phase = returning_until_ ? "return" : !approach_target_.victim ? "lift" :
            pursuing_ ? "pursuit" : lining_up_ ? "lineup" : strike_until_ ? "strike" : "dive";
        char line[128];
        std::snprintf(line, sizeof(line), "Corpse-Weeper %s during %s.", message, phase);
        note(now, line);
        return false;
    }

    /// Issues the stock 3-D motion request and turns the carrier gradually along its flight path.
    bool steer(AActor* bird, ULONGLONG now, std::span<AActor* const> bystanders, const Pose* facing = nullptr) {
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
        const auto at = actor_pose(bird);
        if (!finite(at) || !finite(destination_)) return false;
        const float dx = destination_.x - at.x, dy = destination_.y - at.y, dz = destination_.z - at.z;
        const float horizontal = std::hypot(dx, dy);
        const float range = std::hypot(horizontal, dz);
        const bool level_out = returning_until_ && range <= 120.0f;
        const float dt = static_cast<float>(std::min<ULONGLONG>(now - steering_at_, 100)) / 1000.0f;
        steering_at_ = now;
        const bool orient = dt > 0.0f && (range > 40.0f || level_out || facing);
        const Pose& look = facing ? *facing : destination_;
        const float look_x = look.x - at.x, look_y = look.y - at.y;
        const float bearing_range = std::hypot(look_x, look_y);
        const float turn = !level_out && bearing_range > 10.0f ?
            std::remainder(std::atan2(look_y, look_x) / DegreesToRadians - flight_yaw_, 360.0f) : 0.0f;
        const bool attacking = approach_target_.victim && (diving_ || strike_until_);
        const bool turning = bearing_range > 150.0f && std::abs(turn) > (attacking ? 105.0f : 55.0f);
        const float arrival = strike_until_ ? BirdStrikeArrival : 40.0f;
        const bool arrived = level_out || range <= arrival;
        if (arrived) progress_.reset();
        else if (!progress_.update(at, destination_, turning, now, arrival)) {
            return break_off(bird, now, turning ? "could not complete its turn" : "stalled");
        }
        if (!turning && !arrived &&
            (now >= next_clearance_ || loot_distance_squared(checked_goal_, destination_) > 80.0f * 80.0f)) {
            const auto clear = bird_flight_clear(bird, at, destination_, current_exclusions(), BirdSweep::body, bystanders);
            if (!clear.value_or(false)) {
                return break_off(bird, now, clear ? "found a blocked lane" : "could not verify clearance");
            }
            checked_goal_ = destination_;
            next_clearance_ = now + 100;
        }
        if (orient) flight_yaw_ = std::remainder(flight_yaw_ + std::clamp(turn, -210.0f * dt, 210.0f * dt), 360.0f);
        if (turning || arrived) {
            brake_bird(bird);
        } else {
            const float strength = std::clamp(range / 200.0f, 0.25f, 1.0f);
            const float turn_scale = bearing_range > 150.0f ? std::clamp((110.0f - std::abs(turn)) / 55.0f, 0.2f, 1.0f) : 1.0f;
            const bool slowed = attacking && strength * turn_scale < 1.0f &&
                slow_approach(bird, {dx / range, dy / range, dz / range}, strength * turn_scale);
            if (!slowed) {
                std::memcpy(goal->ContainerPtrToValuePtr<void>(frame.data()), point.data(), sizeof(point));
                *radius->ContainerPtrToValuePtr<float>(frame.data()) = arrival;
                controller->ProcessEvent(call, frame.data());
            }
        }
        if (orient) bird->K2_SetActorRotation({0.0f, flight_yaw_, 0.0f}, false);
        return true;
    }

    /// Stock hover turns and the end of a dive may yield to a new pass once the previous grip is released.
    static bool flight_montage(std::wstring_view path) {
        constexpr std::wstring_view prefix = L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_";
        if (path.empty()) return true;
        if (!path.starts_with(prefix)) return false;
        const auto name = path.substr(prefix.size());
        return name.starts_with(L"Move_") || name == L"Hover_Start.AM_1100_Hover_Start" ||
               name == L"Hover_Lt.AM_1100_Hover_Lt" || name == L"Hover_Rt.AM_1100_Hover_Rt" || path == Pullout;
    }

    /// Let the character's own graph use the authored slot, loop and blend times.
    static bool play_montage(AActor* actor, UObject* montage) {
        auto* call = function(L"/Script/Engine.Character:PlayAnimMontage", 4, 48);
        if (!usable(montage) || !call || !actor->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        auto* asset = scalar(call, L"AnimMontage", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        auto* rate = scalar(call, L"InPlayRate", L"FloatProperty", sizeof(float), call->GetParmsSize());
        auto* duration = scalar(call, L"ReturnValue", L"FloatProperty", sizeof(float), call->GetParmsSize());
        if (!asset || !rate || !duration) return false;
        alignas(16) std::array<std::byte, 48> frame{};
        *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = montage;
        *rate->ContainerPtrToValuePtr<float>(frame.data()) = 1.0f;
        actor->ProcessEvent(call, frame.data());
        return *duration->ContainerPtrToValuePtr<float>(frame.data()) > 0;
    }

    /// Stock AI can spawn without its forward-flight montage resident.
    bool bird_montage(AActor* bird, const wchar_t* path) {
        auto* montage = load_typed_asset(item_name(path), L"/Script/Engine.AnimMontage", L"AnimMontage");
        if (!play_montage(bird, montage)) return false;
        bird_track_ = EffectIdentity(montage);
        return true;
    }

    /// Trace from the stock head to the upper capsule so distant guests can be seen before their combat proxy is needed.
    static bool can_see(AActor* bird, const Candidate& target, std::span<AActor* const> bystanders) {
        if (target.actor && (!usable(target.actor) || target.actor->GetWorld() != bird->GetWorld())) return false;
        auto* mesh = object_field(bird, L"Mesh");
        static const FName head(L"base-1100_Head", FNAME_Find);
        ItemTransform eyes{};
        if (!mesh || !item_world_transform(mesh, head, eyes)) return false;
        const auto& p = eyes.Translation;
        return stock_visibility(bird, {p.X, p.Y, p.Z},
            {target.center.x, target.center.y, target.center.z + target.half_height * 0.7f},
            std::array{bird, target.actor, target.contact_pawn, target.blocker}, bystanders);
    }

    /// Keep a short checked course until it needs refreshing. Try rising or skirting a narrow obstacle.
    bool pursue(AActor* bird, const Pose& at, const Candidate& target, ULONGLONG now, std::span<AActor* const> bystanders) {
        if (!next_course_ || loot_distance_squared(at, destination_) < 100.0f * 100.0f ||
            (now >= next_course_ && loot_distance_squared(course_target_, target.center) > 300.0f * 300.0f)) {
            const auto next = bird_pursuit_waypoint(at, target.center);
            const auto dx = (next.x - at.x) * 0.5f, dy = (next.y - at.y) * 0.5f, dz = (next.z - at.z) * 0.5f;
            const std::array<Pose, 4> options{next, Pose{at.x + dx, at.y + dy, at.z + dz + 340.0f},
                Pose{at.x + dx - dy, at.y + dy + dx, at.z + dz}, Pose{at.x + dx + dy, at.y + dy - dx, at.z + dz}};
            std::optional<Pose> open;
            for (std::size_t lane = 0; lane < options.size(); ++lane) {
                const auto& point = options[(first_lane_ + lane) % options.size()];
                if (bird_flight_clear(bird, at, point, exclusions(target), BirdSweep::body, bystanders).value_or(false)) {
                    open = point;
                    break;
                }
            }
            if (!open) return break_off(bird, now, "lost its flight path");
            destination_ = *open;
            course_target_ = target.center;
            next_course_ = now + 350;
        }
        return steer(bird, now, bystanders);
    }

public:
    bool has_victim() const { return victim_end_ != 0; }
    bool approaching() const { return approach_target_.victim || natural_close_until_; }

    /// A clear lift earns a fresh route history. A contact with no room to lift backs off the same target.
    void record_pickup(BirdCarry target, ULONGLONG now, bool lifted) {
        if (lifted) retry_history_.succeeded(target);
        else retry_history_.fail(target, target_center_, now);
    }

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
        return finite(center) ? std::optional(Candidate{target, center, *radius, *height, pawn, pawn}) : std::nullopt;
    }

    /// A missing target, failed steering, or missed strike releases the AI lease.
    void cancel_approach() {
        if (approach_target_.victim || returning_until_) end_flight();
    }

    void expire_approach(ULONGLONG now, std::span<AActor* const> bystanders) {
        if (natural_close_until_ && (!natural_striker_.Get() || now >= natural_close_until_)) {
            end_flight();
        }
        if (returning_until_) {
            auto* bird = static_cast<AActor*>(flight_logic_.pawn.Get());
            if (!usable(bird) || now >= returning_until_ ||
                native_float(bird, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0.0f) <= 0.0f ||
                !steer(bird, now, bystanders)) { end_flight(); return; }
            const float remaining = loot_distance_squared(actor_pose(bird), patrol_);
            const float range = std::sqrt(remaining);
            if (range + 20.0f < return_range_) { return_range_ = range; progress_at_ = now; }
            if (range > 120.0f && now - progress_at_ > 2500) { end_flight(); return; }
            if (!pulling_out_ && remaining <= 350.0f * 350.0f) {
                const auto action = capture_action(bird);
                if (!action || (action->montage && bird_track_.matches(action->montage))) bird_montage(bird, Pullout);
                pulling_out_ = true;
            }
            if (remaining <= 120.0f * 120.0f) end_flight();
            return;
        }
        if (!approach_target_.victim) return;
        if (!flight_logic_.pawn.Get()) cancel_approach();
        else if (now >= pursuit_until_ || (approach_until_ && now >= approach_until_) ||
                 (strike_until_ && now >= strike_until_)) abandon_approach(now);
    }

    /// Drives one ordinary sighted swoop, then requires genuine talon contact during its stock strike clip.
    std::optional<BirdCarry> contact(AActor* bird, std::span<const Candidate> targets, ULONGLONG now,
                                     GameBridge::Log log, bool grip_available, std::span<AActor* const> bystanders) {
        diagnostic_ = log;
        if (!usable(bird) || targets.empty() || now < next_grab_ || bird->GetClassPrivate()->GetPathName() != BirdClass ||
            (natural_close_until_ && natural_striker_.Get() != bird) ||
            (flight_logic_.pawn.Get() && (!approach_target_.victim || flight_logic_.pawn.Get() != bird))) return {};
        const auto action = capture_action(bird);
        const auto montage = action && action->montage ? action->montage->GetPathName() : std::wstring{};
        const bool striking = montage == Strike && action->sequence && action->sequence->GetPathName() == StrikeClip;
        if (!striking && natural_close_until_) { end_flight(); return {}; }
        const auto volume = attack_volume(bird);
        const auto root_height = native_float(object_field(bird, L"CapsuleComponent"), L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
        if (!volume || !root_height || !(*root_height > 0)) {
            note(now, "Corpse-Weeper could not resolve its stock attack or movement capsule.");
            return {};
        }
        const auto at = actor_pose(bird);
        const auto strike_origin = [&](const Candidate& target) {
            return volume->strike_origin(at, *root_height, target.center, target.half_height);
        };
        const Candidate* touched{};
        const Candidate* closing_target{};
        float nearest_closing = std::numeric_limits<float>::max();
        float nearest = std::numeric_limits<float>::max();
        for (const auto& target : targets) {
            if (!target.target.victim || !finite(target.center) || !(target.radius > 0 && target.radius <= target.half_height &&
                target.half_height <= 200)) continue;
            if (approach_target_.victim && !(target.target == approach_target_)) continue;
            const float gap = bird_talon_gap_squared(volume->center, target.center, target.radius, target.half_height);
            const float reach = target.radius + volume->radius;
            if (grip_available && striking && gap <= reach * reach && gap < nearest && can_see(bird, target, bystanders)) {
                // Overlap alone can reach through thin trees. Trace to the nearest point on the target capsule's axis.
                Pose axis = target.center;
                const float segment = target.half_height - target.radius;
                axis.z += std::clamp(volume->center.z - axis.z, -segment, segment);
                if (bird_flight_clear(bird, volume->center, axis, exclusions(target), BirdSweep::talon_sight, bystanders).value_or(false)) {
                    nearest = gap;
                    touched = &target;
                }
            }
            const float closing = target.radius + 300.0f;
            if (striking && !approach_target_.victim && target.contact_pawn && gap < closing * closing && gap < nearest_closing) {
                nearest_closing = gap;
                closing_target = &target;
            }
        }
        if (touched && (!approach_target_.victim || touched->target == approach_target_)) {
            remember_target(*touched);
            if (strike_ignore_.acquire(bird, touched->contact_pawn)) return touched->target;
        }
        if (striking && !approach_target_.victim) {
            if (closing_target && !natural_close_until_ && can_see(bird, *closing_target, bystanders) &&
                bird_flight_clear(bird, at, strike_origin(*closing_target), exclusions(*closing_target),
                                  BirdSweep::body, bystanders).value_or(false) &&
                strike_ignore_.acquire(bird, closing_target->contact_pawn)) {
                natural_striker_ = bird;
                natural_close_until_ = now + 450;
            }
            return {};
        }
        const Candidate* target{};
        if (approach_target_.victim) {
            const auto found = std::ranges::find(targets, approach_target_, &Candidate::target);
            if (found == targets.end() || (montage != Strike && montage != Dive &&
                !flight_montage(montage))) { abandon_approach(now); return {}; }
            target = &*found;
            if (now >= next_sight_) {
                next_sight_ = now + 200;
                if (!can_see(bird, *target, bystanders)) {
                    abandon_approach(now);
                    return {};
                }
            }
        } else {
            // The stock hover can keep the bird stationary for a full attack. Companions below it
            // can draw a new talon pass if the same sight and flight checks still allow it.
            const bool hovering = montage == HoverAttack;
            if ((!flight_montage(montage) && montage != Dive && !hovering) || now < next_search_) return {};
            next_search_ = now + 300;
            auto* source = authoritative_spawn_source(bird, bird->GetWorld());
            if (!source) return {};
            float best = std::numeric_limits<float>::infinity();
            for (const auto& candidate : targets) {
                const float gap = loot_distance_squared(at, candidate.center);
                if (!candidate.target.victim || !std::isfinite(gap) ||
                    (hovering && (!candidate.target.companion_slot || candidate.target.death_serial))) continue;
                if (target && (target->target.death_serial != 0) == (candidate.target.death_serial != 0) && gap >= best) continue;
                if (target && !target->target.death_serial && candidate.target.death_serial) continue;
                if (!retry_history_.ready(candidate.target, candidate.center, now) || !can_see(bird, candidate, bystanders)) continue;
                best = gap;
                target = &candidate;
            }
            if (!target) return {};
        }
        if (!approach_target_.victim) {
            if (!flight_logic_.acquire(bird)) return {};
            begin_steering(bird, now);
            approach_target_ = target->target;
            pursuit_until_ = now + 25000;
            next_sight_ = now + 200;
            first_lane_ = retry_history_.attempts(target->target, target->center, now);
            pursuing_ = bird_needs_pursuit(at, target->center);
            if (pursuing_) {
                if (!bird_montage(bird, Forward)) { cancel_approach(); return {}; }
                if (log) {
                    char line[104];
                    std::snprintf(line, sizeof(line), "Corpse-Weeper spotted %s at %.0f m and began pursuit.",
                                  target->target.companion_slot ? "a companion" : "a player", std::sqrt(loot_distance_squared(at, target->center)) / 100.0f);
                    log(line);
                }
            }
        }
        remember_target(*target);
        if (pursuing_ && bird_needs_pursuit(at, target->center)) {
            if (!pursue(bird, at, *target, now, bystanders)) retry_approach(now);
            return {};
        }
        if (!lane_ready_) {
            pursuing_ = false;
            patrol_ = at; // Recover near the strike, even after crossing the map to reach it.
            reset_leg();
            const auto strike = volume->entry_goal(target->center, *root_height, target->half_height);
            const float dx = target->center.x - at.x, dy = target->center.y - at.y;
            run_length_ = std::hypot(dx, dy);
            run_in_ = at;
            // Gain horizontal separation before diving when a target is nearly directly below the bird.
            const float height = at.z - target->center.z;
            const float standoff = std::clamp(0.9f * height, 280.0f, 1400.0f);
            lining_up_ = height > 275.0f && (run_length_ < standoff * 0.65f || height > run_length_ + 200.0f);
            if (lining_up_) {
                const auto yaw = run_length_ > 1.0f ? std::atan2(dy, dx) : at.yaw * DegreesToRadians;
                run_in_.x = target->center.x - std::cos(yaw) * standoff;
                run_in_.y = target->center.y - std::sin(yaw) * standoff;
                run_in_.z = std::min(at.z, target->center.z + 0.7f * standoff + 125.0f);
                run_length_ = standoff;
            }
            const auto ignored = exclusions(*target);
            bool unavailable = false;
            const auto entry = bird_run_in(at, strike, run_in_, [&](const Pose& from, const Pose& to) {
                const auto clear = bird_flight_clear(bird, from, to, ignored, BirdSweep::body, bystanders);
                unavailable |= !clear.has_value();
                return clear;
            }, first_lane_);
            if (!entry) {
                note(now, unavailable ? "Corpse-Weeper flight clearance unavailable." : "Corpse-Weeper skipped obstructed swoop lanes.");
                abandon_approach(now);
                return {};
            }
            run_in_ = *entry;
            lining_up_ = loot_distance_squared(at, run_in_) > 100.0f * 100.0f;
            run_length_ = std::hypot(strike.x - run_in_.x, strike.y - run_in_.y);
            lane_ready_ = true;
            if (!approach_until_) approach_until_ = now + ApproachMs;
            if (lining_up_ && montage != Forward && !bird_montage(bird, Forward)) { cancel_approach(); return {}; }
        }
        if (lining_up_) {
            destination_ = run_in_;
            if (loot_distance_squared(at, run_in_) > 100.0f * 100.0f) {
                if (!steer(bird, now, bystanders)) retry_approach(now);
                return {};
            }
            lining_up_ = false;
            reset_leg();
        }
        // Lead the native controller along a descent that flattens as the real toes reach the capsule.
        const auto intercept = bird_intercept(at, target->center);
        destination_ = volume->strike_origin(at, *root_height, intercept, target->half_height);
        const auto dx = destination_.x - at.x, dy = destination_.y - at.y;
        const float horizontal = std::hypot(dx, dy);
        constexpr float Lead = 260.0f;
        if (horizontal > Lead && run_length_ > Lead && !strike_until_) {
            const float remaining = std::clamp((horizontal - Lead) / run_length_, 0.0f, 1.0f);
            destination_.x = at.x + Lead * dx / horizontal;
            destination_.y = at.y + Lead * dy / horizontal;
            destination_.z += std::max(0.0f, run_in_.z - destination_.z) * remaining * remaining;
        }
        const float toe_gap = bird_talon_gap_squared(volume->center, target->center, target->radius, target->half_height);
        const bool swinging = diving_ && volume->in_dive_window(at, target->center, *root_height, target->half_height);
        // The stock movement capsule is wider than the talons. Open the target pair before they touch.
        const float closing = 300.0f + target->radius;
        if ((swinging || toe_gap <= closing * closing) && !strike_ignore_.acquire(bird, target->contact_pawn)) {
            cancel_approach(); return {};
        }
        if (!strike_until_ && (swinging || volume->can_begin_strike(at, strike_origin(*target), toe_gap))) {
            if (!bird_montage(bird, Strike)) { cancel_approach(); return {}; }
            strike_until_ = now + 1300;
            reset_leg();
        } else if (!strike_until_ && !diving_) {
            // Even a short descent uses the authored flight pose until the claws are in range.
            if (!bird_montage(bird, Dive)) { cancel_approach(); return {}; }
            diving_ = true;
        }
        if (strike_until_) destination_ = volume->closing_step(at, destination_);
        const Pose facing = volume->facing_point(at, intercept);
        if (!steer(bird, now, bystanders, &facing)) retry_approach(now);
        return {};
    }

    /// Reuse the flight capsule sweep for the next short leg and the steering clearance cache.
    bool plan_carry(AActor* bird, const Pose& at, ULONGLONG now, std::span<AActor* const> bystanders) {
        const auto goal = carry_course_.next(at, [&](const Pose& from, const Pose& to) {
            return bird_flight_clear(bird, from, to, current_exclusions(), BirdSweep::body, bystanders);
        });
        if (!goal) return false;
        destination_ = checked_goal_ = *goal;
        next_clearance_ = now + 100;
        return true;
    }

    /// Locks only the bird's running combat logic while its stock flight controller climbs.
    bool start_flight(AActor* bird, ULONGLONG now, std::span<AActor* const> bystanders) {
        natural_striker_ = FWeakObjectPtr{};
        natural_close_until_ = 0;
        if (!usable(bird) || bird->GetClassPrivate()->GetPathName() != BirdClass) return false;
        const auto start = actor_pose(bird);
        if (!finite(start)) return false;
        if (approach_target_.victim) {
            if (flight_logic_.pawn.Get() != bird) return false;
        } else {
            if (!flight_logic_.acquire(bird)) return false;
            begin_steering(bird, now);
            // A natural stock strike has no mod-owned run-in point; regain a short aerial run-up.
            patrol_.x -= 400.0f * std::cos(start.yaw * DegreesToRadians);
            patrol_.y -= 400.0f * std::sin(start.yaw * DegreesToRadians);
            patrol_.z += 350.0f;
        }
        approach_target_ = {};
        pursuit_until_ = approach_until_ = strike_until_ = 0;
        reset_leg();
        destination_ = start; // The normal strike can finish closing its talons before ascent begins.
        if (!steer(bird, now, bystanders)) { end_flight(); return false; }
        carry_course_.start(start, (bird->GetInternalIndex() + first_lane_) % 2 == 0);
        if (!plan_carry(bird, start, now, bystanders)) {
            note(now, "Corpse-Weeper abandoned a pickup under an obstruction.");
            return false;
        }
        progress_z_ = start.z;
        close_until_ = progress_at_ = now + 300;
        flight_end_ = now + 8000;
        return true;
    }

    /// Continues a bounded stock ascent, releasing on arrival, loss, or a blocked path.
    bool flight_active(ULONGLONG now, std::span<AActor* const> bystanders) {
        auto* bird = static_cast<AActor*>(flight_logic_.pawn.Get());
        if (!usable(bird) || now >= flight_end_ ||
            native_float(bird, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) <= 0) return false;
        if (close_until_) {
            if (now < close_until_) return true;
            close_until_ = 0;
            bird_montage(bird, Forward);
        }
        const auto at = actor_pose(bird);
        if (!finite(at) || at.z >= carry_course_.ceiling - 50.0f) return false;
        if (now >= next_clearance_ && !plan_carry(bird, at, now, bystanders))
            return break_off(bird, now, "found no clear turn");
        if (at.z > progress_z_ + 10.0f) { progress_z_ = at.z; progress_at_ = now; }
        const auto facing = carry_course_.facing_point(at, destination_);
        return now < progress_at_ + 1200 && steer(bird, now, bystanders, &facing);
    }

    /// After dropping the victim, fly back into normal swoop range before resuming stock patrol.
    void finish_carry(ULONGLONG now) {
        strike_ignore_.clear();
        pass_actors_ = {};
        reset_leg();
        auto* bird = static_cast<AActor*>(flight_logic_.pawn.Get());
        if (!usable(bird) || !finite(patrol_) ||
            native_float(bird, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0.0f) <= 0.0f) {
            end_flight();
            return;
        }
        close_until_ = 0;
        destination_ = patrol_;
        returning_until_ = now + 2200;
        return_range_ = std::sqrt(loot_distance_squared(actor_pose(bird), patrol_));
        progress_at_ = now;
        const auto action = capture_action(bird);
        if (!action || (action->montage && (bird_track_.matches(action->montage) ||
            flight_montage(action->montage->GetPathName())))) bird_montage(bird, Glide);
    }

    /// Returns the bird's stock behavior tree to its original control.
    void end_flight() {
        natural_striker_ = FWeakObjectPtr{};
        natural_close_until_ = 0;
        strike_ignore_.clear();
        pass_actors_ = {};
        reset_leg();
        close_until_ = pursuit_until_ = approach_until_ = strike_until_ = returning_until_ = 0;
        diving_ = lining_up_ = pulling_out_ = pursuing_ = false;
        lane_ready_ = replanned_ = false;
        next_course_ = 0;
        approach_target_ = {};
        steering_at_ = 0;
        flight_speed_.release();
        stop_montage(flight_logic_.anim.Get(), bird_track_);
        flight_logic_.release();
        next_grab_ = game_time_ms() + 650;
    }

private:
    /// The native ascent timer and the actual player ability can start on different frames.
    static bool cursing(AActor* player) {
        return bird_curse_flag(status_manager(player), L"/Script/MadeInAbyss.MIACharacterStatus:IsRisingLoad").value_or(false) ||
               checkpoint_player_tag(player, L"State.AbyssCursing").value_or(false);
    }

    /// Deep Ozen's stock caught loop, without her ability that cancels the player's Curse.
    void start_victim_pose(AActor* victim, bool reg) {
        constexpr auto caught = "/Game/MadeInAbyss/Characters/Seeker/Montages/Default/AM_Seeker_C_1650_Atk6_Dmg.AM_Seeker_C_1650_Atk6_Dmg";
        // Reg shares the human skeleton, but his forearms need the stock 0025 retarget pose.
        auto* montage = reg ? animation_object(victim, L"/Script/MadeInAbyss.MIAAICharacterBase:GetFallMontage") :
                              load_typed_asset(caught, L"/Script/Engine.AnimMontage", L"AnimMontage");
        auto* mesh = object_field(object_field(victim, L"Mesh"), L"SkeletalMesh");
        auto* skeleton = object_field(mesh, L"Skeleton");
        if (skeleton && object_field(montage, L"Skeleton") == skeleton && play_montage(victim, montage))
            caught_pose_ = EffectIdentity(montage);
    }

    /// Never interrupt a stock reaction that has already replaced the grab.
    void stop_victim_pose(AActor* victim) {
        if (!caught_pose_.address) return;
        auto* mesh = usable(victim) ? object_field(victim, L"Mesh") : nullptr;
        stop_montage(animation_object(mesh, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance"), caught_pose_);
    }

    /// Match Ozen's KeepWorld attachment, using the bird mesh as the common parent of both talons.
    /// Verify the inverse operation before attaching a real pawn. No existing attachment is replaced.
    bool player_mount(AActor* player, AActor* bird, bool attach) {
        auto* root = object_field(player, L"RootComponent");
        if (!root || root != object_field(player, L"CapsuleComponent")) return false;
        auto* parent = object_field(root, L"AttachParent");
        auto* detach = function(L"/Script/Engine.Actor:K2_DetachFromActor", 3, 3);
        if (!detach || !player->IsA(static_cast<UClass*>(detach->GetOuterPrivate()))) return false;
        std::array<std::uint8_t, 3> rules{}; // EDetachmentRule::KeepWorld on all three axes.
        for (auto* name : {L"LocationRule", L"RotationRule", L"ScaleRule"}) {
            auto* field = scalar(detach, name, L"EnumProperty", 1, detach->GetParmsSize());
            if (!field) return false;
            *field->ContainerPtrToValuePtr<std::uint8_t>(rules.data()) = 1;
        }
        if (attach) {
            auto* mesh = object_field(bird, L"Mesh");
            if (!mesh) mesh = object_field(bird, L"SkeletalMeshComponent");
            if (parent || !mesh || !attach_part(root, mesh, {}, true)) return false;
            mount_ = EffectIdentity(mesh);
            return true;
        }
        if (parent) {
            if (!mount_.matches(parent)) return false;
            player->ProcessEvent(detach, rules.data());
            if (object_field(root, L"AttachParent")) return false;
        }
        // A banked carrier can be removed between ticks. Level the free capsule before falling.
        return player->K2_SetActorRotation({0.0f, actor_pose(player).yaw, 0.0f}, false);
    }

    /// Stop only our own montage, even for stock assets without a weak serial.
    static void stop_montage(UObject* graph, EffectIdentity& track) {
        const auto owned = std::exchange(track, {});
        if (!owned.address || !usable(graph)) return;
        auto* montage = animation_object(graph, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
        if (!usable(montage) || !owned.matches(montage)) return;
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
    /// A failed first frame must not leave a half-acquired movement or AI lock behind.
    bool try_follow(AActor* victim, AActor* bird, ULONGLONG now, AActor* local_player) {
        const bool attached = has_victim();
        if (follow(victim, bird, now, local_player)) return true;
        if (!attached && has_victim()) release_victim();
        return false;
    }

    /// Sweeps the local captive capsule under the feet so the real avatar's native tick sees the climb.
    bool follow(AActor* victim, AActor* bird, ULONGLONG now, AActor* local_player) {
        if (!usable(victim) || !usable(bird) || !usable(victim->GetWorld()) || bird->GetWorld() != victim->GetWorld() ||
            !usable(local_player) || local_player->GetWorld() != victim->GetWorld() ||
            native_float(victim, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) <= 0) return false;
        const bool owned_companion = victim != local_player;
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
        auto* capsule = object_field(victim, L"CapsuleComponent");
        if (first) {
            if (!capsule || object_field(capsule, L"AttachParent")) return false;
            if (*mode < 1 || *mode > 3) return false; // Walking, nav-walking, or already in free fall.
            const auto height = native_float(capsule, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
            if (!height || *height <= 0 || *height > 200) return false;
            half_height_ = *height;
        }
        Pose grip{(feet[0].x + feet[1].x) * 0.5f, (feet[0].y + feet[1].y) * 0.5f,
                  (feet[0].z + feet[1].z) * 0.5f - half_height_ + 12.0f};
        if (first) {
            // A reliable grip can arrive before the remote bird's interpolated pose catches up.
            // Check the gap before touching the character so the next frame can safely retry.
            if (!finite(grip) || loot_distance_squared(grip, prior) > 350.0f * 350.0f) return false;
            const auto ignores = EnemyGuestTargetLease::ignores_target(capsule, bird);
            if (!ignores) return false;
            pickup_pose_ = prior;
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
            // A remote bird is a moving mesh. Give the exact owned Party pawn the same
            // KeepWorld parent as a mounted player, without replacing an existing attachment.
            if (!player_mount(victim, bird, true)) {
                // A failed attachment never lifted the pawn. Restore the prior movement mode.
                if (movement_mode(movement, *mode) == *mode) locked_movement_ = false;
                return false;
            }
            if (owned_companion) {
                companion_owner_ignore_.acquire(victim, local_player);
                curse_layer_ = bird_curse_layer(local_player); // Only supporters lack the native ascent gauge.
            }
            if (owned_companion || !cursing(victim)) start_victim_pose(victim, owned_companion && carried_reg(victim));
        } else if (captive_.Get() != victim || carried_by_.Get() != bird || held_movement_.Get() != movement ||
                   now >= victim_end_) {
            return false;
        } else if (*mode != 0) {
            if (!locked_movement_ || !bird_relock_movement(owned_companion, relocks_, *mode, now - pickup_at_) ||
                movement_mode(movement, std::uint8_t{0}) != 0) return false;
            ++relocks_;
        }
        auto* parent = object_field(capsule, L"AttachParent");
        if (!parent || !mount_.matches(parent)) return false;
        grip = bird_closing_grip(pickup_pose_, grip, now - pickup_at_);
        if (!finite(grip) || loot_distance_squared(grip, prior) > 350.0f * 350.0f) return false;
        if (!owned_companion && caught_pose_.address && cursing(victim)) stop_victim_pose(victim);
        if (companion_symptom_.spawned && now >= symptom_end_) stop_remote_effect(companion_symptom_);
        {
            FHitResult hit{};
            // Follow the talons and yaw without inheriting the remote bird's pitch or roll.
            victim->K2_SetActorLocationAndRotation({grip.x, grip.y, grip.z}, {0.0f, prior.yaw, 0.0f}, true, hit, false);
            const Pose actual = actor_pose(victim);
            const bool exposed = curse_layer_ && finite(actual) && bird_reaches_curse_height(
                pickup_pose_.z, actual.z, curse_layer_->gauge_max, curse_layer_->accumulation);
            if (owned_companion && exposed && !symptom_end_ &&
                !bird_curse_flag(local_player, L"/Script/MadeInAbyss.MIAPlayerBase:IsInSafeHouse").value_or(true)) {
                symptom_end_ = now + 500; // First timed burst in the stock airborne curse animation.
                apply_bird_companion_curse(victim, local_player, *curse_layer_, companion_symptom_);
                if (captive_.Get() != victim || !usable(victim)) return false;
            }
            const float gap = loot_distance_squared(actual, grip);
            if (gap > 8.0f * 8.0f) {
                if (!blocked_since_) blocked_since_ = now;
                return gap <= half_height_ * half_height_ && now - blocked_since_ < 200;
            }
        }
        blocked_since_ = 0;
        return true;
    }

    /// Restores only owned collision ignores and lets CharacterMovement begin its native fall.
    void release_victim() {
        auto* victim = static_cast<AActor*>(captive_.Get());
        auto* bird = static_cast<AActor*>(carried_by_.Get());
        captive_ = carried_by_ = FWeakObjectPtr{};
        victim_end_ = blocked_since_ = 0;
        relocks_ = 0;
        companion_owner_ignore_.clear();
        curse_layer_.reset();
        if (companion_symptom_.spawned) stop_remote_effect(companion_symptom_);
        symptom_end_ = 0;
        if (mount_.address && usable(victim) && object_field(victim, L"RootComponent") == victim_capsule_.Get())
            player_mount(victim, nullptr, false);
        mount_ = {};
        stop_victim_pose(victim);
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
