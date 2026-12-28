    // Pawn movement and weapon queries are different collision channels. Take
    // the movement envelope from the simulated pawn, never from render bounds.
    using Blocker = RemotePlayerCollision;
    static std::optional<EnemyMovement> sample_movement(AActor* actor, Pose mesh) {
        auto* capsule = Blocker::capsule(actor, L"CapsuleComponent");
        auto* body = object_field(actor, L"Mesh");
        if (!capsule || !body || !finite(mesh)) return {};
        const auto blocks = [&](UObject* part) {
            const auto mode = Blocker::get_enum(part, L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled");
            return actor->GetActorEnableCollision() && (mode == 1 || mode == 3) &&
                   Blocker::player_response(part) == Blocker::Block;
        };
        EnemyMovement shape;
        shape.mesh_blocks = blocks(body);
        if (!blocks(capsule)) return shape;
        const auto size = Blocker::dimensions(capsule, true);
        const auto center = actor_pose(actor);
        if (!size || !finite(center) || loot_distance_squared(center, mesh) > 1200.f * 1200.f) return shape;
        const float dx = center.x - mesh.x, dy = center.y - mesh.y;
        const auto a = mesh.yaw * DegreesToRadians;
        const auto cm = [](float value) { return static_cast<std::int16_t>(std::lround(value)); };
        shape.radius = static_cast<std::uint16_t>(cm(size->radius));
        shape.half = static_cast<std::uint16_t>(cm(size->half_height));
        shape.offset = {cm(dx*std::cos(a)+dy*std::sin(a)), cm(dy*std::cos(a)-dx*std::sin(a)), cm(center.z-mesh.z)};
        return shape.valid() ? std::optional{shape} : std::nullopt;
    }

    static void retire_blocker(Replica& r) {
        if (auto* actor = static_cast<AActor*>(r.movement_blocker.Get()); usable(actor)) {
            actor->SetActorEnableCollision(false);
            actor->K2_DestroyActor();
        }
        r.movement_blocker = FWeakObjectPtr{};
    }

    // Move only the local walking pawn, with the engine sweep, when a newly
    // received body lands across it. Never push through walls or off a ledge.
    static bool separate_player(AActor* player, Pose local, Pose center, const EnemyMovement& shape) {
        auto* move = object_field(player, L"CharacterMovement");
        if (!move || !native_bool(move, L"/Script/Engine.NavMovementComponent:IsMovingOnGround")) return false;
        const auto size = Blocker::dimensions(Blocker::capsule(player,L"CapsuleComponent"));
        if (!size) return false;
        const auto vertical = std::max(0.f, std::abs(center.z-local.z) -
            (shape.half - shape.radius + size->half_height - size->radius));
        const auto radius = shape.radius + size->radius;
        const auto dx = local.x-center.x, dy = local.y-center.y;
        const float horizontal = std::hypot(dx,dy);
        if (vertical >= radius || std::hypot(horizontal,vertical) >= radius - 1.f) return false;
        const float correction = std::min(24.f, std::sqrt(radius*radius-vertical*vertical)-horizontal+1.f);
        const float yaw = horizontal > .01f ? std::atan2(dy,dx) : local.yaw*DegreesToRadians + 3.14159265f;
        Pose next = local;
        next.x += std::cos(yaw)*correction;
        next.y += std::sin(yaw)*correction;
        if (!recovery_floor(player,next)) return false;
        FHitResult hit{};
        return player->K2_SetActorLocationAndRotation({next.x,next.y,next.z},{0.f,next.yaw,0.f},true,hit,false);
    }

    void movement_contacts(AActor* player, const Pose& local, bool walking, ULONGLONG now, ReplicaBudget& budget) {
        bool shifted{};
        for (auto& [id, r] : replicas_) {
            const auto* shape = r.presentation && r.presentation->movement ? &*r.presentation->movement : nullptr;
            auto* body = static_cast<AActor*>(r.actor.Get());
            if (!shape || !shape->radius || r.suspended_collision || r.health.current <= 0.f ||
                !usable(body) || body->GetWorld() != player->GetWorld() || !body->GetActorEnableCollision() ||
                r.mesh == DeepOzenMesh || r.mesh == StockCorpseWeeperMesh) {
                if (r.movement_blocker.Get()) retire_blocker(r);
                continue;
            }
            const auto& offset = shape->offset;
            const auto center = aligned(r.pose,{float(offset[0]),float(offset[1]),float(offset[2])});
            const auto gap = loot_distance_squared(center, local);
            auto* blocker = static_cast<AActor*>(r.movement_blocker.Get());
            const float range = (blocker ? 1200.f : 900.f) + shape->half;
            if (gap > range*range) {
                if (blocker) retire_blocker(r);
                continue;
            }
            if (!usable(blocker)) {
                if (now < r.next_blocker || !budget.take(ReplicaBudget::pickup)) continue;
                r.next_blocker = now + 1000;
                auto* type = static_cast<UClass*>(find(L"/Script/Engine.TriggerCapsule"));
                if (!usable(type)) continue;
                blocker = spawn_actor(player->GetWorld(), type, center, true);
                if (!usable(blocker)) continue;
                blocker->SetActorHiddenInGame(true);
                blocker->SetActorTickEnabled(false);
                auto* capsule = Blocker::capsule(blocker,L"CollisionComponent");
                constexpr std::uint8_t Pawn = 2;
                if (!capsule || !make_movable(capsule) ||
                    !Blocker::configure(capsule, {float(shape->radius), float(shape->half)}, Pawn) || !renew(blocker)) {
                    blocker->K2_DestroyActor();
                    continue;
                }
                r.movement_blocker = blocker;
                if (r.movement_blocker.Get() != blocker) { blocker->K2_DestroyActor(); continue; }
                blocker->SetActorEnableCollision(true);
                r.blocker_pose = center;
            } else if (loot_distance_squared(center, r.blocker_pose) > .01f) {
                if (!set_pose(blocker, center)) {
                    retire_blocker(r);
                    continue;
                }
                r.blocker_pose = center;
            }
            // Most grounded contacts are already tangent. Reject distant
            // candidates before querying movement or performing a floor sweep.
            const auto threshold = shape->radius + 100.f;
            if (!shifted && walking && std::abs(center.z-local.z)<shape->half+200.f &&
                std::hypot(center.x-local.x,center.y-local.y) < threshold)
                shifted = separate_player(player,local,center,*shape);
        }
    }
