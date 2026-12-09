/// Keeps the bird's native movement independent of the exact combat actors supplied by the map owner.
class BirdActorCollision {
    struct Bystander {
        FWeakObjectPtr actor;
        BirdStrikeIgnore ignore;
        bool seen{};
    };
    FWeakObjectPtr bird_, root_;
    std::unordered_map<AActor*, Bystander> bystanders_;

    /// Visual replicas may have only a mesh. A pawn or hidden movement blocker supplies a root capsule.
    static UObject* movement_capsule(AActor* actor) {
        auto* root = object_field(actor, L"RootComponent");
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.CapsuleComponent"));
        return root && usable(type) && root->IsA(type) && root->GetOuterPrivate() == actor ? root : nullptr;
    }

public:
    /// Reconcile the current owner roster. Geometry, hit shape queries and damage remain active.
    void update(AActor* bird, std::span<AActor* const> actors) {
        auto* world = usable(bird) ? bird->GetWorld() : nullptr;
        if (!usable(world)) { clear(); return; }
        if (bird_.Get() != bird || !usable(root_.Get())) {
            clear();
            bird_ = bird;
            root_ = movement_capsule(bird);
            if (bird_.Get() != bird || !usable(root_.Get())) return;
        }
        for (auto& entry : bystanders_) entry.second.seen = false;
        for (auto* actor : actors) {
            if (!usable(actor) || actor == bird || actor->GetWorld() != world) continue;
            auto& row = bystanders_[actor];
            if (row.actor.Get() != actor) {
                if (!row.ignore.bind(root_.Get(), bird, actor, movement_capsule(actor))) continue;
                row.actor = actor;
            }
            row.seen = true;
        }
        std::erase_if(bystanders_, [](const auto& entry) { return !entry.second.seen; });
    }

    /// Release this bird's entries, preserving any still required by a strike or another bird.
    void clear() { bystanders_.clear(); bird_ = root_ = FWeakObjectPtr{}; }
};
