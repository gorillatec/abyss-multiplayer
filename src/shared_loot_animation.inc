/// Holds one stock controller movement-input lock for a shared carcass animation.
class DismantleMovementLock {
public:
    /// Owns only one input lock, without changing the pawn's movement mode or ability state.
    bool acquire(AActor* player) {
        auto* controller = object_field(player, L"Controller");
        if (!owns_player(controller, player)) return false;
        if (controller_.Get() == controller) return true;
        release();

        auto* type = static_cast<UClass*>(find(L"/Script/Engine.Controller"));
        auto* movement = object_field(player, L"CharacterMovement");
        auto* stop = function(L"/Script/Engine.MovementComponent:StopMovementImmediately", 0, 0);
        if (!usable(type) || !controller->IsA(type) || !movement || !stop ||
            !movement->IsA(static_cast<UClass*>(stop->GetOuterPrivate()))) return false;
        const auto identity = enemy_identity(static_cast<AActor*>(controller));
        if (identity.Get() != controller || !set_ignored(controller, true)) return false;
        controller_ = identity;
        movement->ProcessEvent(stop, nullptr); // Prevent old walking velocity from carrying the pawn away.
        return true;
    }

    /// The movement lock belongs to the exact still-possessed local player.
    bool owns(AActor* player) const {
        return owns_player(controller_.Get(), player);
    }

    /// Releases one entry even if the controller has since possessed another pawn.
    void release() {
        auto* controller = controller_.Get();
        controller_ = FWeakObjectPtr{};
        if (usable(controller)) set_ignored(controller, false);
    }

private:
    static bool owns_player(UObject* controller, AActor* player) {
        return usable(player) && usable(controller) && object_field(player, L"Controller") == controller &&
               object_field(controller, L"Pawn") == player && locally_controlled(controller);
    }

    static bool set_ignored(UObject* controller, bool value) {
        auto* call = function(L"/Script/Engine.Controller:SetIgnoreMoveInput", 1, 8);
        if (!call || !controller->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        auto* input = scalar(call, L"bNewMoveInput", L"BoolProperty", 1, call->GetParmsSize());
        if (!input) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        static_cast<FBoolProperty*>(input)->SetPropertyValueInContainer(frame.data(), value);
        controller->ProcessEvent(call, frame.data());
        return true;
    }

    FWeakObjectPtr controller_; // Unreal stacks SetIgnoreMoveInput; release exactly the entry we added.
};

/// Plays the stock carve pose on the existing player graph and returns the authored cut time.
float play_stock_dismantle(AActor* player, bool backpack, float* duration = nullptr) {
    if (duration) *duration = 0.0f;
    auto* body = object_field(player, L"Mesh");
    auto* anim = animation_object(body, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
    auto* skeleton = object_field(object_field(body, L"SkeletalMesh"), L"Skeleton");
    if (!anim || !skeleton || animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage")) return 0.0f;

    constexpr std::string_view WithBackpack = "/Game/MadeInAbyss/Characters/Seeker/Montages/Default/"
        "AM_Seeker_C_Divide_Bkpk.AM_Seeker_C_Divide_Bkpk";
    constexpr std::string_view WithoutBackpack = "/Game/MadeInAbyss/Characters/Seeker/Montages/Default/"
        "AM_Seeker_C_Divide.AM_Seeker_C_Divide";
    auto* stock = load_typed_asset(backpack ? WithBackpack : WithoutBackpack, L"/Script/Engine.AnimMontage", L"AnimMontage");
    const auto sample = sample_montage(stock, 0.0f, 1.0f);
    if (!sample || sample->looping || std::abs(sample->rate - 1.0f) > 0.01f || sample->clip_start != 0.0f) return 0.0f;
    auto* clip = sample->sequence; // Only the sequence plays; stock montage notifies can run gameplay.
    const auto length = action_length(clip);
    if (!length || std::abs(sample->clip_end - *length) > 0.01f || object_field(clip, L"Skeleton") != skeleton ||
        enemy_flag(clip, L"bEnableRootMotion").value_or(true)) return 0.0f;

    /// The retail sequence contains only the two cosmetic audio notifies.
    const auto clip_notifies = animation_rows({clip->GetClassPrivate(), clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 4);
    if (clip_notifies.count != 2) return 0.0f;
    for (int index = 0; index < clip_notifies.count; ++index) {
        const auto row = clip_notifies.row(index);
        auto* cue = animation_field<UObject*>(row, L"Notify", L"ObjectProperty").value_or(nullptr);
        if (!usable(cue) || animation_field<UObject*>(row, L"NotifyStateClass", L"ObjectProperty").value_or(nullptr)) return 0.0f;
        const auto type = cue->GetClassPrivate()->GetPathName();
        if (type != L"/Script/MadeInAbyss.MIAAN_PlayFootStepSe" && type != L"/Script/MadeInAbyss.MIAAN_SeekerActionSe") return 0.0f;
    }

    const auto tracks = animation_rows({stock->GetClassPrivate(), stock}, L"SlotAnimTracks", L"/Script/Engine.SlotAnimationTrack", 1);
    const auto slot = tracks.count == 1 ? animation_field<FName>(tracks.row(0), L"SlotName", L"NameProperty") : std::nullopt;
    if (!slot || *slot == FName{}) return 0.0f;
    float delay = *length; // An unavailable marker defers the claim to the end of the stock clip.
    const auto hit = FName(L"AN_GimmickHit_C", FNAME_Find);
    const auto markers = animation_rows({stock->GetClassPrivate(), stock}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 8);
    for (int index = 0; hit != FName{} && index < markers.count; ++index) {
        const auto row = markers.row(index);
        if (animation_field<FName>(row, L"NotifyName", L"NameProperty") == hit) {
            delay = action_notify_time(row, 0.0f, *length).value_or(delay);
            break;
        }
    }

    auto* play = function(L"/Script/Engine.AnimInstance:PlaySlotAnimationAsDynamicMontage", 9, 48);
    if (!play || !anim->IsA(static_cast<UClass*>(play->GetOuterPrivate()))) return 0.0f;
    const auto size = play->GetParmsSize();
    auto* asset = scalar(play, L"Asset", L"ObjectProperty", sizeof(UObject*), size);
    auto* name = scalar(play, L"SlotNodeName", L"NameProperty", sizeof(FName), size);
    auto* blend_in = scalar(play, L"BlendInTime", L"FloatProperty", sizeof(float), size);
    auto* blend_out = scalar(play, L"BlendOutTime", L"FloatProperty", sizeof(float), size);
    auto* rate = scalar(play, L"InPlayRate", L"FloatProperty", sizeof(float), size);
    auto* loops = scalar(play, L"LoopCount", L"IntProperty", sizeof(std::int32_t), size);
    auto* trigger = scalar(play, L"BlendOutTriggerTime", L"FloatProperty", sizeof(float), size);
    auto* result = scalar(play, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
    if (!asset || !name || !blend_in || !blend_out || !rate || !loops || !trigger || !result) return 0.0f;

    alignas(16) std::array<std::byte, 48> frame{};
    *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = clip;
    *name->ContainerPtrToValuePtr<FName>(frame.data()) = *slot;
    *blend_in->ContainerPtrToValuePtr<float>(frame.data()) = 0.1f;
    *blend_out->ContainerPtrToValuePtr<float>(frame.data()) = static_cast<float>(action_blend_ms(montage_blend_out(stock))) * 0.001f;
    *rate->ContainerPtrToValuePtr<float>(frame.data()) = 1.0f;
    *loops->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = 1;
    *trigger->ContainerPtrToValuePtr<float>(frame.data()) = -1.0f;
    anim->ProcessEvent(play, frame.data());
    if (!usable(*result->ContainerPtrToValuePtr<UObject*>(frame.data()))) return 0.0f;
    const auto cut = std::clamp(delay, 0.2f, 1.5f);
    if (duration) *duration = std::max(cut, std::min(*length / sample->rate, 1.5f));
    return cut;
}
