namespace enemy_poison {

constexpr std::string_view Blue =
    "/Game/MadeInAbyss/Effects/Enemy/Enemy_Abnormal_State/PS_Enemy_Blue_Poison.PS_Enemy_Blue_Poison";
constexpr std::string_view Red =
    "/Game/MadeInAbyss/Effects/Enemy/Enemy_Abnormal_State/PS_Enemy_Red_Poison.PS_Enemy_Red_Poison";

/// The nine names authored by BP_EnemyCoreLogic's OnStartPoison.
struct CloudNames {
    std::array<const wchar_t*, 3> vectors;
    const wchar_t* radius;
};
constexpr std::array CloudFields{
    CloudNames{{L"Smoke_Size", L"Smoke_Velocity", L"Smoke_Acceleration"}, L"Smoke_Radius"},
    CloudNames{{L"Bubble_Size", L"Bubble_Velocity", L"Bubble_Acceleration"}, L"Bubble_Radius"},
};
constexpr auto RingSize = L"Ring_Size";

/// Reads the renderer's actual parameter row, never a guessed size or a gameplay flag.
template <class T>
std::optional<T> parameter(const AnimRows& rows, const wchar_t* wanted, const wchar_t* field,
                           const wchar_t* reflection_type, std::uint8_t parameter_type) {
    const FName name(wanted, FNAME_Find);
    if (name == FName{}) return std::nullopt;
    for (std::int32_t index = 0; index < rows.count; ++index) {
        const auto row = rows.row(index);
        if (animation_field<FName>(row, L"Name", L"NameProperty") != name) continue;
        auto type = animation_field<std::uint8_t>(row, L"ParamType", L"ByteProperty");
        if (!type) type = animation_field<std::uint8_t>(row, L"ParamType", L"EnumProperty");
        if (type == parameter_type) return animation_field<T>(row, field, reflection_type);
    }
    return std::nullopt;
}

/// Captures only a live stock poison emitter still attached to the native enemy mesh.
std::optional<EnemyPoisonEffect> capture(AActor* actor) {
    auto* emitter = object_field(actor, L"PoisonEffect");
    auto* body = emitter ? object_field(actor, L"Mesh") : nullptr;
    auto* particle = emitter ? find(L"/Script/Engine.ParticleSystemComponent") : nullptr;
    if (!body || !usable(particle) || !emitter->IsA(static_cast<UClass*>(particle)) ||
        object_field(emitter, L"AttachParent") != body) return {};
    const AnimRow component{emitter->GetClassPrivate(), emitter};
    auto* active = scalar(component.type, L"bIsActive", L"BoolProperty", 1, component.type->GetStructureSize());
    if (!active || !static_cast<FBoolProperty*>(active)->GetPropertyValueInContainer(emitter)) return {};
    auto* asset = object_field(emitter, L"Template");
    const auto path = asset ? item_name(asset->GetPathName()) : std::string{};
    if (path != Blue && path != Red) return {};

    const auto socket = animation_field<FName>(component, L"AttachSocketName", L"NameProperty");
    const auto scale = animation_field<std::array<float, 3>>(component, L"RelativeScale3D", L"StructProperty");
    const auto rows = animation_rows(component, L"InstanceParameters", L"/Script/Engine.ParticleSysParam", 32);
    if (!socket || !scale || !rows.type || (*socket != FName{} && !has_item_socket(body, *socket))) return {};
    EnemyPoisonEffect result{};
    result.color = path == Blue ? EnemyPoisonColor::blue : EnemyPoisonColor::red;
    if (*socket != FName{}) result.socket = item_name(socket->ToString());
    result.scale = *scale;
    constexpr std::uint8_t ScalarParam = 1, VectorParam = 3; // EParticleSysParamType in UE4.25.
    for (std::size_t index = 0; index < result.clouds.size(); ++index) {
        auto& cloud = result.clouds[index];
        const auto& names = CloudFields[index];
        const std::array fields{&cloud.size, &cloud.velocity, &cloud.acceleration};
        for (std::size_t item = 0; item < fields.size(); ++item) {
            const auto value = parameter<std::array<float, 3>>(rows, names.vectors[item],
                L"Vector", L"StructProperty", VectorParam);
            if (!value) return {};
            *fields[item] = *value;
        }
        const auto radius = parameter<float>(rows, names.radius, L"Scalar", L"FloatProperty", ScalarParam);
        if (!radius) return {};
        cloud.radius = *radius;
    }
    const auto ring = parameter<std::array<float, 3>>(rows, RingSize, L"Vector", L"StructProperty", VectorParam);
    if (!ring) return {};
    result.ring_size = *ring;
    return valid_enemy_poison_effect(result) ? std::optional{std::move(result)} : std::nullopt;
}

/// Configures only the authored named inputs on the newly added replica component.
template <class Value>
struct Setter {
    UFunction* call{};
    FProperty* name{};
    FProperty* value{};

    Setter(UObject* emitter, const wchar_t* path, std::wstring_view kind) {
        call = function(path, 2, 32);
        if (!call || !emitter->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return;
        name = scalar(call, L"ParameterName", L"NameProperty", sizeof(FName), call->GetParmsSize());
        value = scalar(call, L"Param", kind, sizeof(Value), call->GetParmsSize());
    }

    void set(UObject* emitter, const wchar_t* key, const Value& amount) const {
        alignas(16) std::array<std::byte, 32> frame{};
        *name->ContainerPtrToValuePtr<FName>(frame.data()) = FName(key, FNAME_Add);
        *value->ContainerPtrToValuePtr<Value>(frame.data()) = amount;
        emitter->ProcessEvent(call, frame.data());
    }
};

bool activate(UObject* emitter, const EnemyPoisonEffect& poison) {
    if (!usable(emitter)) return false;
    const Setter<std::array<float, 3>> vector(emitter, L"/Script/Engine.FXSystemComponent:SetVectorParameter", L"StructProperty");
    const Setter<float> number(emitter, L"/Script/Engine.FXSystemComponent:SetFloatParameter", L"FloatProperty");
    auto* call = function(L"/Script/Engine.ActorComponent:Activate", 1, 8);
    if (!vector.name || !vector.value || !number.name || !number.value || !call ||
        !emitter->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
    auto* reset = scalar(call, L"bReset", L"BoolProperty", 1, call->GetParmsSize());
    if (!reset) return false;
    for (std::size_t index = 0; index < poison.clouds.size(); ++index) {
        const auto& cloud = poison.clouds[index];
        const auto& names = CloudFields[index];
        vector.set(emitter, names.vectors[0], cloud.size);
        vector.set(emitter, names.vectors[1], cloud.velocity);
        vector.set(emitter, names.vectors[2], cloud.acceleration);
        number.set(emitter, names.radius, cloud.radius);
    }
    vector.set(emitter, RingSize, poison.ring_size);
    alignas(8) std::array<std::byte, 8> frame{};
    emitter->ProcessEvent(call, frame.data());
    return true;
}

} // namespace enemy_poison

/// Owns only the stock poison component attached to this inert replica.
class EnemyPoisonDisplay {
    std::optional<EnemyPoisonEffect> shown_;
    RemoteEffectSlot effect_;
    ULONGLONG retry_at_{};

    /// Stock OnStopPoison destroys the attached emitter before clearing its reference.
    void stop() {
        auto* component = owned_effect_component(effect_);
        auto* destroy = component ? function(L"/Script/Engine.ActorComponent:K2_DestroyComponent", 1, 16) : nullptr;
        auto* caller = destroy ? scalar(destroy, L"Object", L"ObjectProperty", sizeof(UObject*), destroy->GetParmsSize()) : nullptr;
        if (caller) {
            alignas(16) std::array<std::byte, 16> frame{};
            *caller->ContainerPtrToValuePtr<UObject*>(frame.data()) = effect_.owner.Get();
            component->ProcessEvent(destroy, frame.data());
            effect_ = {};
        } else {
            stop_remote_effect(effect_);
        }
    }

public:
    void clear() {
        stop();
        shown_.reset();
        retry_at_ = 0;
    }

    /// The network record changes only when the authority's native particle state changes.
    void update(AActor* actor, const EnemyPoisonEffect* desired, ULONGLONG now) {
        if (!desired) {
            if (shown_) clear();
            return;
        }
        if (!shown_ || !(*shown_ == *desired)) {
            clear();
            shown_ = *desired;
        }
        if (now < retry_at_ || owned_effect_component(effect_)) return;
        retry_at_ = now + 1000;
        CharacterEffect effect{};
        effect.asset = desired->color == EnemyPoisonColor::blue ? enemy_poison::Blue : enemy_poison::Red;
        effect.socket = desired->socket;
        effect.scale = desired->scale;
        if (!spawn_remote_effect(effect_, actor, effect, false, false) ||
            !enemy_poison::activate(owned_effect_component(effect_), *desired)) stop();
    }
};
