/// Draws stock projectiles from the host's launch and stop without creating damage actors on guests.
class EnemyProjectileDisplay {
    static constexpr std::string_view Bubble =
        "/Game/MadeInAbyss/Effects/Enemy/1190/PS_Ene1190_SputumLoop.PS_Ene1190_SputumLoop";
    static constexpr std::string_view BubbleHit =
        "/Game/MadeInAbyss/Effects/Enemy/1190/PS_Ene1190_SputumHit.PS_Ene1190_SputumHit";
    static constexpr std::string_view BubbleEnd =
        "/Game/MadeInAbyss/Effects/Enemy/1190/PS_Ene1090_Sputum.PS_Ene1090_Sputum";
    static constexpr std::string_view Seed =
        "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1370_Seed.PS_Ene1370_Seed";
    static constexpr std::string_view Landing =
        "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1370_Landing.PS_Ene1370_Landing";
    static constexpr std::string_view Unexploded =
        "/Game/MadeInAbyss/Effects/Enemy/1370/PS_Ene1370_Unexploded.PS_Ene1370_Unexploded";
    static constexpr std::string_view Strand =
        "/Game/MadeInAbyss/Effects/Enemy/1070/PS_Ene1070_String.PS_Ene1070_String";
    static constexpr ULONGLONG StopGrace = 500; // Retain the launch ID for a late terminal event.

    /// A local stock emitter follows one host projectile's flight.
    struct Shot {
        std::uint32_t id{};
        StockProjectileKind kind{}; ///< Determines whether to move the emitter or animate a fixed strand.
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

    std::vector<Shot> shots_; // Bounded independently of the enemy roster and gameplay actors.
    PeerId host_{};
    MapId map_{};
    std::uint32_t appearance_{}; // The host's current map appearance, including re-entry into the same map.
    ULONGLONG next_tangent_{}; // Samples the local strand curve at 20 Hz.
    bool reported_seed_{}; // One successful stock launch diagnostic per kind and appearance.
    bool reported_strand_{};
    bool reported_bubble_{};

public:
    /// Removes the module's detached effects on map change or loss of host authority.
    void clear() {
        for (const auto& shot : shots_) retire(shot.emitter.Get());
        shots_.clear();
        host_ = 0;
        map_ = 0;
        appearance_ = 0;
        next_tangent_ = 0;
        reported_seed_ = reported_strand_ = reported_bubble_ = false;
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
                const bool strand = launch->kind == StockProjectileKind::silkfang_strand;
                const bool bubble = launch->kind == StockProjectileKind::croaker_bubble;
                if ((!strand && !bubble && launch->kind != StockProjectileKind::vine_seed) || shots_.size() >= MaxStockProjectiles * 2 ||
                    std::any_of(shots_.begin(), shots_.end(), [&](const Shot& shot) { return shot.id == launch->id; })) continue;
                const auto& pose = launch->pose;
                const auto horizontal = std::hypot(pose.velocity.x, pose.velocity.y);
                const auto pitch = strand ? launch->strand_pitch : std::atan2(pose.velocity.z, horizontal) / DegreesToRadians;
                auto* emitter = spawn_stock_particle(player, strand ? Strand : bubble ? Bubble : Seed,
                                                     {pose.x, pose.y, pose.z}, {pitch, pose.yaw, 0.0f});
                if (!emitter) continue;
                FWeakObjectPtr identity;
                identity = emitter;
                if (identity.Get() != emitter) {
                    retire(emitter);
                    continue;
                }
                shots_.push_back({launch->id, launch->kind, identity, pose, now, now + launch->lifetime_ms});
                if (strand) bend_strand(emitter, 0);
                auto& reported = strand ? reported_strand_ : bubble ? reported_bubble_ : reported_seed_;
                if (log && !reported) {
                    reported = true;
                    log(strand ? "Guest displayed an authoritative Silkfang strand." :
                        bubble ? "Guest displayed a Valley Croaker bubble." :
                                 "Guest displayed an authoritative Vine-stopper projectile.");
                }
            } else if (const auto* stop = std::get_if<StockProjectileStop>(&row.event)) {
                const auto shot = std::find_if(shots_.begin(), shots_.end(), [&](const Shot& active) { return active.id == stop->id; });
                if (shot == shots_.end()) continue;
                retire(shot->emitter.Get());
                if (shot->kind == StockProjectileKind::croaker_bubble && stop->kind != StockProjectileEnd::remove) {
                    spawn_stock_particle(player, stop->kind == StockProjectileEnd::impact ? BubbleHit : BubbleEnd,
                                         stop->position, {});
                } else if (shot->kind == StockProjectileKind::vine_seed &&
                    (stop->kind == StockProjectileEnd::impact || stop->kind == StockProjectileEnd::vanish)) {
                    spawn_stock_particle(player, stop->kind == StockProjectileEnd::impact ? Landing : Unexploded,
                                         stop->position, {});
                }
                shots_.erase(shot);
            }
        }
        const bool update_tangents = now >= next_tangent_;
        if (update_tangents) next_tangent_ = now + 50;
        for (auto shot = shots_.begin(); shot != shots_.end();) {
            if (auto* emitter = shot->emitter.Get(); usable(emitter)) {
                if (now >= shot->expires) {
                    retire(emitter);
                    shot->emitter = FWeakObjectPtr{};
                } else if (shot->kind == StockProjectileKind::silkfang_strand) {
                    if (update_tangents) bend_strand(emitter, now - shot->started);
                } else {
                    const auto elapsed = static_cast<float>(now - shot->started) * 0.001f;
                    const auto& pose = shot->launch;
                    const std::array point{pose.x + elapsed * pose.velocity.x, pose.y + elapsed * pose.velocity.y,
                                           pose.z + elapsed * pose.velocity.z};
                    if (!move.to(emitter, point)) {
                        retire(emitter);
                        shot->emitter = FWeakObjectPtr{};
                    }
                }
            }
            if (now >= shot->expires + StopGrace) shot = shots_.erase(shot);
            else ++shot;
        }
    }
};
