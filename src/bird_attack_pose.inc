/// Levels the animated body of attacking Corpse-Weepers while their upright movement capsules stay under stock control.
class BirdAttackPoses {
    struct Entry {
        FWeakObjectPtr bird, mesh;
        ULONGLONG observed{}, updated{};
        float base_roll{}, applied{};
    };
    std::vector<Entry> entries_; ///< Only attacking birds and birds blending out of a strike.

    static std::optional<std::array<float, 3>> relative(UObject* mesh) {
        if (!usable(mesh)) return {};
        return animation_field<std::array<float, 3>>({mesh->GetClassPrivate(), mesh}, L"RelativeRotation", L"StructProperty");
    }

    /// The shipped mesh faces +Y inside its parent capsule (relative yaw -90). Local roll lowers its beak.
    static bool set_lean(Entry& e, float lean) {
        auto* mesh = e.mesh.Get();
        auto rot = relative(mesh);
        if (!rot || std::abs((*rot)[0]) > 0.2f || std::abs(std::remainder((*rot)[1] + 90.0f, 360.0f)) > 0.2f ||
            std::abs(std::remainder((*rot)[2] - (e.base_roll - e.applied), 360.0f)) > 0.2f) return false;
        auto* call = function(L"/Script/Engine.SceneComponent:K2_SetRelativeRotation", 4, 256);
        auto* arg = call ? scalar(call, L"NewRotation", L"StructProperty", sizeof(*rot), call->GetParmsSize()) : nullptr;
        if (!arg) return false;
        alignas(16) std::array<std::byte, 256> frame{};
        (*rot)[2] = e.base_roll - lean;
        *arg->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = *rot;
        mesh->ProcessEvent(call, frame.data());
        e.applied = lean;
        return true;
    }

    /// Signed elevation in the bird's forward plane stays continuous as the authored head passes behind the pelvis.
    static std::optional<float> body_angle(AActor* bird, UObject* mesh) {
        static const FName pelvis(L"base-Pelvis", FNAME_Find), head(L"base-1100_Head", FNAME_Find);
        ItemTransform from{}, to{};
        if (!item_world_transform(mesh, pelvis, from) || !item_world_transform(mesh, head, to)) return {};
        const auto delta_x = to.Translation.X - from.Translation.X, delta_y = to.Translation.Y - from.Translation.Y;
        const float yaw = static_cast<float>(bird->K2_GetActorRotation().GetYaw()) * DegreesToRadians;
        const float forward = delta_x * std::cos(yaw) + delta_y * std::sin(yaw), up = to.Translation.Z - from.Translation.Z;
        if (!std::isfinite(forward) || !std::isfinite(up) || std::hypot(forward, up) < 1.0f) return {};
        return std::atan2(up, forward) / DegreesToRadians;
    }

public:
    /// Reuse the native montage already sampled for replication to identify attacks on this exact stock species.
    void observe(AActor* bird, UObject* montage, ULONGLONG now) {
        static const FName strike(L"AM_1100_Talons_Attack", FNAME_Add), windup(L"AM_1100_Talons_Start", FNAME_Add),
                           hover(L"AM_1100_Hover_Attack", FNAME_Add);
        const auto name = montage ? montage->GetNamePrivate() : FName{};
        const bool attack = name == strike || name == windup || name == hover;
        for (auto& e : entries_) if (e.bird.Get() == bird) { e.observed = attack ? now : 0; return; }
        if (!attack) return;
        auto* mesh = object_field(bird, L"Mesh");
        const auto rot = relative(mesh);
        if (rot && object_field(mesh, L"AttachParent") == object_field(bird, L"CapsuleComponent"))
            entries_.push_back({FWeakObjectPtr(bird), FWeakObjectPtr(mesh), now, now, (*rot)[2]});
    }

    /// Restore the authored mesh rotation when the strike ends or the replicated bird leaves the active world.
    void tick(UWorld* world, ULONGLONG now) {
        std::erase_if(entries_, [&](Entry& e) {
            auto* bird = static_cast<AActor*>(e.bird.Get());
            auto* mesh = e.mesh.Get();
            if (!usable(mesh)) return true;
            if (!usable(bird) || bird->GetWorld() != world || object_field(bird, L"Mesh") != mesh) {
                if (e.applied) set_lean(e, 0.0f);
                return true;
            }
            // A solo owner observes montages on the 200 ms census. A real end still clears observed immediately.
            const bool attack = e.observed && now - e.observed <= 350;
            const auto angle = attack ? body_angle(bird, mesh) : std::nullopt;
            const float dt = static_cast<float>(now - e.updated) / 1000.0f;
            e.updated = now;
            const float lean = bird_attack_lean(angle.value_or(e.applied), e.applied, dt);
            if (lean != e.applied && !set_lean(e, lean)) return true;
            return !attack && lean == 0.0f;
        });
    }
};
