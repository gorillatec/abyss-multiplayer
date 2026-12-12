namespace menu_ui {

/// Gets a live reflected class by its fixed retail path.
UClass* class_at(const wchar_t* path) {
    auto* type = find(path);
    return usable(type) && type->IsA<UClass>() ? static_cast<UClass*>(type) : nullptr;
}

/// Validates a receiver before writing a stock UMG field or calling a native function.
bool is_a(UObject* object, const wchar_t* class_path) {
    auto* type = class_at(class_path);
    return usable(object) && type && object->IsA(type);
}

/// Checks that the native Blueprint library function belongs to its default object.
UObject* widget_library(UFunction* call) {
    auto* library = find(L"/Script/UMG.Default__WidgetBlueprintLibrary");
    return call && usable(library) && library->HasAnyFlags(RF_ClassDefaultObject) &&
        call->GetOuterPrivate() == library->GetClassPrivate() ? library : nullptr;
}

/// Creates a locally owned widget from the requested concrete game class.
UObject* create_shell(UObject* controller, const wchar_t* class_path = L"/Script/MadeInAbyss.PauseUserWidget") {
    auto* create = function(L"/Script/UMG.WidgetBlueprintLibrary:Create", 4, 32, true);
    auto* library = widget_library(create);
    auto* type = class_at(class_path);
    auto* base = class_at(L"/Script/UMG.UserWidget");
    if (!library || !type || !base || !type->IsChildOf(base) || (type->GetClassFlags() & CLASS_Abstract) ||
        !is_a(controller, L"/Script/Engine.PlayerController")) {
        return nullptr;
    }
    const auto size = create->GetParmsSize(); // UE4.25 validates all four pointers.
    auto* context = scalar(create, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
    auto* widget_type = scalar(create, L"WidgetType", L"ClassProperty", sizeof(UObject*), size);
    auto* owner = scalar(create, L"OwningPlayer", L"ObjectProperty", sizeof(UObject*), size);
    auto* result = scalar(create, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
    if (!context || !widget_type || !owner || !result) {
        return nullptr;
    }
    alignas(16) std::array<std::byte, 32> frame{};
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = controller;
    *widget_type->ContainerPtrToValuePtr<UObject*>(frame.data()) = type;
    *owner->ContainerPtrToValuePtr<UObject*>(frame.data()) = controller;
    library->ProcessEvent(create, frame.data());
    auto* shell = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
    auto* tree = object_field(shell, L"WidgetTree");
    return tree && tree->GetOuterPrivate() == shell && usable(shell) && shell->GetClassPrivate() == type
        ? shell : nullptr;
}

/// Constructs a native child in the menu's own widget tree.
UObject* make_widget(UObject* tree, const wchar_t* class_path) {
    if (!std::wstring_view(class_path).starts_with(L"/Script/UMG.") ||
        !is_a(tree, L"/Script/UMG.WidgetTree")) {
        return nullptr;
    }
    auto* type = class_at(class_path);
    auto* widget = class_at(L"/Script/UMG.Widget");
    if (!type || !widget || !type->IsChildOf(widget) || (type->GetClassFlags() & CLASS_Abstract)) {
        return nullptr;
    }
    FStaticConstructObjectParameters params(type, tree);
    params.SetFlags = RF_Transient;
    auto* child = UObjectGlobals::StaticConstructObject(params);
    return usable(child) && child->GetOuterPrivate() == tree && child->GetClassPrivate() == type ? child : nullptr;
}

/// Gives a newly created shell its visual root before the viewport builds Slate objects.
bool set_root(UObject* shell, UObject* root) {
    auto* tree = object_field(shell, L"WidgetTree");
    if (!is_a(tree, L"/Script/UMG.WidgetTree") || !is_a(root, L"/Script/UMG.Widget") ||
        tree->GetOuterPrivate() != shell || root->GetOuterPrivate() != tree) {
        return false;
    }
    auto* property = scalar(tree, L"RootWidget", L"ObjectProperty", sizeof(UObject*),
                            tree->GetClassPrivate()->GetPropertiesSize());
    auto** value = property ? property->ContainerPtrToValuePtr<UObject*>(tree) : nullptr;
    if (!value || *value) {
        return false;
    }
    *value = root;
    return true;
}

/// Keeps a validated reflected struct and the instance memory it describes together.
struct StructStorage {
    UScriptStruct* type{};
    void* data{};
    FProperty* field{};
};

/// Checks the exact retail struct and storage bounds before inspecting individual fields.
StructStorage struct_storage(UObject* schema, void* data, std::size_t extent, const wchar_t* member,
                             const wchar_t* type_path) {
    auto* field = schema->GetPropertyByNameInChain(member);
    if (!field || field->GetClass().GetFName().ToString() != L"StructProperty" || field->GetElementSize() <= 0) {
        return {};
    }
    auto* type = static_cast<FStructProperty*>(field)->GetStruct().Get();
    if (!usable(type) || type != find(type_path) || type->GetStructureSize() != field->GetElementSize() ||
        !scalar(schema, member, L"StructProperty", field->GetElementSize(), extent)) {
        return {};
    }
    return {type, field->ContainerPtrToValuePtr<void>(data), field};
}

/// Uses the stock System typeface from the same composite font as the save and pause menus.
bool set_font(UObject* text, int size) {
    const bool input_box = is_a(text, L"/Script/UMG.EditableTextBox");
    if (!input_box && !is_a(text, L"/Script/UMG.TextBlock")) {
        return false;
    }
    UObject* schema = text->GetClassPrivate();
    void* data = text;
    auto extent = text->GetClassPrivate()->GetPropertiesSize();
    if (input_box) {
        const auto style = struct_storage(schema, data, extent, L"WidgetStyle", L"/Script/SlateCore.EditableTextBoxStyle");
        if (!style.type) {
            return false;
        }
        schema = style.type;
        data = style.data;
        extent = style.type->GetStructureSize();
    }
    const auto info = struct_storage(schema, data, extent, L"Font", L"/Script/SlateCore.SlateFontInfo");
    if (!info.type) {
        return false;
    }
    auto* font = load_typed_asset("/Game/MadeInAbyss/Core/UI/Font_Main.Font_Main", L"/Script/Engine.Font", L"Font");
    const auto width = info.type->GetStructureSize();
    auto* resource = scalar(info.type, L"FontObject", L"ObjectProperty", sizeof(UObject*), width);
    auto* face = scalar(info.type, L"TypefaceFontName", L"NameProperty", sizeof(FName), width);
    auto* point_size = scalar(info.type, L"Size", L"IntProperty", sizeof(std::int32_t), width);
    if (!font || !resource || !face || !point_size) {
        return false;
    }
    *resource->ContainerPtrToValuePtr<UObject*>(info.data) = font;
    *face->ContainerPtrToValuePtr<FName>(info.data) = FName(L"System", FNAME_Add);
    *point_size->ContainerPtrToValuePtr<std::int32_t>(info.data) = size;
    return true;
}

/// Configures an unattached brush using a cooked sprite's atlas dimensions.
bool stock_brush(const StructStorage& brush, std::string_view path, std::array<float, 4> margins, bool sliced = true) {
    auto* sprite = load_typed_asset(path, L"/Script/Paper2D.PaperSprite", L"PaperSprite");
    if (!brush.type || !sprite) {
        return false;
    }
    const auto sprite_size = struct_storage(sprite->GetClassPrivate(), sprite, sprite->GetClassPrivate()->GetPropertiesSize(),
                                            L"BakedSourceDimension", L"/Script/CoreUObject.Vector2D");
    if (!sprite_size.type || sprite_size.type->GetStructureSize() != 2 * sizeof(float)) {
        return false;
    }
    const auto width = brush.type->GetStructureSize();
    auto* resource = scalar(brush.type, L"ResourceObject", L"ObjectProperty", sizeof(UObject*), width);
    const auto border = struct_storage(brush.type, brush.data, width, L"Margin", L"/Script/SlateCore.Margin");
    const auto size = struct_storage(brush.type, brush.data, width, L"ImageSize", L"/Script/CoreUObject.Vector2D");
    auto* draw = scalar(brush.type, L"DrawAs", L"ByteProperty", sizeof(std::uint8_t), width);
    if (!resource || !border.type || border.type->GetStructureSize() != sizeof(margins) || !size.type || !draw) {
        return false;
    }
    std::array<float, 2> dimensions{};
    std::memcpy(dimensions.data(), sprite_size.data, sizeof(dimensions));
    if (!std::isfinite(dimensions[0]) || !std::isfinite(dimensions[1]) || dimensions[0] <= 0 || dimensions[1] <= 0) {
        return false;
    }
    std::memcpy(border.data, margins.data(), sizeof(margins));
    std::memcpy(size.data, dimensions.data(), sizeof(dimensions));
    *draw->ContainerPtrToValuePtr<std::uint8_t>(brush.data) = sliced ? 1 : 3; // ESlateBrushDrawType::Box or Image.
    *resource->ContainerPtrToValuePtr<UObject*>(brush.data) = sprite; // Slate handles PaperSprite atlas UVs.
    return true;
}

/// Reads the stock image brush on a fresh UImage or its native class default.
StructStorage image_brush(UObject* image) {
    if (!is_a(image, L"/Script/UMG.Image")) {
        return {};
    }
    return struct_storage(image->GetClassPrivate(), image, image->GetClassPrivate()->GetPropertiesSize(),
                          L"Brush", L"/Script/SlateCore.SlateBrush");
}

/// Reuses the parchment from the game's common confirmation dialogue.
bool set_parchment(UObject* image) {
    return stock_brush(image_brush(image), "/Game/MadeInAbyss/UI/Common/Textures/SPR_YesNoWindow.SPR_YesNoWindow",
                       {.09f, .16f, .09f, .10f});
}

/// Uses the retail map's player marker for each member of the party icon.
bool set_player_icon(UObject* image) {
    const auto brush = image_brush(image);
    return stock_brush(brush,
        "/Game/MadeInAbyss/UI/Menu/Map/Textures/SPR_MapListPlayer.SPR_MapListPlayer", {}, false) ||
        stock_brush(brush,
        "/Game/MadeInAbyss/UI/Menu/Map/Textures/SPR_MapDetailPlayer.SPR_MapDetailPlayer", {}, false);
}

/// A small stock title-screen star supplies the join invite's shimmer.
bool set_invite_star(UObject* image) {
    return stock_brush(image_brush(image),
        "/Game/MadeInAbyss/Maps/Title/Textures/SPR_TitleBGStar.SPR_TitleBGStar", {}, false);
}

/// Use the native bitfield setter so neighboring input flags retain their authored values.
bool input_flag(UObject* widget, const wchar_t* name, bool value) {
    if (!usable(widget)) return false;
    auto* field = scalar(widget, name, L"BoolProperty", 1, widget->GetClassPrivate()->GetPropertiesSize());
    if (!field) return false;
    static_cast<FBoolProperty*>(field)->SetPropertyValueInContainer(widget, value);
    return true;
}

/// Assigns an authored atlas sprite to each requested state of a native button.
bool set_button_art(UObject* button, std::string_view normal, std::string_view focus,
                    std::array<float, 4> margins, bool slot) {
    if (!is_a(button, L"/Script/UMG.Button")) {
        return false;
    }
    const auto style = struct_storage(button->GetClassPrivate(), button, button->GetClassPrivate()->GetPropertiesSize(),
                                      L"WidgetStyle", L"/Script/SlateCore.ButtonStyle");
    auto* defaults = find(L"/Script/UMG.Default__Image");
    if (!style.type || !usable(defaults) || !defaults->HasAnyFlags(RF_ClassDefaultObject)) {
        return false;
    }
    const auto blank = image_brush(defaults); // Removes inherited core-style resources before assigning stock sprites.
    if (!blank.type) {
        return false;
    }
    constexpr std::array<std::wstring_view, 4> states{L"Normal", L"Hovered", L"Pressed", L"Disabled"};
    for (const auto state : states) {
        const auto target = struct_storage(style.type, style.data, style.type->GetStructureSize(),
                                           state.data(), L"/Script/SlateCore.SlateBrush");
        if (!target.field) {
            return false;
        }
        target.field->CopyCompleteValue(target.data, blank.data);
        if (state == L"Disabled" && !slot) {
            auto* draw = scalar(target.type, L"DrawAs", L"ByteProperty", sizeof(std::uint8_t), target.type->GetStructureSize());
            if (!draw) {
                return false;
            }
            *draw->ContainerPtrToValuePtr<std::uint8_t>(target.data) = 0; // Let Slate dim the normal brush.
            continue;
        }
        const bool idle = state == L"Normal" || state == L"Disabled";
        if (!stock_brush(target, idle ? normal : focus, margins, !slot)) return false;
    }
    return true;
}

/// Stock Settings tab brushes also serve as the fallback for title artwork.
constexpr std::string_view OptionTab = "/Game/MadeInAbyss/UI/Option/Textures/SPR_OptionTabPlateNml.SPR_OptionTabPlateNml";
constexpr std::string_view OptionTabHighlight =
    "/Game/MadeInAbyss/UI/Option/Textures/SPR_OptionTabPlateFocus.SPR_OptionTabPlateFocus";
constexpr std::array<float, 4> OptionTabMargins{.16f, .18f, .16f, .18f};

/// Settings owns its own hover. The server menu uses a single mouse and keyboard cursor.
bool set_button_style(UObject* button, bool focused = false, bool native_hover = true) {
    const auto art = focused ? OptionTabHighlight : OptionTab;
    return set_button_art(button, art, native_hover ? OptionTabHighlight : art, OptionTabMargins, false);
}

/// WBP_OptionListPlate joins two pieces of parchment behind the label and its value.
bool set_option_paper(UObject* image, bool right) {
    constexpr auto left_art = "/Game/MadeInAbyss/UI/Option/Textures/SPR_OptionPlateNmlLeft.SPR_OptionPlateNmlLeft";
    constexpr auto right_art = "/Game/MadeInAbyss/UI/Option/Textures/SPR_OptionPlateNmlRight.SPR_OptionPlateNmlRight";
    return stock_brush(image_brush(image), right ? right_art : left_art, {}, false);
}

/// The logical cursor owns the highlight, including when a stationary mouse is over another row.
bool set_slot_style(UObject* button, bool selected = false) {
    constexpr auto plain = "/Game/MadeInAbyss/UI/Save/Textures/SPR_SaveSlot01.SPR_SaveSlot01";
    constexpr auto green = "/Game/MadeInAbyss/UI/Save/Textures/SPR_SaveSlot02.SPR_SaveSlot02";
    const auto* art = selected ? green : plain;
    return set_button_art(button, art, art, {}, true);
}

/// The save-slot flower follows the cursor, independent of the native keyboard focus target.
bool set_slot_marker(UObject* image) {
    return stock_brush(image_brush(image), "/Game/MadeInAbyss/UI/HUD/Textures/SPR_FlowerMark.SPR_FlowerMark", {}, false);
}

/// Keeps the label inside the artwork using UE4.25's native button-slot padding.
bool set_button_padding(UObject* slot, const std::array<float, 4>& padding) {
    auto* call = function(L"/Script/UMG.ButtonSlot:SetPadding", 1, sizeof(padding));
    if (!call || !is_a(slot, L"/Script/UMG.ButtonSlot")) {
        return false;
    }
    alignas(16) std::array<std::byte, sizeof(padding)> frame{};
    const auto margin = struct_storage(call, frame.data(), call->GetParmsSize(), L"InPadding", L"/Script/SlateCore.Margin");
    if (!margin.type || margin.type->GetStructureSize() != sizeof(padding)) {
        return false;
    }
    std::memcpy(margin.data, padding.data(), sizeof(padding));
    slot->ProcessEvent(call, frame.data());
    return true;
}

/// Lets native ScrollBoxes handle the wheel only when populated rows exceed the viewport.
bool set_list_scrolling(UObject* list, bool allow) {
    if (!is_a(list, L"/Script/UMG.ScrollBox")) {
        return false;
    }
    const auto set_enum = [list](const wchar_t* path, const wchar_t* parameter, std::uint8_t value) {
        auto* call = function(path, 1, sizeof(value));
        auto* field = call ? scalar(call, parameter, L"EnumProperty", sizeof(value), call->GetParmsSize()) : nullptr;
        if (!field) {
            return false;
        }
        alignas(16) std::array<std::byte, sizeof(value)> frame{};
        *field->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = value;
        list->ProcessEvent(call, frame.data());
        return true;
    };
    const auto wheel = set_enum(L"/Script/UMG.ScrollBox:SetConsumeMouseWheel", L"NewConsumeMouseWheel",
                                allow ? 0 : 2); // WhenScrollingPossible or Never.
    const auto bar = set_enum(L"/Script/UMG.ScrollBox:SetScrollbarVisibility", L"NewScrollBarVisibility",
                              allow ? 0 : 1); // Visible or Collapsed.
    if (!allow) {
        if (auto* stop = function(L"/Script/UMG.ScrollBox:EndInertialScrolling", 0, 0)) {
            list->ProcessEvent(stop, nullptr);
        }
        if (auto* start = function(L"/Script/UMG.ScrollBox:ScrollToStart", 0, 0)) {
            list->ProcessEvent(start, nullptr);
        }
    }
    return wheel && bar;
}

/// Scroll only on navigation. Hovering a partially visible row must not move the mouse target.
void reveal_row(UObject* list, UObject* row) {
    auto* call = function(L"/Script/UMG.ScrollBox:ScrollWidgetIntoView", 4, 16);
    if (!list || !row || !call) return;
    auto* target = scalar(call, L"WidgetToFind", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
    if (!target) return;
    alignas(16) std::array<std::byte, 16> frame{}; // IntoView, no animation, no padding.
    *target->ContainerPtrToValuePtr<UObject*>(frame.data()) = row;
    list->ProcessEvent(call, frame.data());
}

/// Sample only on navigation or hover events, never while the menu is idle.
std::optional<std::array<float, 2>> pointer_position(UObject* controller) {
    auto* call = function(L"/Script/Engine.PlayerController:GetMousePosition", 3, 16);
    if (!controller || !call) return {};
    const auto bytes = call->GetParmsSize();
    auto* x = scalar(call, L"LocationX", L"FloatProperty", sizeof(float), bytes);
    auto* y = scalar(call, L"LocationY", L"FloatProperty", sizeof(float), bytes);
    auto* ok = scalar(call, L"ReturnValue", L"BoolProperty", 1, bytes);
    if (!x || !y || !ok) return {};
    alignas(16) std::array<std::byte, 16> frame{};
    controller->ProcessEvent(call, frame.data());
    if (!static_cast<FBoolProperty*>(ok)->GetPropertyValueInContainer(frame.data())) return {};
    return std::array{*x->ContainerPtrToValuePtr<float>(frame.data()), *y->ContainerPtrToValuePtr<float>(frame.data())};
}

/// Returns the native offset in layout units for positioning menus beside scrolled rows.
float list_scroll_offset(UObject* list) {
    auto* call = function(L"/Script/UMG.ScrollBox:GetScrollOffset", 1, sizeof(float));
    auto* result = call ? scalar(call, L"ReturnValue", L"FloatProperty", sizeof(float), call->GetParmsSize()) : nullptr;
    if (!result || !is_a(list, L"/Script/UMG.ScrollBox")) {
        return 0.0f;
    }
    alignas(16) std::array<std::byte, sizeof(float)> frame{};
    list->ProcessEvent(call, frame.data());
    const auto offset = *result->ContainerPtrToValuePtr<float>(frame.data());
    return std::isfinite(offset) && offset > 0.0f ? offset : 0.0f;
}

/// Changes input only for the local owner, leaving game pause and network ticks alone.
bool set_input_mode(UObject* controller, UObject* focus, bool ui_only) {
    auto* call = ui_only ? function(L"/Script/UMG.WidgetBlueprintLibrary:SetInputMode_UIOnlyEx", 3, 24, true)
                         : function(L"/Script/UMG.WidgetBlueprintLibrary:SetInputMode_GameOnly", 1, 8, true);
    auto* library = widget_library(call);
    if (!library || !is_a(controller, L"/Script/Engine.PlayerController")) {
        return false;
    }
    const auto bytes = call->GetParmsSize();
    auto* player = scalar(call, L"PlayerController", L"ObjectProperty", sizeof(UObject*), bytes);
    if (!player) {
        return false;
    }
    alignas(16) std::array<std::byte, 24> frame{};
    *player->ContainerPtrToValuePtr<UObject*>(frame.data()) = controller;
    if (ui_only) {
        auto* widget = scalar(call, L"InWidgetToFocus", L"ObjectProperty", sizeof(UObject*), bytes);
        auto* lock = scalar(call, L"InMouseLockMode", L"EnumProperty", sizeof(std::uint8_t), bytes);
        if (!widget || !lock || !is_a(focus, L"/Script/UMG.Widget")) {
            return false;
        }
        *widget->ContainerPtrToValuePtr<UObject*>(frame.data()) = focus;
        *lock->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 0; // EMouseLockMode::DoNotLock.
    }
    library->ProcessEvent(call, frame.data());
    return true;
}

/// Finds the stock bitfield that owns pointer visibility for this controller.
FBoolProperty* cursor_field(UObject* controller) {
    if (!is_a(controller, L"/Script/Engine.PlayerController")) {
        return nullptr;
    }
    return static_cast<FBoolProperty*>(scalar(controller, L"bShowMouseCursor", L"BoolProperty", 1,
                                               controller->GetClassPrivate()->GetPropertiesSize()));
}

/// Reads pointer visibility so closing the menu can restore the original value.
std::optional<bool> cursor_visible(UObject* controller) {
    auto* field = cursor_field(controller);
    return field ? std::optional(field->GetPropertyValueInContainer(controller)) : std::nullopt;
}

/// Changes only this local controller's pointer visibility.
bool set_cursor_visible(UObject* controller, bool visible) {
    auto* field = cursor_field(controller);
    if (!field) {
        return false;
    }
    field->SetPropertyValueInContainer(controller, visible);
    return true;
}

/// Copies an engine-owned FText into an initialized widget property or function parameter.
bool write_text(FProperty* text, void* target, const wchar_t* label) {
    auto* convert = function(L"/Script/Engine.KismetTextLibrary:Conv_StringToText", 2, 48, true);
    auto* library = find(L"/Script/Engine.Default__KismetTextLibrary");
    auto* input = convert ? scalar(convert, L"InString", L"StrProperty", sizeof(FString), convert->GetParmsSize()) : nullptr;
    auto* output = text_parameter(convert, L"ReturnValue");
    if (!input || !output || !text || !usable(library) || library->GetClassPrivate() != convert->GetOuterPrivate()) {
        return false;
    }
    const FString source{label};
    alignas(16) std::array<std::byte, 48> conversion{};
    input->InitializeValue_InContainer(conversion.data());
    output->InitializeValue_InContainer(conversion.data());
    input->CopyCompleteValue(input->ContainerPtrToValuePtr<void>(conversion.data()), &source);
    library->ProcessEvent(convert, conversion.data());
    text->CopyCompleteValue(text->ContainerPtrToValuePtr<void>(target),
                            output->ContainerPtrToValuePtr<void>(conversion.data()));
    output->DestroyValue_InContainer(conversion.data());
    input->DestroyValue_InContainer(conversion.data());
    return true;
}

/// Passes a string to a reflected text parameter using UE4.25's FText lifetime and size.
bool send_text(UObject* widget, UFunction* call, const wchar_t* parameter, const wchar_t* label) {
    if (!usable(widget) || !call || call->GetParmsSize() > 32) return false;
    auto* text = text_parameter(call, parameter);
    if (!text) return false;
    alignas(16) std::array<std::byte, 32> frame{};
    text->InitializeValue_InContainer(frame.data());
    const bool ready = write_text(text, frame.data(), label);
    if (ready) widget->ProcessEvent(call, frame.data());
    text->DestroyValue_InContainer(frame.data());
    return ready;
}

/// Uses the resident retail footer so the game chooses the current keyboard or pad glyphs.
UObject* create_help_line(UObject* controller) {
    auto* line = create_shell(controller, L"/Game/MadeInAbyss/Art/UI/WBP_HelpLine.WBP_HelpLine_C");
    if (!line || !is_a(object_field(line, L"HelpPanel"), L"/Script/UMG.HorizontalBox")) return nullptr;

    // Follow WBP_OptionFooter. The help parser converts logical icons to the active input layout.
    auto* library = find(L"/Script/MadeInAbyss.Default__MIAUIFunctionLibrary");
    auto* kind = function(L"/Script/MadeInAbyss.MIAUIFunctionLibrary:GetButtonTextureKind", 1, 1, true);
    auto* guide = function(L"/Script/MadeInAbyss.MIAUIFunctionLibrary:GetUIHelpText", 2, 32, true);
    if (!usable(library) || !kind || !guide || library->GetClassPrivate() != kind->GetOuterPrivate() ||
        library->GetClassPrivate() != guide->GetOuterPrivate()) return nullptr;
    auto* clear = line->GetFunctionByNameInChain(L"ClearHelp");
    auto* texture = line->GetFunctionByNameInChain(L"SetTextureKind");
    auto* add_help = line->GetFunctionByNameInChain(L"AddIconMessageHelp");
    if (!usable(clear) || clear->GetNumParms() || !usable(texture) || texture->GetNumParms() != 2 ||
        texture->GetParmsSize() > 2 || !usable(add_help) || add_help->GetNumParms() != 4 ||
        add_help->GetParmsSize() > 32) return nullptr;
    auto* input = scalar(texture, L"InKind", L"EnumProperty", 1, texture->GetParmsSize());
    auto* id = scalar(guide, L"ID", L"IntProperty", sizeof(int), guide->GetParmsSize());
    auto* text = text_parameter(guide, L"ReturnValue");
    const auto bytes = add_help->GetParmsSize();
    auto* message = scalar(add_help, L"Message", L"StrProperty", sizeof(FString), bytes);
    auto* spacing = scalar(add_help, L"SpaceX", L"FloatProperty", sizeof(float), bytes);
    auto* added = scalar(add_help, L"ReturnValue", L"BoolProperty", 1, bytes);
    if (!input || !id || !text || !message || !spacing || !added) return nullptr;

    line->ProcessEvent(clear, nullptr);
    std::array<std::byte, 2> device{};
    library->ProcessEvent(kind, input->ContainerPtrToValuePtr<void>(device.data()));
    line->ProcessEvent(texture, device.data());
    alignas(16) std::array<std::byte, 32> lookup{}, frame{};
    *id->ContainerPtrToValuePtr<int>(lookup.data()) = 11; // Stock Move Cursor, Confirm, Close.
    text->InitializeValue_InContainer(lookup.data());
    library->ProcessEvent(guide, lookup.data());
    const auto label = text->ContainerPtrToValuePtr<FText>(lookup.data())->ToString();
    text->DestroyValue_InContainer(lookup.data());
    if (label.empty()) return nullptr;
    const FString source{label.c_str()};
    message->InitializeValue_InContainer(frame.data());
    message->CopyCompleteValue(message->ContainerPtrToValuePtr<void>(frame.data()), &source);
    *spacing->ContainerPtrToValuePtr<float>(frame.data()) = 16.f;
    line->ProcessEvent(add_help, frame.data());
    message->DestroyValue_InContainer(frame.data());
    return static_cast<FBoolProperty*>(added)->GetPropertyValueInContainer(frame.data()) ? line : nullptr;
}

} // namespace menu_ui
