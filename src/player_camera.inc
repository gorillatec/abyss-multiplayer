/// A single local sightline, shared by the name tags and both kinds of party replica.
struct PartyCamera {
    std::array<float, 3> eye{};
    bool available{};

    PartyCamera(AActor* player, Pose focus, bool needed) {
        auto* manager = needed ? object_field(object_field(player, L"Controller"), L"PlayerCameraManager") : nullptr;
        available = manager && components(manager, L"/Script/Engine.PlayerCameraManager:GetCameraLocation", eye);
        if (!available) eye = {focus.x, focus.y, focus.z + 100.f};
    }
};

struct CameraFade {
    float alpha{1.f};
    std::uint64_t last_update{};

    /// Closest points on the camera segment and the upright capsule's central axis.
    static bool blocks(const std::array<float, 3>& eye, Pose focus, Pose center, float radius, float height) {
        if (!(radius > 0.f && height >= radius)) return false;
        const float dx = focus.x - eye[0], dy = focus.y - eye[1], dz = focus.z - eye[2];
        const float x = center.x - eye[0], y = center.y - eye[1], z = center.z - eye[2];
        const float horizontal = dx * dx + dy * dy;
        const float length2 = horizontal + dz * dz;
        if (!(length2 > 1.f)) return false;
        const float dot = x * dx + y * dy;
        const float t = horizontal > 0.f ? std::clamp(dot / horizontal, 0.f, 1.f) : 0.f;
        const float axis = z + std::clamp(t * dz - z, radius - height, height - radius);
        const float along = std::clamp((dot + axis * dz) / length2, 0.f, 1.f);
        const float a = x - along * dx, b = y - along * dy, c = axis - along * dz;
        const float width = radius + 8.f; // Allow for clothing outside the movement capsule.
        return a * a + b * b + c * c <= width * width;
    }

    bool advance(bool blocked, std::uint64_t now) {
        const float step = std::min(1.f, static_cast<float>(now - last_update) / 150.f);
        last_update = now;
        const auto old = alpha;
        alpha = blocked ? std::max(.12f, alpha - step) : std::min(1.f, alpha + step);
        return alpha != old;
    }
};

/// Include every owned piece, including a tool or a companion's secondary attachment.
template<class Visual, class Visit>
void visit_party_meshes(const Visual& visual, Visit visit) {
    visit(visual.actor, L"SkeletalMeshComponent");
    for (const auto& part : visual.parts) visit(part, L"SkeletalMeshComponent");
    visit(visual.held_actor, visual.held_item && visual.held_item->skeletal ? L"SkeletalMeshComponent" : L"StaticMeshComponent");
    if constexpr (requires { visual.attachment; }) visit(visual.attachment.held_actor, L"StaticMeshComponent");
}

void set_camera_alpha(UObject* mesh, float value);

/// Use UCel's alpha on the mod's own mesh components. Never touch the stock pawn or its collision.
template<class Visual>
void fade_party_member(Visual& visual, const PartyCamera& camera, Pose local, Pose center, ULONGLONG now,
                       bool tool_changed) {
    const auto size = visual.collision.dimensions();
    const bool blocked = camera.available && CameraFade::blocks(camera.eye, local, center, size.radius, size.half_height);
    if (!visual.fade.advance(blocked, now) && !(tool_changed && visual.fade.alpha < 1.f)) return;
    visit_party_meshes(visual, [&](const FWeakObjectPtr& owner, const wchar_t* property) {
        auto* actor = owner.Get();
        auto* mesh = object_field(actor, property);
        if (mesh && mesh->GetOuterPrivate() == actor) set_camera_alpha(mesh, visual.fade.alpha);
    });
}
