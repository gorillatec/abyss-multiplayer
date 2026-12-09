/// Drives one ordinary Corpse-Weeper and the locally possessed captive using their stock components.
class CorpseWeeperCarry {
    static constexpr auto BirdClass =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C";
    static constexpr auto Strike =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Talons_Attack.AM_1100_Talons_Attack";
    static constexpr auto StrikeClip =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Animations/A_1100_Attack_Talons_Attack.A_1100_Attack_Talons_Attack";
    static constexpr auto Ascent =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/Montages/AM_1100_Move_GoUp.AM_1100_Move_GoUp";
    FWeakObjectPtr bird_, brain_, flight_anim_; ///< Native carrier and AI resources owned by this flight.
    Pose destination_; ///< The ordinary flight controller steers toward this world-space location.
    ULONGLONG flight_end_{}, progress_at_{}, next_grab_{}; ///< Deadlines for release, obstruction, and rearming.
    float progress_z_{}; ///< Last verified ascent on the real enemy pawn.
    FWeakObjectPtr captive_, carried_by_; ///< Actors participating in the local movement override.
    FWeakObjectPtr held_movement_, victim_capsule_, bird_capsule_; ///< Exact native components whose state we own.
    bool ignore_bird_{}, ignore_victim_{}; ///< Only movement-ignore entries actually added by this carry.
    bool locked_movement_{}; ///< The mod successfully put this particular captive into MOVE_None.
    float half_height_{}; ///< Captive's scaled stock capsule half-height.
    float pickup_z_{}; ///< The initial claw closure cannot push a grounded captive into the floor.
    ULONGLONG victim_end_{}; ///< Restores movement if the network release never arrives.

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

    /// Plays the normal ascent montage from this bird's stock HoverAndUp task.
    static void ascent_pose(AActor* bird) {
        auto* montage = find(Ascent);
        auto* call = function(L"/Script/Engine.Character:PlayAnimMontage", 4, 48);
        if (!usable(montage) || !call || !bird->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return;
        auto* asset = scalar(call, L"AnimMontage", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        auto* rate = scalar(call, L"InPlayRate", L"FloatProperty", sizeof(float), call->GetParmsSize());
        if (!asset || !rate) return;
        alignas(16) std::array<std::byte, 48> frame{};
        *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = montage;
        *rate->ContainerPtrToValuePtr<float>(frame.data()) = 1.0f;
        bird->ProcessEvent(call, frame.data());
    }

public:
    /// Distinguishes a late replica at grab start from a carrier disappearing mid-flight.
    bool has_victim() const { return victim_end_ != 0; }

    /// Admits only the attacking talon segment touching a living player's capsule on this map.
    std::optional<PeerId> contact(AActor* bird, AActor* player, PeerId local_id,
                                  const std::vector<RemotePlayer>& peers) const {
        static const FName species(L"BP_1100Nakikabane_C", FNAME_Add);
        if (!usable(bird) || !usable(player) || bird->GetWorld() != player->GetWorld() || bird_.Get() ||
            bird->GetClassPrivate()->GetNamePrivate() != species || game_time_ms() < next_grab_ ||
            bird->GetClassPrivate()->GetPathName() != BirdClass) return {};
        const auto action = capture_action(bird);
        if (!action || !action->montage || !action->sequence || action->montage->GetPathName() != Strike ||
            action->sequence->GetPathName() != StrikeClip) return {};
        std::array<Pose, 2> feet{};
        auto* capsule = object_field(player, L"CapsuleComponent");
        const auto radius = native_float(capsule, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleRadius");
        const auto height = native_float(capsule, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
        if (!radius || !height || *radius <= 0 || *height < *radius || *height > 200 || !talons(bird, feet)) return {};
        std::optional<PeerId> nearest;
        float reach = (*radius + 18.0f) * (*radius + 18.0f); // Include the end of each curled talon.
        const auto consider = [&](PeerId peer, Pose pawn) {
            if (!peer || !finite(pawn)) return;
            for (const auto& claw : feet) {
                const float gap = bird_talon_gap_squared(claw, pawn, *radius, *height);
                if (gap < reach || (!nearest && gap == reach)) { reach = gap; nearest = peer; }
            }
        };
        if (native_float(player, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) > 0)
            consider(local_id, actor_pose(player));
        for (const auto& peer : peers) if (peer.combat_alive) consider(peer.peer, peer.pose);
        return nearest;
    }

    /// Locks only the bird's running combat logic while its stock flight controller climbs.
    bool start_flight(AActor* bird, ULONGLONG now) {
        if (bird_.Get() || !usable(bird) || bird->GetClassPrivate()->GetPathName() != BirdClass) return false;
        auto* controller = object_field(bird, L"Controller");
        auto* brain = object_field(controller, L"BrainComponent");
        auto* anim = animation_object(object_field(bird, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        const GuestEnemyView::Api api;
        if (!brain || !anim || !api.running(brain).value_or(false) || api.paused(brain).value_or(true) ||
            !api.lock.ready(api.library) || !api.unlock.ready(api.library) ||
            animation_object(anim, L"/Script/Engine.AnimInstance:TryGetPawnOwner") != bird) return false;
        const auto start = actor_pose(bird);
        if (!finite(start)) return false;
        destination_ = {start.x + 600 * std::cos(start.yaw * DegreesToRadians),
                        start.y + 600 * std::sin(start.yaw * DegreesToRadians), start.z + 1600};
        bird_ = bird;
        brain_ = brain;
        flight_anim_ = anim;
        api.lock(api.library, anim);
        if (!api.paused(brain).value_or(false) || !steer(bird)) { end_flight(); return false; }
        progress_z_ = start.z;
        progress_at_ = now;
        flight_end_ = now + 8000;
        ascent_pose(bird);
        return true;
    }

    /// Continues a bounded stock ascent, releasing on arrival, loss, or a blocked path.
    bool flight_active(ULONGLONG now) {
        auto* bird = static_cast<AActor*>(bird_.Get());
        if (!usable(bird) || now >= flight_end_ ||
            native_float(bird, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) <= 0) return false;
        const auto at = actor_pose(bird);
        if (!finite(at) || at.z >= destination_.z - 50.0f) return false;
        if (at.z > progress_z_ + 10.0f) { progress_z_ = at.z; progress_at_ = now; }
        return now < progress_at_ + 1200 && steer(bird);
    }

    /// Returns the bird's stock behavior tree to its original control.
    void end_flight() {
        auto* bird = static_cast<AActor*>(bird_.Get());
        auto* anim = flight_anim_.Get();
        auto* brain = brain_.Get();
        bird_ = brain_ = flight_anim_ = FWeakObjectPtr{};
        next_grab_ = game_time_ms() + 1800;
        if (!usable(bird) || !usable(anim) || !usable(brain) ||
            object_field(object_field(bird, L"Controller"), L"BrainComponent") != brain ||
            animation_object(anim, L"/Script/Engine.AnimInstance:TryGetPawnOwner") != bird) return;
        const GuestEnemyView::AiLock unlock{L"/Script/AIModule.AIBlueprintHelperLibrary:UnlockAIResourcesWithAnimation",
                                             L"bUnlockMovement", L"UnlockAILogic"};
        auto* library = find(L"/Script/AIModule.Default__AIBlueprintHelperLibrary");
        if (unlock.ready(library)) unlock(library, anim);
    }

    /// Sweeps the real captive capsule under the feet. The local stock player tick observes the ascent.
    bool follow(AActor* victim, AActor* bird, ULONGLONG now) {
        if (!usable(victim) || !usable(bird) || !usable(victim->GetWorld()) || bird->GetWorld() != victim->GetWorld() ||
            !locally_controlled(object_field(victim, L"Controller"))) return false;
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
            victim_end_ = now + 10000;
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
    }
};
