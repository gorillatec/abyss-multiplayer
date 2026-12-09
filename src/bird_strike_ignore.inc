/// Owns the movement-ignore entries between one bird and one actor. Strike and bystander leases can overlap.
class BirdStrikeIgnore {
    friend class BirdActorCollision;

    /// One native directional ignore. The last holder restores the state it originally observed.
    struct Entry {
        FWeakObjectPtr capsule, other;
        bool added{};

        ~Entry() {
            auto* component = capsule.Get();
            auto* actor = static_cast<AActor*>(other.Get());
            if (added && usable(component) && usable(actor)) EnemyGuestTargetLease::move_ignore(component, actor, false);
        }
    };
    using Link = std::shared_ptr<Entry>;
    Link forward_, reverse_;

    /// Reuse a directional entry for simultaneous birds or a strike passing through its own bystander.
    static Link retain(UObject* capsule, AActor* actor) {
        using Key = std::pair<UObject*, AActor*>;
        static thread_local std::map<Key, std::weak_ptr<Entry>> known;
        static thread_local unsigned inserted{};
        const Key key{capsule, actor};
        if (const auto it = known.find(key); it != known.end()) {
            if (auto link = it->second.lock(); link && link->capsule.Get() == capsule && link->other.Get() == actor) return link;
        }
        const auto ignored = EnemyGuestTargetLease::ignores_target(capsule, actor);
        if (!ignored) return {};
        auto link = std::make_shared<Entry>();
        link->capsule = capsule;
        link->other = actor;
        if (link->capsule.Get() != capsule || link->other.Get() != actor) return {};
        link->added = !*ignored;
        if (link->added && !EnemyGuestTargetLease::move_ignore(capsule, actor, true)) return {};
        if (++inserted % 64 == 0) std::erase_if(known, [](const auto& slot) { return slot.second.expired(); });
        known[key] = link;
        return link;
    }

    /// The incoming direction has a native moving capsule for pawns and replica blockers.
    bool bind(UObject* bird_root, AActor* bird, AActor* target, UObject* target_root) {
        if (forward_ && forward_->capsule.Get() == bird_root && forward_->other.Get() == target &&
            (target_root ? reverse_ && reverse_->capsule.Get() == target_root && reverse_->other.Get() == bird : !reverse_)) return true;
        clear();
        if (!bird_root) return false;
        auto forward = retain(bird_root, target);
        if (!forward) return false;
        auto reverse = target_root ? retain(target_root, bird) : Link{};
        if (target_root && !reverse) return false;
        forward_ = std::move(forward);
        reverse_ = std::move(reverse);
        return true;
    }

public:
    /// An authenticated native strike target must provide its actual character capsule.
    bool acquire(AActor* bird, AActor* target) {
        if (!target) { clear(); return true; }
        auto* world = usable(bird) ? bird->GetWorld() : nullptr;
        auto* root = usable(target) && bird != target && usable(world) && target->GetWorld() == world ?
            EnemyGuestTargetLease::stock_capsule(target) : nullptr;
        if (!root) { clear(); return false; }
        return bind(EnemyGuestTargetLease::stock_capsule(bird), bird, target, root);
    }

    void clear() { reverse_.reset(); forward_.reset(); }
};

#include "bird_actor_collision.inc"
