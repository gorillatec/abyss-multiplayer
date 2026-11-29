/// Draws stock projectiles from the host's launch and stop without creating damage actors on guests.
class EnemyProjectileDisplay {
    static constexpr std::string_view Seed =
        "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1370_Seed.PS_Ene1370_Seed";
    static constexpr std::string_view Landing =
        "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1370_Landing.PS_Ene1370_Landing";
    static constexpr std::string_view Unexploded =
        "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1370_Unexploded.PS_Ene1370_Unexploded";
    static constexpr ULONGLONG StopGrace = 500; // Retain the launch ID for a late terminal event.

    /// A local stock emitter follows one host projectile's flight.
    struct Shot {
        std::uint32_t id{};
        FWeakObjectPtr emitter;
        Pose launch;
        ULONGLONG started{};
        ULONGLONG expires{};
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

    /// Stops an owned particle system so Unreal can finish and remove its remaining particles.
    static void retire(UObject* emitter) {
        auto* deactivate = function(L"/Script/Engine.ActorComponent:Deactivate", 0, 8);
        if (usable(emitter) && deactivate && emitter->IsA(static_cast<UClass*>(deactivate->GetOuterPrivate()))) {
            emitter->ProcessEvent(deactivate, nullptr);
        }
    }

    std::vector<Shot> shots_; // Bounded independently of the enemy roster and gameplay actors.
    PeerId host_{};
    MapId map_{};
    std::uint32_t appearance_{}; // The host's current map appearance, including re-entry into the same map.
    bool reported_{}; // One successful stock launch diagnostic per host appearance.

public:
    /// Removes the module's detached effects on map change or loss of host authority.
    void clear() {
        for (const auto& shot : shots_) retire(shot.emitter.Get());
        shots_.clear();
        host_ = 0;
        map_ = 0;
        appearance_ = 0;
        reported_ = false;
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
                if (launch->kind != StockProjectileKind::vine_seed || shots_.size() >= MaxStockProjectiles * 2 ||
                    std::any_of(shots_.begin(), shots_.end(), [&](const Shot& shot) { return shot.id == launch->id; })) continue;
                const auto& pose = launch->pose;
                const auto horizontal = std::hypot(pose.velocity.x, pose.velocity.y);
                const auto pitch = std::atan2(pose.velocity.z, horizontal) / DegreesToRadians;
                auto* emitter = spawn_stock_particle(player, Seed, {pose.x, pose.y, pose.z}, {pitch, pose.yaw, 0.0f});
                if (!emitter) continue;
                FWeakObjectPtr identity;
                identity = emitter;
                if (identity.Get() != emitter) {
                    retire(emitter);
                    continue;
                }
                shots_.push_back({launch->id, identity, pose, now, now + launch->lifetime_ms});
                if (log && !reported_) {
                    reported_ = true;
                    log("Guest displayed an authoritative Vine-stopper projectile.");
                }
            } else if (const auto* stop = std::get_if<StockProjectileStop>(&row.event)) {
                const auto shot = std::find_if(shots_.begin(), shots_.end(), [&](const Shot& active) { return active.id == stop->id; });
                if (shot == shots_.end()) continue;
                auto* emitter = shot->emitter.Get();
                if (stop->kind == StockProjectileEnd::impact || stop->kind == StockProjectileEnd::vanish) {
                    move.to(emitter, stop->position);
                    spawn_stock_particle(player, stop->kind == StockProjectileEnd::impact ? Landing : Unexploded,
                                         stop->position, {});
                }
                retire(emitter);
                shots_.erase(shot);
            }
        }
        for (auto shot = shots_.begin(); shot != shots_.end();) {
            if (auto* emitter = shot->emitter.Get(); usable(emitter)) {
                const auto elapsed = static_cast<float>(now - shot->started) * 0.001f;
                const auto& pose = shot->launch;
                const std::array point{pose.x + elapsed * pose.velocity.x, pose.y + elapsed * pose.velocity.y,
                                       pose.z + elapsed * pose.velocity.z};
                if (now >= shot->expires || !move.to(emitter, point)) {
                    retire(emitter);
                    shot->emitter = FWeakObjectPtr{};
                }
            }
            if (now >= shot->expires + StopGrace) shot = shots_.erase(shot);
            else ++shot;
        }
    }
};
