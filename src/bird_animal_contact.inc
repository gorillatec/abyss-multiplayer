/// Detects local stock animal contact for one native Corpse-Weeper owned by this map simulator.
class BirdAnimalContact {
    struct Sample {
        FWeakObjectPtr actor;
        Pose pose;
        BirdContactCapsule capsule;
        bool attempted{};
    };
    Sample bird_; ///< Last real body position, independent of the planned flight.
    static constexpr std::size_t Capacity = MaxSharedEnemies * 2;
    std::array<Sample, Capacity> animals_{}; ///< Only nearby members of the authoritative roster.
    std::size_t count_{};
    ULONGLONG sampled_at_{};

    static constexpr auto BirdClass =
        L"/Game/MadeInAbyss/Enemies/1100Nakikabane/AI/BP_1100Nakikabane.BP_1100Nakikabane_C";
    static constexpr float CapsuleLimit = 512.0f; ///< Maximum supported stock capsule in centimetres.

    /// Reads only the exact stock movement capsule, accepting tilted roots only if the shape is a sphere.
    static std::optional<BirdContactCapsule> shape(AActor* actor) {
        auto* body = object_field(actor, L"CapsuleComponent");
        if (!body || object_field(actor, L"RootComponent") != body || body->GetOuterPrivate() != actor ||
            !actor->GetActorEnableCollision()) return {};
        const auto radius = native_float(body, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleRadius");
        const auto height = native_float(body, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
        if (!radius || !height || !(*radius > 0.0f && *height >= *radius && *height <= CapsuleLimit)) return {};
        if (*radius != *height) {
            const auto rotation = actor->K2_GetActorRotation();
            if (std::abs(std::remainder(rotation.GetPitch(), 360.0)) > 0.1 ||
                std::abs(std::remainder(rotation.GetRoll(), 360.0)) > 0.1) return {};
        }
        return BirdContactCapsule{*radius, *height};
    }

    /// Preserves the stock animal's death callbacks rather than retiring its actor directly.
    static bool finish(AActor* animal, const FWeakObjectPtr& identity) {
        auto* death = function(L"/Script/MadeInAbyss.MIAAICharacterBase:InstantDeath", 0, 1);
        if (!death || !animal->IsA(static_cast<UClass*>(death->GetOuterPrivate())) || !PeerHealthHud::living(animal)) return false;
        animal->ProcessEvent(death, nullptr);
        auto* survivor = static_cast<AActor*>(identity.Get());
        return !usable(survivor) || !PeerHealthHud::living(survivor) ||
            native_float(survivor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(1) <= 0;
    }

    /// The verified stock rooted encounter families stay outside the wildlife contact rule.
    static bool rooted(AActor* animal) {
        if (stock_vine_sleep(animal)) return true;
        auto* mesh = object_field(object_field(animal, L"Mesh"), L"SkeletalMesh");
        return mesh && stock_vine_stopper_mesh(item_name(mesh->GetPathName()));
    }

    /// Interpolates only the observed physics positions.
    static Pose point(const Pose& start, const Pose& end, float time) {
        return {start.x + (end.x - start.x) * time, start.y + (end.y - start.y) * time, start.z + (end.z - start.z) * time};
    }

    /// An overlap cannot count through solid cover between the two capsule axes.
    static bool clear_contact(AActor* bird, AActor* animal, Pose a, Pose b, BirdContactCapsule first,
                              BirdContactCapsule other, std::span<AActor* const> bystanders) {
        const auto a_low = a.z - first.axis(), a_high = a.z + first.axis();
        const auto b_low = b.z - other.axis(), b_high = b.z + other.axis();
        if (a_high < b_low) { a.z = a_high; b.z = b_low; }
        else if (b_high < a_low) { a.z = a_low; b.z = b_high; }
        else a.z = b.z = (std::max(a_low, b_low) + std::min(a_high, b_high)) * 0.5f;
        if (loot_distance_squared(a, b) < 0.01f) return true;
        return bird_flight_clear(bird, a, b, {animal, nullptr, nullptr}, BirdSweep::talon_sight, bystanders).value_or(false);
    }

public:
    /// Samples only authenticated, same-world living actors already admitted to the map owner's enemy roster.
    bool update(AActor* bird, std::span<AActor* const> animals, ULONGLONG now, std::span<AActor* const> bystanders) {
        constexpr ULONGLONG SampleMs = 33;
        if (sampled_at_ && now - sampled_at_ < SampleMs) return false;
        auto* world = usable(bird) ? bird->GetWorld() : nullptr;
        const auto body = usable(world) && bird->GetClassPrivate()->GetPathName() == BirdClass &&
            PeerHealthHud::living(bird) ? shape(bird) : std::nullopt;
        if (!body) { bird_ = {}; count_ = 0; sampled_at_ = 0; return false; }
        const auto current = actor_pose(bird);
        if (!finite(current)) { bird_ = {}; count_ = 0; sampled_at_ = 0; return false; }
        const auto elapsed = now - sampled_at_;
        const bool moved = bird_.actor.Get() == bird && bird_.capsule == *body &&
                           bird_contact_segment(bird_.pose, current, elapsed);
        const auto start = moved ? bird_.pose : current;
        std::array<Sample, Capacity> next{};
        std::size_t count{};
        bool changed{};
        for (auto* animal : animals) {
            if (count == next.size()) break;
            if (!usable(animal) || animal == bird || animal->GetWorld() != world ||
                animal->GetClassPrivate()->GetPathName() == BirdClass) continue;
            const auto center = actor_pose(animal);
            constexpr float BroadRange = CapsuleLimit * 2.0f + 1000.0f;
            if (!finite(center) || loot_distance_squared(current, center) > BroadRange * BroadRange ||
                !ordinary_enemy(animal, world) || !ordinary_enemy_damage_target(animal) || rooted(animal) ||
                enemy_flag(animal, L"bHidden").value_or(true)) continue;
            const auto capsule = shape(animal);
            if (!capsule) continue;
            auto& incoming = next[count++];
            incoming = {enemy_identity(animal), center, *capsule, false};
            if (incoming.actor.Get() != animal) continue;
            const auto end = animals_.begin() + count_;
            const auto prior = moved ? std::find_if(animals_.begin(), end, [animal](const Sample& item) {
                return item.actor.Get() == animal;
            }) : end;
            const bool tracked = prior != end && prior->capsule == *capsule && bird_contact_segment(prior->pose, center, elapsed);
            const auto from = tracked ? prior->pose : center;
            const auto bird_from = tracked ? start : current;
            const auto contact = bird_capsule_contact(bird_from, current, *body, from, center, *capsule);
            if (!contact) continue;
            incoming.attempted = (tracked && prior->attempted) ||
                clear_contact(bird, animal, point(bird_from, current, *contact), point(from, center, *contact), *body, *capsule, bystanders);
            if (incoming.attempted && (!tracked || !prior->attempted)) {
                changed |= finish(animal, incoming.actor);
            }
        }
        bird_ = {enemy_identity(bird), current, *body, false};
        animals_.swap(next);
        count_ = count;
        sampled_at_ = now;
        return changed;
    }
};
