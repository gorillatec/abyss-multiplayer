/// Exact cooked Vine-stopper graph and its native position inputs.
constexpr auto VinePlantGraph = L"/Game/MadeInAbyss/Core/Characters/Enemy/ABP_EnemyPlant.ABP_EnemyPlant_C";
constexpr auto VineAimAsset = "/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/BlendSpaces/AO_1370_Aim.AO_1370_Aim";
constexpr auto VineIdleAsset = "/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/BlendSpaces/BS_1370_Idle.BS_1370_Idle";

/// Resolves only the generated stock plant graph on an already-bound mesh.
UObject* vine_plant_anim(UObject* body) {
    auto* anim = animation_object(body, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
    return anim && anim->GetClassPrivate() == find(VinePlantGraph) ? anim : nullptr;
}

/// Checks the native SDK's reflected FVector2D before accessing its aim coordinates.
FProperty* vine_aim_field(UObject* anim) {
    auto* field = scalar(anim, L"AimOffset", L"StructProperty", sizeof(std::array<float, 2>),
                         anim->GetClassPrivate()->GetPropertiesSize());
    auto* type = field ? static_cast<FStructProperty*>(field)->GetStruct().Get() : nullptr;
    return usable(type) && type->GetPathName() == L"/Script/CoreUObject.Vector2D" ? field : nullptr;
}

/// Captures only the authored additive aim layer, in cooked yaw/pitch coordinates.
std::array<std::int8_t, 2> capture_vine_aim(UObject* body) {
    auto* anim = vine_plant_anim(body);
    if (!anim) return {};
    auto* aim_asset = object_field(anim, L"AimOffsetAsset");
    const auto mode = animation_field<std::int32_t>({anim->GetClassPrivate(), anim}, L"AimType", L"IntProperty");
    auto* field = mode == 1 && aim_asset && item_name(aim_asset->GetPathName()) == VineAimAsset ? vine_aim_field(anim) : nullptr;
    if (!field) return {};
    const auto& aim = *field->ContainerPtrToValuePtr<std::array<float, 2>>(anim);
    if (!std::isfinite(aim[0]) || !std::isfinite(aim[1])) return {};
    return {static_cast<std::int8_t>(std::round(std::clamp(aim[0], -90.0f, 90.0f))),
            static_cast<std::int8_t>(std::round(std::clamp(aim[1], -45.0f, 45.0f)))};
}

/// Uses the stock plant's authored aim layer on a visual-only mesh with no AI owner.
class VineAimDisplay {
    std::array<float, 2> shown_{}; // Current interpolated yaw and pitch in the stock graph.
    FProperty* offset_{}; // Borrowed from the generated class while its native instance remains bound.

public:
    /// Gives an inert stock-compatible mesh the plant graph and its authored base and additive blend spaces.
    bool bind(UObject* body, UObject* mesh, const std::array<std::int8_t, 2>& aim) {
        // A guest can receive the plant before the local spawner loads its graph.
        auto* graph = load_stock_class(VinePlantGraph);
        auto* native = find(L"/Script/MadeInAbyss.MIAAnimAIBase");
        auto* skeleton = object_field(mesh, L"Skeleton");
        auto* setter = function(L"/Script/Engine.SkeletalMeshComponent:SetAnimClass", 1, 8);
        if (!usable(body) || !skeleton || !graph || !usable(native) || !setter ||
            graph->GetSuperStruct() != native ||
            !body->IsA(static_cast<UClass*>(setter->GetOuterPrivate()))) return false;
        auto* input = scalar(setter, L"NewClass", L"ClassProperty", sizeof(UClass*), setter->GetParmsSize());
        auto* idle = load_typed_asset(VineIdleAsset, L"/Script/Engine.BlendSpace1D", L"BlendSpace1D");
        auto* offset = load_typed_asset(VineAimAsset, L"/Script/Engine.AimOffsetBlendSpace", L"AimOffsetBlendSpace");
        if (!input || !idle || !offset || object_field(idle, L"Skeleton") != skeleton ||
            object_field(offset, L"Skeleton") != skeleton) return false;

        alignas(8) std::array<std::byte, 8> frame{};
        *input->ContainerPtrToValuePtr<UClass*>(frame.data()) = graph;
        body->ProcessEvent(setter, frame.data());
        auto* anim = vine_plant_anim(body);
        if (!anim || object_field(anim, L"CurrentSkeleton") != skeleton || object_field(anim, L"OwningCharacter")) return false;
        const auto size = anim->GetClassPrivate()->GetPropertiesSize();
        auto* base = scalar(anim, L"IdleWalkRun", L"ObjectProperty", sizeof(UObject*), size);
        auto* asset = scalar(anim, L"AimOffsetAsset", L"ObjectProperty", sizeof(UObject*), size);
        auto* mode = scalar(anim, L"AimType", L"IntProperty", sizeof(std::int32_t), size);
        auto* parallel = scalar(anim, L"bUseMultiThreadedAnimationUpdate", L"BoolProperty", 1, size);
        auto* axes = vine_aim_field(anim);
        if (!base || !asset || !mode || !parallel || !axes) return false;
        // The instance copies these graph inputs while updating on the game thread.
        static_cast<FBoolProperty*>(parallel)->SetPropertyValueInContainer(anim, false);
        *base->ContainerPtrToValuePtr<UObject*>(anim) = idle;
        *asset->ContainerPtrToValuePtr<UObject*>(anim) = offset;
        *mode->ContainerPtrToValuePtr<std::int32_t>(anim) = 1; // Native SetAimingMode chooses the additive branch for this asset.
        shown_ = {static_cast<float>(aim[0]), static_cast<float>(aim[1])};
        *axes->ContainerPtrToValuePtr<std::array<float, 2>>(anim) = shown_;
        offset_ = axes;
        return true;
    }

    /// Supplies the checked visual instance for the stock DefaultSlot clip sampler.
    UObject* instance(UObject* body) const {
        return offset_ ? vine_plant_anim(body) : nullptr;
    }

    /// Eases quantized motion between host updates while leaving the base montage and root untouched.
    void update(AActor* actor, const std::array<std::int8_t, 2>& aim, float fraction) {
        const std::array desired{static_cast<float>(aim[0]), static_cast<float>(aim[1])};
        if (!offset_ || shown_ == desired) return;
        auto* anim = instance(object_field(actor, L"SkeletalMeshComponent"));
        if (!anim) return;
        for (std::size_t axis = 0; axis < shown_.size(); ++axis) {
            const auto next = std::lerp(shown_[axis], desired[axis], fraction);
            shown_[axis] = std::abs(next - desired[axis]) < 0.05f ? desired[axis] : next;
        }
        *offset_->ContainerPtrToValuePtr<std::array<float, 2>>(anim) = shown_;
    }
};
