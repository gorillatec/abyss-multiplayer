#include "throw_landing.inc"
#include "timed_item_visual.inc"

// BP_RifleBullet is the cooked parent of both bullet and arrow families.
bool stock_player_projectile(UObject* actor, UObject* player) {
    if (!usable(player) || !usable(actor) || actor->GetWorld() != player->GetWorld() ||
        object_field(actor, L"Owner") != player) return false;
    auto* instigator = object_field(actor, L"Instigator");
    return (!instigator || instigator == player) && menu_ui::is_a(actor,
        L"/Game/MadeInAbyss/Core/Items/Projectile/BP_RifleBullet.BP_RifleBullet_C");
}

/// Only the map owner can register a remote item landing. Ranged replicas are visual only.
class PlayerThrows {
    struct Pellet {
        FWeakObjectPtr actor;
        Velocity velocity;
    };
    struct Flight {
        FWeakObjectPtr actor;
        ULONGLONG started{};
        PlayerThrowEvent launch;
        FWeakObjectPtr source; // The local shooter, or the item linked by BP_OnThrew.
        std::vector<Pellet> extra; // Additional local shotgun actors, in native spawn order.
        std::vector<FWeakObjectPtr> emitters; // Remote shotgun trails only.
        std::uint16_t flying{};
        ULONGLONG segment{}; // Start of the last ballistic arc. Bounces never extend the original lifetime.
        bool bounced{}, stopped{};
        FWeakObjectPtr drop{}; // Exact native item spawned inside a stock stop callback.
        ULONGLONG retry_at{};
        unsigned attempts{};
        bool created{}, owns_world{};
        TimedItemVisual device;
        RemoteEffectSlot trail{};
        bool shot{};
    };
    std::vector<Flight> local_, remote_; // Game-thread weak identities only.
    std::uint32_t serial_{};
    throw_landing::Devices devices_;
    std::mutex mutex_;
    struct Arrival { PlayerThrowEvent event; ULONGLONG received; };
    std::vector<Arrival> incoming_;
    std::vector<PlayerThrowEvent> outgoing_;
    UObject* stopping_{}; // Compared only during the synchronous projectile delegate dispatch.

    static std::uint32_t number(UObject* object, const wchar_t* name) {
        if (!usable(object)) return 0;
        const auto id = animation_field<std::int32_t>({object->GetClassPrivate(), object}, name, L"IntProperty");
        return id && *id > 0 ? static_cast<std::uint32_t>(*id) : 0;
    }

    /// The sphere family stores its stock identity in LureItemID instead of ItemId.
    static std::uint32_t drop_item(UObject* object) {
        const auto id = number(object, L"ItemId");
        if (id || !usable(object)) return id;
        const auto lure = number(object, L"LureItemID");
        if (!lure) return 0;
        const auto name = L"BP_GM_" + std::to_wstring(lure) + L"LightBall";
        return object->GetClassPrivate()->GetPathName() ==
               L"/Game/MadeInAbyss/Placeables/Gimmicks/LightBall/" + name + L"." + name + L"_C" ? lure : 0;
    }

    static UClass* drop_class(AActor* actor) {
        static const FName apple(L"BP_Projectile_3901Apple_C", FNAME_Add);
        if (actor->GetClassPrivate()->GetNamePrivate() == apple)
            return static_cast<UClass*>(find(L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Apple.BP_GM_Apple_C"));
        auto* field = scalar(actor, L"SpawnGimmickClass", L"ClassProperty", sizeof(UClass*),
                             actor->GetClassPrivate()->GetPropertiesSize());
        return field ? *field->ContainerPtrToValuePtr<UClass*>(actor) : nullptr;
    }

    static bool contact(FName name, bool& stop) {
        static const FName bounce(L"BndEvt__ProjectileMovement_K2Node_ComponentBoundEvent_1_OnProjectileBounceDelegate__DelegateSignature", FNAME_Add);
        static const FName finish(L"BndEvt__ProjectileMovement_K2Node_ComponentBoundEvent_0_OnProjectileStopDelegate__DelegateSignature", FNAME_Add);
        stop = name == finish;
        return stop || name == bounce;
    }

    /// Sample the mesh the game actually assigned after the deferred spawn, including food and device variants.
    static bool sample(AActor* player, AActor* actor, UObject* movement, UObject* held, PlayerThrowEvent& event) {
        auto* owner = object_field(actor, L"Owner");
        auto* instigator = object_field(actor, L"Instigator");
        if (instigator != player && owner != player && object_field(owner, L"Owner") != player &&
            object_field(held, L"Owner") != player && object_field(held, L"Instigator") != player &&
            (!held || object_field(holding_manager(player), L"CurrentHoldingItem") != held)) return false;
        auto* mesh = object_field(actor, L"StaticMesh");
        event.skeletal = !mesh;
        if (!mesh) mesh = object_field(actor, L"SkeletalMesh");
        auto* asset = object_field(mesh, event.skeletal ? L"SkeletalMesh" : L"StaticMesh");
        if (!asset || mesh->GetOuterPrivate() != actor) return false;
        auto* drop = drop_class(actor);
        if (usable(drop) && !event.item) event.item = drop_item(drop->GetClassDefaultObject().Get());
        if (!event.item) event.item = number(actor, L"ID");
        if (event.item > 65535) event.item = 0;
        event.mesh = item_name(asset->GetPathName());
        if (!stock_item_mesh(event.mesh)) return false;
        const auto velocity = animation_field<std::array<float, 3>>({movement->GetClassPrivate(), movement},
                                                                   L"Velocity", L"StructProperty");
        const auto gravity = native_float(movement, L"/Script/Engine.MovementComponent:GetGravityZ");
        std::array<float, 3> point{}, angles{}, scale{};
        if (!velocity || !gravity || !std::isfinite(std::hypot((*velocity)[0], (*velocity)[1], (*velocity)[2])) ||
            !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point) ||
            !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", angles) ||
            !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentScale", scale)) return false;
        event.pose = {point[0], point[1], point[2], angles[1], {(*velocity)[0], (*velocity)[1], (*velocity)[2]}};
        event.gravity = *gravity;
        event.pitch = angles[0];
        event.roll = angles[2];
        event.scale = scale[0];
        if (auto* spin = object_field(actor, L"RotatingMovement"))
            event.spin = animation_field<std::array<float, 3>>({spin->GetClassPrivate(), spin},
                                                              L"RotationRate", L"StructProperty").value_or(event.spin);
        return true;
    }

    static Velocity pellet_velocity(Velocity v) {
        // InitialSpeed can exceed MaxSpeed until the first projectile movement tick.
        const auto speed = std::hypot(v.x, v.y, v.z);
        if (!std::isfinite(speed)) return {};
        if (speed <= PelletSpeed) return v;
        const auto scale = PelletSpeed / speed;
        return {v.x * scale, v.y * scale, v.z * scale};
    }

    // Sibling pellets share the first muzzle and mesh. Only their velocities differ.
    static Velocity read_pellet(UObject* actor) {
        auto* movement = object_field(actor, L"ProjectileMovement");
        if (!movement) return {};
        const auto v = animation_field<Velocity>({movement->GetClassPrivate(), movement}, L"Velocity", L"StructProperty");
        return v ? pellet_velocity(*v) : Velocity{};
    }

    static void sample_shot(AActor* player, AActor* actor, UObject* movement, PlayerThrowEvent& launch) {
        if (!movement || !stock_player_projectile(actor, player)) return;
        PlayerThrowEvent event{};
        // ID is filled after FinishSpawning. OwnerId identifies the weapon, never the ammo.
        if (!sample(player, actor, movement, nullptr, event)) return;
        if (!event.item && launch.item == ShotgunAmmo) event.item = ShotgunAmmo;
        if (event.item == ShotgunAmmo) event.pose.velocity = pellet_velocity(event.pose.velocity);
        if (event.pose.velocity == Velocity{} && !launch.mesh.empty()) return;
        // Deferred movement can override velocity after BeginPlay. Keep the verified
        // muzzle origin: a round moving for 50 ms can already be 500 cm away.
        if (!launch.mesh.empty()) {
            event.pose.x = launch.pose.x;
            event.pose.y = launch.pose.y;
            event.pose.z = launch.pose.z;
        }
        launch = std::move(event);
    }

    /// Never spawn an item Blueprint, pickup, overlap trigger or movement component on a viewer.
    static FWeakObjectPtr display(UWorld* world, const PlayerThrowEvent& event) {
        if (!stock_item_mesh(event.mesh)) return {};
        // The light round uses a trail without a visible projectile mesh.
        const bool trail_only = event.item == 3105;
        auto* asset = trail_only ? nullptr : load_typed_asset(event.mesh, event.skeletal ? L"/Script/Engine.SkeletalMesh" : L"/Script/Engine.StaticMesh",
                                       event.skeletal ? L"SkeletalMesh" : L"StaticMesh");
        auto* type = static_cast<UClass*>(find(event.skeletal ? MeshActorClass : L"/Script/Engine.StaticMeshActor"));
        auto* actor = (trail_only || asset) && usable(type) ? spawn_actor(world, type, event.pose, true) : nullptr;
        if (!actor) return {};
        actor->SetActorTickEnabled(false);
        auto* mesh = object_field(actor, event.skeletal ? L"SkeletalMeshComponent" : L"StaticMeshComponent");
        if (mesh && (trail_only ? make_movable(mesh) : event.skeletal ? bind_mesh(mesh, asset) : bind_item_static_mesh(mesh, asset)) &&
            set_visual_scale(mesh, event.scale) && renew(actor)) {
            const auto identity = enemy_identity(actor);
            if (identity.Get() == actor) return identity;
        }
        actor->K2_DestroyActor();
        return {};
    }

    static void trail(Flight& flight, AActor* actor) {
        const auto id = flight.launch.item;
        if (!stock_ammo(id)) return;
        CharacterEffect effect{};
        effect.asset = stock_arrow(id) ? "/Game/MadeInAbyss/Effects/Item/Arrow/Trail/PS_Arrow_Trail.PS_Arrow_Trail"
            : "/Game/MadeInAbyss/Effects/Item/Gun/PS_Bullet_Trail.PS_Bullet_Trail";
        effect.anchor = EffectAnchor::held_item;
        spawn_remote_effect(flight.trail, actor, effect);
    }

    // Shotgun meshes are hidden in stock. Move the actual trail effect with no replica projectiles.
    static void spread_trails(Flight& flight, AActor* player, float age) {
        constexpr auto trail_asset =
            "/Game/MadeInAbyss/Effects/Item/Bullet/Shotgun/PS_Shutgun_Bullet_Trail.PS_Shutgun_Bullet_Trail";
        const auto& event = flight.launch;
        const auto& p = event.pose;
        if (!flight.created) flight.emitters.resize(1 + event.spread.size());
        const EnemyProjectileDisplay::Move move;
        for (std::size_t i = 0; i < flight.emitters.size(); ++i) {
            auto& emitter = flight.emitters[i];
            const auto v = i ? event.spread[i - 1] : pellet_velocity(p.velocity);
            if (!flight.created) {
                const auto pitch = std::atan2(v.z, std::hypot(v.x, v.y)) / DegreesToRadians;
                const auto yaw = std::atan2(v.y, v.x) / DegreesToRadians;
                auto* component = spawn_stock_particle(player, trail_asset, {p.x, p.y, p.z}, {pitch, yaw, 0.f});
                if (component) emitter = component;
                if (emitter.Get() != component) EnemyProjectileDisplay::retire(component);
            }
            auto* component = emitter.Get();
            if (!component) continue;
            // A hit batched with the launch can show its muzzle, never a frame past the wall.
            const bool moving = (flight.flying & (1u << i)) != 0;
            const float t = moving ? age : 0.f;
            if ((!moving && flight.created) ||
                !move.to(component, {p.x + v.x * t, p.y + v.y * t, p.z + (v.z + 0.5f * event.gravity * t) * t})) {
                EnemyProjectileDisplay::retire(component);
                emitter = FWeakObjectPtr{};
            }
        }
        flight.created = true;
    }

    static void retire(Flight& flight) {
        for (auto& emitter : flight.emitters) EnemyProjectileDisplay::retire(emitter.Get());
        if (flight.trail.spawned) stop_remote_effect(flight.trail);
        flight.device.clear();
        if (auto* actor = static_cast<AActor*>(flight.actor.Get()); usable(actor)) actor->K2_DestroyActor();
    }

public:
    /// Bound matching to a real projectile delegate, never a loose search for nearby world items.
    void before_stop(UObject* actor, UFunction* event) noexcept {
        if (local_.empty() || !event || !actor) return;
        bool stop{};
        static const FName hit(L"ReceiveHit", FNAME_Add);
        static const FName destroyed(L"ReceiveDestroyed", FNAME_Add);
        if (event->GetNamePrivate() == hit || event->GetNamePrivate() == destroyed) {
            for (auto& row : local_) if (row.shot) {
                if (row.actor.Get() == actor) {
                    row.stopped = true;
                    if (!row.launch.item) {
                        try { row.launch.item = number(actor, L"ID"); } catch (...) { /* Leave unverified shots local. */ }
                    }
                }
                for (auto& pellet : row.extra) if (pellet.actor.Get() == actor) pellet.actor = FWeakObjectPtr{};
            }
            return;
        }
        if (contact(event->GetNamePrivate(), stop) &&
            std::any_of(local_.begin(), local_.end(), [actor](const auto& row) { return row.actor.Get() == actor; }))
            stopping_ = actor;
    }

    // Observe the actual deferred spawn. Aim, blend-out and reload are not launches.
    void observe(AActor* actor, AActor* player = nullptr, MapId map = 0) {
        if (!usable(actor)) return;
        if (stopping_) {
            for (auto& row : local_) {
                auto* source = static_cast<AActor*>(row.actor.Get());
                if (source != stopping_ || !usable(source) || source->GetWorld() != actor->GetWorld() ||
                    actor->GetClassPrivate() != drop_class(source)) continue;
                row.drop = enemy_identity(actor);
                row.stopped = true;
                break;
            }
        }
        auto* type = actor->GetClassPrivate();
        auto* parent = type->GetSuperClass();
        static const FName family(L"BP_Projectile_SmokeCandleTorchBase_C", FNAME_Add);
        static const FName apple(L"BP_Projectile_3901Apple_C", FNAME_Add);
        const bool shot = (!parent || parent->GetNamePrivate() != family) && type->GetNamePrivate() != apple;
        if (shot && (!map || !player || object_field(actor, L"Owner") != player)) return;
        const auto path = type->GetPathName();
        if (!path.starts_with(L"/Game/MadeInAbyss/Core/Items/Projectile/") ||
            std::any_of(local_.begin(), local_.end(), [actor](const Flight& row) { return row.actor.Get() == actor; })) return;
        const auto identity = enemy_identity(actor);
        if (identity.Get() != actor || (shot && !stock_player_projectile(actor, player))) return;
        // All nine actors are created synchronously. Their cooked class is available before ID.
        const bool shotgun = shot && path == L"/Game/MadeInAbyss/Core/Items/Projectile/BP_3102Bullet.BP_3102Bullet_C";
        if (shotgun) {
            for (auto& group : local_) {
                if (group.launch.id || group.launch.item != ShotgunAmmo || group.source.Get() != player ||
                    group.launch.map != map) continue;
                for (const auto& pellet : group.extra) if (pellet.actor.Get() == actor) return;
                if (group.extra.size() + 1 < MaxShotgunPellets)
                    group.extra.push_back({identity, read_pellet(actor)});
                return;
            }
        }
        if (local_.size() >= MaxPlayerThrows) return;
        auto& row = local_.emplace_back();
        row.actor = identity;
        row.started = game_time_ms();
        row.shot = shot;
        if (shot) {
            row.source = player;
            if (shotgun) row.launch.item = ShotgunAmmo;
            sample_shot(player, actor, object_field(actor, L"ProjectileMovement"), row.launch);
            row.launch.map = map;
        }
    }

    bool pending_shot() const {
        return std::any_of(local_.begin(), local_.end(), [](const Flight& row) {
            return row.shot && !row.launch.id;
        });
    }

    /// The native held-item callback also covers deferred spawns that bypassed the BeginPlay observer.
    void threw(UObject* held, UFunction* event, void* frame) {
        static const FName name(L"BP_OnThrew", FNAME_Add);
        if (!event) return;
        const auto callback = event->GetNamePrivate();
        bool stop{};
        if (contact(callback, stop)) {
            if (stopping_ == held) stopping_ = nullptr;
            for (auto& row : local_) if (held && row.actor.Get() == held) {
                row.bounced = !stop;
                row.stopped = row.stopped || stop;
            }
            return;
        }
        if (callback != name || !frame || !usable(held) ||
            event->GetOuterPrivate() != find(L"/Script/MadeInAbyss.MIAHoldingItemBase")) return;
        auto* field = scalar(event, L"threwActor", L"ObjectProperty", sizeof(UObject*), event->GetParmsSize());
        if (!field) return;
        auto* actor = *field->ContainerPtrToValuePtr<AActor*>(frame);
        if (!usable(actor)) return;
        observe(actor);
        for (auto& row : local_) if (row.actor.Get() == actor) row.source = held;
    }

    std::vector<PlayerThrowEvent> exchange(std::vector<PlayerThrowEvent> incoming) {
        const std::lock_guard lock(mutex_);
        for (auto& event : incoming) {
            if (incoming_.size() >= (event.mesh.empty() && !event.bounce && !event.flying ? MaxThrowEvents : MaxThrowEvents / 2)) continue;
            incoming_.push_back({std::move(event), game_time_ms()});
        }
        return std::exchange(outgoing_, {});
    }

    void clear() {
        devices_.clear();
        for (auto& row : remote_) retire(row);
        remote_.clear();
        stopping_ = nullptr;
        local_.clear();
        const std::lock_guard lock(mutex_);
        incoming_.clear();
        outgoing_.clear();
    }

    void update(AActor* player, MapId map, const std::vector<RemotePlayer>& remotes, ULONGLONG now,
                GameBridge::Log log, ReplicaBudget& budget, bool owns_world) {
        auto* world = player->GetWorld();
        devices_.update(world, owns_world);
        std::vector<Arrival> incoming;
        {
            const std::lock_guard lock(mutex_);
            incoming.swap(incoming_);
        }
        for (auto it = local_.begin(); it != local_.end();) {
            auto* actor = static_cast<AActor*>(it->actor.Get());
            auto* move = usable(actor) && actor->GetWorld() == world ? object_field(actor, L"ProjectileMovement") : nullptr;
            if (move && !it->shot && !it->drop.Get()) {
                auto* child = object_field(actor, L"SpawnedGimmick");
                if (child && child->GetClassPrivate() == drop_class(actor))
                    it->drop = enemy_identity(static_cast<AActor*>(child));
            }
            bool active = !it->stopped && move && object_field(move, L"UpdatedComponent") &&
                          !it->drop.Get() && now < it->started + ThrowLifetimeMs;
            auto& event = it->launch;
            if (!event.id) {
                // Deferred aim can replace the arrow class default velocity after BeginPlay.
                if (it->shot && (it->source.Get() != player || event.map != map)) {
                    it = local_.erase(it);
                    continue;
                }
                if (it->shot && active) {
                    sample_shot(player, actor, move, event);
                    event.map = map;
                }
                const bool ready = it->shot ? stock_ammo(event.item) && !event.mesh.empty() && event.pose.velocity != Velocity{} :
                    active && sample(player, actor, move, it->source.Get(), event);
                if (!ready) {
                    // The first actor can expire before its movement initializes. Keep the muzzle
                    // and retry with the next observed pellet, consuming one candidate each time.
                    if (!active && event.item == ShotgunAmmo && !it->extra.empty()) {
                        it->actor = it->extra.front().actor;
                        event.pose.velocity = it->extra.front().velocity;
                        it->extra.erase(it->extra.begin());
                        it->stopped = !it->actor.Get();
                        continue;
                    }
                    if (!it->stopped && usable(actor) && now < it->started + 180) ++it;
                    else it = local_.erase(it);
                    continue;
                }
                event.map = map;
                event.id = ++serial_;
                if (event.item == ShotgunAmmo) {
                    std::erase_if(it->extra, [&](const Pellet& pellet) {
                        auto v = read_pellet(pellet.actor.Get());
                        if (v == Velocity{}) v = pellet.velocity; // Already hit before this update.
                        if (v == Velocity{}) return true;
                        event.spread.push_back(v);
                        return false;
                    });
                    it->flying = event.pellet_mask();
                }
                it->bounced = false;
                if (log) log(it->shot ? "Observed a native ranged projectile." : "Observed a native player item throw.");
                const std::lock_guard lock(mutex_);
                if (outgoing_.size() < MaxThrowEvents / 2) outgoing_.push_back(event);
            }
            if (it->shot && event.item == ShotgunAmmo) {
                std::uint16_t flying = active ? 1 : 0;
                for (std::size_t i = 0; i < it->extra.size(); ++i) {
                    auto* other = it->extra[i].actor.Get();
                    if (usable(other) && other->GetWorld() == world &&
                        object_field(object_field(other, L"ProjectileMovement"), L"UpdatedComponent"))
                        flying |= static_cast<std::uint16_t>(2u << i);
                }
                flying &= it->flying;
                active = flying && now < it->started + PelletLifetimeMs;
                if (active && flying != it->flying) {
                    PlayerThrowEvent partial;
                    partial.map = map;
                    partial.id = event.id;
                    partial.flying = flying;
                    const std::lock_guard lock(mutex_);
                    if (outgoing_.size() < MaxThrowEvents / 2) {
                        outgoing_.push_back(std::move(partial));
                        it->flying = flying;
                    }
                }
            }
            if (!active) {
                auto* drop = static_cast<AActor*>(it->drop.Get());
                if (!it->shot && usable(drop) && drop->GetWorld() == world && event.item && drop_item(drop) == event.item) {
                    const auto index = number(drop, L"GimmickIndex");
                    // Retail BeginPlay delays GetDroppedItemIndex until a later world tick.
                    if (!index && !it->retry_at) it->retry_at = now + 1000;
                    if (!index && now < it->retry_at) { ++it; continue; }
                    if (index) {
                        if (const auto clock = throw_landing::device_clock(drop); clock && clock->running() &&
                            native_bool(object_field(drop, L"MIATimedDevice"), L"/Script/Engine.ActorComponent:IsComponentTickEnabled")) {
                            event.duration = clock->duration;
                            event.remaining = clock->remaining;
                        }
                        event.pose = actor_pose(drop);
                        const auto angles = drop->K2_GetActorRotation();
                        event.pitch = static_cast<float>(angles.GetPitch());
                        event.roll = static_cast<float>(angles.GetRoll());
                        event.landed = finite(event.pose) && std::isfinite(event.pitch) && std::isfinite(event.roll);
                    }
                }
                if (!event.landed) event.duration = event.remaining = 0;
                event.mesh.clear();
                event.spread.clear();
                event.bounce = 0;
                const std::lock_guard lock(mutex_);
                if (outgoing_.size() < MaxThrowEvents) outgoing_.push_back(std::move(event));
                it = local_.erase(it);
                continue;
            } else if (!it->shot && it->bounced && event.bounce < MaxThrowBounces && now >= it->segment) {
                // Coalesce tiny floor contacts. Reaching the correction cap must not end native observation.
                it->segment = now + 60;
                // Read the post-impact velocity on the next pawn tick, after stock bounce resolution.
                it->bounced = false;
                PlayerThrowEvent correction;
                if (sample(player, actor, move, it->source.Get(), correction)) {
                    correction.map = event.map;
                    correction.id = event.id;
                    correction.mesh.clear();
                    correction.bounce = ++event.bounce;
                    const std::lock_guard lock(mutex_);
                    if (outgoing_.size() < MaxThrowEvents / 2) outgoing_.push_back(std::move(correction));
                }
            }
            ++it;
        }
        const auto visible = [&](const PlayerThrowEvent& event) {
            return event.map == map && std::any_of(remotes.begin(), remotes.end(), [&](const auto& peer) {
                return peer.map == map && peer.peer == event.peer && peer.appearance == event.appearance;
            });
        };
        // Apply the complete batch before creating anything. A launch and stop can arrive in one frame.
        for (const auto& arrival : incoming) {
            const auto& event = arrival.event;
            const auto received = std::min(now, arrival.received);
            if (!visible(event)) continue;
            const auto existing = std::find_if(remote_.begin(), remote_.end(), [&](const Flight& row) {
                return row.launch.peer == event.peer && row.launch.appearance == event.appearance && row.launch.id == event.id;
            });
            if (event.flying) {
                if (existing != remote_.end()) existing->flying &= event.flying;
            } else if (event.bounce) {
                if (existing != remote_.end()) {
                    existing->launch.pose = event.pose;
                    existing->segment = received;
                }
            } else if (event.mesh.empty()) {
                if (existing == remote_.end() || existing->launch.landed) continue;
                // A short shot can start and stop in one transport batch. Show its muzzle
                // for a single frame rather than dropping both messages or overshooting.
                if (!existing->created && stock_ammo(existing->launch.item)) {
                    existing->stopped = true;
                    continue;
                }
                const bool matched = event.landed && event.item == existing->launch.item &&
                                     now < existing->started + ThrowLifetimeMs;
                const bool register_drop = matched && owns_world && existing->owns_world;
                const bool timed_view = matched && !owns_world && event.remaining > 0 &&
                                        !registered_device_class(static_cast<std::int32_t>(event.item)).empty();
                if (!timed_view) retire(*existing);
                if (!register_drop && !timed_view) {
                    remote_.erase(existing);
                    continue;
                }
                // A timed viewer parks its existing non-interactive mesh. A map owner registers one gameplay child.
                auto landing = event;
                landing.mesh = std::move(existing->launch.mesh);
                landing.skeletal = existing->launch.skeletal;
                landing.scale = existing->launch.scale;
                existing->launch = std::move(landing);
                existing->segment = received;
                existing->owns_world = register_drop;
                existing->retry_at = 0;
                if (register_drop) existing->actor = FWeakObjectPtr{};
            } else if (existing == remote_.end() && remote_.size() < MaxGuests * MaxPlayerThrows) {
                auto& pending = remote_.emplace_back();
                pending.started = pending.segment = received;
                pending.launch = event;
                pending.flying = event.pellet_mask();
                pending.owns_world = owns_world;
            }
        }
        for (auto it = remote_.begin(); it != remote_.end();) {
            const auto& event = it->launch;
            const auto age = static_cast<float>(now - it->segment) * 0.001f;
            if (event.landed && it->owns_world) {
                if (owns_world && visible(event) && now < it->started + ThrowLifetimeMs &&
                    (!event.remaining || event.remaining > age)) {
                    if (!budget.take(ReplicaBudget::pickup)) { ++it; continue; }
                    auto landing = event;
                    if (landing.remaining > 0) landing.remaining -= age;
                    throw_landing::apply(player, landing, log, devices_);
                }
                it = remote_.erase(it);
                continue;
            }
            it->owns_world = it->owns_world && owns_world;
            if (!visible(event) || (event.item == ShotgunAmmo && now >= it->started + PelletLifetimeMs) ||
                (it->stopped && (it->created || age >= 0.1f)) ||
                (event.landed ? owns_world || age >= event.remaining : now >= it->started + ThrowLifetimeMs)) {
                retire(*it);
                it = remote_.erase(it);
                continue;
            }
            if (event.item == ShotgunAmmo) {
                if (it->created || budget.take(ReplicaBudget::pickup)) {
                    const bool first = !it->created;
                    spread_trails(*it, player, it->stopped ? 0.f : age);
                    if (first && log) {
                        const auto count = std::count_if(it->emitters.begin(), it->emitters.end(),
                            [](const auto& emitter) { return emitter.Get() != nullptr; });
                        char message[96];
                        std::snprintf(message, sizeof(message), "Remote shotgun trails displayed: %zu/%zu.",
                                      static_cast<std::size_t>(count), it->emitters.size());
                        log(message);
                    }
                }
                ++it;
                continue;
            }
            if (!it->created) {
                if (it->attempts >= 3 || now < it->retry_at ||
                    !budget.take(event.skeletal ? ReplicaBudget::enemy : ReplicaBudget::pickup)) { ++it; continue; }
                ++it->attempts;
                const auto visual = display(world, event);
                if (!visual.Get()) {
                    it->retry_at = now + 50 * it->attempts;
                    ++it;
                    continue;
                }
                it->actor = visual;
                it->retry_at = 0;
                it->created = true;
                trail(*it, static_cast<AActor*>(visual.Get()));
                if (log) log(stock_ammo(event.item) ? "Displayed a remote ranged projectile." : "Displayed a remote player's thrown item.");
            }
            auto* actor = static_cast<AActor*>(it->actor.Get());
            if (!usable(actor) || actor->GetWorld() != world) {
                ++it; // Retain the launch identity until its terminal event even if the visual was collected.
                continue;
            }
            if (event.landed) {
                if (!it->device.started && budget.take(ReplicaBudget::pickup)) it->device.start(actor, event, event.remaining - age);
                it->device.fade(event.remaining - age, now);
                if (now >= it->retry_at) {
                    if (!it->retry_at) set_pose(actor, event.pose, event.pitch, event.roll);
                    renew(actor);
                    it->retry_at = now + 5000;
                }
                ++it;
                continue;
            }
            const float t = it->stopped ? 0.f : age;
            const float elapsed = static_cast<float>(now - it->started) * 0.001f;
            auto pose = event.pose;
            pose.x += pose.velocity.x * t;
            pose.y += pose.velocity.y * t;
            pose.z += (pose.velocity.z + 0.5f * event.gravity * t) * t;
            pose.yaw += event.spin[1] * t;
            float pitch = event.pitch + event.spin[0] * elapsed;
            if (stock_arrow(event.item)) {
                const auto& v = pose.velocity;
                pitch += (std::atan2(v.z + event.gravity*t, std::hypot(v.x,v.y)) -
                          std::atan2(v.z, std::hypot(v.x,v.y))) / DegreesToRadians;
            }
            set_pose(actor, pose, pitch, event.roll + event.spin[2] * elapsed);
            ++it;
        }
    }
};
