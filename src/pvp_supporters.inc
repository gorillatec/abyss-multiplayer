/// One living player or supporter resolved on this game thread. A zero slot denotes the player.
struct PvpFighter {
    PeerId owner{};
    std::uint32_t appearance{};
    std::uint8_t slot{};
    std::uint32_t instance{};
    AActor* body{}; ///< Native local pawn or remote display actor.
    Pose center{}; ///< Capsule center, independent of the displayed mesh pivot.
    const CompanionSample* supporter{};
};

/// Direct only the local owner's stock supporters. The host settles their strikes from shared actions.
class PvpSupporters {
    /// Each controller gets its own temporary TargetActor. Never write the shared PlayerActor key.
    struct Focus {
        FWeakObjectPtr pawn, controller, marker, prior;
        ULONGLONG retry{};
    };
    /// Prevent multiple recipients or repeated damage from one combat segment.
    struct Swing {
        std::uint32_t instance{}, attack{};
        ULONGLONG available{};
    };
    std::array<Focus, MaxStockCompanions> focus_{};
    std::map<std::pair<PeerId, std::uint8_t>, Swing> swings_;
    std::uint32_t rule_{};
    ULONGLONG next_scan_{};

    /// Restore only a target still owned by this temporary override.
    static void release(Focus& focus) {
        auto* marker = static_cast<AActor*>(focus.marker.Get());
        auto* controller = focus.controller.Get();
        if (usable(marker)) {
            if (usable(controller) && object_field(controller, L"Pawn") == focus.pawn.Get() &&
                PlayerZeroEnemyTargets::blackboard_target(controller) == marker) {
                auto* prior = static_cast<AActor*>(focus.prior.Get());
                PlayerZeroEnemyTargets::blackboard_target(controller,
                    usable(prior) && prior->GetWorld() == marker->GetWorld() ? prior : nullptr, true);
            }
            marker->K2_DestroyActor();
        }
        focus = {};
    }

    /// Stock combo tasks require a character target. This transient pawn has no collision or party slot.
    static void direct(Focus& focus, AActor* pawn, const Pose& target, ULONGLONG now) {
        auto* controller = object_field(pawn, L"Controller");
        if (focus.pawn.Get() != pawn || focus.controller.Get() != controller) release(focus);
        if (!controller || object_field(controller, L"Pawn") != pawn || now < focus.retry) return;
        const auto current = PlayerZeroEnemyTargets::blackboard_target(controller);
        if (!current) return;
        auto* marker = static_cast<AActor*>(focus.marker.Get());
        if (!usable(marker)) {
            auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIACharacterBase"));
            focus.pawn = enemy_identity(pawn);
            focus.controller = enemy_identity(static_cast<AActor*>(controller));
            focus.retry = now + 1000;
            if (!usable(type) || focus.pawn.Get() != pawn || focus.controller.Get() != controller) return;
            marker = spawn_actor(pawn->GetWorld(), type, target, true);
            if (!usable(marker)) return;
            marker->SetActorHiddenInGame(true);
            marker->SetActorTickEnabled(false);
            marker->SetActorEnableCollision(false);
            focus.marker = enemy_identity(marker);
            if (focus.marker.Get() != marker || object_field(marker, L"Controller") ||
                !EnemyGuestTargetLease::isolate_movement(marker)) {
                marker->K2_DestroyActor();
                return;
            }
            if (usable(*current)) focus.prior = enemy_identity(*current);
            focus.retry = 0;
        }
        if (marker->GetWorld() != pawn->GetWorld() || !set_pose(marker, target)) { release(focus); return; }
        if (*current != marker) PlayerZeroEnemyTargets::blackboard_target(controller, marker, true);
    }

public:
    PvpThreats threats; ///< Directed player attacks for the current map and PvP rule.

    /// Some supporter Blueprints ignore a cosmetic damage causer. Apply the approved loss once.
    static bool damage(AActor* pawn, AActor* source, Pose origin, float amount) {
        constexpr auto health = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
        const auto before = native_float(pawn, health);
        if (!before || *before <= 0 || !std::isfinite(amount) || amount <= 0 ||
            !PeerHealthHud::living(pawn) || enemy_flag(pawn, L"bIsDisabled").value_or(true) ||
            !enemy_flag(pawn, L"bCanBeDamaged").value_or(false)) return false;
        const auto identity = enemy_identity(pawn);
        if (apply_stock_point_damage(pawn, source, nullptr, origin, amount)) return true;
        if (identity.Get() != pawn || native_float(pawn, health) != before) return false;
        auto* set = function(L"/Script/MadeInAbyss.MIACharacterBase:SetHealth", 1, sizeof(float));
        auto* value = set ? scalar(set, L"NewHealth", L"FloatProperty", sizeof(float), set->GetParmsSize()) : nullptr;
        if (!value || !pawn->IsA(static_cast<UClass*>(set->GetOuterPrivate()))) return false;
        float frame{};
        *value->ContainerPtrToValuePtr<float>(&frame) = std::max(0.f, *before - amount);
        pawn->ProcessEvent(set, &frame);
        return native_float(identity.Get(), health).value_or(*before) < *before;
    }

    /// Release on timeout, world travel, disabling PvP, or supporter replacement.
    void clear() {
        for (auto& focus : focus_) release(focus);
        threats.clear();
        swings_.clear();
        next_scan_ = rule_ = 0;
    }

    /// No active party requires a per-frame world search.
    bool ready(std::uint32_t rule, ULONGLONG now) {
        if (rule_ != rule) { clear(); rule_ = rule; }
        return !threats.empty() && now >= next_scan_;
    }

    /// Assign each supporter its nearest opposing party member and resolve at most one hit per action.
    template<class Hit>
    void update(std::span<const PvpFighter> party, PeerId local, bool host, ULONGLONG now, Hit hit) {
        next_scan_ = now + 50;
        std::array<bool, MaxStockCompanions> active{};
        for (const auto& source : party) {
            if (!source.supporter || (!host && source.owner != local)) continue;
            const PvpFighter* nearest{};
            const PvpThreat* threat{};
            float best = 2000.0f; // Only chase opponents inside the local combat area.
            for (const auto& other : party) {
                const auto* hostile = threats.find(source.owner, other.owner);
                if (!hostile) continue;
                const auto range = std::hypot(source.center.x - other.center.x, source.center.y - other.center.y,
                                              source.center.z - other.center.z);
                if (range < best) { best = range; nearest = &other; threat = hostile; }
            }
            if (!nearest) continue;
            if (source.owner == local) {
                active[source.slot - 1] = true;
                direct(focus_[source.slot - 1], source.body, nearest->center, now);
            }
            const auto& action = source.supporter->action_animation;
            if (!host || !action || action->looping || action->play_rate <= 0) continue;
            auto& swing = swings_[{source.owner, source.slot}];
            if (swing.instance == source.instance && (swing.attack == action->instance || now < swing.available)) continue;
            const auto reach = supporter_attack_reach(action->asset);
            if (!reach || best > reach) continue;
            swing = {source.instance, action->instance, now + 500};
            hit(source, *nearest, *threat, action->instance);
        }
        for (std::size_t i = 0; i < active.size(); ++i)
            if (!active[i] && (focus_[i].marker.Get() || focus_[i].retry)) release(focus_[i]);
    }
};
