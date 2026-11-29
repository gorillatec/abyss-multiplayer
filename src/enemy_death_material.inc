/// Applies the cooked UCel corpse color and opacity to one mod-owned skeletal mesh.
class EnemyDeathMaterial {
    /// A checked native mesh setter and its two reflected arguments.
    struct Setter {
        UFunction* call{}; // UMeshComponent's dynamic material parameter setter.
        FProperty* key{}; // ParameterName, a reflected FName.
        FProperty* value{}; // ParameterValue, a reflected float or UE4.25 FVector.
    };

    EffectIdentity bound_; // Identity of the original inert body, never dereferenced by the cache.
    bool checked_{}; // Validate ownership and stock material slots once.
    float tint_{1.0f}; // Last applied RGB multiplier.
    float alpha_{1.0f}; // Last applied effect alpha.

    /// Binds the stock Blueprint-callable setter without assuming native offsets.
    static Setter parameter(const wchar_t* path, std::wstring_view kind, std::size_t width) {
        auto* call = function(path, 2, 24);
        if (!call) return {};
        const auto size = call->GetParmsSize();
        auto* key = scalar(call, L"ParameterName", L"NameProperty", sizeof(FName), size);
        auto* value = scalar(call, L"ParameterValue", kind, width, size);
        return key && value ? Setter{call, key, value} : Setter{};
    }

    /// Writes through UE's setter, which installs and reuses component-local dynamic material instances.
    template <class T>
    static void set(UObject* body, const Setter& setter, FName key, const T& value) {
        alignas(16) std::array<std::byte, 24> frame{};
        *setter.key->ContainerPtrToValuePtr<FName>(frame.data()) = key;
        *setter.value->ContainerPtrToValuePtr<T>(frame.data()) = value;
        body->ProcessEvent(setter.call, frame.data());
    }

public:
    /// Changes the stock tint and fade only when the caller's visual clocks advance.
    void apply(UObject* body, float tint, float alpha) {
        if (!std::isfinite(tint) || !std::isfinite(alpha)) return;
        tint = std::clamp(tint, 0.0f, 1.0f);
        alpha = std::clamp(alpha, 0.0f, 1.0f);
        if ((tint == tint_ && alpha == alpha_) || !usable(body)) return;

        using Color = std::array<float, 3>; // UMeshComponent expands FVector to FLinearColor with alpha 1.
        static const auto color = parameter(L"/Script/Engine.MeshComponent:SetVectorParameterValueOnMaterials",
                                            L"StructProperty", sizeof(Color));
        static const auto opacity = parameter(L"/Script/Engine.MeshComponent:SetScalarParameterValueOnMaterials",
                                              L"FloatProperty", sizeof(float));
        if (!color.call || !opacity.call) return;
        if (!checked_) {
            checked_ = true;
            auto* skeletal = static_cast<UClass*>(find(L"/Script/Engine.SkeletalMeshComponent"));
            auto* mesh = object_field(body, L"SkeletalMesh");
            auto* overrides = scalar(body, L"OverrideMaterials", L"ArrayProperty", sizeof(FScriptArray),
                                     body->GetClassPrivate()->GetPropertiesSize());
            // Starting with only the asset's stock slots precludes inheriting anyone else's dynamic material.
            if (!usable(skeletal) || !body->IsA(skeletal) || !mesh || !stock_enemy_mesh(item_name(mesh->GetPathName())) ||
                !overrides || overrides->GetOwnerVariant().ToUObject() != color.call->GetOuterPrivate() ||
                overrides->ContainerPtrToValuePtr<FScriptArray>(body)->Num() != 0) return;
            bound_ = EffectIdentity(body);
        }
        if (!bound_.matches(body)) return;

        static const FName effect_color(L"EffectColor", FNAME_Add);
        static const FName effect_alpha(L"EffectAlpha", FNAME_Add);
        if (tint != tint_) set(body, color, effect_color, Color{tint, tint, tint});
        if (alpha != alpha_) set(body, opacity, effect_alpha, alpha);
        tint_ = tint;
        alpha_ = alpha;
    }
};
