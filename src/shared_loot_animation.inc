/// Holds one balanced controller movement lock for a loot interaction.
class LootMovementLock {
public:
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
        if (identity.Get() != controller) return false;
        if (!set_ignored(controller, true)) return false;
        controller_ = identity;
        movement->ProcessEvent(stop, nullptr); // Prevent old walking velocity from carrying the pawn away.
        return true;
    }

    /// The movement lock belongs to the exact still-possessed local player.
    bool active() const { return controller_.Get() != nullptr; }
    bool owns(AActor* player) const {
        return owns_player(controller_.Get(), player);
    }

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

    FWeakObjectPtr controller_; // Never clear the controller's entire ignore stack.
};

/// Guest montages skip the interacting Blueprint. Balance the same temporary
/// hand stack it would own, without replaying an interaction or awarding items.
class LootHand {
    FWeakObjectPtr pawn_;
    std::int32_t previous_{}, temporary_{};
    bool active_{};

    static UFunction* method(AActor* player, bool restore) {
        auto* call = native_interface_method(player, L"/Script/MadeInAbyss.MIAHoldingItemInterface",
            restore ? L"/Script/MadeInAbyss.MIAHoldingItemInterface:RestoreHoldingItemTemporary"
                    : L"/Script/MadeInAbyss.MIAHoldingItemInterface:ChangeHoldingItemTemporary", 2, 8);
        if (!call || !scalar(call, L"bUpdateRingMenuSelectingItemState", L"BoolProperty", 1, call->GetParmsSize()) ||
            !scalar(call, restore ? L"Delay" : L"ItemId", restore ? L"FloatProperty" : L"IntProperty",
                    4, call->GetParmsSize())) return nullptr;
        return call;
    }

    template<class T>
    static void dispatch(AActor* player, UFunction* call, T value) {
        constexpr bool restore = std::is_same_v<T, float>;
        const auto size = call->GetParmsSize();
        auto* arg = scalar(call, restore ? L"Delay" : L"ItemId", restore ? L"FloatProperty" : L"IntProperty", 4, size);
        auto* ring = scalar(call, L"bUpdateRingMenuSelectingItemState", L"BoolProperty", 1, size);
        alignas(8) std::array<std::byte, 8> frame{};
        *arg->ContainerPtrToValuePtr<T>(frame.data()) = value;
        static_cast<FBoolProperty*>(ring)->SetPropertyValueInContainer(frame.data(), true);
        player->ProcessEvent(call, frame.data());
    }

public:
    /// An active swap must never become the saved equipment selection.
    bool active() const { return active_; }

    bool prepare(AActor* player, LootKind kind) {
        if (kind == LootKind::explorer_pack || kind == LootKind::gather) return true;
        const auto held = checkpoint_native::held_item_id(player);
        if (!held || active()) return false;
        std::int32_t item{};
        if (kind == LootKind::ore) {
            if (mining_pick(*held)) return true;
            item = pick_id(player);
            if (item <= 0) return false;
        }
        if (*held == item) return true;
        auto* change = method(player, false);
        const auto pawn = enemy_identity(player);
        if (pawn.Get() != player || !change || !method(player, true)) return false;
        pawn_ = pawn;
        previous_ = *held;
        temporary_ = item;
        active_ = true;
        dispatch(player, change, item);
        return active_ && pawn.Get() == player && checkpoint_native::held_item_id(player) == item;
    }

    void restore(bool completed) {
        auto* player = static_cast<AActor*>(pawn_.Get());
        pawn_ = FWeakObjectPtr{};
        if (!std::exchange(active_, false) || !usable(player)) return;
        const auto current = checkpoint_native::held_item_id(player);
        // Never re-equip over a newer selection. Pop only our saved hand on interruption.
        if (current != temporary_ || !PeerHealthHud::living(player)) {
            auto* pop = native_interface_method(player, L"/Script/MadeInAbyss.MIAHoldingItemInterface",
                L"/Script/MadeInAbyss.MIAHoldingItemInterface:RestoreHoldingItemId", 3, 16);
            if (!pop) return;
            const auto size = pop->GetParmsSize();
            auto* id = scalar(pop, L"outItemId", L"IntProperty", 4, size);
            auto* peek = scalar(pop, L"bDontPop", L"BoolProperty", 1, size);
            if (!id || !peek || !scalar(pop, L"outIsEmptyHand", L"BoolProperty", 1, size)) return;
            alignas(8) std::array<std::byte, 16> frame{};
            static_cast<FBoolProperty*>(peek)->SetPropertyValueInContainer(frame.data(), true);
            player->ProcessEvent(pop, frame.data());
            if (*id->ContainerPtrToValuePtr<int>(frame.data()) != previous_) return;
            static_cast<FBoolProperty*>(peek)->SetPropertyValueInContainer(frame.data(), false);
            player->ProcessEvent(pop, frame.data());
        } else if (auto* call = method(player, true)) {
            dispatch(player, call, completed ? .2f : 0.f);
        }
    }

private:
    static std::int32_t pick_id(AActor* player) {
        auto* status = status_manager(player);
        auto* query = function(L"/Script/MadeInAbyss.MIACharacterStatus:GetItemIdByKind", 2, 8);
        if (!status || !query || !status->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return 0;
        auto* kind = scalar(query, L"InKind", L"EnumProperty", 1, query->GetParmsSize());
        auto* result = scalar(query, L"ReturnValue", L"IntProperty", 4, query->GetParmsSize());
        if (!kind || !result) return 0;
        alignas(8) std::array<std::byte, 8> frame{};
        *kind->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 13; // EItemKind::IK_Pickel.
        status->ProcessEvent(query, frame.data());
        const auto id = *result->ContainerPtrToValuePtr<std::int32_t>(frame.data());
        return mining_pick(id) && stock_item_quantity(player, id, false).value_or(0) > 0 ? id : 0;
    }
};

/// Tracks one visual-only dynamic montage on the current stock player AnimInstance.
struct StockLootAnimation {
    EffectIdentity anim; // Exact possessed player's graph when the animation began.
    EffectIdentity montage; // Exact private dynamic montage, never a stock gameplay montage.
    float marker{}; // Authored stock AN_GimmickHit contact in montage seconds.
    float duration{}; // Clip length at the verified unit play rate.
};

/// Reads the stock inventory's equipped backpack without invoking a native interface thunk on the wrong object type.
std::optional<bool> stock_loot_backpack(AActor* player) {
    auto* component = object_field(player, L"BackpackComponent");
    auto* type = find(L"/Script/MadeInAbyss.MIABackPackComponent");
    if (!component || !usable(type) || component->GetClassPrivate() != type || component->GetOuterPrivate() != player) return std::nullopt;
    auto* field = component->GetPropertyByNameInChain(L"BackPack");
    if (!field || field->GetElementSize() <= 0 ||
        scalar(component, L"BackPack", L"StructProperty", field->GetElementSize(),
               component->GetClassPrivate()->GetPropertiesSize()) != field) return std::nullopt;
    auto* stock = static_cast<FStructProperty*>(field)->GetStruct().Get();
    if (!usable(stock) || stock->GetPathName() != L"/Script/MadeInAbyss.MIABackPack" ||
        stock->GetStructureSize() != field->GetElementSize()) return std::nullopt;
    const auto id = animation_field<std::int32_t>({stock, field->ContainerPtrToValuePtr<void>(component)},
                                                 L"ID", L"IntProperty");
    return id ? std::optional(*id > 0) : std::nullopt;
}

/// Maps the host's checked native loot presentation to an exact stock montage family.
std::string_view stock_loot_montage_name(LootKind kind) {
    switch (kind) {
    case LootKind::corpse:
    case LootKind::fish:
        return "AM_Seeker_C_Divide";
    case LootKind::ground:
    case LootKind::gather_marker:
    case LootKind::gather_bait:
        return "AM_Seeker_C_PickUpBait";
    case LootKind::ground_lure:
    case LootKind::ground_skeletal:
        return "AM_Seeker_C_Hold_TakeOut";
    case LootKind::fruit:
        return "AM_Seeker_C_Hold_Pick";
    case LootKind::gather_pluck:
        return "AM_Seeker_C_PluckUp";
    case LootKind::explorer_pack:
        return "AM_Seeker_C_PickUpLugage";
    case LootKind::ground_take_out:
    case LootKind::gather_take_out:
        return "AM_Seeker_C_Hold_M_TakeOut";
    default:
        return {};
    }
}

/// Allows stock cosmetic notifies on the sequence; the original montage's gameplay contact is never dispatched.
bool cosmetic_loot_sequence(UObject* clip, bool ore) {
    auto* type = clip->GetClassPrivate();
    const auto* field = scalar(clip, L"Notifies", L"ArrayProperty", sizeof(FScriptArray), type->GetPropertiesSize());
    if (!field) return false;
    const auto* list = field->ContainerPtrToValuePtr<FScriptArray>(clip);
    if (list->Num() == 0) return true; // Stock Hold_TakeOut sequences are silent.
    const auto rows = animation_rows({type, clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 8);
    if (!rows.type || rows.count != list->Num()) return false;
    for (int index = 0; index < rows.count; ++index) {
        const auto row = rows.row(index);
        const auto cue = animation_field<UObject*>(row, L"Notify", L"ObjectProperty");
        const auto state = animation_field<UObject*>(row, L"NotifyStateClass", L"ObjectProperty");
        if (!cue || !state) return false;
        if (*state) {
            if (!ore || *cue || !usable(*state) ||
                (*state)->GetClassPrivate()->GetPathName() != L"/Script/MadeInAbyss.MIAANS_Facial") return false;
            continue;
        }
        if (!usable(*cue)) return false;
        const auto path = (*cue)->GetClassPrivate()->GetPathName();
        if (path != L"/Script/MadeInAbyss.MIAAN_PlayFootStepSe" && path != L"/Script/MadeInAbyss.MIAAN_SeekerActionSe" &&
            !(ore && path == L"/Script/Engine.AnimNotify_PlayParticleEffect")) return false;
    }
    return true;
}

/// Reads the montage's authored BlendIn duration; the original carve timer used a 100 ms fallback.
float loot_montage_blend_in(UObject* stock, float fallback) {
    auto* field = stock->GetPropertyByNameInChain(L"BlendIn");
    if (!field || field->GetElementSize() <= 0 ||
        scalar(stock, L"BlendIn", L"StructProperty", field->GetElementSize(),
               stock->GetClassPrivate()->GetPropertiesSize()) != field) return fallback;
    auto* type = static_cast<FStructProperty*>(field)->GetStruct().Get();
    if (!usable(type) || type->GetPathName() != L"/Script/Engine.AlphaBlend" ||
        type->GetStructureSize() != field->GetElementSize()) return fallback;
    const auto blend = animation_field<float>({type, field->ContainerPtrToValuePtr<void>(stock)}, L"BlendTime", L"FloatProperty");
    return blend && std::isfinite(*blend) && *blend >= 0.0f && *blend <= 0.5f ? *blend : fallback;
}

std::optional<bool> checkpoint_player_tag(AActor* actor, const wchar_t* name);

/// Uses the exact legacy GetPickelAnimMontage choices from both stock ore classes.
std::string_view stock_ore_montage(AActor* player) {
    if (checkpoint_player_tag(player, L"State.Roping").value_or(false)) {
        return "/Game/MadeInAbyss/Characters/Seeker/Montages/RopeAccess/"
               "AM_Seeker_C_RopeAccess_Pickel_Mining.AM_Seeker_C_RopeAccess_Pickel_Mining";
    }
    if (checkpoint_player_tag(player, L"State.Climbing").value_or(false)) {
        return "/Game/MadeInAbyss/Characters/Seeker/Montages/WallClimb/"
               "AM_Seeker_C_WallClimb_Pickel_Mining.AM_Seeker_C_WallClimb_Pickel_Mining";
    }
    return "/Game/MadeInAbyss/Characters/Seeker/Montages/Pickel/AM_Seeker_C_Mining.AM_Seeker_C_Mining";
}

/// Plays only the stock sequence, returning its contact marker and an identity suitable for real phase checks.
std::optional<StockLootAnimation> play_stock_loot_animation(AActor* player, LootKind kind) {
    const bool ore = kind == LootKind::ore;
    const auto stem = stock_loot_montage_name(kind);
    if (!ore && stem.empty()) return std::nullopt;
    auto* body = object_field(player, L"Mesh");
    auto* anim = animation_object(body, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
    auto* skeleton = object_field(object_field(body, L"SkeletalMesh"), L"Skeleton");
    if (!anim || !skeleton || animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage")) {
        return std::nullopt;
    }

    std::string path;
    if (ore) {
        path = stock_ore_montage(player);
    } else {
        const auto backpack = stock_loot_backpack(player);
        if (!backpack) return std::nullopt;
        auto object = std::string(stem);
        if (*backpack) object += "_Bkpk";
        path = "/Game/MadeInAbyss/Characters/Seeker/Montages/Default/" + object + "." + object;
    }
    auto* stock = load_typed_asset(path, L"/Script/Engine.AnimMontage", L"AnimMontage");
    const auto sample = sample_montage(stock, 0.0f, 1.0f);
    if (!sample || sample->looping || std::abs(sample->rate - 1.0f) > 0.01f || sample->clip_start != 0.0f) return std::nullopt;
    auto* clip = sample->sequence;
    const auto length = action_length(clip);
    if (!length || *length > 3.0f || std::abs(sample->clip_end - *length) > 0.01f ||
        object_field(clip, L"Skeleton") != skeleton || enemy_flag(clip, L"bEnableRootMotion").value_or(true) ||
        !cosmetic_loot_sequence(clip, ore)) return std::nullopt;

    const auto tracks = animation_rows({stock->GetClassPrivate(), stock}, L"SlotAnimTracks", L"/Script/Engine.SlotAnimationTrack", 1);
    const auto slot = tracks.count == 1 ? animation_field<FName>(tracks.row(0), L"SlotName", L"NameProperty") : std::nullopt;
    if (!slot || *slot == FName{}) return std::nullopt;
    std::optional<float> marker; // A missing contact marker would leave the claim without a playback witness.
    const FName hit(L"AN_GimmickHit_C", FNAME_Find);
    const auto markers = animation_rows({stock->GetClassPrivate(), stock}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 8);
    for (int index = 0; hit != FName{} && index < markers.count; ++index) {
        const auto row = markers.row(index);
        if (animation_field<FName>(row, L"NotifyName", L"NameProperty") == hit) {
            marker = action_notify_time(row, 0.0f, *length);
            break;
        }
    }
    if (!marker || *marker <= 0.0f || *marker >= *length) return std::nullopt;
    const auto trigger_time = animation_field<float>({stock->GetClassPrivate(), stock}, L"BlendOutTriggerTime", L"FloatProperty");
    const float blend_trigger = trigger_time && std::isfinite(*trigger_time) && *trigger_time >= -1.0f &&
        *trigger_time <= 0.5f ? *trigger_time : -1.0f;
    const float in = loot_montage_blend_in(stock, carve_loot(kind) ? 0.1f : 0.25f);
    const float out = montage_blend_out(stock);

    auto* play = function(L"/Script/Engine.AnimInstance:PlaySlotAnimationAsDynamicMontage", 9, 48);
    if (!play || !anim->IsA(static_cast<UClass*>(play->GetOuterPrivate()))) return std::nullopt;
    const auto size = play->GetParmsSize();
    auto* asset = scalar(play, L"Asset", L"ObjectProperty", sizeof(UObject*), size);
    auto* name = scalar(play, L"SlotNodeName", L"NameProperty", sizeof(FName), size);
    auto* blend_in = scalar(play, L"BlendInTime", L"FloatProperty", sizeof(float), size);
    auto* blend_out = scalar(play, L"BlendOutTime", L"FloatProperty", sizeof(float), size);
    auto* rate = scalar(play, L"InPlayRate", L"FloatProperty", sizeof(float), size);
    auto* loops = scalar(play, L"LoopCount", L"IntProperty", sizeof(std::int32_t), size);
    auto* trigger = scalar(play, L"BlendOutTriggerTime", L"FloatProperty", sizeof(float), size);
    auto* result = scalar(play, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
    if (!asset || !name || !blend_in || !blend_out || !rate || !loops || !trigger || !result) return std::nullopt;

    alignas(16) std::array<std::byte, 48> frame{};
    *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = clip;
    *name->ContainerPtrToValuePtr<FName>(frame.data()) = *slot;
    *blend_in->ContainerPtrToValuePtr<float>(frame.data()) = in;
    *blend_out->ContainerPtrToValuePtr<float>(frame.data()) = out;
    *rate->ContainerPtrToValuePtr<float>(frame.data()) = 1.0f;
    *loops->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = 1;
    *trigger->ContainerPtrToValuePtr<float>(frame.data()) = blend_trigger;
    anim->ProcessEvent(play, frame.data());
    auto* dynamic = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
    if (!usable(dynamic) || dynamic->GetClassPrivate() != stock->GetClassPrivate() ||
        animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage") != dynamic) return std::nullopt;
    return StockLootAnimation{EffectIdentity(anim), EffectIdentity(dynamic), *marker, *length};
}

/// Reads real animation time until this exact montage is interrupted or leaves the active slot.
std::optional<float> stock_loot_animation_phase(AActor* player, const StockLootAnimation& animation) {
    auto* body = object_field(player, L"Mesh");
    auto* anim = animation_object(body, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
    if (!anim || !animation.anim.matches(anim)) return std::nullopt;
    auto* current = animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
    if (!current || !animation.montage.matches(current)) return std::nullopt;
    const auto phase = montage_value(anim, current, L"/Script/Engine.AnimInstance:Montage_GetPosition");
    return phase && *phase >= 0.0f && *phase <= animation.duration + 0.01f ? phase : std::nullopt;
}
