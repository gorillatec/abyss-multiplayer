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
        const auto sprite = state == L"Normal" || state == L"Disabled" ? normal : focus;
        if (!stock_brush(target, sprite, margins, !slot)) {
            return false;
        }
    }
    return true;
}

/// The regular stock option tab is shared by action buttons and the PvP effect.
constexpr std::string_view OptionTab = "/Game/MadeInAbyss/UI/Option/Textures/SPR_OptionTabPlateNml.SPR_OptionTabPlateNml";
constexpr std::string_view OptionTabHighlight =
    "/Game/MadeInAbyss/UI/Option/Textures/SPR_OptionTabPlateFocus.SPR_OptionTabPlateFocus";
constexpr std::array<float, 4> OptionTabMargins{.16f, .18f, .16f, .18f};

/// Uses the exact same tab artwork on both visual layers of the PvP control.
bool set_option_tab_image(UObject* image) {
    return stock_brush(image_brush(image), OptionTab, OptionTabMargins);
}

/// Preserves the game's option-tab artwork for the action buttons.
bool set_button_style(UObject* button, bool focused = false) {
    return set_button_art(button, focused ? OptionTabHighlight : OptionTab, OptionTabHighlight,
                          OptionTabMargins, false);
}

/// Uses the rectangular save-menu artwork for both lists, including empty rows.
bool set_slot_style(UObject* button, bool selectable) {
    constexpr std::string_view idle = "/Game/MadeInAbyss/UI/Save/Textures/SPR_SaveSlot01.SPR_SaveSlot01";
    constexpr std::string_view focus = "/Game/MadeInAbyss/UI/Save/Textures/SPR_SaveSlot02.SPR_SaveSlot02";
    return set_button_art(button, idle, selectable ? focus : idle, {}, true);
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
    const auto bar = set_enum(L"/Script/UMG.ScrollBox:SetScrollBarVisibility", L"NewScrollBarVisibility",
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

/// Lets Slate keep the selected row visible during keyboard or controller navigation.
void set_list_focus_scroll(UObject* list) {
    if (!is_a(list, L"/Script/UMG.ScrollBox")) return;
    auto* schema = list->GetClassPrivate();
    auto* scroll = scalar(schema, L"ScrollWhenFocusChanges", L"EnumProperty", sizeof(std::uint8_t),
                          schema->GetPropertiesSize());
    if (scroll) *scroll->ContainerPtrToValuePtr<std::uint8_t>(list) = 2; // EScrollWhenFocusChanges::Animated.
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

} // namespace menu_ui
