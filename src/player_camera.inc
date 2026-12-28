/// A single local sightline, shared by the name tags and both kinds of party replica.
struct PartyCamera {
    std::array<float, 3> eye{};
    float radius{}, half_height{};
    bool available{};

    PartyCamera(AActor* player, Pose focus, bool needed) {
        auto* manager = needed ? object_field(object_field(player, L"Controller"), L"PlayerCameraManager") : nullptr;
        available = manager && components(manager, L"/Script/Engine.PlayerCameraManager:GetCameraLocation", eye);
        if (available) {
            if (const auto shape = RemotePlayerCollision::measure(player, focus)) {
                radius = shape->radius;
                half_height = shape->half_height;
            }
        }
        if (!available) eye = {focus.x, focus.y, focus.z + 100.f};
    }
};

/// After a local catch the spring arm can still be blending from the old position.
/// Keep the controller's view unless its own path is blocked close to the rider.
std::optional<std::array<float, 3>> rope_restore_view(AActor* player, UObject* controller, auto trace) {
    auto* view = animation_object(controller, L"/Script/Engine.Controller:GetViewTarget");
    auto* tps = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIATPSCameraBase"));
    if (!view || !usable(tps) || !view->IsA(tps) || view->GetWorld() != player->GetWorld() ||
        object_field(player, L"Controller") != controller ||
        checked_native_bool(controller, L"/Script/Engine.Controller:IsLookInputIgnored") != false) return {};
    auto* arm = object_field(view, L"SpringArmComponent");
    if (!arm || arm->GetOuterPrivate() != view ||
        !native_bool(arm, L"/Script/Engine.SpringArmComponent:IsCollisionFixApplied")) return {};

    const auto length = animation_field<float>({arm->GetClassPrivate(), arm}, L"TargetArmLength", L"FloatProperty");
    const auto at = actor_pose(player);
    const PartyCamera camera(player, at, true);
    if (!length || !std::isfinite(*length) || *length <= 0.f || !finite(at) || !camera.available) return {};
    const auto close = std::min(100.f, *length / 3.f);
    if (std::hypot(camera.eye[0] - at.x, camera.eye[1] - at.y, camera.eye[2] - at.z) > close) return {};

    std::array<float, 3> rotation{};
    if (!components(controller, L"/Script/Engine.Controller:GetControlRotation", rotation)) return {};
    const std::array<float, 3> origin{at.x, at.y, at.z};
    const auto pitch = rotation[0] * DegreesToRadians;
    const auto blocked = [&](float yaw, float distance) {
        const auto horizontal = distance * std::cos(pitch);
        return trace(origin, std::array<float, 3>{at.x - horizontal * std::cos(yaw * DegreesToRadians),
                        at.y - horizontal * std::sin(yaw * DegreesToRadians), at.z - distance * std::sin(pitch)});
    };
    if (blocked(rotation[1], close) != true) return {};
    for (const auto turn : {90.f, -90.f, 135.f, -135.f, 180.f}) {
        const auto yaw = std::remainder(rotation[1] + turn, 360.f);
        if (blocked(yaw, *length) != false) continue;
        rotation[1] = yaw;
        return rotation;
    }
    return {};
}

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
        const float along = (dot + axis * dz) / length2;
        if (along <= 0.f || along >= 1.f) return false;
        const float a = x - along * dx, b = y - along * dy, c = axis - along * dz;
        const float width = radius + 8.f; // Allow for clothing outside the movement capsule.
        return a * a + b * b + c * c <= width * width;
    }

    bool advance(bool blocked, std::uint64_t now) {
        // UCelSceneActor blends CameraVisibility at 0.2 per 60 Hz frame.
        const float step = last_update ? std::min(1.f, static_cast<float>(now - last_update) * .012f) : 1.f;
        last_update = now;
        const auto old = alpha;
        const float goal = blocked ? 0.f : 1.f;
        alpha += (goal - alpha) * step;
        if (std::abs(goal - alpha) < .004f) alpha = goal;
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
    auto radius = size.radius > 0 ? size.radius : camera.radius;
    auto height = size.half_height > 0 ? size.half_height : camera.half_height;
    if constexpr (requires { visual.capsule; }) {
        if (visual.capsule) {
            radius = visual.capsule->radius;
            height = visual.capsule->half_height;
        } else center.z += height; // The companion mesh originates at its feet.
    }
    const bool blocked = camera.available && CameraFade::blocks(camera.eye, local, center, radius, height);
    if (!visual.fade.advance(blocked, now) && !(tool_changed && visual.fade.alpha < 1.f)) return;
    visit_party_meshes(visual, [&](const FWeakObjectPtr& owner, const wchar_t* property) {
        auto* actor = owner.Get();
        auto* mesh = object_field(actor, property);
        if (mesh && mesh->GetOuterPrivate() == actor) set_camera_alpha(mesh, visual.fade.alpha);
    });
}
