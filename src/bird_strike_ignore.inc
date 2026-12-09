/// Lets the stock talons reach the nominated live pawn during the closing portion of a swoop.
class BirdStrikeIgnore {
    /// One directional UE movement-ignore entry, with weak identities for cleanup after travel.
    struct Entry {
        FWeakObjectPtr capsule, other;
        bool added{};

        bool acquire(UObject* component, AActor* actor) {
            const auto ignored = EnemyGuestTargetLease::ignores_target(component, actor);
            if (!ignored) return false;
            capsule = component;
            other = actor;
            if (capsule.Get() != component || other.Get() != actor) return false;
            added = !*ignored;
            return !added || EnemyGuestTargetLease::move_ignore(component, actor, true);
        }

        void clear() {
            auto* component = capsule.Get();
            auto* actor = static_cast<AActor*>(other.Get());
            if (added && usable(component) && usable(actor)) EnemyGuestTargetLease::move_ignore(component, actor, false);
            *this = {};
        }
    };
    Entry bird_, target_;

public:
    /// Acquires both directions as a pair. A mesh-only replica has no native target pawn to ignore.
    bool acquire(AActor* bird, AActor* target) {
        if (!target) { clear(); return true; }
        auto* world = usable(bird) ? bird->GetWorld() : nullptr;
        if (!usable(world) || !usable(target) || bird == target || world != target->GetWorld()) {
            clear();
            return false;
        }
        auto* bird_capsule = EnemyGuestTargetLease::stock_capsule(bird);
        auto* target_capsule = EnemyGuestTargetLease::stock_capsule(target);
        if (bird_capsule && target_capsule && bird_.capsule.Get() == bird_capsule && bird_.other.Get() == target &&
            target_.capsule.Get() == target_capsule && target_.other.Get() == bird) return true;
        clear();
        if (bird_capsule && target_capsule && bird_.acquire(bird_capsule, target) && target_.acquire(target_capsule, bird)) return true;
        clear(); // Roll back a partial acquire, including a native write whose readback failed.
        return false;
    }

    /// Restore the prior movement behavior without removing entries present before the swoop.
    void clear() { bird_.clear(); target_.clear(); }
};
