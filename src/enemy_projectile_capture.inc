/// Reads native enemy seed flights and strands on the host. Collision and damage stay native.
class EnemyProjectileCapture {
    static constexpr auto Seed = L"/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/Blueprints/BP_Ene1370_Bullet.BP_Ene1370_Bullet_C";
    static constexpr auto Strand = L"/Game/MadeInAbyss/Enemies/1070Gokouge/Blueprints/BP_Ene1070_String.BP_Ene1070_String_C";
    static constexpr auto BulletBase = L"/Game/MadeInAbyss/Core/Projectiles/BP_BulletBase.BP_BulletBase_C";
    static constexpr auto SeedEffect = L"/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1370_Seed.PS_Ene1370_Seed";
    static constexpr auto StrandEffect = L"/Game/MadeInAbyss/Effects/Enemy/1070/PS_Ene1070_String.PS_Ene1070_String";
    static constexpr ULONGLONG InitWindow = 150; // Deferred spawn callers may finish initialization after BeginPlay.
    static constexpr ULONGLONG StopGrace = 500; // Retain the native identity through any end-of-flight callback.
    static constexpr std::size_t MaxStrands = 12; // Stock Silkfang maximum; leaves space for short seed flights.

    /// One bounded observation, owned by the gameplay thread for the current host map.
    struct Record {
        FWeakObjectPtr actor; // Weak identity detects real actor destruction and prevents slot reuse.
        StockProjectileKind kind{}; // Selects the exact native observation and display.
        ULONGLONG observed{}; // Receipt time from the bridge's monotonic clock.
        ULONGLONG expires{}; // Safety deadline for an actor whose stock end event was missed.
        std::optional<StockProjectileSpawn> launch; // Held until the next host pump publishes the launch.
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
        if (kind == StockProjectileKind::silkfang_strand) {
            return type == SilkfangClass && view_only_silkfang(static_cast<AActor*>(owner), world);
        }
        return (type == L"/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/AI/BP_1370Houdai.BP_1370Houdai_C" ||
                type == L"/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/AI/BP_1371Houdai.BP_1371Houdai_C") &&
               ordinary_enemy(static_cast<AActor*>(owner), world);
    }

    /// Identifies the exact native effect component before borrowing its world transform.
    static UObject* effect_component(UObject* actor, const wchar_t* expected) {
        auto* component = object_field(actor, L"ParticleSystem");
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystemComponent"));
        auto* asset = object_field(component, L"Template");
        return usable(type) && component && component->IsA(type) && asset && asset->GetPathName() == expected ? component : nullptr;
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
    static std::optional<StockProjectileSpawn> capture_seed(AActor* actor) {
        auto* movement = object_field(actor, L"ProjectileMovement");
        auto* type = find(L"/Script/Engine.ProjectileMovementComponent");
        if (!movement || movement->GetClassPrivate() != type) return std::nullopt;
        const auto motion = AnimRow{movement->GetClassPrivate(), movement};
        const auto gravity = animation_field<float>(motion, L"ProjectileGravityScale", L"FloatProperty");
        const auto velocity = animation_field<std::array<float, 3>>(motion, L"Velocity", L"StructProperty");
        if (!gravity || *gravity != 0.0f || !velocity) return std::nullopt;
        const auto speed = std::hypot((*velocity)[0], (*velocity)[1], (*velocity)[2]);
        if (!std::isfinite(speed) || speed <= 0.0f) return std::nullopt;

        const auto flight = AnimRow{actor->GetClassPrivate(), actor};
        const auto duration = animation_field<float>(flight, L"LifeTime", L"FloatProperty");
        const auto elapsed = animation_field<float>(flight, L"StartTime", L"FloatProperty");
        const auto range = animation_field<float>(flight, L"LifeRange", L"FloatProperty");
        const auto origin = animation_field<std::array<float, 3>>(flight, L"StartLocation", L"StructProperty");
        auto* emitter = effect_component(actor, SeedEffect);
        std::array<float, 3> point{};
        if (!duration || !elapsed || !range || !origin || !emitter ||
            !components(emitter, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point) ||
            !std::isfinite(*duration) ||
            !std::isfinite(*elapsed) || !std::isfinite(*range) || *elapsed < 0.0f || *range <= 0.0f) return std::nullopt;
        const auto location = actor_pose(actor);
        const auto traveled = std::hypot(location.x - (*origin)[0], location.y - (*origin)[1], location.z - (*origin)[2]);
        const auto remaining = 1000.0f * std::min(*duration - *elapsed, (*range - traveled) / speed);
        Pose pose{point[0], point[1], point[2], location.yaw,
                  {(*velocity)[0], (*velocity)[1], (*velocity)[2]}};
        if (!finite(pose) || !std::isfinite(traveled) || !std::isfinite(remaining) || remaining <= 0.0f) return std::nullopt;
        return StockProjectileSpawn{0, StockProjectileKind::vine_seed, pose,
            static_cast<std::uint16_t>(std::clamp(std::ceil(remaining), 1.0f, static_cast<float>(MaxStockProjectileLifetimeMs)))};
    }

    /// Reads the Silkfang trap's static beam transform and remaining stock lifetime.
    static std::optional<StockProjectileSpawn> capture(AActor* actor, StockProjectileKind kind) {
        if (!stock_owner(actor, kind)) return std::nullopt;
        if (kind == StockProjectileKind::vine_seed) return capture_seed(actor);
        auto* emitter = effect_component(actor, StrandEffect);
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
        if ((type != Seed && type != Strand) ||
            std::any_of(records_.begin(), records_.end(), [actor](const Record& row) { return row.actor.Get() == actor; })) return;
        const auto kind = type == Seed ? StockProjectileKind::vine_seed : StockProjectileKind::silkfang_strand;
        if (kind == StockProjectileKind::silkfang_strand &&
            std::count_if(records_.begin(), records_.end(), [](const Record& row) {
                return row.kind == StockProjectileKind::silkfang_strand;
            }) >= static_cast<std::ptrdiff_t>(MaxStrands)) return;
        const auto identity = enemy_identity(actor);
        if (identity.Get() != actor) return;
        const auto now = game_time_ms();
        const auto launch = capture(actor, kind);
        const auto position = launch ? launch->pose : actor_pose(actor);
        const auto limit = kind == StockProjectileKind::vine_seed ? MaxStockProjectileLifetimeMs : MaxStockStrandLifetimeMs;
        records_.push_back({identity, kind, now, now + limit + StopGrace, launch,
                            std::nullopt, {position.x, position.y, position.z}});
    }

    /// Captures the exact result of BP_BulletBase:ReceiveDestroyed after stock classified the end.
    void observe_end(UObject* object, UFunction* event) {
        static const FName destroyed(L"ReceiveDestroyed", FNAME_Add);
        if (records_.empty() || !event || event->GetNamePrivate() != destroyed || !object) return;
        const auto row = std::find_if(records_.begin(), records_.end(), [object](const Record& record) {
            return record.actor.Get() == object;
        });
        if (row == records_.end() || row->end || !usable(object) || event->GetNumParms() != 0) return;
        if (row->kind == StockProjectileKind::silkfang_strand) {
            if (event->GetOuterPrivate() == find(Strand)) row->end = StockProjectileStop{0, StockProjectileEnd::remove, row->position};
            return;
        }
        if (event->GetOuterPrivate() != find(BulletBase)) return;
        const auto hit = enemy_flag(object, L"IsHit");
        const auto vanish = enemy_flag(object, L"IsVanish");
        const auto kind = hit.value_or(false) ? StockProjectileEnd::impact :
                          vanish.value_or(false) ? StockProjectileEnd::vanish : StockProjectileEnd::remove;
        row->end = StockProjectileStop{0, kind, terminal_position(object).value_or(row->position)};
    }

    /// Publishes at most one reliable launch and one terminal state per native projectile.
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
            if (row->end || !alive || now >= row->expires) {
                auto terminal = row->end.value_or(StockProjectileStop{0, StockProjectileEnd::remove, row->position});
                terminal.id = row->launch->id;
                stop(terminal);
                row = records_.erase(row);
                continue;
            }
            if (row->kind == StockProjectileKind::silkfang_strand) { ++row; continue; }
            auto point = actor->K2_GetActorLocation();
            const std::array position{static_cast<float>(point.GetX()), static_cast<float>(point.GetY()), static_cast<float>(point.GetZ())};
            if (std::all_of(position.begin(), position.end(), [](float value) { return std::isfinite(value); })) row->position = position;
            ++row;
        }
    }

    /// Discards observations on leaving the host map; the session clears that map's visuals.
    void clear() { records_.clear(); }
};
