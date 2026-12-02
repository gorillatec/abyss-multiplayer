/// Stock tags describe continuous gameplay. The checkpoint never replays an ability or its damage.
std::optional<bool> checkpoint_player_tag(AActor* actor, const wchar_t* name) {
    auto* query = function(L"/Script/MadeInAbyss.MIACharacterBase:HasGameplayTag", 2, 16);
    auto* argument = query ? scalar(query, L"Tag", L"StructProperty", sizeof(FName), query->GetParmsSize()) : nullptr;
    auto* tag = argument ? static_cast<FStructProperty*>(argument)->GetStruct().Get() : nullptr;
    auto* result = query ? scalar(query, L"ReturnValue", L"BoolProperty", 1, query->GetParmsSize()) : nullptr;
    if (!usable(actor) || !result || !usable(tag) || tag->GetPathName() != L"/Script/GameplayTags.GameplayTag" ||
        !actor->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return std::nullopt;
    auto* tag_name = scalar(tag, L"TagName", L"NameProperty", sizeof(FName), sizeof(FName));
    const FName stock_name(std::wstring(name), FNAME_Find);
    if (!tag_name || stock_name == FName{}) return std::nullopt;
    alignas(16) std::array<std::byte, 16> frame{};
    auto* tag_data = argument->ContainerPtrToValuePtr<void>(frame.data());
    *tag_name->ContainerPtrToValuePtr<FName>(tag_data) = stock_name;
    actor->ProcessEvent(query, frame.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
}

/// Returns only the living pawn's stock poison and injury manager.
UObject* checkpoint_abnormal_manager(AActor* actor) {
    auto* status = object_field(actor, L"DetrimentalEffectManager");
    auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAAbnormalState"));
    return status && usable(type) && status->IsA(type) ? status : nullptr;
}

/// Reads the reflected floats indexed by the SDK's EAbnormalState.
std::optional<std::span<const float>> checkpoint_condition_array(UObject* manager, const wchar_t* name) {
    auto* field = scalar(manager, name, L"ArrayProperty", sizeof(FScriptArray),
                         manager->GetClassPrivate()->GetPropertiesSize());
    auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
    if (!inner || inner->GetClass().GetFName().ToString() != L"FloatProperty" ||
        inner->GetElementSize() != sizeof(float)) return std::nullopt;
    const auto* array = field->ContainerPtrToValuePtr<FScriptArray>(manager);
    const auto count = array->Num();
    const auto* values = static_cast<const float*>(array->GetData());
    if (count < 0 || count > 6 || (count && !values)) return std::nullopt;
    return std::span<const float>{values, static_cast<std::size_t>(count)};
}

/// Captures the stock condition bitmask and all remaining condition durations in seconds.
std::optional<PlayerLiveCheckpoint> checkpoint_conditions(UObject* manager) {
    auto* query = function(L"/Script/MadeInAbyss.MIAAbnormalState:GetAbnormalStateBitMask", 1, 8);
    auto* bits = query ? scalar(query, L"ReturnValue", L"IntProperty", sizeof(std::int32_t), query->GetParmsSize()) : nullptr;
    if (!manager || !bits) return std::nullopt;
    alignas(16) std::array<std::byte, 8> frame{};
    manager->ProcessEvent(query, frame.data());
    const auto mask = *bits->ContainerPtrToValuePtr<std::int32_t>(frame.data());
    if (mask < 0 || mask > 63) return std::nullopt;
    const auto poison = mask & 7;
    if (poison & (poison - 1)) return std::nullopt; // Retail admits only one poison type at a time.
    PlayerLiveCheckpoint result;
    result.conditions = static_cast<std::uint8_t>(mask);
    if (!mask) return result;
    const auto timers = checkpoint_condition_array(manager, L"Timer");
    if (!timers || timers->size() != result.timers.size()) return std::nullopt;
    for (std::size_t i = 0; i < result.timers.size(); ++i) {
        if (!(mask & (1u << i))) continue;
        const auto seconds = (*timers)[i];
        if (seconds != -1.0f && !(seconds > 0.0f && seconds <= 604800.0f)) return std::nullopt;
        result.timers[i] = seconds; // -1 is the exact indefinite sentinel in retail StateTick.
    }
    return result;
}

/// Samples the local pawn's live condition data and records whether the current pose is suspended.
std::optional<PlayerLiveCheckpoint> capture_player_live(AActor* actor) {
    auto result = checkpoint_conditions(checkpoint_abnormal_manager(actor));
    if (!result) return std::nullopt;
    const auto climbing = checkpoint_player_tag(actor, L"State.Climbing");
    const auto curse = checkpoint_player_tag(actor, L"State.AbyssCursing");
    if (!climbing || !curse) return std::nullopt;
    result->flags = static_cast<std::uint8_t>((*climbing ? PlayerLiveCheckpoint::Climbing : 0u) |
                                              (*curse ? PlayerLiveCheckpoint::AbyssCurse : 0u));
    return result;
}

/// Resolves the retail enum parameter from the two native condition mutators.
FProperty* checkpoint_condition_param(UFunction* call) {
    if (!call) return nullptr;
    auto* state = scalar(call, L"State", L"EnumProperty", 1, call->GetParmsSize());
    return state ? state : scalar(call, L"State", L"ByteProperty", 1, call->GetParmsSize());
}

/// Restores poison, numbness, and limb injuries through their stock add and recovery functions.
/// The climb and Abyss Curse flags are observations. They depend on live world and ability state.
bool restore_player_live(AActor* actor, const PlayerLiveCheckpoint& saved) {
    auto* manager = checkpoint_abnormal_manager(actor);
    const auto current = checkpoint_conditions(manager);
    const auto poison = saved.conditions & 7;
    if (!current || saved.conditions > 63 || (poison & (poison - 1))) return false;
    if (current->conditions == saved.conditions && current->timers == saved.timers) return true;
    auto* apply = function(L"/Script/MadeInAbyss.MIAAbnormalState:SetAbnormalState", 2, 16);
    auto* clear = function(L"/Script/MadeInAbyss.MIAAbnormalState:RecoveryAbnormalState", 1, 8);
    auto* target = checkpoint_condition_param(apply);
    auto* cleared = checkpoint_condition_param(clear);
    auto* duration = apply ? scalar(apply, L"EffectTime", L"FloatProperty", sizeof(float), apply->GetParmsSize()) : nullptr;
    if (!target || !cleared || !duration) return false;

    const auto resistance = checkpoint_condition_array(manager, L"ResistanceRates");
    std::array<float, 6> input_times{}; // The stock setter applies resistance to timed numbness and injuries.
    for (std::size_t i = 0; i < saved.timers.size(); ++i) {
        const auto seconds = saved.timers[i];
        if (!(saved.conditions & (1u << i))) {
            if (seconds != 0.0f) return false;
            continue;
        }
        if (seconds != -1.0f && !(seconds > 0.0f && seconds <= 604800.0f)) return false;
        const bool scaled = i >= 3 && seconds > 0.0f;
        if (scaled && !resistance) return false;
        const auto rate = scaled && i < resistance->size() ? (*resistance)[i] : 1.0f;
        if (!std::isfinite(rate) || rate <= 0.0f) return false;
        input_times[i] = seconds / rate;
        if (!std::isfinite(input_times[i]) || input_times[i] > 6048000.0f ||
            (seconds > 0.0f && input_times[i] <= 0.0f)) return false;
    }
    for (std::size_t i = 0; i < saved.timers.size(); ++i) {
        if (!(current->conditions & (1u << i)) || current->timers[i] == saved.timers[i]) continue;
        alignas(16) std::array<std::byte, 8> frame{};
        *cleared->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = static_cast<std::uint8_t>(i);
        manager->ProcessEvent(clear, frame.data());
    }
    for (std::size_t i = 0; i < saved.timers.size(); ++i) {
        if (!(saved.conditions & (1u << i)) || current->timers[i] == saved.timers[i]) continue;
        alignas(16) std::array<std::byte, 16> frame{};
        *target->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = static_cast<std::uint8_t>(i);
        *duration->ContainerPtrToValuePtr<float>(frame.data()) = input_times[i];
        manager->ProcessEvent(apply, frame.data());
    }
    const auto applied = checkpoint_conditions(manager);
    if (!applied || applied->conditions != saved.conditions) return false;
    for (std::size_t i = 0; i < saved.timers.size(); ++i) {
        if (std::abs(applied->timers[i] - saved.timers[i]) > 0.1f) return false;
    }
    return true;
}
