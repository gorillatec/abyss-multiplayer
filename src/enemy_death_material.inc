/// Checked material access shared by the mod's transient skeletal components.
struct ReplicaMaterial {
    /// A checked native MID setter and its two reflected arguments.
    struct Setter {
        UFunction* call{};
        FProperty* key{}; // ParameterName is an FName.
        FProperty* value{}; // Value is a float or FLinearColor.
    };

    /// Binds a stock Blueprint-callable setter without assuming native offsets.
    static Setter parameter(const wchar_t* path, std::wstring_view kind, std::size_t width,
                            const wchar_t* value_name = L"Value") {
        auto* call = function(path, 2, 24);
        if (!call) return {};
        const auto size = call->GetParmsSize();
        auto* key = scalar(call, L"ParameterName", L"NameProperty", sizeof(FName), size);
        auto* value = scalar(call, value_name, kind, width, size);
        return key && value ? Setter{call, key, value} : Setter{};
    }

    /// Reads the actual slot, including a static override or the stock asset's fallback.
    static UObject* material_at(UObject* body, std::int32_t index) {
        auto* getter = function(L"/Script/Engine.PrimitiveComponent:GetMaterial", 2, 16);
        if (!getter || !body->IsA(static_cast<UClass*>(getter->GetOuterPrivate()))) return nullptr;
        const auto size = getter->GetParmsSize();
        auto* arg = scalar(getter, L"ElementIndex", L"IntProperty", sizeof(index), size);
        auto* result = scalar(getter, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        if (!arg || !result) return nullptr;
        alignas(16) std::array<std::byte, 16> frame{};
        *arg->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = index;
        body->ProcessEvent(getter, frame.data());
        auto* material = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        return usable(material) ? material : nullptr;
    }

    /// Create an override on the replica only. Never write to a mesh asset or a shared material.
    static UObject* instance(UObject* body, std::int32_t index) {
        auto* start = material_at(body, index);
        auto* dynamic = static_cast<UClass*>(find(L"/Script/Engine.MaterialInstanceDynamic"));
        if (!start || !usable(dynamic)) return nullptr;
        if (start->IsA(dynamic)) return start->GetOuterPrivate() == body ? start : nullptr;
        auto* create = function(L"/Script/Engine.PrimitiveComponent:CreateDynamicMaterialInstance", 4, 32);
        if (!create || !body->IsA(static_cast<UClass*>(create->GetOuterPrivate()))) return nullptr;
        const auto size = create->GetParmsSize();
        auto* arg = scalar(create, L"ElementIndex", L"IntProperty", sizeof(index), size);
        auto* result = scalar(create, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        if (!arg || !result || !scalar(create, L"SourceMaterial", L"ObjectProperty", sizeof(UObject*), size) ||
            !scalar(create, L"OptionalName", L"NameProperty", sizeof(FName), size)) return nullptr;
        alignas(16) std::array<std::byte, 32> frame{}; // Null source keeps the original parent.
        *arg->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = index;
        body->ProcessEvent(create, frame.data());
        auto* material = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        return usable(material) && material->IsA(dynamic) && material->GetOuterPrivate() == body &&
               material_at(body, index) == material ? material : nullptr;
    }

    /// Writes the exact UCel parameter on a private MID.
    template <class T>
    static void set(UObject* material, const Setter& setter, FName key, const T& value) {
        alignas(16) std::array<std::byte, 24> frame{};
        *setter.key->ContainerPtrToValuePtr<FName>(frame.data()) = key;
        *setter.value->ContainerPtrToValuePtr<T>(frame.data()) = value;
        material->ProcessEvent(setter.call, frame.data());
    }
};

/// Applies the cooked UCel corpse color and opacity to one mod-owned skeletal mesh.
class EnemyDeathMaterial : private ReplicaMaterial {
    /// An installed slot and the exact dynamic material created for this body.
    struct Slot {
        std::int32_t index{};
        EffectIdentity material;
    };

    static constexpr std::int32_t MaxSlots = 32; // Bound stock material discovery.
    std::vector<Slot> slots_; // Empty until the corpse first needs a tint or opacity change.
    EffectIdentity bound_; // Identity of the original inert body, never dereferenced by the cache.
    bool checked_{}; // Try binding only once per visual.
    float tint_{1.0f}; // Last applied RGB multiplier.
    float alpha_{1.0f}; // Last applied effect alpha.

    /// Installs private instances on the verified stock creature's slots.
    bool bind(UObject* body) {
        auto* skeletal = static_cast<UClass*>(find(L"/Script/Engine.SkeletalMeshComponent"));
        auto* mesh = object_field(body, L"SkeletalMesh");
        auto* count = function(L"/Script/Engine.PrimitiveComponent:GetNumMaterials", 1, 8);
        const auto path = mesh ? item_name(mesh->GetPathName()) : std::string{};
        if (!usable(skeletal) || !body->IsA(skeletal) || (!stock_enemy_mesh(path) && !stock_fish_mesh(path)) ||
            !count || !body->IsA(static_cast<UClass*>(count->GetOuterPrivate()))) return false;
        auto* total = scalar(count, L"ReturnValue", L"IntProperty", sizeof(std::int32_t), count->GetParmsSize());
        if (!total) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        body->ProcessEvent(count, frame.data());
        const auto length = *total->ContainerPtrToValuePtr<std::int32_t>(frame.data());
        if (length <= 0 || length > MaxSlots) return false;
        slots_.reserve(length);
        for (std::int32_t index = 0; index < length; ++index) {
            if (auto* material = instance(body, index)) slots_.push_back({index, EffectIdentity(material)});
        }
        bound_ = EffectIdentity(body);
        return !slots_.empty();
    }

public:
    /// Changes the stock tint and fade only when the caller's visual clocks advance.
    void apply(UObject* body, float tint, float alpha, GameBridge::Log log = nullptr) {
        if (!std::isfinite(tint) || !std::isfinite(alpha)) return;
        tint = std::clamp(tint, 0.0f, 1.0f);
        alpha = std::clamp(alpha, 0.0f, 1.0f);
        if ((tint == tint_ && alpha == alpha_) || !usable(body)) return;

        using Color = std::array<float, 4>; // Stock UE4.25 FLinearColor is four floats.
        static const auto color = parameter(L"/Script/Engine.MaterialInstanceDynamic:SetVectorParameterValue",
                                            L"StructProperty", sizeof(Color));
        static const auto opacity = parameter(L"/Script/Engine.MaterialInstanceDynamic:SetScalarParameterValue",
                                              L"FloatProperty", sizeof(float));
        if (!checked_) {
            checked_ = true;
            auto* dynamic = static_cast<UClass*>(find(L"/Script/Engine.MaterialInstanceDynamic"));
            auto* color_type = color.value ? static_cast<FStructProperty*>(color.value)->GetStruct().Get() : nullptr;
            if (!usable(dynamic) || !color.call || !opacity.call || color.call->GetOuterPrivate() != dynamic ||
                opacity.call->GetOuterPrivate() != dynamic || !usable(color_type) ||
                color_type->GetPathName() != L"/Script/CoreUObject.LinearColor") {
                if (log) log("Guest stock corpse material functions were unavailable.");
                return;
            }
            if (!bind(body)) {
                if (log) log("Guest could not bind an owned stock material for the corpse.");
                return;
            }
            if (log) log("Guest bound stock corpse material effects.");
        }
        if (slots_.empty() || !bound_.matches(body)) return;

        static const FName effect_color(L"EffectColor", FNAME_Add);
        static const FName effect_alpha(L"EffectAlpha", FNAME_Add);
        for (const auto& slot : slots_) {
            auto* material = slot.material.weak.Get();
            if (!material) material = material_at(body, slot.index);
            if (!usable(material) || !slot.material.matches(material) || material->GetOuterPrivate() != body) continue;
            if (tint != tint_) set(material, color, effect_color, Color{tint, tint, tint, 1.0f});
            if (alpha != alpha_) set(material, opacity, effect_alpha, alpha);
        }
        tint_ = tint;
        alpha_ = alpha;
    }
};
