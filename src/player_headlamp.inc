// The helmet aims independently of the head bone. Sample what the stock device actually
// renders, including its separately enabled climbing cone and the fill ahead of the lamp.
Headlamp capture_headlamp(AActor* player, const Pose& pawn) {
    Headlamp result{};
    auto* manager = holding_manager(player);
    auto* item = object_field(manager, L"CurrentHeadLightItem");
    if (!item || manager->GetOuterPrivate() != player || item->GetWorld() != player->GetWorld() ||
        stock_menu_flag(item, L"bHidden")) return {};
    constexpr std::array names{L"SpotLight_Normal", L"SpotLight_Climbing", L"PointLight"};
    const float angle = pawn.yaw * DegreesToRadians, c = std::cos(angle), s = std::sin(angle);
    for (std::size_t i = 0; i < names.size(); ++i) {
        auto* source = object_field(item, names[i]);
        if (!source || source->GetOuterPrivate() != item || !visible_part(source)) continue;
        std::array<float, 3> p{}, r{};
        if (!components(source, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", p)) continue;
        const auto scale = i == 2 ? 8.f : 2.f;
        const auto dx = p[0] - pawn.x, dy = p[1] - pawn.y, dz = p[2] - pawn.z;
        if (!(std::hypot(dx, dy, dz) <= 100 * scale)) continue;
        const auto offset = [scale](float v) { return static_cast<std::int8_t>(std::lround(v / scale)); };
        const auto field = [&](const wchar_t* key, float step = 1.f) {
            const auto v = animation_field<float>({source->GetClassPrivate(), source}, key, L"FloatProperty").value_or(0) / step;
            return static_cast<std::uint8_t>(v > 0 && v <= 255 ? std::lround(v) : 0);
        };
        LampLight light{};
        light.offset = {offset(c*dx+s*dy), offset(c*dy-s*dx), offset(dz)};
        light.intensity = field(L"Intensity");
        light.radius = field(L"AttenuationRadius", 50);
        if (i != 2) {
            if (!components(source, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", r)) continue;
            light.pitch = static_cast<std::int16_t>(std::lround(std::remainder(r[0], 360.f) * 100));
            light.yaw = static_cast<std::int16_t>(std::lround(std::remainder(r[1] - pawn.yaw, 360.f) * 100));
            light.inner = field(L"InnerConeAngle");
            light.outer = field(L"OuterConeAngle");
        }
        if (light.intensity && light.valid(i)) result[i] = light;
    }
    return result;
}

// Use only non-colliding engine lights. No gameplay device, player-zero camera tick or
// environment-light overlap actors. All stock helmets use unitless climbing light,
// candelas for the other two, and the same gray point-light color.
bool configure_headlamp(AActor* actor, std::size_t slot, const LampLight& light) {
    auto* target = object_field(actor, L"LightComponent");
    if (!target || !make_movable(target)) return false;
    if (slot == 2) {
        auto* color = scalar(target, L"LightColor", L"StructProperty", 4, target->GetClassPrivate()->GetPropertiesSize());
        if (!color) return false;
        *color->ContainerPtrToValuePtr<std::uint32_t>(target) = 0xffc8c8c8;
    } else if (!menu_ui::set(target, L"/Script/Engine.SpotLightComponent:SetInnerConeAngle",
                             L"NewInnerConeAngle", L"FloatProperty", float(light.inner)) ||
               !menu_ui::set(target, L"/Script/Engine.SpotLightComponent:SetOuterConeAngle",
                             L"NewOuterConeAngle", L"FloatProperty", float(light.outer))) return false;
    return menu_ui::set(target, L"/Script/Engine.LightComponentBase:SetCastShadows", L"bNewValue", L"BoolProperty", false) &&
           menu_ui::set(target, L"/Script/Engine.LocalLightComponent:SetIntensityUnits", L"NewIntensityUnits",
                        L"EnumProperty", static_cast<std::uint8_t>(slot != 1)) &&
           menu_ui::set(target, L"/Script/Engine.LocalLightComponent:SetAttenuationRadius", L"NewRadius",
                        L"FloatProperty", light.radius * 50.f) &&
           menu_ui::set(target, L"/Script/Engine.LightComponent:SetIntensity", L"NewIntensity",
                        L"FloatProperty", float(light.intensity));
}

void present_headlamp(Proxy& proxy, UWorld* world, const Headlamp& sample, ULONGLONG now) {
    if (!proxy.lamp_at && sample == Headlamp{}) return;
    const float mix = 1.f - std::exp(-float(now - proxy.lamp_at) / 40.f);
    proxy.lamp_at = sample == Headlamp{} ? 0 : now;
    for (std::size_t i = 0; i < sample.size(); ++i) {
        const auto& light = sample[i];
        auto& beam = proxy.lamps[i];
        if (!light.intensity) {
            if (beam.applied.intensity || beam.retry_at) beam.clear();
            continue;
        }
        if (now < beam.retry_at) continue;
        auto* actor = static_cast<AActor*>(beam.actor.Get());
        const float t = usable(actor) ? mix : 1.f;
        const float scale = i == 2 ? 8.f : 2.f;
        auto& at = beam.offset;
        at.x += (light.offset[0] * scale - at.x) * t;
        at.y += (light.offset[1] * scale - at.y) * t;
        at.z += (light.offset[2] * scale - at.z) * t;
        at.yaw += std::remainder(light.yaw * .01f - at.yaw, 360.f) * t;
        beam.pitch += (light.pitch * .01f - beam.pitch) * t;
        const auto pose = aligned(proxy.pose, at);
        const auto& old = beam.applied;
        if (!usable(actor)) {
            auto* type = static_cast<UClass*>(find(i == 2 ? L"/Script/Engine.PointLight" : L"/Script/Engine.SpotLight"));
            if (!usable(type)) { beam.retry_at = now + 1000; continue; }
            actor = spawn_actor(world, type, pose, true, nullptr, [&](AActor* a) { return configure_headlamp(a, i, light); });
            if (!actor || (beam.actor = enemy_identity(actor)).Get() != actor || !renew(actor)) {
                if (usable(actor)) actor->K2_DestroyActor();
                beam.retry_at = now + 1000;
                continue;
            }
        } else if (old.intensity != light.intensity || old.radius != light.radius ||
                   old.inner != light.inner || old.outer != light.outer) {
            if (!configure_headlamp(actor, i, light)) { beam.clear(); continue; }
        }
        beam.applied = light;
        set_pose(actor, pose, beam.pitch);
    }
}
