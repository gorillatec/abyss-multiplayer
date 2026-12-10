namespace menu_ui {

/// Calls a UMG setter through its reflected argument and rejects an unexpected frame.
template<class Value>
bool set(UObject* receiver, const wchar_t* path, const wchar_t* parameter,
         std::wstring_view kind, const Value& value) {
    auto* call = function(path, 1, 128);
    auto* field = call ? scalar(call, parameter, kind, sizeof(Value), call->GetParmsSize()) : nullptr;
    if (!receiver || !field) return false;
    alignas(16) std::array<std::byte, 128> frame{};
    if constexpr (std::is_same_v<Value, bool>) {
        static_cast<FBoolProperty*>(field)->SetPropertyValueInContainer(frame.data(), value);
    } else {
        std::memcpy(field->ContainerPtrToValuePtr<void>(frame.data()), &value, sizeof(value));
    }
    receiver->ProcessEvent(call, frame.data());
    return true;
}

/// Attaches a child using the stock panel API and returns the resulting slot.
UObject* add(UObject* panel, UObject* child) {
    auto* call = function(L"/Script/UMG.PanelWidget:AddChild", 2, 16);
    if (!panel || !child || !call) return nullptr;
    auto* content = scalar(call, L"Content", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
    auto* result = scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
    if (!content || !result) return nullptr;
    alignas(16) std::array<std::byte, 16> frame{};
    *content->ContainerPtrToValuePtr<UObject*>(frame.data()) = child;
    panel->ProcessEvent(call, frame.data());
    auto* slot = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
    return usable(slot) ? slot : nullptr;
}

/// Dispatches an existing parameterless UMG function.
void no_args(UObject* receiver, const wchar_t* path) {
    auto* method = function(path, 0, 0);
    if (usable(receiver) && method) receiver->ProcessEvent(method, nullptr);
}

/// Sends an FText through UE4.25's reflection facilities so the engine owns its lifetime.
bool set_text(UObject* widget, const wchar_t* path, const wchar_t* parameter, const std::wstring& label) {
    auto* convert = function(L"/Script/Engine.KismetTextLibrary:Conv_StringToText", 2, 48, true);
    auto* call = function(path, 1, 32);
    auto* library = find(L"/Script/Engine.Default__KismetTextLibrary");
    auto* input = convert ? scalar(convert, L"InString", L"StrProperty", sizeof(FString), convert->GetParmsSize()) : nullptr;
    auto* output = text_parameter(convert, L"ReturnValue");
    auto* text = text_parameter(call, parameter);
    if (!widget || !input || !output || !text || !usable(library) || library->GetClassPrivate() != convert->GetOuterPrivate()) {
        return false;
    }
    const FString source{label.c_str()};
    alignas(16) std::array<std::byte, 48> conversion{};
    alignas(16) std::array<std::byte, 32> frame{};
    input->InitializeValue_InContainer(conversion.data());
    output->InitializeValue_InContainer(conversion.data());
    input->CopyCompleteValue(input->ContainerPtrToValuePtr<void>(conversion.data()), &source);
    library->ProcessEvent(convert, conversion.data());
    text->InitializeValue_InContainer(frame.data());
    text->CopyCompleteValue(text->ContainerPtrToValuePtr<void>(frame.data()),
                            output->ContainerPtrToValuePtr<void>(conversion.data()));
    widget->ProcessEvent(call, frame.data());
    text->DestroyValue_InContainer(frame.data());
    output->DestroyValue_InContainer(conversion.data());
    input->DestroyValue_InContainer(conversion.data());
    return true;
}

/// Reads the text typed into the stock edit box and bounds names sent to the session.
std::wstring name_text(UObject* entry) {
    auto* get = function(L"/Script/UMG.EditableTextBox:GetText", 1, 32);
    auto* text = text_parameter(get, L"ReturnValue");
    if (!usable(entry) || !text) return {};
    alignas(16) std::array<std::byte, 32> frame{};
    text->InitializeValue_InContainer(frame.data());
    entry->ProcessEvent(get, frame.data());
    auto label = text->ContainerPtrToValuePtr<FText>(frame.data())->ToString();
    text->DestroyValue_InContainer(frame.data());
    if (label.size() > 32) {
        label.resize(32);
        if (label.back() >= 0xd800 && label.back() <= 0xdbff) label.pop_back();
    }
    return label;
}

/// Uses the stock color struct for legible labels against each type of artwork.
bool ink(UObject* widget, const std::array<float, 4>& color) {
    auto* call = function(L"/Script/UMG.TextBlock:SetColorAndOpacity", 1, 64);
    auto* member = call ? call->GetPropertyByNameInChain(L"InColorAndOpacity") : nullptr;
    if (!member || member->GetClass().GetFName().ToString() != L"StructProperty" ||
        member->GetOffset_Internal() != 0 || member->GetElementSize() != call->GetParmsSize()) return false;
    auto* type = static_cast<FStructProperty*>(member)->GetStruct().Get();
    auto* field = type ? scalar(type, L"SpecifiedColor", L"StructProperty", sizeof(color), call->GetParmsSize()) : nullptr;
    if (!field) return false;
    alignas(16) std::array<std::byte, 64> frame{}; // Zero is the stock "specified color" rule.
    std::memcpy(field->ContainerPtrToValuePtr<void>(frame.data()), color.data(), sizeof(color));
    widget->ProcessEvent(call, frame.data());
    return true;
}

/// Hides a widget and its complete input subtree while it is unused.
bool show(UObject* widget, bool visible) {
    return set(widget, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty",
               static_cast<std::uint8_t>(visible ? 0 : 1));
}

/// Sets native enabled state so keyboard focus follows the visible controls.
void enable(UObject* widget, bool enabled) {
    set(widget, L"/Script/UMG.Widget:SetIsEnabled", L"bInIsEnabled", L"BoolProperty", enabled);
}

/// Uses UButton's native click delegate for mouse, keyboard, and controller activation.
UFunction* click_method() {
    return function(L"/Script/UMG.Widget:InvalidateLayoutAndVolatility", 0, 0);
}

/// Forwards a parameterless native button event from a control this menu owns.
bool bind_button_signal(UObject* button, const wchar_t* name, UFunction* event) {
    auto* field = button->GetPropertyByNameInChain(name);
    if (!event || !field || field->GetClass().GetFName().ToString() != L"MulticastInlineDelegateProperty" ||
        field->GetArrayDim() != 1 || field->GetElementSize() != sizeof(FMulticastScriptDelegate)) return false;
    const auto offset = field->GetOffset_Internal();
    if (offset < 0 || offset + field->GetElementSize() > button->GetClassPrivate()->GetPropertiesSize()) return false;
    auto* delegates = field->ContainerPtrToValuePtr<FMulticastScriptDelegate>(button);
    FScriptDelegate callback;
    callback.BindUFunction(button, event->GetFName());
    if (callback.GetUObject() != button) return false;
    if (!delegates->Contains(callback)) delegates->InvocationList.Add(callback);
    return true;
}

/// Supplies a lightweight no-argument callback for Slate hover and press transitions.
UFunction* highlight_method() {
    return function(L"/Script/UMG.Widget:ResetCursor", 0, 0);
}

/// Reads native hover or press state after Slate chooses the matching button brush.
bool button_state(UObject* button, const wchar_t* path) {
    auto* call = function(path, 1, 8);
    auto* result = call ? scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize()) : nullptr;
    if (!result) return false;
    alignas(8) std::array<std::byte, 8> frame{};
    button->ProcessEvent(call, frame.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
}

} // namespace menu_ui

/// Owns one native menu widget tree for the current local controller.
class MultiplayerMenu {
    static constexpr std::size_t VisibleSaveRows = 3; ///< Default save list height.
    static constexpr std::size_t VisiblePlayerRows = 4; ///< Default roster height.
    static constexpr std::size_t VisibleBanRows = 5; ///< Independent ban popup height.
    static constexpr std::size_t VisiblePublicRows = 5; ///< Public server browser height.
    static constexpr float RowHeight = 46.0f; ///< Row artwork height in menu units.
    static constexpr float SaveRowHeight = 63.0f; ///< Three rows fill roughly the same area as four player rows.
    static constexpr float RowGap = 7.0f; ///< Spacing between adjacent list rows.
    static constexpr float RowPitch = RowHeight + RowGap;
    static constexpr float SaveRowPitch = SaveRowHeight + RowGap;
    static constexpr float ListsTop = 210.0f; ///< Canvas position used to anchor row dropdowns.
    static constexpr float DropdownWidth = 272.0f;
    static constexpr float DropdownButtonHeight = 52.0f;
    static constexpr float DropdownInset = 13.0f;
    static constexpr float DropdownGap = 8.0f;
    static constexpr float DropdownHeight = 4 * DropdownButtonHeight + 3 * DropdownGap + 2 * DropdownInset;
    static constexpr ULONGLONG PvpFadeMs = 180; ///< Stock gray to green transition duration.
    static constexpr std::array<float, 4> PaperInk{0.075f, 0.043f, 0.021f, 1.0f};
    static constexpr std::array<float, 4> ButtonInk{0.95f, 0.88f, 0.69f, 1.0f};
    static constexpr std::array<float, 4> HighlightInk{0.0f, 0.0f, 0.0f, 1.0f};

    /// Keeps each click mapped to either a session action or a local row selection.
    enum class Control { pick_slot, pick_empty, pick_player, invite, leave, save, new_slot, load, duplicate, delete_slot,
                         new_server, host_invite_only, host_public, browse_public, refresh_public, close_public,
                         join_public, teleport, teleport_all, heal, kick, ban, dismiss_actions,
                         banned_list, close_bans, unban, pvp, carry_dead, confirm, cancel, close };

    /// Chooses the stock brush and text alignment for a control.
    enum class Art { action, slot, orange, red };

    /// Each row dropdown has the same parchment layout and owns four actions.
    enum class Dropdown { none, player, save };
    struct ActionStyle {
        Control control;
        const wchar_t* caption;
        Art art;
    };
    struct DropdownCard {
        UObject* panel{};
        std::array<UObject*, 4> options{};
    };

    /// Stores one command and whether the current view allows activating it.
    struct Button {
        Control control{};
        std::uint64_t id{};
        UObject* text{};
        std::wstring label;
        std::wstring displayed;
        bool enabled{true};
        bool contrast_on_highlight{}; ///< This control uses the stock yellow hover and press brush.
        bool highlighted{}; ///< Last label color applied to the widget.
    };

public:
    /// Releases the menu and hands input back to the controller on the game thread.
    void close() {
        auto* shell = shell_.Get();
        auto* owner = controller_.Get();
        const bool embedded = std::exchange(embedded_, false);
        shell_ = FWeakObjectPtr{};
        controller_ = FWeakObjectPtr{};
        buttons_.clear();
        previous_.reset();
        pending_.reset();
        return_focus_ = FWeakObjectPtr{};
        dropdown_focus_ = FWeakObjectPtr{};
        dropdown_ = Dropdown::none;
        action_target_ = 0;
        bans_open_ = false;
        public_browser_open_ = false;
        pvp_fade_started_ = 0;
        commands_.clear();
        menu_ui::no_args(shell, L"/Script/UMG.Widget:RemoveFromParent");
        if (usable(owner)) {
            if (!embedded) menu_ui::set_input_mode(owner, nullptr, false);
            menu_ui::set_cursor_visible(owner, previous_cursor_);
        }
    }

    /// Mounts the shared controls in the stock Options page without replacing its input mode.
    bool open_in_options(UObject* controller, UObject* panel, const MenuView& view) {
        if (visible()) close();
        if (open(controller, view, panel)) return true;
        close();
        return false;
    }

    /// Creates or removes the menu on a proven local player tick.
    void tick(UObject* controller, bool toggle, bool close_requested, bool escape,
              const MenuView& view, void (*log)(const char*)) {
        if (shell_.Get() && controller_.Get() != controller) close();
        if (close_requested || ((toggle || escape) && shell_.Get())) {
            if (escape && !toggle && !close_requested) {
                if (pending_) { dismiss_dialog(); return; }
                if (public_browser_open_) { show_public_browser(false); return; }
                if (bans_open_) { show_bans(false); return; }
                if (dropdown_ != Dropdown::none) { dismiss_actions(); return; }
            }
            close();
            return;
        }
        if (!shell_.Get()) {
            if (!toggle || stock_menu_flag(controller, L"bIsEventPlay") ||
                stock_menu_flag(controller, L"bShowedMenu") || stock_menu_flag(controller, L"bOpenedSystemMenu")) return;
            if (!open(controller, view)) {
                if (log) log("Could not build the multiplayer menu using the stock UMG assets.");
                close();
                return;
            }
            if (log) log("Opened the stock-styled multiplayer menu.");
        }
        if (!previous_ || view != *previous_) refresh(view);
        if (pvp_fade_started_) animate_pvp(game_time_ms());
    }

    /// Handles only this menu's native button bindings.
    void button_event(UObject* object, UFunction* method) {
        if (!shell_.Get() || buttons_.empty()) return;
        const auto found = buttons_.find(object);
        if (found == buttons_.end()) return;
        if (found->second.contrast_on_highlight && method == menu_ui::highlight_method()) {
            update_button_ink(object, found->second);
            return;
        }
        if (!found->second.enabled || method != menu_ui::click_method()) return;
        const auto control = found->second.control;
        if (pending_ && control != Control::cancel && control != Control::confirm &&
            control != Control::host_invite_only && control != Control::host_public) return;
        switch (control) {
        case Control::pick_slot:
        case Control::pick_empty: open_slot_actions(object, found->second.id); return;
        case Control::pick_player: open_player_actions(object, found->second.id); return;
        case Control::close: close(); return;
        case Control::cancel: dismiss_dialog(); return;
        case Control::confirm:
        case Control::host_invite_only:
        case Control::host_public:
            if (pending_ && commands_.size() < 8) {
                if (control == Control::host_public) pending_->action = MenuAction::new_public_server;
                commands_.push_back(std::move(*pending_));
            }
            dismiss_dialog();
            return;
        case Control::invite: send(MenuAction::invite); return;
        case Control::leave: confirm(object, MenuAction::leave); return;
        case Control::save:
            if (action_target_) confirm_row_action(MenuAction::save);
            else {
                send(MenuAction::save, 0, name());
                dismiss_actions();
            }
            return;
        case Control::new_slot: send(MenuAction::save, 0, name()); return;
        case Control::load: confirm_row_action(MenuAction::load); return;
        case Control::delete_slot: confirm_row_action(MenuAction::delete_slot); return;
        case Control::duplicate:
            send(MenuAction::duplicate_slot, action_target_);
            dismiss_actions();
            return;
        case Control::new_server: confirm(object, MenuAction::new_server, 0, name()); return;
        case Control::browse_public: show_public_browser(true); return;
        case Control::refresh_public: search_public_servers(); return;
        case Control::close_public: show_public_browser(false); return;
        case Control::join_public: send(MenuAction::join_public, found->second.id); return;
        case Control::teleport:
        case Control::heal:
            send(control == Control::teleport ? MenuAction::teleport : MenuAction::heal, action_target_);
            dismiss_actions();
            return;
        case Control::kick:
        case Control::ban: confirm_row_action(control == Control::kick ? MenuAction::kick : MenuAction::ban); return;
        case Control::dismiss_actions: dismiss_actions(); return;
        case Control::banned_list: show_bans(true); return;
        case Control::close_bans: show_bans(false); return;
        case Control::unban: send(MenuAction::unban, found->second.id); return;
        case Control::teleport_all: confirm(object, MenuAction::teleport_all); return;
        case Control::pvp: send(MenuAction::pvp); return;
        case Control::carry_dead: send(MenuAction::carry_dead); return;
        }
    }

    /// Clears processed clicks once the bridge has copied them to the session.
    std::vector<MenuCommand> take_commands() { return std::exchange(commands_, {}); }

    /// Checks whether native gameplay input is currently owned by this menu.
    bool visible() const { return shell_.Get() != nullptr && controller_.Get() != nullptr; }

private:
    /// Switches to black only while the yellow stock artwork is active.
    void update_button_ink(UObject* widget, Button& item) {
        if (!item.contrast_on_highlight) return;
        const bool highlight = item.enabled &&
            (menu_ui::button_state(widget, L"/Script/UMG.Widget:IsHovered") ||
             menu_ui::button_state(widget, L"/Script/UMG.Button:IsPressed"));
        if (item.highlighted != highlight &&
            menu_ui::ink(item.text, highlight ? HighlightInk : ButtonInk)) item.highlighted = highlight;
    }

    /// Creates a native UMG child inside the stock shell's widget tree.
    UObject* create(const wchar_t* type) {
        return menu_ui::make_widget(tree_, type);
    }

    /// Places a native widget at the given coordinates on the scaled paper canvas.
    bool place(UObject* widget, float x, float y, float width, float height, UObject* panel = nullptr) {
        auto* slot = menu_ui::add(panel ? panel : canvas_, widget);
        return menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition", L"StructProperty",
                            std::array<float, 2>{x, y}) &&
               menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetSize", L"InSize", L"StructProperty",
                            std::array<float, 2>{width, height});
    }

    /// Prepares a stock-font label for a canvas position or native button.
    UObject* label(const std::wstring& text, int size, bool light = false, bool center = false) {
        auto* widget = create(L"/Script/UMG.TextBlock");
        if (!widget || !menu_ui::set_font(widget, size) || !menu_ui::ink(widget, light ? ButtonInk : PaperInk) ||
            !menu_ui::set_text(widget, L"/Script/UMG.TextBlock:SetText", L"InText", text)) return nullptr;
        menu_ui::set(widget, L"/Script/UMG.Widget:SetClipping", L"InClipping", L"EnumProperty", std::uint8_t{1});
        if (center) menu_ui::set(widget, L"/Script/UMG.TextLayoutWidget:SetJustification", L"InJustification",
                                 L"ByteProperty", std::uint8_t{1});
        return widget;
    }

    /// Creates a clickable stock-styled button and records what it does.
    UObject* button(Control control, const std::wstring& caption, std::uint64_t id = 0,
                    Art art = Art::action, bool interactive = true) {
        auto* widget = create(L"/Script/UMG.Button");
        const bool tinted = art == Art::orange || art == Art::red;
        const bool stock_row = art == Art::slot && control != Control::banned_list;
        const bool row = stock_row || tinted;
        auto* text = label(caption, row ? 13 : 14, art == Art::action || art == Art::red, !row);
        auto* slot = menu_ui::add(widget, text);
        const auto padding = row ? std::array<float, 4>{20, 8, 20, 8} : std::array<float, 4>{17, 8, 17, 8};
        if (!slot) return nullptr;
        menu_ui::set_button_padding(slot, padding);
        menu_ui::set(slot, L"/Script/UMG.ButtonSlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                     L"ByteProperty", std::uint8_t{0});
        bool stock_action = false;
        if (art == Art::action) stock_action = menu_ui::set_button_style(widget);
        else menu_ui::set_slot_style(widget, stock_row && interactive);
        if (tinted) {
            const std::array<float, 4> tint = art == Art::orange ?
                std::array<float, 4>{1.0f, .46f, .13f, 1.0f} : std::array<float, 4>{.71f, .10f, .08f, 1.0f};
            menu_ui::set(widget, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor", L"StructProperty", tint);
        }
        if (interactive) {
            if (!menu_ui::bind_button_signal(widget, L"OnClicked", menu_ui::click_method())) return nullptr;
            bool contrast = stock_action && control != Control::pvp && !caption.empty();
            if (contrast) {
                auto* event = menu_ui::highlight_method();
                for (const auto* signal : {L"OnHovered", L"OnUnhovered", L"OnPressed", L"OnReleased"}) {
                    contrast = contrast && menu_ui::bind_button_signal(widget, signal, event);
                }
            }
            buttons_.emplace(widget, Button{control, id, text, caption, caption, true, contrast});
        } else {
            menu_ui::enable(widget, false);
        }
        if (row && interactive && control != Control::pick_empty) {
            menu_ui::set_text(widget, L"/Script/UMG.Widget:SetToolTipText", L"InToolTipText", caption);
        }
        return widget;
    }

    /// Holds each list row to its chosen height and adds a gutter for the scrollbar.
    void add_list_item(UObject* list, UObject* item, float height) {
        auto* size = create(L"/Script/UMG.SizeBox");
        if (!menu_ui::add(size, item) ||
            !menu_ui::set(size, L"/Script/UMG.SizeBox:SetHeightOverride", L"InHeightOverride",
                          L"FloatProperty", height)) return;
        menu_ui::set(menu_ui::add(list, size), L"/Script/UMG.ScrollBoxSlot:SetPadding", L"InPadding",
                     L"StructProperty", std::array<float, 4>{0, 0, 9, RowGap});
    }

    /// Adds a stock rectangular action or placeholder to a list.
    void add_row(UObject* list, Control control, const std::wstring& caption, std::uint64_t id = 0,
                 bool interactive = true) {
        add_list_item(list, button(control, caption, id, Art::slot, interactive),
                      list == saves_ ? SaveRowHeight : RowHeight);
    }

    /// Adds a collapsed overlay with a native shade to block interaction behind a popup.
    UObject* overlay(std::int32_t z, bool dim) {
        auto* panel = create(L"/Script/UMG.CanvasPanel");
        if (!menu_ui::show(panel, false) || !place(panel, 0, 0, 1020, 640) ||
            !menu_ui::set(object_field(panel, L"Slot"), L"/Script/UMG.CanvasPanelSlot:SetZOrder", L"InZOrder",
                          L"IntProperty", z)) return nullptr;
        if (!dim) return panel;
        auto* shade = create(L"/Script/UMG.Image");
        return menu_ui::show(shade, true) && menu_ui::set(shade, L"/Script/UMG.Image:SetColorAndOpacity",
               L"InColorAndOpacity", L"StructProperty", std::array<float, 4>{0, 0, 0, .56f}) &&
               place(shade, 0, 0, 1020, 640, panel) ? panel : nullptr;
    }

    /// Places a focusable confirmation card above the inactive main menu.
    bool build_dialog() {
        dialog_ = overlay(20, true);
        auto* paper = create(L"/Script/UMG.Image");
        dialog_title_ = label(L"", 21);
        dialog_text_ = label(L"", 15);
        cancel_button_ = button(Control::cancel, L"Cancel");
        confirm_button_ = button(Control::confirm, L"Confirm");
        host_invite_button_ = button(Control::host_invite_only, L"Invite-only");
        host_public_button_ = button(Control::host_public, L"Public");
        return dialog_ &&
               paper && menu_ui::set_parchment(paper) && place(paper, 218, 170, 584, 300, dialog_) &&
               place(dialog_title_, 278, 240, 464, 42, dialog_) &&
               place(dialog_text_, 278, 290, 464, 74, dialog_) &&
               place(cancel_button_, 278, 376, 132, 48, dialog_) &&
               place(confirm_button_, 578, 376, 164, 48, dialog_) &&
               place(host_invite_button_, 421, 376, 151, 48, dialog_) &&
               place(host_public_button_, 583, 376, 159, 48, dialog_);
    }

    /// Builds one parchment action card inside the common dropdown layer.
    bool build_action_card(DropdownCard& card, const std::array<ActionStyle, 4>& styles) {
        card.panel = create(L"/Script/UMG.CanvasPanel");
        auto* paper = create(L"/Script/UMG.Image");
        if (!menu_ui::show(card.panel, false) || !paper || !menu_ui::set_parchment(paper) ||
            !place(card.panel, 0, 0, DropdownWidth, DropdownHeight, actions_layer_) ||
            !place(paper, 0, 0, DropdownWidth, DropdownHeight, card.panel)) return false;
        for (std::size_t index = 0; index < styles.size(); ++index) {
            const auto& style = styles[index];
            card.options[index] = button(style.control, style.caption, 0, style.art);
            const float y = DropdownInset + static_cast<float>(index) * (DropdownButtonHeight + DropdownGap);
            if (!place(card.options[index], DropdownInset, y, DropdownWidth - 2 * DropdownInset,
                       DropdownButtonHeight, card.panel)) return false;
        }
        return true;
    }

    /// Both action cards share the same outside-click surface and layering.
    bool build_actions() {
        actions_layer_ = overlay(5, false);
        if (!actions_layer_) return false;
        auto* outside = button(Control::dismiss_actions, L"");
        if (usable(outside)) {
            auto* focus = scalar(outside, L"IsFocusable", L"BoolProperty", 1,
                                 outside->GetClassPrivate()->GetPropertiesSize());
            if (focus) static_cast<FBoolProperty*>(focus)->SetPropertyValueInContainer(outside, false);
        }
        return menu_ui::set(outside, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor", L"StructProperty",
                            std::array<float, 4>{0, 0, 0, 0}) &&
               place(outside, 0, 0, 1020, 640, actions_layer_) &&
               build_action_card(player_actions_, {{{Control::teleport, L"Teleport to me", Art::slot},
                   {Control::heal, L"Heal", Art::slot}, {Control::kick, L"Kick", Art::orange},
                   {Control::ban, L"Ban", Art::red}}}) &&
               build_action_card(slot_actions_, {{{Control::save, L"Save Game", Art::slot},
                   {Control::load, L"Load Game", Art::slot}, {Control::duplicate, L"Duplicate", Art::slot},
                   {Control::delete_slot, L"Delete", Art::red}}});
    }

    /// Uses a scrollable stock-paper popup for the host's persisted bans.
    bool build_bans() {
        ban_dialog_ = overlay(10, true);
        ban_list_ = create(L"/Script/UMG.ScrollBox");
        auto* paper = create(L"/Script/UMG.Image");
        close_bans_ = button(Control::close_bans, L"Close");
        return ban_dialog_ && paper && menu_ui::set_parchment(paper) &&
               place(paper, 200, 110, 620, 426, ban_dialog_) &&
               place(label(L"Banned players", 21), 259, 183, 330, 40, ban_dialog_) &&
               place(close_bans_, 628, 180, 132, 45, ban_dialog_) &&
               place(ban_list_, 259, 235, 501, VisibleBanRows * RowPitch, ban_dialog_);
    }

    /// Builds a scrollable browser with the same parchment and controls as the moderation popup.
    bool build_public_browser() {
        public_browser_ = overlay(10, true);
        public_list_ = create(L"/Script/UMG.ScrollBox");
        public_status_ = label(L"", 15);
        close_public_ = button(Control::close_public, L"Close");
        auto* paper = create(L"/Script/UMG.Image");
        return public_browser_ && paper && menu_ui::set_parchment(paper) &&
               place(paper, 130, 75, 760, 490, public_browser_) &&
               place(label(L"Public Servers", 21), 188, 147, 320, 42, public_browser_) &&
               place(button(Control::refresh_public, L"Refresh"), 532, 142, 132, 46, public_browser_) &&
               place(close_public_, 681, 142, 132, 46, public_browser_) &&
               place(label(L"Server", 14), 208, 207, 284, 25, public_browser_) &&
               place(label(L"Players", 14), 500, 207, 94, 25, public_browser_) &&
               place(public_list_, 188, 234, 640, VisiblePublicRows * RowPitch, public_browser_) &&
               place(public_status_, 188, 508, 624, 32, public_browser_);
    }

    /// Keeps both visual states independent of the host-only input button.
    bool build_pvp() {
        auto* gray = create(L"/Script/UMG.Image");
        pvp_color_ = create(L"/Script/UMG.Image");
        auto* action = button(Control::pvp, L"PvP off");
        if (!gray || !pvp_color_ || !action ||
            !menu_ui::set_option_tab_image(gray) || !menu_ui::set_option_tab_image(pvp_color_)) return false;
        menu_ui::enable(gray, false); // Slate applies its stock desaturation to the original artwork.
        for (auto* layer : {gray, pvp_color_}) {
            if (!menu_ui::set(layer, L"/Script/UMG.Widget:SetVisibility", L"InVisibility",
                              L"EnumProperty", std::uint8_t{3}) || !place(layer, 526, 495, 184, 45)) return false;
        }
        return menu_ui::set(action, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor",
                            L"StructProperty", std::array<float, 4>{0, 0, 0, 0}) &&
               place(action, 526, 495, 184, 45);
    }

    /// Uses a stock scroll box per list. The design scales to the viewport through UMG.
    bool build() {
        auto* paper = create(L"/Script/UMG.Image");
        if (!paper || !menu_ui::set_parchment(paper) || !place(paper, 0, 0, 1020, 640)) return false;
        if (!place(label(L"Multiplayer", 26), 64, 81, 580, 45) ||
            !place(label(L"Save slots", 19), 64, 165, 430, 35)) return false;
        players_title_ = label(L"Players", 19);
        saves_ = create(L"/Script/UMG.ScrollBox");
        players_ = create(L"/Script/UMG.ScrollBox");
        entry_ = create(L"/Script/UMG.EditableTextBox");
        server_ = label(L"", 14);
        if (!place(server_, 65, 128, 720, 30) || !place(players_title_, 526, 165, 228, 35) ||
            !place(saves_, 64, ListsTop, 426, VisibleSaveRows * SaveRowPitch) ||
            !place(players_, 526, ListsTop, 430, VisiblePlayerRows * RowPitch) ||
            !place(entry_, 64, 495, 426, 45)) return false;
        if (!menu_ui::set_font(entry_, 14) ||
            !menu_ui::set_text(entry_, L"/Script/UMG.EditableTextBox:SetHintText", L"InText", L"Slot or server name (optional)")) return false;
        ban_toggle_ = button(Control::banned_list, L"Banned list", 0, Art::slot);
        public_toggle_ = button(Control::browse_public, L"Browse Public Servers");
        auto* carry_dead = button(Control::carry_dead, L"Carry fallen allies off");
        if (!carry_dead) return false;
        menu_ui::set_text(carry_dead, L"/Script/UMG.Widget:SetToolTipText", L"InToolTipText",
                          L"Allow Corpse-Weepers to pick up dead players and companions.");
        close_button_ = button(Control::close, L"Close");
        return place(close_button_, 824, 83, 132, 46) &&
               place(button(Control::invite, L"Invite Friends"), 764, 159, 192, 46) &&
               place(button(Control::new_slot, L"New save"), 64, 432, 148, 48) &&
               place(carry_dead, 224, 432, 266, 48) &&
               place(button(Control::teleport_all, L"Teleport everyone"), 526, 432, 430, 48) &&
               build_pvp() &&
               place(button(Control::new_server, L"New server"), 723, 495, 233, 45) &&
               place(button(Control::leave, L"Leave"), 64, 553, 130, 46) &&
               place(ban_toggle_, 211, 555, 150, 42) && place(public_toggle_, 526, 553, 430, 46) &&
               build_actions() && build_bans() && build_public_browser() && build_dialog();
    }

    /// Opens a stock controller-owned shell and takes focus only after construction succeeds.
    bool open(UObject* controller, const MenuView& view, UObject* panel = nullptr) {
        auto* shell = menu_ui::create_shell(controller);
        if (!shell) return false;
        shell_ = shell;
        tree_ = object_field(shell, L"WidgetTree");
        canvas_ = create(L"/Script/UMG.CanvasPanel");
        auto* scale = create(L"/Script/UMG.ScaleBox");
        auto* size = create(L"/Script/UMG.SizeBox");
        const auto cursor = menu_ui::cursor_visible(controller);
        if (!cursor || !menu_ui::add(scale, size) || !menu_ui::add(size, canvas_) ||
            !menu_ui::set(size, L"/Script/UMG.SizeBox:SetWidthOverride", L"InWidthOverride", L"FloatProperty", 1020.0f) ||
            !menu_ui::set(size, L"/Script/UMG.SizeBox:SetHeightOverride", L"InHeightOverride", L"FloatProperty", 640.0f) ||
            !menu_ui::set_root(shell, scale) || !build()) return false;
        menu_ui::set(dialog_text_, L"/Script/UMG.TextBlock:SetAutoWrapText", L"InAutoTextWrap", L"BoolProperty", true);
        if (!menu_ui::set(scale, L"/Script/UMG.ScaleBox:SetStretch", L"InStretch", L"ByteProperty", std::uint8_t{2})) return false;
        refresh(view);
        if (panel) {
            if (!menu_ui::add(panel, shell)) return false;
            embedded_ = true;
            controller_ = controller;
            previous_cursor_ = *cursor;
            menu_ui::set_cursor_visible(controller, true);
            menu_ui::no_args(close_button_, L"/Script/UMG.Widget:SetKeyboardFocus");
            return true;
        }
        if (!menu_ui::set(shell, L"/Script/UMG.UserWidget:AddToViewport", L"ZOrder", L"IntProperty", std::int32_t{75})) {
            return false;
        }
        previous_cursor_ = *cursor;
        controller_ = controller;
        return menu_ui::set_cursor_visible(controller, true) && menu_ui::set_input_mode(controller, entry_, true);
    }

    /// Rebuilds only a list that actually changed, so unrelated updates preserve scrolling.
    void refresh(const MenuView& view) {
        if (public_browser_open_ && view.connected) {
            close();
            return;
        }
        if (!previous_ || previous_->slots != view.slots) {
            if (dropdown_ == Dropdown::save) dismiss_actions(false);
            std::erase_if(buttons_, [](const auto& item) {
                return item.second.control == Control::pick_slot || item.second.control == Control::pick_empty;
            });
            menu_ui::no_args(saves_, L"/Script/UMG.PanelWidget:ClearChildren");
            for (const auto& slot : view.slots) {
                auto caption = slot.name;
                if (slot.level) caption += L"  ·  Map " + std::to_wstring(slot.level);
                add_row(saves_, Control::pick_slot, caption, slot.id);
            }
            for (auto index = view.slots.size(); index < VisibleSaveRows; ++index) {
                add_row(saves_, Control::pick_empty, L"Empty save slot", 0, index == view.slots.size());
            }
            menu_ui::set_list_scrolling(saves_, view.slots.size() > VisibleSaveRows);
        }
        if (!previous_ || previous_->players != view.players) {
            if (dropdown_ == Dropdown::player) dismiss_actions(false);
            std::erase_if(buttons_, [](const auto& item) { return item.second.control == Control::pick_player; });
            menu_ui::no_args(players_, L"/Script/UMG.PanelWidget:ClearChildren");
            for (const auto& player : view.players) {
                auto caption = player.name + (player.host ? L"  ·  Host" : L"");
                if (player.local && player.name != L"You") caption += L"  ·  You";
                add_row(players_, Control::pick_player, caption, player.id, can_open_player(player));
            }
            for (auto index = view.players.size(); index < VisiblePlayerRows; ++index) {
                add_row(players_, Control::pick_player, L"Empty player slot", 0, false);
            }
            menu_ui::set_list_scrolling(players_, view.players.size() > VisiblePlayerRows);
            menu_ui::set_text(players_title_, L"/Script/UMG.TextBlock:SetText", L"InText",
                              L"Players  " + std::to_wstring(view.players.size()) + L" / " + std::to_wstring(MaxPlayers));
        }
        if (!previous_ || previous_->server_name != view.server_name) {
            menu_ui::set_text(server_, L"/Script/UMG.TextBlock:SetText", L"InText", view.server_name);
        }
        if (bans_open_ && !view.can_manage_bans) {
            bans_open_ = false;
            menu_ui::show(ban_dialog_, false);
        }
        if (bans_open_ && (!previous_ || previous_->bans != view.bans)) refresh_bans(view.bans);
        if (public_browser_open_) {
            if (!previous_ || previous_->public_lobbies != view.public_lobbies) {
                refresh_public_list(view.public_lobbies);
            }
            update_public_status(view);
        }
        if (!previous_ || previous_->pvp_enabled != view.pvp_enabled) {
            set_pvp_visual(view.pvp_enabled, previous_.has_value());
        }
        previous_ = view;
        update_controls();
    }

    /// Gives the host a self-heal option alongside authenticated remote player actions.
    static bool can_open_player(const MenuPlayer& player) {
        return player.manageable || (player.local && player.host);
    }

    /// Resolves the selected player in the current Steam roster before opening its card.
    void open_player_actions(UObject* source, PeerId peer) {
        if (!previous_) return;
        const auto& roster = previous_->players;
        const auto row = std::ranges::find(roster, peer, &MenuPlayer::id);
        if (row == roster.end() || !can_open_player(*row)) return;
        const auto index = static_cast<float>(row - roster.begin());
        open_actions(source, Dropdown::player, peer, 956.0f, players_, index, RowPitch, RowHeight,
                     VisiblePlayerRows, row->local ? 1 : 0);
    }

    /// Slot zero represents the next empty save row.
    void open_slot_actions(UObject* source, std::uint64_t slot) {
        if (!previous_ || !previous_->host_world_ready) return;
        const auto& slots = previous_->slots;
        const auto row = std::ranges::find(slots, slot, &MenuSlot::id);
        if (slot && row == slots.end()) return;
        open_actions(source, Dropdown::save, slot, 490.0f, saves_, static_cast<float>(row - slots.begin()),
                     SaveRowPitch, SaveRowHeight, VisibleSaveRows, 0);
    }

    /// Anchors either stock dropdown to the clicked row and focuses its first available action.
    void open_actions(UObject* source, Dropdown target, std::uint64_t id, float right, UObject* list, float index,
                      float pitch, float height, std::size_t visible, std::size_t focus) {
        auto& card = target == Dropdown::player ? player_actions_ : slot_actions_;
        const auto row_top = std::clamp(ListsTop + index * pitch - menu_ui::list_scroll_offset(list),
                                        ListsTop, ListsTop + visible * pitch - height);
        const auto below = row_top + pitch;
        constexpr float Bottom = 610.0f;
        const auto y = below + DropdownHeight <= Bottom ? below : std::max(30.0f, row_top - RowGap - DropdownHeight);
        if (!menu_ui::set(object_field(card.panel, L"Slot"), L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition",
                          L"StructProperty", std::array<float, 2>{right - DropdownWidth, y}) ||
            !menu_ui::show(actions_layer_, true) || !menu_ui::show(card.panel, true)) return;
        dropdown_ = target;
        action_target_ = id;
        dropdown_focus_ = source;
        update_controls();
        menu_ui::no_args(card.options[focus], L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// Releases dropdown focus without retaining a pointer to a rebuilt row.
    void dismiss_actions(bool focus = true) {
        auto* source = dropdown_focus_.Get();
        dropdown_focus_ = FWeakObjectPtr{};
        dropdown_ = Dropdown::none;
        action_target_ = 0;
        menu_ui::show(player_actions_.panel, false);
        menu_ui::show(slot_actions_.panel, false);
        menu_ui::show(actions_layer_, false);
        update_controls();
        if (focus) menu_ui::no_args(source, L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// Uses the same confirmation overlay for save and player actions.
    void confirm_row_action(MenuAction action) {
        const auto target = action_target_;
        auto* source = dropdown_focus_.Get();
        dismiss_actions(false);
        confirm(source, action, target);
    }

    /// Shows each persisted Steam name with its own right-aligned unban control.
    void refresh_bans(const std::vector<MenuBan>& bans) {
        std::erase_if(buttons_, [](const auto& item) { return item.second.control == Control::unban; });
        menu_ui::no_args(ban_list_, L"/Script/UMG.PanelWidget:ClearChildren");
        if (bans.empty()) menu_ui::add(ban_list_, label(L"No banned players", 15));
        for (const auto& ban : bans) {
            auto* row = create(L"/Script/UMG.CanvasPanel");
            auto* background = button(Control::unban, L"", 0, Art::slot, false);
            auto* title = label(ban.name.empty() ? std::to_wstring(ban.id) : ban.name, 13);
            auto* action = button(Control::unban, L"Unban", ban.id);
            if (!place(background, 0, 0, 474, RowHeight, row) ||
                !place(title, 20, 12, 300, 31, row) || !place(action, 331, 2, 130, 42, row)) continue;
            menu_ui::set_text(action, L"/Script/UMG.Widget:SetToolTipText", L"InToolTipText",
                              L"Unban " + (ban.name.empty() ? std::to_wstring(ban.id) : ban.name));
            add_list_item(ban_list_, row, RowHeight);
        }
        menu_ui::set_list_scrolling(ban_list_, bans.size() > VisibleBanRows);
    }

    /// Opens the moderation popup and restores focus when it closes.
    void show_bans(bool visible) {
        if (!previous_ || (visible && !previous_->can_manage_bans) || !menu_ui::show(ban_dialog_, visible)) return;
        bans_open_ = visible;
        if (visible) refresh_bans(previous_->bans);
        update_controls();
        menu_ui::no_args(visible ? close_bans_ : ban_toggle_, L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// Keeps the count and PvP status readable even when the lobby name is clipped.
    void refresh_public_list(const std::vector<MenuPublicLobby>& lobbies) {
        std::erase_if(buttons_, [](const auto& item) { return item.second.control == Control::join_public; });
        menu_ui::no_args(public_list_, L"/Script/UMG.PanelWidget:ClearChildren");
        for (const auto& lobby : lobbies) {
            auto* row = create(L"/Script/UMG.CanvasPanel");
            auto* background = button(Control::join_public, L"", 0, Art::slot, false);
            auto* join = button(Control::join_public, L"Join", lobby.id);
            const std::wstring title = lobby.name.empty() ? L"Unnamed server" : lobby.name;
            const auto count = std::to_wstring(lobby.players) + L"/" + std::to_wstring(lobby.capacity);
            if (!place(background, 0, 0, 612, RowHeight, row) ||
                !place(label(title, 13), 20, 12, 280, 32, row) ||
                !place(label(count, 13), 312, 12, 81, 32, row) ||
                !place(label(lobby.pvp ? L"PvP on" : L"PvP off", 13), 402, 12, 86, 32, row) ||
                !place(join, 500, 2, 103, 42, row)) continue;
            menu_ui::set_text(join, L"/Script/UMG.Widget:SetToolTipText", L"InToolTipText", L"Join " + title);
            add_list_item(public_list_, row, RowHeight);
        }
        menu_ui::set_list_scrolling(public_list_, lobbies.size() > VisiblePublicRows);
    }

    /// Shows the outcome of the latest search or join attempt.
    void update_public_status(const MenuView& view) {
        const wchar_t* status = L"";
        if (view.joining_public) status = L"Joining server...";
        else if (view.public_search == MenuLobbySearch::searching) status = L"Searching Steam...";
        else if (view.public_join_failed) status = L"Could not join that server. Refresh and try again.";
        else if (view.public_search == MenuLobbySearch::failed) status = L"Steam search failed. Try Refresh.";
        else if (view.public_search == MenuLobbySearch::ready && view.public_lobbies.empty()) {
            status = L"No compatible public servers found.";
        }
        menu_ui::set_text(public_status_, L"/Script/UMG.TextBlock:SetText", L"InText", status);
    }

    /// Only an explicit open or refresh asks Steam for a new server list.
    void search_public_servers() {
        send(MenuAction::browse_public);
        menu_ui::set_text(public_status_, L"/Script/UMG.TextBlock:SetText", L"InText", L"Searching Steam...");
    }

    /// Keeps the browser independent of the underlying save and player menus.
    void show_public_browser(bool visible) {
        if (!previous_ || (visible && !previous_->can_browse_public) ||
            !menu_ui::show(public_browser_, visible)) return;
        public_browser_open_ = visible;
        if (visible) {
            refresh_public_list(previous_->public_lobbies);
            search_public_servers();
        }
        update_controls();
        menu_ui::no_args(visible ? close_public_ : public_toggle_, L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// Updates only options that changed and keeps the base controls out of popup navigation.
    void update_controls() {
        if (!previous_) return;
        const auto& view = *previous_;
        const bool host = view.host_world_ready;
        const bool guests = std::ranges::any_of(view.players, &MenuPlayer::manageable);
        const bool base = !pending_ && dropdown_ == Dropdown::none && !bans_open_ && !public_browser_open_;
        const bool saves = !pending_ && host && dropdown_ == Dropdown::save;
        const bool hosting_choice = pending_ && pending_->action == MenuAction::new_server;
        const bool browse = public_browser_open_ && view.can_browse_public && !view.joining_public;
        const auto target = dropdown_ == Dropdown::player ?
            std::ranges::find(view.players, action_target_, &MenuPlayer::id) : view.players.end();
        const bool player = !pending_ && host && target != view.players.end();
        for (auto& [widget, item] : buttons_) {
            auto caption = item.label;
            bool enabled = base;
            switch (item.control) {
            case Control::invite: enabled &= view.can_invite; break;
            case Control::leave: enabled &= view.connected; break;
            case Control::new_server: enabled &= view.can_create; break;
            case Control::host_invite_only:
            case Control::host_public: enabled = hosting_choice && view.can_create; break;
            case Control::browse_public: enabled &= view.can_browse_public; break;
            case Control::refresh_public: enabled = browse && view.public_search != MenuLobbySearch::searching; break;
            case Control::close_public: enabled = public_browser_open_; break;
            case Control::join_public: enabled = browse && view.public_search == MenuLobbySearch::ready; break;
            case Control::new_slot: enabled &= host; break;
            case Control::save: enabled = saves; break;
            case Control::load:
            case Control::duplicate:
            case Control::delete_slot: enabled = saves && action_target_; break;
            case Control::teleport_all: enabled &= host && guests; break;
            case Control::teleport:
            case Control::kick:
            case Control::ban: enabled = player && target->manageable; break;
            case Control::heal: enabled = player && can_open_player(*target); break;
            case Control::dismiss_actions: enabled = !pending_ && dropdown_ != Dropdown::none; break;
            case Control::banned_list: enabled &= view.can_manage_bans; break;
            case Control::unban:
            case Control::close_bans: enabled = !pending_ && bans_open_ && view.can_manage_bans; break;
            case Control::pvp:
                enabled &= host;
                caption = view.pvp_enabled ? L"PvP on" : L"PvP off";
                break;
            case Control::carry_dead:
                enabled &= host;
                caption = view.carry_dead_enabled ? L"Carry fallen allies on" : L"Carry fallen allies off";
                break;
            case Control::pick_slot:
            case Control::pick_empty:
                enabled &= host;
                if (dropdown_ == Dropdown::save && item.id == action_target_) caption = L"> " + caption;
                break;
            case Control::pick_player:
                enabled &= host && std::ranges::any_of(view.players, [&](const MenuPlayer& row) {
                    return row.id == item.id && can_open_player(row);
                });
                if (dropdown_ == Dropdown::player && item.id == action_target_) caption = L"> " + caption;
                break;
            case Control::confirm: enabled = pending_ && !hosting_choice; break;
            case Control::cancel: enabled = pending_.has_value(); break;
            case Control::close: break;
            }
            if (item.enabled != enabled) {
                item.enabled = enabled;
                menu_ui::enable(widget, enabled);
                update_button_ink(widget, item);
            }
            if (caption != item.displayed) {
                menu_ui::set_text(item.text, L"/Script/UMG.TextBlock:SetText", L"InText", caption);
                item.displayed = std::move(caption);
            }
        }
        menu_ui::enable(entry_, base);
    }

    /// Interpolates the original colored tab over its gray copy only while the state is changing.
    void animate_pvp(ULONGLONG now) {
        const auto t = std::min(1.0f, static_cast<float>(now - pvp_fade_started_) / static_cast<float>(PvpFadeMs));
        const auto eased = t * t * (3.0f - 2.0f * t);
        const auto opacity = pvp_from_ + (pvp_to_ - pvp_from_) * eased;
        if (pvp_opacity_ != opacity) {
            pvp_opacity_ = opacity;
            menu_ui::set(pvp_color_, L"/Script/UMG.Widget:SetRenderOpacity", L"InOpacity", L"FloatProperty", opacity);
        }
        if (t >= 1.0f) pvp_fade_started_ = 0;
    }

    /// Initializes immediately on open and reverses smoothly if the player toggles mid-transition.
    void set_pvp_visual(bool enabled, bool animate) {
        const auto now = game_time_ms();
        if (pvp_fade_started_) animate_pvp(now);
        pvp_to_ = enabled ? 1.0f : 0.0f;
        if (animate) {
            pvp_from_ = pvp_opacity_;
            pvp_fade_started_ = now;
        } else {
            pvp_opacity_ = pvp_to_;
            menu_ui::set(pvp_color_, L"/Script/UMG.Widget:SetRenderOpacity", L"InOpacity", L"FloatProperty", pvp_opacity_);
        }
    }

    /// Opens the confirmation popup with focus on Cancel before a destructive or party-wide action.
    void confirm(UObject* source, MenuAction action, std::uint64_t selection = 0, std::wstring text = {}) {
        const wchar_t* title{};
        std::wstring description;
        switch (action) {
        case MenuAction::leave:
            title = L"Leave lobby?";
            description = L"Disconnect from the current Steam lobby.";
            break;
        case MenuAction::save:
            title = L"Replace this save?";
            description = L"Update the selected slot with the party's current checkpoints.";
            break;
        case MenuAction::load:
            title = L"Load this save?";
            description = L"Restore the party's saved checkpoints.";
            break;
        case MenuAction::delete_slot: {
            if (!previous_) return;
            const auto& slots = previous_->slots;
            const auto slot = std::ranges::find(slots, selection, &MenuSlot::id);
            if (slot == slots.end()) return;
            title = L"Delete save?";
            description = L"Remove " + slot->name + L" from this lobby's save list.";
            break;
        }
        case MenuAction::new_server:
            title = L"Host a new server";
            description = previous_ && previous_->connected ?
                L"The current party will disconnect. Public servers appear in the browser." :
                L"Public servers appear in the browser. Invite-only servers require an invite.";
            break;
        case MenuAction::teleport_all:
            title = L"Teleport everyone?";
            description = L"Bring all guests in this campaign to your current location.";
            break;
        case MenuAction::kick:
        case MenuAction::ban: {
            if (!previous_) return;
            const auto& roster = previous_->players;
            const auto target = std::ranges::find(roster, selection, &MenuPlayer::id);
            if (target == roster.end() || !target->manageable) return;
            title = action == MenuAction::kick ? L"Kick player?" : L"Ban player?";
            description = target->name + (action == MenuAction::kick ? L" will be disconnected from this lobby." :
                                                                       L" will be blocked from your lobbies.");
            break;
        }
        default: return;
        }
        const bool hosting_choice = action == MenuAction::new_server;
        menu_ui::show(confirm_button_, !hosting_choice);
        menu_ui::show(host_invite_button_, hosting_choice);
        menu_ui::show(host_public_button_, hosting_choice);
        if (!menu_ui::set_text(dialog_title_, L"/Script/UMG.TextBlock:SetText", L"InText", title) ||
            !menu_ui::set_text(dialog_text_, L"/Script/UMG.TextBlock:SetText", L"InText", description) ||
            !menu_ui::show(dialog_, true)) return;
        pending_ = MenuCommand{action, selection, std::move(text)};
        return_focus_ = source;
        update_controls();
        menu_ui::no_args(cancel_button_, L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// Returns to the button that opened the popup and keeps the main menu visible.
    void dismiss_dialog() {
        pending_.reset();
        menu_ui::show(dialog_, false);
        update_controls();
        auto* source = return_focus_.Get();
        return_focus_ = FWeakObjectPtr{};
        menu_ui::no_args(source, L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// Queues one authorized click for the session owner to validate again.
    void send(MenuAction action, std::uint64_t selection = 0, std::wstring text = {}) {
        if (commands_.size() < 8) commands_.push_back({action, selection, std::move(text)});
    }

    /// Reads the optional name from the native keyboard input control.
    std::wstring name() const { return menu_ui::name_text(entry_); }

    FWeakObjectPtr shell_; ///< Native widget lifetime follows the owning local controller.
    FWeakObjectPtr controller_; ///< Controller whose input mode the menu changed.
    bool embedded_{}; ///< The stock Options layout owns input while it hosts these controls.
    bool previous_cursor_{}; ///< Cursor state before entering the menu.
    UObject* tree_{}; ///< Owned by the shell while open.
    UObject* canvas_{}; ///< Root of the fixed-size layout inside the scale box.
    UObject* saves_{}; ///< Scrollable checkpoint slot list.
    UObject* players_{}; ///< Scrollable Steam roster.
    UObject* players_title_{}; ///< Current player count.
    UObject* entry_{}; ///< Optional name for newly created slot or server.
    UObject* close_button_{}; ///< Initial keyboard focus when mounted in Settings.
    UObject* server_{}; ///< Active lobby name.
    UObject* pvp_color_{}; ///< Colored tab that fades over its stock desaturated copy.
    ULONGLONG pvp_fade_started_{}; ///< Zero once the visual state is settled.
    float pvp_from_{}; ///< Opacity at the start of a transition.
    float pvp_to_{}; ///< Opacity for the current lobby rule.
    float pvp_opacity_{}; ///< Last opacity applied to Slate.
    UObject* actions_layer_{}; ///< Outside-click surface shared by both row dropdowns.
    DropdownCard player_actions_; ///< Positioned by the selected player row.
    DropdownCard slot_actions_; ///< Positioned by the selected save row.
    UObject* ban_dialog_{}; ///< Host's banned list popup.
    UObject* ban_list_{}; ///< Scrollable names and unban controls.
    UObject* ban_toggle_{}; ///< Small button that opens the banned list.
    UObject* close_bans_{}; ///< Initial focus in the banned list.
    UObject* public_browser_{}; ///< Public server overlay.
    UObject* public_list_{}; ///< Search results shown only while browsing.
    UObject* public_status_{}; ///< Search and join feedback.
    UObject* public_toggle_{}; ///< Opens the browser and starts a search.
    UObject* close_public_{}; ///< Returns focus to the main menu.
    UObject* dialog_{}; ///< Blocking overlay and independent parchment card.
    UObject* dialog_title_{}; ///< Question above the confirmation details.
    UObject* dialog_text_{}; ///< Short description contained by the popup.
    UObject* cancel_button_{}; ///< The safe default focus while confirming.
    UObject* confirm_button_{}; ///< Accepts the ordinary confirmation.
    UObject* host_invite_button_{}; ///< Creates an invite-only server.
    UObject* host_public_button_{}; ///< Creates a public server.
    FWeakObjectPtr return_focus_; ///< The button that opened the current popup.
    FWeakObjectPtr dropdown_focus_; ///< The selected row, which may be rebuilt.
    Dropdown dropdown_{}; ///< Identifies the open row dropdown.
    std::uint64_t action_target_{}; ///< The selected Steam account or named checkpoint.
    bool bans_open_{}; ///< The banned list owns input when visible.
    bool public_browser_open_{}; ///< The public server browser owns input when visible.
    std::unordered_map<UObject*, Button> buttons_; ///< Contains only current native buttons.
    std::optional<MenuView> previous_; ///< Last snapshot rendered in the game.
    std::optional<MenuCommand> pending_; ///< Operation waiting for local confirmation.
    std::vector<MenuCommand> commands_; ///< Recent clicks awaiting transfer to the network pump.
};
