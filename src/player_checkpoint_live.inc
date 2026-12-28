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

// A movement tag may also be owned by a transition. Verify the live ability and its avatar.
bool active_traversal(AActor* player, const wchar_t* path) {
    auto* asc = object_field(player, L"AbilitySystemComponent");
    auto* ability_class = find(path);
    auto* call = function(L"/Script/MadeInAbyss.MIAAbilitySystemComponent:FindCurrentAbility", 2, 16);
    auto* kind = call ? scalar(call, L"abilityClass", L"ClassProperty", sizeof(UClass*), call->GetParmsSize()) : nullptr;
    auto* result = call ? scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize()) : nullptr;
    if (!asc || asc->GetOuterPrivate() != player || !usable(ability_class) || !ability_class->IsA<UClass>() ||
        !kind || !result || !asc->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
    alignas(16) std::array<std::byte, 16> frame{};
    *kind->ContainerPtrToValuePtr<UClass*>(frame.data()) = static_cast<UClass*>(ability_class);
    asc->ProcessEvent(call, frame.data());
    auto* ability = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
    return usable(ability) && ability->GetClassPrivate() == ability_class && !ability->HasAnyFlags(RF_ClassDefaultObject) &&
           enemy_flag(ability,L"bIsActive") == true &&
           animation_object(ability,L"/Script/GameplayAbilities.GameplayAbility:GetAvatarActorFromActorInfo") == player;
}

bool active_wall_climb(AActor* player) {
    return active_traversal(player, L"/Game/MadeInAbyss/Core/Abilities/GA_Player_ClimbWall.GA_Player_ClimbWall_C");
}

/// Samples the local pawn's live condition data and records whether the current pose is suspended.
std::optional<PlayerLiveCheckpoint> capture_player_live(AActor* actor, bool* raid_traversal = nullptr) {
    const auto climbing = checkpoint_player_tag(actor, L"State.Climbing");
    const bool roping = checkpoint_player_tag(actor, L"State.Roping") == true ||
                        checkpoint_player_tag(actor, L"State.Roping.Air") == true;
    // MIASpawnRaidEnemy::IsGround uses these tags, independently of rope installation.
    if (raid_traversal) *raid_traversal = climbing == true || roping;
    auto result = checkpoint_conditions(checkpoint_abnormal_manager(actor));
    if (!result) return std::nullopt;
    auto* rope = object_field(actor, L"RopeActor");
    const bool assisted = checkpoint_player_tag(actor, L"State.RegRope") == true;
    const bool riding = roping ||
        (rope && object_field(rope, L"Owner") == actor && enemy_flag(rope, L"bGrabbed") == true);
    const auto curse = checkpoint_player_tag(actor, L"State.AbyssCursing");
    if (!climbing || !curse) return std::nullopt;
    using Live = PlayerLiveCheckpoint;
    if (assisted) result->flags = Live::Climbing | Live::Assisted;
    else if (riding) {
        result->flags = Live::Climbing | Live::Rope;
        result->rope_anchor = SharedLootNative::gripped_rope(actor);
    } else if (*climbing) {
        result->flags = Live::Climbing;
        if (active_wall_climb(actor)) result->flags |= Live::Wall;
    }
    if (*curse) result->flags |= Live::AbyssCurse;
    return result;
}

/// Resolves the retail enum parameter from the two native condition mutators.
FProperty* checkpoint_condition_param(UFunction* call) {
    if (!call) return nullptr;
    auto* state = scalar(call, L"State", L"EnumProperty", 1, call->GetParmsSize());
    return state ? state : scalar(call, L"State", L"ByteProperty", 1, call->GetParmsSize());
}

// Let the active ability run its normal end callbacks, including rope and movement cleanup.
bool cancel_player_tag(AActor* player, const wchar_t* name) {
    auto* asc = object_field(player, L"AbilitySystemComponent");
    auto* cancel = function(L"/Script/MadeInAbyss.MIAAbilitySystemComponent:BP_CancelAbility", 1, 16);
    auto* tag = cancel ? scalar(cancel, L"Tag", L"StructProperty", sizeof(FName), cancel->GetParmsSize()) : nullptr;
    if (!asc || asc->GetOuterPrivate() != player || !tag || !asc->IsA(static_cast<UClass*>(cancel->GetOuterPrivate())) ||
        static_cast<FStructProperty*>(tag)->GetStruct().Get() != find(L"/Script/GameplayTags.GameplayTag")) return false;
    alignas(16) std::array<std::byte, 16> args{};
    *tag->ContainerPtrToValuePtr<FName>(args.data()) = FName(std::wstring(name), FNAME_Find);
    asc->ProcessEvent(cancel, args.data());
    return checkpoint_player_tag(player, name) == false;
}

bool end_climb_for_warp(AActor* player) {
    for (const auto* tag : {L"State.Roping.Air.FastDown", L"State.Roping", L"State.Climbing"}) {
        if (checkpoint_player_tag(player, tag) == true && !cancel_player_tag(player, tag)) return false;
    }
    auto* cable = object_field(player, L"RopeActor");
    if (!cable || enemy_flag(cable, L"bGrabbed") != true) return true;
    if (object_field(cable, L"Owner") != player) return false;
    // ReleaseRope keeps the pawn's reusable actor. Only RemoveRope withdraws the placement.
    return menu_ui::set(player, L"/Script/MadeInAbyss.MIAPlayerBase:ReleaseRope",
                        L"bWantAutoRetrieveRope", L"BoolProperty", false) &&
           object_field(player, L"RopeActor") == cable && enemy_flag(cable, L"bGrabbed") == false &&
           checkpoint_player_tag(player, L"Flag.Player.Rope.Catched") == false;
}

/// Heal only blue poison. At server startup, leave timed effects alone.
/// The stock manager notifies the ability system when it removes the bit.
bool recover_blue_poison(AActor* player, bool retry) {
    auto* manager = checkpoint_abnormal_manager(player);
    if (!manager || manager->GetOuterPrivate() != player) return false;
    const auto before = checkpoint_conditions(manager);
    if (!before) return false;
    if (before->conditions & 1u) {
        if (!retry && before->timers[0] != -1.f) return true;
        auto* clear = function(L"/Script/MadeInAbyss.MIAAbnormalState:RecoveryAbnormalState", 1, 8);
        auto* state = checkpoint_condition_param(clear);
        if (!state || !manager->IsA(static_cast<UClass*>(clear->GetOuterPrivate()))) return false;
        alignas(8) std::array<std::byte, 8> args{};
        *state->ContainerPtrToValuePtr<std::uint8_t>(args.data()) = 0; // AS_BluePoison
        manager->ProcessEvent(clear, args.data());
        if (checkpoint_abnormal_manager(player) != manager) return false;
        const auto after = checkpoint_conditions(manager);
        if (!after || (after->conditions & 1u)) return false;
    }
    // A loaded pawn can retain the visual ability even after its timer is gone.
    constexpr auto blue = L"DetrimentalEffect.Player.Poison.Blue";
    if (checkpoint_player_tag(player, blue) != true) return true;
    return cancel_player_tag(player, blue);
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

/// Ends only active stock curse abilities belonging to the local avatar.
bool cancel_player_curse(AActor* actor) {
    auto* asc = object_field(actor, L"AbilitySystemComponent");
    auto* query = function(L"/Script/MadeInAbyss.MIAAbilitySystemComponent:FindCurrentAbility", 2, 16);
    auto* kind = query ? scalar(query, L"abilityClass", L"ClassProperty", sizeof(UClass*), query->GetParmsSize()) : nullptr;
    auto* result = query ? scalar(query, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), query->GetParmsSize()) : nullptr;
    auto* avatar = function(L"/Script/GameplayAbilities.GameplayAbility:GetAvatarActorFromActorInfo", 1, 8);
    auto* owner = avatar ? scalar(avatar, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), avatar->GetParmsSize()) : nullptr;
    auto* cancel = function(L"/Script/GameplayAbilities.GameplayAbility:K2_CancelAbility", 0, 0);
    if (!asc || !kind || !result || !owner || !cancel || !asc->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return false;

    // The retail assets use distinct abilities for the warning, base curse, and each floor's reaction.
    constexpr const wchar_t* CurseAbilities[] = {
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_AbyssCurseWarning.GA_Player_AbyssCurseWarning_C",
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_AbyssCursing.GA_Player_AbyssCursing_C",
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_Abysscursing_Nausea.GA_Player_Abysscursing_Nausea_C",
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_Abysscursing_Vomit.GA_Player_Abysscursing_Vomit_C",
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_AbyssCursing_LostBalance.GA_Player_AbyssCursing_LostBalance_C",
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_AbyssCursing_Hallucinations.GA_Player_AbyssCursing_Hallucinations_C",
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_AbyssCursing_Bleeding.GA_Player_AbyssCursing_Bleeding_C",
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_AbyssCursing_Anesthesia.GA_Player_AbyssCursing_Anesthesia_C",
        L"/Game/MadeInAbyss/Core/Characters/Player/Reg/Abilities/GA_RegRope_AbyssCursing_Vomit.GA_RegRope_AbyssCursing_Vomit_C",
    };
    bool all_canceled = true;
    auto* ability_base = static_cast<UClass*>(cancel->GetOuterPrivate());
    for (const auto* path : CurseAbilities) {
        auto* ability_class = find(path);
        if (!usable(ability_class) || !ability_class->IsA<UClass>()) continue; // An unloaded class has no active instance.
        alignas(16) std::array<std::byte, 16> search_frame{};
        *kind->ContainerPtrToValuePtr<UClass*>(search_frame.data()) = static_cast<UClass*>(ability_class);
        asc->ProcessEvent(query, search_frame.data());
        auto* ability = *result->ContainerPtrToValuePtr<UObject*>(search_frame.data());
        if (!usable(ability)) continue;
        if (!ability->IsA(ability_base) || !ability->IsA(static_cast<UClass*>(ability_class)) ||
            ability->HasAnyFlags(RF_ClassDefaultObject)) {
            all_canceled = false;
            continue;
        }
        auto* flag = static_cast<FBoolProperty*>(scalar(ability, L"bIsActive", L"BoolProperty", 1,
                                                       ability->GetClassPrivate()->GetPropertiesSize()));
        if (!flag) {
            all_canceled = false;
            continue;
        }
        if (!flag->GetPropertyValueInContainer(ability)) continue;
        alignas(16) std::array<std::byte, 8> owner_frame{};
        ability->ProcessEvent(avatar, owner_frame.data());
        if (*owner->ContainerPtrToValuePtr<UObject*>(owner_frame.data()) != actor) {
            all_canceled = false;
            continue;
        }
        ability->ProcessEvent(cancel, nullptr);
        if (usable(ability) && flag->GetPropertyValueInContainer(ability)) all_canceled = false;
    }
    return all_canceled;
}

/// Uses the retail full-recovery function to fill the three gauges and clear status ailments.
void heal_living_player(AActor* actor, void (*log)(const char*)) {
    constexpr auto Health = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
    constexpr auto MaxHealth = L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth";
    const auto current = native_float(actor, Health);
    auto* status = status_manager(actor);
    auto* recover = function(L"/Script/MadeInAbyss.MIACharacterStatus:ForcedRecoveryStatus", 0, 0);
    if (!current || *current <= 0.0f || !status || !recover ||
        !status->IsA(static_cast<UClass*>(recover->GetOuterPrivate()))) return;
    const bool canceled = cancel_player_curse(actor);
    status->ProcessEvent(recover, nullptr);
    // The native timer reset also clears any stock ascent warning still on screen.
    if (auto* reset = function(L"/Script/MadeInAbyss.MIACharacterStatus:ResetRisingLoadTimer", 0, 0)) {
        status->ProcessEvent(reset, nullptr);
    }
    const auto applied = native_float(actor, Health);
    const auto maximum = native_float(actor, MaxHealth);
    if (applied) refresh_player_health_gauge(actor, *applied);
    const auto satiety = read_gauge(status, SubGauge::satiety);
    const auto stamina = read_gauge(status, SubGauge::stamina);
    const auto conditions = checkpoint_conditions(checkpoint_abnormal_manager(actor));
    if (!log) return;
    if (applied && maximum && std::abs(*applied - *maximum) < 0.05f && satiety && *satiety >= 99.95f &&
        stamina && *stamina >= 99.95f && conditions && !conditions->conditions) {
        log("Restored health, hunger and stamina and cleared stock conditions.");
    } else {
        log("Stock full recovery ran, but some gauges or conditions could not be verified.");
    }
    if (!canceled || checkpoint_player_tag(actor, L"State.AbyssCursing").value_or(false)) {
        log("Could not verify that every active curse ended.");
    }
}
