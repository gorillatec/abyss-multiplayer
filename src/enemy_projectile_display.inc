/// Draws stock projectiles from the host's launch and stop without creating damage actors on guests.
class EnemyProjectileDisplay {
    friend class PlayerThrows; // Share the detached Cascade movement and cleanup paths.
    friend class EncounterEffects; // Share cleanup for looping stock particle components.
    static constexpr ULONGLONG StopGrace = 500; // Retain the launch ID for a late terminal event.

    /// A local stock emitter follows one host projectile's flight.
    struct Shot {
        std::uint32_t id{};
        StockProjectileKind kind{}; ///< Determines whether to move the emitter or animate a fixed strand.
        std::array<FWeakObjectPtr, std::size(LightEaterRing)> emitters{}; // Only the ring uses multiple layers.
        Pose launch;
        ULONGLONG started{};
        ULONGLONG expires{};
        float gravity_z{};

        std::array<float, 3> point_at(ULONGLONG now) {
            const float elapsed = now > started ? static_cast<float>(now - started) * 0.001f : 0.f;
            if (kind == StockProjectileKind::inbyo_throw) {
                // Advance only the unsimulated time. Linear shots keep a fixed launch origin.
                advance_inbyo_throw(launch, gravity_z, elapsed);
                started = now;
                return {launch.x, launch.y, launch.z};
            }
            // The Light-eater spread has gravity but no speed cap. Linear shots have zero gravity.
            return {launch.x + elapsed * launch.velocity.x, launch.y + elapsed * launch.velocity.y,
                    launch.z + elapsed * (launch.velocity.z + 0.5f * gravity_z * elapsed)};
        }
    };

    /// Binds the native world-location setter once for the active visual batch.
    struct Move {
        UFunction* call{};
        FProperty* location{};
        FBoolProperty* teleport{};

        Move() {
            call = function(L"/Script/Engine.SceneComponent:K2_SetWorldLocation", 4, 256);
            if (!call) return;
            const auto size = call->GetParmsSize();
            location = scalar(call, L"NewLocation", L"StructProperty", sizeof(std::array<float, 3>), size);
            auto* flag = scalar(call, L"bTeleport", L"BoolProperty", 1, size);
            teleport = flag ? static_cast<FBoolProperty*>(flag) : nullptr;
        }

        /// Moves a detached visual in world space without sweeping for collision.
        bool to(UObject* emitter, const std::array<float, 3>& position) const {
            if (!location || !teleport || !usable(emitter) || !emitter->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) {
                return false;
            }
            alignas(16) std::array<std::byte, 256> frame{}; // bSweep remains disabled.
            *location->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = position;
            teleport->SetPropertyValueInContainer(frame.data(), true);
            emitter->ProcessEvent(call, frame.data());
            return true;
        }
    };

    /// Replays the strand Blueprint's local 0.2 → 0.5 → 0.2 tangent without moving the beam.
    static void bend_strand(UObject* emitter, ULONGLONG elapsed_ms) {
        auto* call = function(L"/Script/Engine.FXSystemComponent:SetVectorParameter", 2, 32);
        if (!call || !emitter->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return;
        auto* name = scalar(call, L"ParameterName", L"NameProperty", sizeof(FName), call->GetParmsSize());
        auto* param = scalar(call, L"Param", L"StructProperty", sizeof(std::array<float, 3>), call->GetParmsSize());
        if (!name || !param) return;
        const auto time = static_cast<float>(elapsed_ms % 6000);
        const auto alpha = std::clamp(1.0f - std::abs(time - 2500.0f) / 2500.0f, 0.0f, 1.0f);
        const auto tangent = 0.2f + 0.3f * alpha * alpha * (3.0f - 2.0f * alpha);
        static const FName key(L"Tangent", FNAME_Add);
        alignas(16) std::array<std::byte, 32> frame{}; // FName followed by the UE4.25 vector.
        *name->ContainerPtrToValuePtr<FName>(frame.data()) = key;
        *param->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = {tangent, tangent, tangent};
        emitter->ProcessEvent(call, frame.data());
    }

    /// Destroys a detached flight or strand emitter and its persistent particles.
    static void retire(UObject* emitter) {
        if (!usable(emitter)) return;
        auto* destroy = function(L"/Script/Engine.ActorComponent:K2_DestroyComponent", 1, 16);
        if (!destroy || !emitter->IsA(static_cast<UClass*>(destroy->GetOuterPrivate()))) return;
        auto* caller = scalar(destroy, L"Object", L"ObjectProperty", sizeof(UObject*), destroy->GetParmsSize());
        if (!caller) return;
        alignas(16) std::array<std::byte, 16> frame{};
        *caller->ContainerPtrToValuePtr<UObject*>(frame.data()) = emitter;
        emitter->ProcessEvent(destroy, frame.data());
    }

    static void retire(Shot& shot) {
        for (auto& emitter : shot.emitters) {
            retire(emitter.Get());
            emitter = FWeakObjectPtr{};
        }
    }

    std::vector<Shot> shots_; // Bounded independently of the enemy roster and gameplay actors.
    PeerId host_{};
    MapId map_{};
    std::uint32_t appearance_{}; // The host's current map appearance, including re-entry into the same map.
    ULONGLONG next_tangent_{}; // Samples the local strand curve at 20 Hz.
    std::array<bool, std::size(StockProjectileVisuals)> reported_{}; // Once per visual and map appearance.

public:
    /// Removes the module's detached effects on map change or loss of host authority.
    void clear() {
        for (auto& shot : shots_) retire(shot);
        shots_.clear();
        host_ = 0;
        map_ = 0;
        appearance_ = 0;
        next_tangent_ = 0;
        reported_.fill(false);
    }

    /// Presents new launches and moves their stock emitters until a verified stop or expiry.
    void update(AActor* player, MapId map, PeerId host, std::uint32_t appearance, const std::vector<StockProjectileEvent>& events,
                ULONGLONG now, GameBridge::Log log) {
        if (!host || !appearance || host != host_ || map != map_ || appearance != appearance_) {
            clear();
            host_ = host;
            map_ = map;
            appearance_ = appearance;
        }
        if (!host || !appearance || (events.empty() && shots_.empty())) return;
        const Move move;
        for (const auto& row : events) {
            if (row.map != map) continue;
            if (const auto* launch = std::get_if<StockProjectileSpawn>(&row.event)) {
                const auto active = std::ranges::find(shots_, launch->id, &Shot::id);
                if (launch->kind == StockProjectileKind::light_eater_guidance) {
                    if (active != shots_.end() && active->kind == StockProjectileKind::light_eater_homing) {
                        active->launch = launch->pose;
                        active->started = now;
                    }
                    continue;
                }
                const bool strand = launch->kind == StockProjectileKind::silkfang_strand;
                const bool bubble = launch->kind == StockProjectileKind::croaker_bubble;
                const bool ring = launch->kind == StockProjectileKind::light_eater_ring;
                const auto* visual = projectile_visual(launch->kind);
                if (!visual || shots_.size() >= MaxStockProjectiles * 2 || active != shots_.end()) continue;
                const auto& pose = launch->pose;
                const auto horizontal = std::hypot(pose.velocity.x, pose.velocity.y);
                const auto pitch = strand ? launch->strand_pitch : std::atan2(pose.velocity.z, horizontal) / DegreesToRadians;
                Shot shot{launch->id, launch->kind, {}, pose, now, now + launch->lifetime_ms, launch->gravity_z};
                for (std::size_t i = 0; i < (ring ? std::size(LightEaterRing) : 1); ++i) {
                    const auto asset = ring ? LightEaterRing[i].asset : visual->flight;
                    const auto z = pose.z + (ring ? LightEaterRing[i].height : 0.f);
                    auto* emitter = spawn_stock_particle(player, asset, {pose.x, pose.y, z}, {pitch, pose.yaw, 0.f});
                    if (emitter) shot.emitters[i] = emitter;
                    if (!emitter || shot.emitters[i].Get() != emitter) {
                        shot.emitters[i] = FWeakObjectPtr{};
                        retire(emitter);
                        retire(shot);
                        break;
                    }
                }
                if (!shot.emitters.front().Get()) {
                    retire(shot);
                    // A culled or unavailable flight emitter must not swallow the
                    // host's later impact. Track the shot until its stop or expiry.
                    if (!visual->impact.empty() || !visual->vanish.empty()) shots_.push_back(shot);
                    continue;
                }
                shots_.push_back(shot);
                if (strand) bend_strand(shot.emitters.front().Get(), 0);
                const bool spread = launch->kind == StockProjectileKind::light_eater_spread;
                if (spread) spawn_stock_particle(player,
                    "/Game/MadeInAbyss/Effects/Enemy/1290/PS_Ene1290_Attack_5_6_ShotMark.PS_Ene1290_Attack_5_6_ShotMark",
                    {pose.x, pose.y, pose.z}, {pitch, pose.yaw, 0.f});
                const bool arc = launch->kind == StockProjectileKind::inbyo_throw;
                const bool ice = launch->kind == StockProjectileKind::tidal_ice;
                auto& reported = reported_[visual - StockProjectileVisuals];
                if (log && !reported) {
                    reported = true;
                    log(ring ? "Guest displayed a Light-eater ring." :
                        spread ? "Guest displayed a Light-eater spread shot." :
                        launch->kind == StockProjectileKind::light_eater_homing ? "Guest displayed a Light-eater homing shot." :
                        strand ? "Guest displayed an authoritative Silkfang strand." :
                        bubble ? "Guest displayed a Valley Croaker bubble." :
                        arc ? "Guest displayed an Inbyo throw." :
                        ice ? "Guest displayed a Tidal-freezer ice block." :
                                 "Guest displayed an authoritative Vine-stopper projectile.");
                }
            } else if (const auto* stop = std::get_if<StockProjectileStop>(&row.event)) {
                const auto shot = std::find_if(shots_.begin(), shots_.end(), [&](const Shot& active) { return active.id == stop->id; });
                if (shot == shots_.end()) continue;
                retire(*shot);
                const auto* visual = projectile_visual(shot->kind);
                if (visual && stop->kind != StockProjectileEnd::remove) {
                    const auto effect = stop->kind == StockProjectileEnd::impact ? visual->impact : visual->vanish;
                    const bool ice_hit = shot->kind == StockProjectileKind::tidal_ice && stop->kind == StockProjectileEnd::impact;
                    if (!effect.empty()) spawn_stock_particle(player, effect, stop->position, {0.f, 0.f, ice_hit ? 60.f : 0.f});
                }
                shots_.erase(shot);
            }
        }
        const bool update_tangents = now >= next_tangent_;
        if (update_tangents) next_tangent_ = now + 50;
        for (auto shot = shots_.begin(); shot != shots_.end();) {
            if (now >= shot->expires) {
                retire(*shot);
            } else if (auto* emitter = shot->emitters.front().Get(); usable(emitter)) {
                if (shot->kind == StockProjectileKind::silkfang_strand) {
                    if (update_tangents) bend_strand(emitter, now - shot->started);
                } else if (shot->kind != StockProjectileKind::light_eater_ring && !move.to(emitter, shot->point_at(now))) {
                    retire(*shot);
                }
            }
            if (now >= shot->expires + StopGrace) shot = shots_.erase(shot);
            else ++shot;
        }
    }
};
