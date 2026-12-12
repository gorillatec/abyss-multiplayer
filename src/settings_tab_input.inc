/// FKeyEvent and FEventReply carry Unreal-owned state and must use reflected copies.
bool stock_options_can_copy_input() {
    return FProperty::VTableLayoutMap.contains(L"InitializeValueInternal") &&
           FProperty::VTableLayoutMap.contains(L"CopyValuesInternal") &&
           FProperty::VTableLayoutMap.contains(L"DestroyValueInternal");
}

/// Resolve the retail UI bindings in the player's current keyboard or gamepad layout.
std::uint8_t stock_menu_assignment(UFunction* event, void* incoming, bool direction) {
    if (!event || !incoming || !stock_options_can_copy_input()) return 0;
    alignas(16) std::array<std::byte, 64> frame{};
    auto* call = function(direction ? L"/Script/MadeInAbyss.UIUtilities:SelectDPadAssignWithMask"
                                    : L"/Script/MadeInAbyss.UIUtilities:SelectButtonAssignWithMask",
                          3, frame.size(), true);
    auto* library = find(L"/Script/MadeInAbyss.Default__UIUtilities");
    if (!call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate()) return 0;
    const auto bytes = call->GetParmsSize();
    constexpr auto key = L"/Script/SlateCore.KeyEvent";
    const auto from = menu_ui::struct_storage(event, incoming, event->GetParmsSize(), L"InKeyEvent", key);
    const auto to = menu_ui::struct_storage(call, frame.data(), bytes, L"KeyEvent", key);
    auto* mask = scalar(call, L"MaskFlag", L"IntProperty", sizeof(int), bytes);
    auto* result = scalar(call, direction ? L"DPadAssign" : L"ButtonAssign", L"EnumProperty", 1, bytes);
    if (!from.field || !to.field || !mask || !result) return 0;
    *mask->ContainerPtrToValuePtr<int>(frame.data()) = direction ? 15 : 3; // All directions or OK/Cancel.
    to.field->InitializeValue(to.data);
    to.field->CopyCompleteValue(to.data, from.data);
    library->ProcessEvent(call, frame.data());
    to.field->DestroyValue(to.data);
    return *result->ContainerPtrToValuePtr<std::uint8_t>(frame.data());
}

/// Let held directions scroll, but do not let a held confirm key accept a second dialog.
bool stock_menu_repeat(UFunction* event, void* incoming) {
    alignas(16) std::array<std::byte, 48> frame{};
    auto* call = function(L"/Script/Engine.KismetInputLibrary:InputEvent_IsRepeat", 2, frame.size(), true);
    auto* library = find(L"/Script/Engine.Default__KismetInputLibrary");
    if (!call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate()) return false;
    const auto key = menu_ui::struct_storage(event, incoming, event->GetParmsSize(), L"InKeyEvent", L"/Script/SlateCore.KeyEvent");
    const auto base = menu_ui::struct_storage(call, frame.data(), call->GetParmsSize(), L"Input", L"/Script/SlateCore.InputEvent");
    auto* result = scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize());
    if (!key.field || !base.field || !result || !key.type->IsChildOf(base.type)) return false;
    base.field->InitializeValue(base.data);
    base.field->CopyCompleteValue(base.data, key.data);
    library->ProcessEvent(call, frame.data());
    base.field->DestroyValue(base.data);
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
}

/// Play one stock ESystemSeKind cue after handling a menu action.
void play_menu_sound(std::uint8_t sound) {
    auto* call = function(L"/Script/MadeInAbyss.LibSound:PlaySystemSe", 2, 16, true);
    auto* library = find(L"/Script/MadeInAbyss.Default__LibSound");
    if (!call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate()) return;
    auto* kind = scalar(call, L"Kind", L"EnumProperty", sizeof(sound), call->GetParmsSize());
    if (!kind) return;
    alignas(16) std::array<std::byte, 16> frame{};
    *kind->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = sound;
    library->ProcessEvent(call, frame.data());
}

/// Resolves the same tab controls as the stock Settings keyboard and controller handler.
std::optional<bool> stock_options_tab_direction(UObject* layout, UFunction* on_key_down, void* frame) {
    if (!usable(layout) || !on_key_down || !frame || !stock_options_can_copy_input() ||
        object_field(layout, L"SubWindow")) return std::nullopt;
    auto* phase = scalar(layout, L"PadPhase", L"IntProperty", sizeof(std::int32_t),
                         layout->GetClassPrivate()->GetPropertiesSize());
    if (!phase || *phase->ContainerPtrToValuePtr<std::int32_t>(layout) != 0) return std::nullopt;

    // Use the same input resolver as the stock KeyControl Blueprint.
    constexpr std::int32_t OptionsButtonMask = 59;
    constexpr std::uint8_t PreviousTab = 5; // EButtonAssign::PAD_L1
    constexpr std::uint8_t NextTab = 6; // EButtonAssign::PAD_R1
    alignas(16) std::array<std::byte, 64> parameters{};
    auto* call = function(L"/Script/MadeInAbyss.PauseUserWidget:WidgetPressedButtonAssign", 4, parameters.size());
    if (!call) return std::nullopt;
    const auto bytes = call->GetParmsSize();
    auto* mask = scalar(call, L"MaskFlag", L"IntProperty", sizeof(OptionsButtonMask), bytes);
    auto* forced = scalar(call, L"bForced", L"BoolProperty", 1, bytes);
    auto* assign = scalar(call, L"ButtonAssign", L"EnumProperty", sizeof(std::uint8_t), bytes);
    const auto input = menu_ui::struct_storage(on_key_down, frame, on_key_down->GetParmsSize(),
                                               L"InKeyEvent", L"/Script/SlateCore.KeyEvent");
    const auto key = menu_ui::struct_storage(call, parameters.data(), bytes,
                                             L"InKeyEvent", L"/Script/SlateCore.KeyEvent");
    if (!input.field || !key.field || !mask || !forced || !assign) return std::nullopt;

    key.field->InitializeValue(key.data);
    key.field->CopyCompleteValue(key.data, input.data);
    *mask->ContainerPtrToValuePtr<std::int32_t>(parameters.data()) = OptionsButtonMask;
    static_cast<FBoolProperty*>(forced)->SetPropertyValueInContainer(parameters.data(), false);
    layout->ProcessEvent(call, parameters.data());
    const auto button = *assign->ContainerPtrToValuePtr<std::uint8_t>(parameters.data());
    key.field->DestroyValue(key.data);
    if (button == PreviousTab) return true;
    if (button == NextTab) return false;
    return std::nullopt;
}

/// Lets the stock Blueprint update its cursor, list, and help when leaving the added page.
bool move_stock_options_tab(UObject* layout, bool previous) {
    constexpr auto path = L"/Game/MadeInAbyss/UI/Option/WBP_OptionLayout.WBP_OptionLayout_C:MoveTab";
    auto* object = find(path);
    if (!usable(layout) || !usable(object) || !object->IsA<UFunction>()) return false;
    auto* call = static_cast<UFunction*>(object);
    alignas(8) std::array<std::byte, 8> parameters{};
    if (call->GetNumParms() != 2 || call->GetParmsSize() > parameters.size()) return false;
    auto* assign = scalar(call, L"Assign", L"EnumProperty", 1, call->GetParmsSize());
    auto* moved = scalar(call, L"bResult", L"BoolProperty", 1, call->GetParmsSize());
    if (!assign || !moved) return false;
    *assign->ContainerPtrToValuePtr<std::uint8_t>(parameters.data()) = previous ? 5 : 6;
    layout->ProcessEvent(call, parameters.data());
    return static_cast<FBoolProperty*>(moved)->GetPropertyValueInContainer(parameters.data());
}

/// Consumes a stock Settings input using the same engine reply as its Blueprint.
bool handle_stock_options_reply(UFunction* on_key_down, void* frame) {
    if (!on_key_down || !frame || !stock_options_can_copy_input()) return false;
    alignas(16) std::array<std::byte, 256> parameters{};
    auto* call = function(L"/Script/UMG.WidgetBlueprintLibrary:Handled", 1, parameters.size(), true);
    auto* library = find(L"/Script/UMG.Default__WidgetBlueprintLibrary");
    if (!call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate()) return false;
    const auto result = menu_ui::struct_storage(call, parameters.data(), call->GetParmsSize(),
                                                L"ReturnValue", L"/Script/UMG.EventReply");
    const auto reply = menu_ui::struct_storage(on_key_down, frame, on_key_down->GetParmsSize(),
                                               L"ReturnValue", L"/Script/UMG.EventReply");
    if (!result.field || !reply.field) return false;

    result.field->InitializeValue(result.data);
    library->ProcessEvent(call, parameters.data());
    reply.field->CopyCompleteValue(reply.data, result.data);
    result.field->DestroyValue(result.data);
    return true;
}
