/// Convert a template offset or animation socket into a world-space visual anchor.
std::array<float, 3> effect_position(const ItemTransform& pose, const std::array<float, 3>& offset) {
    std::array<float, 3> result{pose.Translation.X, pose.Translation.Y, pose.Translation.Z};
    if (offset == std::array<float, 3>{}) return result;
    auto* lib = find(L"/Script/Engine.Default__KismetMathLibrary");
    auto* call = function(L"/Script/Engine.KismetMathLibrary:TransformLocation", 3, 96, true);
    if (!usable(lib) || !call || lib->GetClassPrivate() != call->GetOuterPrivate()) return result;
    const auto size = call->GetParmsSize();
    auto* transform = scalar(call, L"T", L"StructProperty", sizeof(ItemTransform), size);
    auto* input = scalar(call, L"Location", L"StructProperty", sizeof(result), size);
    auto* out = scalar(call, L"ReturnValue", L"StructProperty", sizeof(result), size);
    if (!transform || !input || !out) return result;
    alignas(16) std::array<std::byte, 96> frame{};
    std::memcpy(transform->ContainerPtrToValuePtr<void>(frame.data()), &pose, sizeof(pose));
    std::memcpy(input->ContainerPtrToValuePtr<void>(frame.data()), offset.data(), sizeof(result));
    lib->ProcessEvent(call, frame.data());
    std::memcpy(result.data(), out->ContainerPtrToValuePtr<void>(frame.data()), sizeof(result));
    return result;
}

/// A remote timed item owns cosmetic components only. The map simulator alone starts
/// MIATimedDevice, registers the pickup and applies its gameplay effects.
struct TimedItemVisual {
    FWeakObjectPtr light, emitter;
    float intensity{};
    ULONGLONG refresh_at{};
    bool started{};

    /// Resolve the most derived component template, including inherited device defaults.
    static UObject* component(UClass* type, const wchar_t* suffix, const wchar_t* component_type) {
        auto* expected = static_cast<UClass*>(find(component_type));
        if (!usable(expected)) return nullptr;
        for (int i = 0; i < 3 && usable(type); ++i, type = type->GetSuperClass()) {
            auto* object = find((type->GetPathName() + L":" + suffix).c_str());
            if (usable(object) && object->GetOuterPrivate() == type && object->IsA(expected)) return object;
        }
        return nullptr;
    }

    /// The torch tip sits above the actor pivot. Use the final stock drop rotation for sloped surfaces.
    static std::array<float, 3> location(const PlayerThrowEvent& event, UObject* tip) {
        std::array<float, 3> result{event.pose.x, event.pose.y, event.pose.z};
        if (!tip) return result;
        const auto offset = animation_field<std::array<float, 3>>({tip->GetClassPrivate(), tip}, L"RelativeLocation", L"StructProperty");
        if (!offset || !(std::hypot((*offset)[0], (*offset)[1], (*offset)[2]) <= 200)) return result;
        return effect_position(throw_landing::transform_for(event), *offset);
    }

    /// Configure only an inert local light, using the same component fields as the cooked actor.
    void start(AActor* mesh, const PlayerThrowEvent& event, float remaining) {
        started = true;
        const auto path = registered_device_class(static_cast<int>(event.item));
        if (path.empty() || !usable(mesh) || !event.landed || remaining <= 0 || remaining > 750) return;
        auto* type = load_stock_class(std::wstring(path).c_str());
        auto* parent = usable(type) ? type->GetSuperClass() : nullptr;
        if (!usable(parent) || !throw_landing::device_type(parent)) return;
        auto* tip = component(type, L"EffectParticlePoint_GEN_VARIABLE", L"/Script/Engine.ArrowComponent");
        const auto point = location(event, tip);
        auto* device = component(type, L"MIATimedDevice_GEN_VARIABLE", L"/Script/MadeInAbyss.MIATimedDeviceComponent");
        if (auto* asset = object_field(device, L"ActivatedParticleTemplate")) {
            auto* particle = spawn_stock_particle(mesh, item_name(asset->GetPathName()), point, {});
            if (usable(particle)) emitter = particle;
        }
        auto* source = component(type, L"PointLight_GEN_VARIABLE", L"/Script/Engine.PointLightComponent");
        if (!source) return; // Smoke signals have no point light.
        const AnimRow row{source->GetClassPrivate(), source};
        const auto strength = animation_field<float>(row, L"Intensity", L"FloatProperty");
        const auto radius = animation_field<float>(row, L"AttenuationRadius", L"FloatProperty");
        if (!strength || !radius || !(*strength > 0 && *strength <= 100000 && *radius > 0 && *radius <= 10000)) return;
        intensity = *strength;
        auto* klass = static_cast<UClass*>(find(L"/Script/Engine.PointLight"));
        if (!usable(klass)) return;
        auto* actor = spawn_actor(mesh->GetWorld(), klass, {point[0], point[1], point[2]}, true, nullptr,
            [&](AActor* spawned) {
                auto* target = object_field(spawned, L"LightComponent");
                if (!target || target->GetClassPrivate() != source->GetClassPrivate()) return false;
                const auto extent = row.type->GetPropertiesSize();
                auto* color = scalar(target, L"LightColor", L"StructProperty", 4, extent);
                if (!color) return false;
                color->CopyCompleteValue(color->ContainerPtrToValuePtr<void>(target), color->ContainerPtrToValuePtr<void>(source));
                return make_movable(target) &&
                    menu_ui::set(target, L"/Script/Engine.LightComponentBase:SetCastShadows", L"bNewValue", L"BoolProperty", false) &&
                    menu_ui::set(target, L"/Script/Engine.LocalLightComponent:SetAttenuationRadius", L"newRadius", L"FloatProperty", *radius) &&
                    menu_ui::set(target, L"/Script/Engine.LightComponent:SetIntensity", L"NewIntensity", L"FloatProperty", intensity);
            });
        if (!actor) return;
        light = enemy_identity(actor);
        if (light.Get() != actor || !menu_ui::set(actor, L"/Script/Engine.Actor:SetLifeSpan", L"InLifespan", L"FloatProperty", remaining))
            actor->K2_DestroyActor();
    }

    /// The common timed-device Blueprint fades its point light over the last three seconds.
    void fade(float remaining, ULONGLONG now) {
        if (!intensity || remaining > 3 || now < refresh_at) return;
        refresh_at = now + 50;
        if (auto* actor = light.Get()) {
            auto* lamp = object_field(actor, L"LightComponent");
            if (lamp) menu_ui::set(lamp, L"/Script/Engine.LightComponent:SetIntensity", L"NewIntensity",
                                    L"FloatProperty", intensity * std::clamp(remaining / 3.f, 0.f, 1.f));
        }
    }

    void clear() const {
        if (auto* actor = static_cast<AActor*>(light.Get()); usable(actor)) actor->K2_DestroyActor();
        if (auto* particle = emitter.Get(); usable(particle))
            menu_ui::no_args(particle, L"/Script/Engine.ActorComponent:Deactivate");
    }
};
