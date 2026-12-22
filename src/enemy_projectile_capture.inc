/// Capture and playback share a local table. Only the numeric kind goes on the wire.
struct StockProjectileVisual {
    StockProjectileKind kind;
    const wchar_t* actor;
    std::string_view flight, impact, vanish;
};

// BP_1290Bullet7 starts all three Cascade systems together. Its timelines run hit checks only.
struct LightEaterRingLayer {
    const wchar_t* component;
    std::string_view asset;
    float height;
};
constexpr LightEaterRingLayer LightEaterRing[] = {
    {L"ParticleSystem1", "/Game/MadeInAbyss/Effects/Enemy/1290/PS_Ene1290_Attack7_01.PS_Ene1290_Attack7_01", 80.f},
    {L"ParticleSystem2", "/Game/MadeInAbyss/Effects/Enemy/1290/PS_Ene1290_Attack7_02.PS_Ene1290_Attack7_02", 170.f},
    {L"ParticleSystem3", "/Game/MadeInAbyss/Effects/Enemy/1290/PS_Ene1290_Attack7_03.PS_Ene1290_Attack7_03", 135.f}
};

constexpr StockProjectileVisual StockProjectileVisuals[] = {
    {StockProjectileKind::light_eater_spread,
     L"/Game/MadeInAbyss/Enemies/1290Kujaku/AI/BP_1290Bullet1.BP_1290Bullet1_C",
     "/Game/MadeInAbyss/Effects/Enemy/1290/PS_Ene1290_Attack_5_6.PS_Ene1290_Attack_5_6", {}, {}},
    {StockProjectileKind::light_eater_homing,
     L"/Game/MadeInAbyss/Enemies/1290Kujaku/AI/BP_1290Bullet2.BP_1290Bullet2_C",
     "/Game/MadeInAbyss/Effects/Enemy/1290/PS_Ene1290_Attack1.PS_Ene1290_Attack1", {}, {}},
    {StockProjectileKind::light_eater_ring,
     L"/Game/MadeInAbyss/Enemies/1290Kujaku/AI/BP_1290Bullet7.BP_1290Bullet7_C",
     LightEaterRing[0].asset, {}, {}},
    {StockProjectileKind::inbyo_throw,
     L"/Game/MadeInAbyss/Enemies/1080Inbyou/AI/BP_1080_Bullet.BP_1080_Bullet_C",
     "/Game/MadeInAbyss/Effects/Enemy/1080/PS_Ene1080_Throw.PS_Ene1080_Throw", {}, {}},
    {StockProjectileKind::vine_seed,
     L"/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/Blueprints/BP_Ene1370_Bullet.BP_Ene1370_Bullet_C",
     "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1370_Seed.PS_Ene1370_Seed",
     "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1370_Landing.PS_Ene1370_Landing",
     "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1370_Unexploded.PS_Ene1370_Unexploded"},
    {StockProjectileKind::akatsutsuso_seed,
     L"/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/Blueprints/BP_Ene1380_Bullet.BP_Ene1380_Bullet_C",
     "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1380_Seed.PS_Ene1380_Seed",
     "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1380_Landing.PS_Ene1380_Landing",
     "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1380_Unexploded.PS_Ene1380_Unexploded"},
    {StockProjectileKind::aotsutsuso_seed,
     L"/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/Blueprints/BP_Ene1390_Bullet.BP_Ene1390_Bullet_C",
     "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1390_Seed.PS_Ene1390_Seed",
     "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1390_Landing.PS_Ene1390_Landing",
     "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1390_Unexploded.PS_Ene1390_Unexploded"},
    {StockProjectileKind::croaker_bubble,
     L"/Game/MadeInAbyss/Enemies/1190Frog/Blueprints/BP_Ene1190_Sputum.BP_Ene1190_Sputum_C",
     "/Game/MadeInAbyss/Effects/Enemy/1190/PS_Ene1190_SputumLoop.PS_Ene1190_SputumLoop",
     "/Game/MadeInAbyss/Effects/Enemy/1190/PS_Ene1190_SputumHit.PS_Ene1190_SputumHit",
     "/Game/MadeInAbyss/Effects/Enemy/1190/PS_Ene1090_Sputum.PS_Ene1090_Sputum"},
    {StockProjectileKind::tidal_ice,
     L"/Game/MadeInAbyss/Enemies/1310LeafySeadragon/Blueprints/BP_Ene1310_IceBlock.BP_Ene1310_IceBlock_C",
     "/Game/MadeInAbyss/Effects/Enemy/1310/PS_Ene1310_Attack1_IceBlock.PS_Ene1310_Attack1_IceBlock",
     "/Game/MadeInAbyss/Effects/Enemy/1310/PS_Ene1310_Attack1_IceBlock_Hit.PS_Ene1310_Attack1_IceBlock_Hit",
     "/Game/MadeInAbyss/Effects/Enemy/1310/PS_Ene1310_Attack1_IceBlock_Time_Out.PS_Ene1310_Attack1_IceBlock_Time_Out"},
    {StockProjectileKind::silkfang_strand,
     L"/Game/MadeInAbyss/Enemies/1070Gokouge/Blueprints/BP_Ene1070_String.BP_Ene1070_String_C",
     "/Game/MadeInAbyss/Effects/Enemy/1070/PS_Ene1070_String.PS_Ene1070_String",
     {}, {}}
};

constexpr const StockProjectileVisual* projectile_visual(StockProjectileKind kind) {
    for (const auto& visual : StockProjectileVisuals) if (visual.kind == kind) return &visual;
    return nullptr;
}

/// Observe stock flights and beams on the map owner. Collision and damage stay native.
class EnemyProjectileCapture {
    static constexpr auto BulletBase = L"/Game/MadeInAbyss/Core/Projectiles/BP_BulletBase.BP_BulletBase_C";
    static constexpr ULONGLONG InitWindow = 150; // Deferred spawn callers may finish initialization after BeginPlay.
    static constexpr ULONGLONG StopGrace = 500; // Retain the native identity through any end-of-flight callback.
    static constexpr std::size_t MaxStrands = 12; // Stock Silkfang maximum; leaves space for short seed flights.

    /// One bounded observation, owned by the gameplay thread for the current host map.
    struct Record {
        FWeakObjectPtr actor; // Weak identity detects real actor destruction and prevents slot reuse.
        StockProjectileKind kind{}; // Selects the exact native observation and display.
        ULONGLONG observed{}; // Receipt time, then the latest homing sample time.
        ULONGLONG expires{}; // Safety deadline for an actor whose stock end event was missed.
        std::optional<StockProjectileSpawn> launch; // Native launch ID and most recently published motion.
        std::optional<StockProjectileStop> end; // Exact stock phase, captured before native actor destruction completes.
        std::array<float, 3> position{}; // Last known world position for quiet cleanup.
    };

    std::vector<Record> records_; // Limited to the wire's shared stock projectile count.
    std::uint32_t next_id_{}; // IDs follow publication order across map and host role changes.

    /// Restricts capture to the authored host encounter that created this actor.
    static bool stock_owner(AActor* actor, StockProjectileKind kind) {
        auto* world = actor->GetWorld();
        auto* owner = object_field(actor, L"Owner");
        auto* instigator = object_field(actor, L"Instigator");
        if (!owner || (instigator && owner != instigator)) return false;
        const auto type = owner->GetClassPrivate()->GetPathName();
        if (kind == StockProjectileKind::light_eater_spread || kind == StockProjectileKind::light_eater_homing ||
            kind == StockProjectileKind::light_eater_ring) {
            // SpawnProjectile supplies Owner. Both direct deferred spawns also set Instigator.
            return type == L"/Game/MadeInAbyss/Enemies/1290Kujaku/AI/BP_1290Kujaku.BP_1290Kujaku_C" &&
                   (kind == StockProjectileKind::light_eater_spread || instigator == owner) &&
                   ordinary_enemy(static_cast<AActor*>(owner), world) && enemy_has_no_qte(static_cast<AActor*>(owner));
        }
        if (kind == StockProjectileKind::croaker_bubble) {
            return type.starts_with(L"/Game/MadeInAbyss/Enemies/1190Frog/AI/") &&
                   ordinary_enemy(static_cast<AActor*>(owner), world) && enemy_has_no_qte(static_cast<AActor*>(owner));
        }
        if (kind == StockProjectileKind::tidal_ice) {
            return type == TidalFreezerClass &&
                   object_field(actor, L"RefEnemy") == owner && ordinary_enemy(static_cast<AActor*>(owner), world) &&
                   enemy_has_no_qte(static_cast<AActor*>(owner));
        }
        if (kind == StockProjectileKind::silkfang_strand) {
            return type == SilkfangClass && view_only_silkfang(static_cast<AActor*>(owner), world);
        }
        // Read the class supplied to the native SpawnProjectile call. The red and
        // blue plants override this property while sharing their parent's behavior.
        const bool arc = kind == StockProjectileKind::inbyo_throw;
        if (arc) {
            if (type != L"/Game/MadeInAbyss/Enemies/1080Inbyou/AI/BP_1080Inbyou.BP_1080Inbyou_C" ||
                owner != instigator || !enemy_has_no_qte(static_cast<AActor*>(owner))) return false;
        } else {
            auto* plant = static_cast<UClass*>(find(
                L"/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/AI/BP_1370Houdai.BP_1370Houdai_C"));
            if (!usable(plant) || !owner->IsA(plant)) return false;
        }
        auto* bullet = scalar(owner, arc ? L"BulletActorClass" : L"BulletActor", L"ClassProperty", sizeof(UClass*),
                              owner->GetClassPrivate()->GetPropertiesSize());
        return bullet && *bullet->ContainerPtrToValuePtr<UClass*>(owner) == actor->GetClassPrivate() &&
               ordinary_enemy(static_cast<AActor*>(owner), world);
    }

    /// Identifies the exact native effect component before borrowing its world transform.
    static UObject* effect_component(UObject* actor, std::string_view expected, const wchar_t* field = L"ParticleSystem") {
        auto* component = object_field(actor, field);
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystemComponent"));
        auto* asset = object_field(component, L"Template");
        if (!usable(type) || !component || !component->IsA(type) || !asset) return nullptr;
        return std::ranges::equal(asset->GetPathName(), expected) ? component : nullptr;
    }

    /// Uses the sphere position that stock HitBullet and VanishBullet use for their bursts.
    static std::optional<std::array<float, 3>> terminal_position(UObject* actor) {
        auto* sphere = object_field(actor, L"Sphere");
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.SphereComponent"));
        std::array<float, 3> point{};
        if (!sphere || !usable(type) || !sphere->IsA(type) ||
            !components(sphere, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point)) return std::nullopt;
        return point;
    }

    /// Measures the current visual origin and stock movement, also honoring the authored range limit.
    static std::optional<StockProjectileSpawn> capture_flight(AActor* actor, StockProjectileKind kind) {
        auto* movement = object_field(actor, L"ProjectileMovement");
        auto* type = find(L"/Script/Engine.ProjectileMovementComponent");
        if (!movement || movement->GetClassPrivate() != type) return std::nullopt;
        const auto motion = AnimRow{movement->GetClassPrivate(), movement};
        const auto gravity = animation_field<float>(motion, L"ProjectileGravityScale", L"FloatProperty");
        const auto velocity = animation_field<std::array<float, 3>>(motion, L"Velocity", L"StructProperty");
        const bool inbyo = kind == StockProjectileKind::inbyo_throw;
        const bool spread = kind == StockProjectileKind::light_eater_spread;
        const bool homing = kind == StockProjectileKind::light_eater_homing;
        if (!gravity || *gravity != (inbyo ? 1.0f : spread ? 0.1f : 0.0f) || !velocity) return std::nullopt;
        const auto speed = std::hypot((*velocity)[0], (*velocity)[1], (*velocity)[2]);
        if (!std::isfinite(speed) || speed <= 0.0f) return std::nullopt;

        const auto flight = AnimRow{actor->GetClassPrivate(), actor};
        const bool direct = kind == StockProjectileKind::croaker_bubble || kind == StockProjectileKind::tidal_ice;
        const auto duration = animation_field<float>(flight, direct ? L"Lifetime" : L"LifeTime", L"FloatProperty");
        const auto elapsed = kind == StockProjectileKind::croaker_bubble ? std::optional{0.f} :
            animation_field<float>(flight, direct ? L"CurrentLifetime" : L"StartTime", L"FloatProperty");
        const auto range = animation_field<float>(flight, direct ? L"MaxRange" : L"LifeRange", L"FloatProperty");
        const auto origin = animation_field<std::array<float, 3>>(flight, L"StartLocation", L"StructProperty");
        const auto* visual = projectile_visual(kind);
        auto* emitter = visual ? effect_component(actor, visual->flight) : nullptr;
        std::array<float, 3> point{};
        if (!duration || !elapsed || !range || !origin || !emitter ||
            !components(emitter, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point) ||
            !std::isfinite(*duration) ||
            !std::isfinite(*elapsed) || !std::isfinite(*range) || *elapsed < 0.0f ||
            (homing ? *range != 0.0f : *range <= 0.0f)) return std::nullopt;
        const auto location = actor_pose(actor);
        const auto traveled = std::hypot(location.x - (*origin)[0], location.y - (*origin)[1], location.z - (*origin)[2]);
        if (!std::isfinite(traveled) || (*range > 0.f && traveled >= *range)) return std::nullopt;
        float gravity_z = 0.f;
        float seconds = *duration - *elapsed;
        if (stock_projectile_arc(kind)) {
            // Inbyo assigns its throw velocity after BeginPlay. The first movement
            // update may be a vertical drop, even if the spawn vector was horizontal.
            if ((inbyo && (*elapsed <= 0.f || speed > InbyoMaxSpeed + 0.01f)) ||
                animation_field<float>(motion, L"MaxSpeed", L"FloatProperty") != (spread ? 0.f : InbyoMaxSpeed) ||
                enemy_flag(movement, L"bIsHomingProjectile") != false) return std::nullopt;
            gravity_z = native_float(movement, L"/Script/Engine.MovementComponent:GetGravityZ").value_or(0.f);
            if (!(gravity_z < 0.f && gravity_z >= -10000.f)) return std::nullopt;
            // Range along an arc is nonlinear. The native stop owns the endpoint.
        } else if (homing) {
            // BP_BulletBase treats a zero LifeRange as unlimited. The host supplies turns.
            if (animation_field<float>(motion, L"MaxSpeed", L"FloatProperty") != 1200.f || speed > 1200.01f)
                return std::nullopt;
        } else {
            seconds = std::min(seconds, (*range - traveled) / speed);
        }
        const auto remaining = 1000.f * seconds;
        Pose pose{point[0], point[1], point[2], location.yaw,
                  {(*velocity)[0], (*velocity)[1], (*velocity)[2]}};
        if (!finite(pose) || !std::isfinite(remaining) || remaining <= 0.0f) return std::nullopt;
        const float limit = stock_flight_limit(kind);
        const auto ms = static_cast<std::uint16_t>(std::clamp(std::ceil(remaining), 1.f, limit));
        return StockProjectileSpawn{0, kind, pose, ms, 0.f, gravity_z};
    }

    /// ProjectileMovement sweeps only the root. The ice block's blocking child capsule
    /// catches a moving local pawn, but a pose-driven visitor never sweeps back into it.
    /// Let the native ReceiveHit resolve player contacts without changing terrain responses.
    static void sweep_ice(AActor* actor) {
        using Collision = RemotePlayerCollision;
        auto* sphere = object_field(actor, L"Sphere");
        if (!sphere || sphere->GetOuterPrivate() != actor || sphere != object_field(actor, L"RootComponent") ||
            sphere != object_field(object_field(actor, L"ProjectileMovement"), L"UpdatedComponent") ||
            Collision::get_enum(sphere, L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled") != 0 ||
            !Collision::set_enum(sphere, L"/Script/Engine.PrimitiveComponent:SetCollisionResponseToAllChannels",
                                 L"NewResponse", Collision::Ignore) ||
            Collision::player_response(sphere, Collision::Block) != Collision::Block) return;
        Collision::set_enum(sphere, L"/Script/Engine.PrimitiveComponent:SetCollisionEnabled", L"NewType", Collision::QueryOnly);
    }

    /// Sample the native actor after both helper and direct deferred spawns finish.
    static std::optional<StockProjectileSpawn> capture(AActor* actor, StockProjectileKind kind) {
        if (!stock_owner(actor, kind)) return std::nullopt;
        if (kind == StockProjectileKind::light_eater_ring) {
            for (const auto& layer : LightEaterRing) {
                auto* emitter = effect_component(actor, layer.asset, layer.component);
                if (!emitter || emitter->GetOuterPrivate() != actor) return std::nullopt;
            }
            const auto pose = actor_pose(actor);
            if (!finite(pose)) return std::nullopt;
            return StockProjectileSpawn{0, kind, pose, stock_flight_limit(kind)};
        }
        // A visitor can regain a combat pawn while a previously launched block is in flight.
        if (kind == StockProjectileKind::tidal_ice) sweep_ice(actor);
        if (kind != StockProjectileKind::silkfang_strand) return capture_flight(actor, kind);
        auto* emitter = effect_component(actor, projectile_visual(StockProjectileKind::silkfang_strand)->flight);
        std::array<float, 3> point{}, rotation{};
        const auto remaining = animation_field<float>({actor->GetClassPrivate(), actor}, L"TimeRemaining", L"FloatProperty");
        if (!emitter || !remaining || !std::isfinite(*remaining) || *remaining <= 0.0f ||
            !components(emitter, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point) ||
            !components(emitter, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", rotation)) return std::nullopt;
        const Pose pose{point[0], point[1], point[2], rotation[1]};
        if (!finite(pose) || !std::isfinite(rotation[0])) return std::nullopt;
        const auto ms = std::clamp(std::ceil(*remaining * 1000.0f), 1.0f, static_cast<float>(MaxStockStrandLifetimeMs));
        return StockProjectileSpawn{0, kind, pose, static_cast<std::uint16_t>(ms), rotation[0]};
    }

public:
    /// Queues only the exact stock projectile class observed after native BeginPlay.
    void observe(AActor* actor) {
        if (records_.size() >= MaxStockProjectiles || !usable(actor)) return;
        const auto type = actor->GetClassPrivate()->GetPathName();
        const auto* visual = std::ranges::find(StockProjectileVisuals, type, &StockProjectileVisual::actor);
        if (visual == std::end(StockProjectileVisuals) ||
            std::any_of(records_.begin(), records_.end(), [actor](const Record& row) { return row.actor.Get() == actor; })) return;
        const auto kind = visual->kind;
        if (kind == StockProjectileKind::silkfang_strand &&
            std::count_if(records_.begin(), records_.end(), [](const Record& row) {
                return row.kind == StockProjectileKind::silkfang_strand;
            }) >= static_cast<std::ptrdiff_t>(MaxStrands)) return;
        const auto identity = enemy_identity(actor);
        if (identity.Get() != actor) return;
        const auto now = game_time_ms();
        const auto launch = capture(actor, kind);
        const auto position = launch ? launch->pose : actor_pose(actor);
        const auto limit = stock_flight_limit(kind);
        records_.push_back({identity, kind, now, now + limit + StopGrace, launch,
                            std::nullopt, {position.x, position.y, position.z}});
    }

    /// Bubbles and ice blocks disable collision on contact before their actors are destroyed.
    void observe_end(UObject* object, UFunction* event, void* frame) {
        static const FName destroyed(L"ReceiveDestroyed", FNAME_Add);
        static const FName hit_event(L"ReceiveHit", FNAME_Add);
        if (records_.empty() || !event || !object) return;
        const auto row = std::find_if(records_.begin(), records_.end(), [object](const Record& record) {
            return record.actor.Get() == object;
        });
        if (row == records_.end() || row->end || !usable(object)) return;
        if (event->GetNamePrivate() == hit_event) {
            if (!frame || (row->kind != StockProjectileKind::croaker_bubble && row->kind != StockProjectileKind::tidal_ice) ||
                event->GetOuterPrivate() != find(projectile_visual(row->kind)->actor) ||
                static_cast<AActor*>(object)->GetActorEnableCollision()) return;
            auto* point = scalar(event, L"HitLocation", L"StructProperty", sizeof(row->position), event->GetParmsSize());
            if (point) row->position = *point->ContainerPtrToValuePtr<std::array<float, 3>>(frame);
            row->end = StockProjectileStop{0, StockProjectileEnd::impact, row->position};
            return;
        }
        if (event->GetNamePrivate() != destroyed || event->GetNumParms() != 0) return;
        if (row->kind == StockProjectileKind::silkfang_strand) {
            if (event->GetOuterPrivate() == find(projectile_visual(StockProjectileKind::silkfang_strand)->actor)) {
                row->end = StockProjectileStop{0, StockProjectileEnd::remove, row->position};
            }
            return;
        }
        if (event->GetOuterPrivate() != find(BulletBase)) return;
        const auto hit = enemy_flag(object, L"IsHit");
        const auto vanish = enemy_flag(object, L"IsVanish");
        const auto kind = hit.value_or(false) ? StockProjectileEnd::impact :
                          vanish.value_or(false) ? StockProjectileEnd::vanish : StockProjectileEnd::remove;
        row->end = StockProjectileStop{0, kind, terminal_position(object).value_or(row->position)};
    }

    /// Publish one launch and one terminal state per actor, with bounded corrections for homing.
    template <class Spawn, class Stop>
    void tick(UWorld* world, ULONGLONG now, Spawn spawn, Stop stop) {
        for (auto row = records_.begin(); row != records_.end();) {
            auto* actor = static_cast<AActor*>(row->actor.Get());
            const bool alive = usable(actor) && actor->GetWorld() == world;
            if (!row->launch && alive && !row->end) row->launch = capture(actor, row->kind);
            if (!row->launch) {
                if (!alive || row->end || now >= row->observed + InitWindow) row = records_.erase(row);
                else ++row;
                continue;
            }
            if (!row->launch->id) {
                if (next_id_ == std::numeric_limits<std::uint32_t>::max()) {
                    row = records_.erase(row);
                    continue;
                }
                row->launch->id = ++next_id_;
                const auto& pose = row->launch->pose;
                row->position = {pose.x, pose.y, pose.z};
                spawn(*row->launch);
            }
            if (!row->end && alive && !actor->GetActorEnableCollision() &&
                (row->kind == StockProjectileKind::croaker_bubble || row->kind == StockProjectileKind::tidal_ice)) {
                const auto point = row->kind == StockProjectileKind::tidal_ice ?
                    object_field(actor, L"ParticleSystem") : object_field(actor, L"Sphere");
                std::array<float, 3> location{};
                if (!point || !components(point, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", location))
                    location = row->position;
                row->end = StockProjectileStop{0, StockProjectileEnd::vanish, location};
            }
            if (row->end || !alive || now >= row->expires) {
                auto terminal = row->end.value_or(StockProjectileStop{0, StockProjectileEnd::remove, row->position});
                terminal.id = row->launch->id;
                stop(terminal);
                row = records_.erase(row);
                continue;
            }
            if (row->kind == StockProjectileKind::light_eater_homing && now >= row->observed + 75) {
                row->observed = now;
                if (auto turn = capture_flight(actor, row->kind); turn && turn->lifetime_ms < row->launch->lifetime_ms) {
                    const auto& a = turn->pose.velocity;
                    const auto& b = row->launch->pose.velocity;
                    // Keep straight flight local. Refresh after half a second even on a steady heading.
                    if (std::hypot(a.x - b.x, a.y - b.y, a.z - b.z) > 5.f ||
                        row->launch->lifetime_ms - turn->lifetime_ms >= 500) {
                        turn->id = row->launch->id;
                        row->launch = *turn;
                        turn->kind = StockProjectileKind::light_eater_guidance;
                        spawn(*turn);
                    }
                }
            }
            if (row->kind == StockProjectileKind::silkfang_strand || row->kind == StockProjectileKind::light_eater_ring) {
                ++row;
                continue;
            }
            auto point = actor->K2_GetActorLocation();
            const std::array position{static_cast<float>(point.GetX()), static_cast<float>(point.GetY()), static_cast<float>(point.GetZ())};
            if (std::all_of(position.begin(), position.end(), [](float value) { return std::isfinite(value); })) row->position = position;
            ++row;
        }
    }

    /// Discards observations on leaving the host map; the session clears that map's visuals.
    void clear() { records_.clear(); }
};
