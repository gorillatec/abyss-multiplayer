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

/// Binds a click only on buttons this menu created, without changing stock Blueprint delegates.
bool bind_click(UObject* button) {
    auto* click = click_method();
    auto* field = button->GetPropertyByNameInChain(L"OnClicked");
    if (!click || !field || field->GetClass().GetFName().ToString() != L"MulticastInlineDelegateProperty" ||
        field->GetArrayDim() != 1 || field->GetElementSize() != sizeof(FMulticastScriptDelegate)) return false;
    const auto offset = field->GetOffset_Internal();
    if (offset < 0 || offset + field->GetElementSize() > button->GetClassPrivate()->GetPropertiesSize()) return false;
    auto* delegates = field->ContainerPtrToValuePtr<FMulticastScriptDelegate>(button);
    FScriptDelegate callback;
    callback.BindUFunction(button, click->GetFName());
    if (callback.GetUObject() != button) return false;
    if (!delegates->Contains(callback)) delegates->InvocationList.Add(callback);
    return true;
}

} // namespace menu_ui

/// Owns one native menu widget tree for the current local controller.
class MultiplayerMenu {
    static constexpr std::size_t VisibleSaveRows = 3; ///< Default save list height.
    static constexpr std::size_t VisiblePlayerRows = 4; ///< Default roster height.
    static constexpr std::size_t VisibleBanRows = 5; ///< Independent ban popup height.
    static constexpr float RowHeight = 46.0f; ///< Row artwork height in menu units.
    static constexpr float RowGap = 7.0f; ///< Spacing between adjacent list rows.
    static constexpr float RowPitch = RowHeight + RowGap;
    static constexpr float PlayersTop = 210.0f; ///< Canvas position used to anchor the player dropdown.
    static constexpr float DropdownWidth = 272.0f;
    static constexpr float DropdownButtonHeight = 52.0f;
    static constexpr float DropdownInset = 13.0f;
    static constexpr float DropdownGap = 8.0f;
    static constexpr float DropdownHeight = 4 * DropdownButtonHeight + 3 * DropdownGap + 2 * DropdownInset;
    static constexpr std::array<float, 4> PaperInk{0.075f, 0.043f, 0.021f, 1.0f};
    static constexpr std::array<float, 4> ButtonInk{0.95f, 0.88f, 0.69f, 1.0f};

    /// Keeps each click mapped to either a session action or a local row selection.
    enum class Control { pick_slot, pick_empty, pick_player, invite, leave, save, new_slot, load,
                         new_server, teleport, teleport_all, heal, kick, ban, dismiss_player,
                         banned_list, close_bans, unban, pvp_off, pvp_on, confirm, cancel, close };

    /// Chooses the stock brush and text alignment for a control.
    enum class Art { action, slot, orange, red };

    /// Stores one command and whether the current view allows activating it.
    struct Button {
        Control control{};
        std::uint64_t id{};
        UObject* text{};
        std::wstring label;
        std::wstring displayed;
        bool enabled{true};
    };

public:
    /// Releases the menu and hands input back to the controller on the game thread.
    void close() {
        auto* shell = shell_.Get();
        auto* owner = controller_.Get();
        shell_ = FWeakObjectPtr{};
        controller_ = FWeakObjectPtr{};
        buttons_.clear();
        previous_.reset();
        pending_.reset();
        return_focus_ = FWeakObjectPtr{};
        player_focus_ = FWeakObjectPtr{};
        selected_player_ = 0;
        bans_open_ = false;
        commands_.clear();
        menu_ui::no_args(shell, L"/Script/UMG.Widget:RemoveFromParent");
        if (usable(owner)) {
            menu_ui::set_input_mode(owner, nullptr, false);
            menu_ui::set_cursor_visible(owner, previous_cursor_);
        }
    }

    /// Creates or removes the menu on a proven local player tick.
    void tick(UObject* controller, bool toggle, bool close_requested, bool escape,
              const MenuView& view, void (*log)(const char*)) {
        if (shell_.Get() && controller_.Get() != controller) close();
        if (close_requested || ((toggle || escape) && shell_.Get())) {
            if (escape && !toggle && !close_requested) {
                if (pending_) { dismiss_dialog(); return; }
                if (bans_open_) { show_bans(false); return; }
                if (selected_player_) { dismiss_player_actions(); return; }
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
    }

    /// Handles only this menu's bindings after the native click reaches its own button.
    void clicked(UObject* object, UFunction* method) {
        if (!shell_.Get() || buttons_.empty()) return;
        const auto found = buttons_.find(object);
        if (found == buttons_.end() || !found->second.enabled || method != menu_ui::click_method()) return;
        const auto control = found->second.control;
        if (pending_ && control != Control::cancel && control != Control::confirm) return;
        switch (control) {
        case Control::pick_slot: selected_slot_ = found->second.id; selected_empty_ = false; update_controls(); return;
        case Control::pick_empty: selected_empty_ = true; selected_slot_ = 0; update_controls(); return;
        case Control::pick_player: open_player_actions(object, found->second.id); return;
        case Control::close: close(); return;
        case Control::cancel: dismiss_dialog(); return;
        case Control::confirm:
            if (pending_ && commands_.size() < 8) commands_.push_back(std::move(*pending_));
            dismiss_dialog();
            return;
        case Control::invite: send(MenuAction::invite); return;
        case Control::leave: confirm(object, MenuAction::leave); return;
        case Control::save:
            if (selected_slot_) confirm(object, MenuAction::save, selected_slot_);
            else if (selected_empty_) send(MenuAction::save, 0, name());
            return;
        case Control::new_slot: send(MenuAction::save, 0, name()); return;
        case Control::load: confirm(object, MenuAction::load, selected_slot_); return;
        case Control::new_server: confirm(object, MenuAction::new_server, 0, name()); return;
        case Control::teleport:
        case Control::heal:
            send(control == Control::teleport ? MenuAction::teleport : MenuAction::heal, selected_player_);
            dismiss_player_actions();
            return;
        case Control::kick:
        case Control::ban: {
            const auto peer = selected_player_;
            auto* focus = player_focus_.Get();
            dismiss_player_actions(false);
            confirm(focus, control == Control::kick ? MenuAction::kick : MenuAction::ban, peer);
            return;
        }
        case Control::dismiss_player: dismiss_player_actions(); return;
        case Control::banned_list: show_bans(true); return;
        case Control::close_bans: show_bans(false); return;
        case Control::unban: send(MenuAction::unban, found->second.id); return;
        case Control::teleport_all: confirm(object, MenuAction::teleport_all); return;
        case Control::pvp_off:
        case Control::pvp_on: send(MenuAction::pvp); return;
        }
    }

    /// Clears processed clicks once the bridge has copied them to the session.
    std::vector<MenuCommand> take_commands() { return std::exchange(commands_, {}); }

    /// Checks whether native gameplay input is currently owned by this menu.
    bool visible() const { return shell_.Get() != nullptr && controller_.Get() != nullptr; }

private:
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
        const bool stock_row = art == Art::slot && control != Control::pvp_off && control != Control::banned_list;
        const bool row = stock_row || tinted;
        auto* text = label(caption, row ? 13 : 14, art == Art::action || art == Art::red, !row);
        auto* slot = menu_ui::add(widget, text);
        const auto padding = row ? std::array<float, 4>{20, 8, 20, 8} : std::array<float, 4>{17, 8, 17, 8};
        if (!slot) return nullptr;
        menu_ui::set_button_padding(slot, padding);
        menu_ui::set(slot, L"/Script/UMG.ButtonSlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                     L"ByteProperty", std::uint8_t{0});
        if (art == Art::action) menu_ui::set_button_style(widget, control == Control::pvp_on);
        else menu_ui::set_slot_style(widget, stock_row && interactive);
        if (tinted) {
            const std::array<float, 4> tint = art == Art::orange ?
                std::array<float, 4>{1.0f, .46f, .13f, 1.0f} : std::array<float, 4>{.71f, .10f, .08f, 1.0f};
            menu_ui::set(widget, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor", L"StructProperty", tint);
        }
        if (interactive) {
            if (!menu_ui::bind_click(widget)) return nullptr;
            buttons_.emplace(widget, Button{control, id, text, caption, caption});
        } else {
            menu_ui::enable(widget, false);
        }
        if (row && interactive && control != Control::pick_empty) {
            menu_ui::set_text(widget, L"/Script/UMG.Widget:SetToolTipText", L"InToolTipText", caption);
        }
        return widget;
    }

    /// Holds rectangular rows to the same height and separates their artwork.
    void add_row(UObject* list, Control control, const std::wstring& caption, std::uint64_t id = 0,
                 bool interactive = true) {
        auto* size = create(L"/Script/UMG.SizeBox");
        auto* item = button(control, caption, id, Art::slot, interactive);
        if (!menu_ui::add(size, item) ||
            !menu_ui::set(size, L"/Script/UMG.SizeBox:SetHeightOverride", L"InHeightOverride", L"FloatProperty", RowHeight)) return;
        menu_ui::set(menu_ui::add(list, size), L"/Script/UMG.ScrollBoxSlot:SetPadding", L"InPadding",
                     L"StructProperty", std::array<float, 4>{0, 0, 9, RowGap});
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
        auto* accept = button(Control::confirm, L"Confirm");
        return dialog_ &&
               paper && menu_ui::set_parchment(paper) && place(paper, 218, 170, 584, 300, dialog_) &&
               place(dialog_title_, 278, 240, 464, 42, dialog_) &&
               place(dialog_text_, 278, 290, 464, 74, dialog_) &&
               place(cancel_button_, 410, 376, 152, 48, dialog_) && place(accept, 578, 376, 164, 48, dialog_);
    }

    /// Adds a compact action dropdown above the clicked roster row.
    bool build_player_actions() {
        player_actions_ = overlay(5, false);
        player_card_ = create(L"/Script/UMG.CanvasPanel");
        auto* paper = create(L"/Script/UMG.Image");
        auto* outside = button(Control::dismiss_player, L"");
        teleport_button_ = button(Control::teleport, L"Teleport to me", 0, Art::slot);
        if (usable(outside)) {
            auto* focus = scalar(outside, L"IsFocusable", L"BoolProperty", 1,
                                 outside->GetClassPrivate()->GetPropertiesSize());
            if (focus) static_cast<FBoolProperty*>(focus)->SetPropertyValueInContainer(outside, false);
        }
        const auto add_action = [&](UObject* action, unsigned index) {
            const float y = DropdownInset + static_cast<float>(index) * (DropdownButtonHeight + DropdownGap);
            return place(action, DropdownInset, y, DropdownWidth - 2 * DropdownInset,
                         DropdownButtonHeight, player_card_);
        };
        return player_actions_ && paper && menu_ui::set_parchment(paper) &&
               menu_ui::set(outside, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor", L"StructProperty",
                            std::array<float, 4>{0, 0, 0, 0}) &&
               place(outside, 0, 0, 1020, 640, player_actions_) &&
               place(player_card_, 0, 0, DropdownWidth, DropdownHeight, player_actions_) &&
               place(paper, 0, 0, DropdownWidth, DropdownHeight, player_card_) &&
               add_action(teleport_button_, 0) &&
               add_action(button(Control::heal, L"Heal", 0, Art::slot), 1) &&
               add_action(button(Control::kick, L"Kick", 0, Art::orange), 2) &&
               add_action(button(Control::ban, L"Ban", 0, Art::red), 3);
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
            !place(saves_, 64, 210, 426, VisibleSaveRows * RowPitch) ||
            !place(players_, 526, PlayersTop, 430, VisiblePlayerRows * RowPitch) ||
            !place(entry_, 64, 495, 426, 45)) return false;
        if (!menu_ui::set_font(entry_, 14) ||
            !menu_ui::set_text(entry_, L"/Script/UMG.EditableTextBox:SetHintText", L"InText", L"Slot or server name (optional)")) return false;
        pvp_off_ = button(Control::pvp_off, L"PvP off", 0, Art::slot);
        pvp_on_ = button(Control::pvp_on, L"PvP on");
        ban_toggle_ = button(Control::banned_list, L"Banned list", 0, Art::slot);
        return place(button(Control::close, L"Close"), 824, 83, 132, 46) &&
               place(button(Control::invite, L"Invite Friends"), 764, 159, 192, 46) &&
               place(button(Control::new_slot, L"New save"), 64, 432, 148, 48) &&
               place(button(Control::save, L"Save"), 222, 432, 118, 48) &&
               place(button(Control::load, L"Load"), 350, 432, 140, 48) &&
               place(button(Control::teleport_all, L"Teleport everyone"), 526, 432, 430, 48) &&
               place(pvp_off_, 526, 495, 184, 45) && place(pvp_on_, 526, 495, 184, 45) &&
               place(button(Control::new_server, L"New server"), 723, 495, 233, 45) &&
               place(button(Control::leave, L"Leave"), 64, 553, 130, 46) &&
               place(ban_toggle_, 211, 555, 150, 42) && build_player_actions() && build_bans() && build_dialog();
    }

    /// Opens a stock controller-owned shell and takes focus only after construction succeeds.
    bool open(UObject* controller, const MenuView& view) {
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
        if (!menu_ui::set(shell, L"/Script/UMG.UserWidget:AddToViewport", L"ZOrder", L"IntProperty", std::int32_t{75})) {
            return false;
        }
        previous_cursor_ = *cursor;
        controller_ = controller;
        return menu_ui::set_cursor_visible(controller, true) && menu_ui::set_input_mode(controller, entry_, true);
    }

    /// Rebuilds only a list that actually changed, so unrelated updates preserve scrolling.
    void refresh(const MenuView& view) {
        if (!previous_ || previous_->slots != view.slots) {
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
            selected_empty_ = false;
            if (std::ranges::none_of(view.slots, [&](const MenuSlot& row) { return row.id == selected_slot_; })) {
                selected_slot_ = 0;
            }
        }
        if (!previous_ || previous_->players != view.players) {
            if (selected_player_) dismiss_player_actions(false);
            std::erase_if(buttons_, [](const auto& item) { return item.second.control == Control::pick_player; });
            menu_ui::no_args(players_, L"/Script/UMG.PanelWidget:ClearChildren");
            for (const auto& player : view.players) {
                auto caption = player.name + (player.host ? L"  ·  Host" : L"");
                if (player.local && player.name != L"You") caption += L"  ·  You";
                add_row(players_, Control::pick_player, caption, player.id, player.manageable);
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
        previous_ = view;
        update_controls();
    }

    /// Anchors the native dropdown below the chosen filled row inside the scaled menu.
    void open_player_actions(UObject* source, PeerId peer) {
        if (!previous_) return;
        const auto& roster = previous_->players;
        const auto row = std::ranges::find(roster, peer, &MenuPlayer::id);
        if (row == roster.end() || !row->manageable) return;
        const auto index = static_cast<float>(row - roster.begin());
        const auto row_top = std::clamp(PlayersTop + index * RowPitch - menu_ui::list_scroll_offset(players_),
                                        PlayersTop, PlayersTop + VisiblePlayerRows * RowPitch - RowHeight);
        const auto below = row_top + RowPitch;
        constexpr float Bottom = 610.0f;
        const auto y = below + DropdownHeight <= Bottom ? below : std::max(30.0f, row_top - RowGap - DropdownHeight);
        if (!menu_ui::set(object_field(player_card_, L"Slot"), L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition",
                          L"StructProperty", std::array<float, 2>{956.0f - DropdownWidth, y}) ||
            !menu_ui::show(player_actions_, true)) return;
        selected_player_ = peer;
        player_focus_ = source;
        update_controls();
        menu_ui::no_args(teleport_button_, L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// Releases dropdown focus without retaining a pointer to a rebuilt player row.
    void dismiss_player_actions(bool focus = true) {
        auto* source = player_focus_.Get();
        player_focus_ = FWeakObjectPtr{};
        selected_player_ = 0;
        menu_ui::show(player_actions_, false);
        update_controls();
        if (focus) menu_ui::no_args(source, L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// Shows each persisted Steam name with its own right-aligned unban control.
    void refresh_bans(const std::vector<MenuBan>& bans) {
        std::erase_if(buttons_, [](const auto& item) { return item.second.control == Control::unban; });
        menu_ui::no_args(ban_list_, L"/Script/UMG.PanelWidget:ClearChildren");
        if (bans.empty()) menu_ui::add(ban_list_, label(L"No banned players", 15));
        for (const auto& ban : bans) {
            auto* row = create(L"/Script/UMG.CanvasPanel");
            auto* size = create(L"/Script/UMG.SizeBox");
            auto* background = button(Control::unban, L"", 0, Art::slot, false);
            auto* title = label(ban.name.empty() ? std::to_wstring(ban.id) : ban.name, 13);
            auto* action = button(Control::unban, L"Unban", ban.id);
            if (!place(background, 0, 0, 474, RowHeight, row) ||
                !place(title, 20, 12, 300, 31, row) || !place(action, 331, 2, 130, 42, row) ||
                !menu_ui::add(size, row) ||
                !menu_ui::set(size, L"/Script/UMG.SizeBox:SetHeightOverride", L"InHeightOverride",
                              L"FloatProperty", RowHeight)) continue;
            menu_ui::set_text(action, L"/Script/UMG.Widget:SetToolTipText", L"InToolTipText",
                              L"Unban " + (ban.name.empty() ? std::to_wstring(ban.id) : ban.name));
            menu_ui::set(menu_ui::add(ban_list_, size), L"/Script/UMG.ScrollBoxSlot:SetPadding", L"InPadding",
                         L"StructProperty", std::array<float, 4>{0, 0, 9, RowGap});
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

    /// Updates only options that changed and keeps the base controls out of popup navigation.
    void update_controls() {
        if (!previous_) return;
        const auto& view = *previous_;
        const bool host = view.host_world_ready;
        const bool guests = std::ranges::any_of(view.players, &MenuPlayer::manageable);
        const bool base = !pending_ && !selected_player_ && !bans_open_;
        for (auto& [widget, item] : buttons_) {
            auto caption = item.label;
            bool enabled = base;
            switch (item.control) {
            case Control::invite: enabled &= view.can_invite; break;
            case Control::leave: enabled &= view.connected; break;
            case Control::new_server: enabled &= view.can_create; break;
            case Control::new_slot: enabled &= host; break;
            case Control::save: enabled &= host && (selected_slot_ || selected_empty_); break;
            case Control::load: enabled &= host && selected_slot_; break;
            case Control::teleport_all: enabled &= host && guests; break;
            case Control::teleport:
            case Control::heal:
            case Control::kick:
            case Control::ban: enabled = !pending_ && host && selected_player_; break;
            case Control::dismiss_player: enabled = !pending_ && selected_player_; break;
            case Control::banned_list: enabled &= view.can_manage_bans; break;
            case Control::unban:
            case Control::close_bans: enabled = !pending_ && bans_open_ && view.can_manage_bans; break;
            case Control::pvp_off: enabled &= host && !view.pvp_enabled; break;
            case Control::pvp_on: enabled &= host && view.pvp_enabled; break;
            case Control::pick_slot: if (item.id == selected_slot_) caption = L"> " + caption; break;
            case Control::pick_empty:
                enabled &= host;
                if (selected_empty_) caption = L"> " + caption;
                break;
            case Control::pick_player:
                enabled &= host && std::ranges::any_of(view.players, [&](const MenuPlayer& row) {
                    return row.id == item.id && row.manageable;
                });
                if (item.id == selected_player_) caption = L"> " + caption;
                break;
            case Control::confirm:
            case Control::cancel: enabled = pending_.has_value(); break;
            case Control::close: break;
            }
            if (item.enabled != enabled) {
                item.enabled = enabled;
                menu_ui::enable(widget, enabled);
            }
            if (caption != item.displayed) {
                menu_ui::set_text(item.text, L"/Script/UMG.TextBlock:SetText", L"InText", caption);
                item.displayed = std::move(caption);
            }
        }
        menu_ui::enable(entry_, base);
        menu_ui::show(pvp_off_, !view.pvp_enabled);
        menu_ui::show(pvp_on_, view.pvp_enabled);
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
            description = L"Restore the party's saved positions and vitals.";
            break;
        case MenuAction::new_server:
            title = L"Start a new server?";
            description = L"The current party will disconnect. Your save slots will stay available.";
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
    bool previous_cursor_{}; ///< Cursor state before entering the menu.
    UObject* tree_{}; ///< Owned by the shell while open.
    UObject* canvas_{}; ///< Root of the fixed-size layout inside the scale box.
    UObject* saves_{}; ///< Scrollable checkpoint slot list.
    UObject* players_{}; ///< Scrollable Steam roster.
    UObject* players_title_{}; ///< Current player count.
    UObject* entry_{}; ///< Optional name for newly created slot or server.
    UObject* server_{}; ///< Active lobby name.
    UObject* pvp_off_{}; ///< Neutral stock backing when PvP is off.
    UObject* pvp_on_{}; ///< Green stock backing when PvP is on.
    UObject* player_actions_{}; ///< Outside-click surface and per-player dropdown.
    UObject* player_card_{}; ///< Positioned beneath the selected roster row.
    UObject* teleport_button_{}; ///< Initial keyboard focus in the dropdown.
    UObject* ban_dialog_{}; ///< Host's banned list popup.
    UObject* ban_list_{}; ///< Scrollable names and unban controls.
    UObject* ban_toggle_{}; ///< Small button that opens the banned list.
    UObject* close_bans_{}; ///< Initial focus in the banned list.
    UObject* dialog_{}; ///< Blocking overlay and independent parchment card.
    UObject* dialog_title_{}; ///< Question above the confirmation details.
    UObject* dialog_text_{}; ///< Short description contained by the popup.
    UObject* cancel_button_{}; ///< The safe default focus while confirming.
    FWeakObjectPtr return_focus_; ///< The button that opened the current popup.
    FWeakObjectPtr player_focus_; ///< The selected row, which may be rebuilt when the lobby changes.
    PeerId selected_player_{}; ///< Selected remote Steam identity.
    std::uint64_t selected_slot_{}; ///< Selected local checkpoint slot.
    bool selected_empty_{}; ///< The next empty slot is selected for a new save.
    bool bans_open_{}; ///< The banned list owns input when visible.
    std::unordered_map<UObject*, Button> buttons_; ///< Contains only current native buttons.
    std::optional<MenuView> previous_; ///< Last snapshot rendered in the game.
    std::optional<MenuCommand> pending_; ///< Operation waiting for local confirmation.
    std::vector<MenuCommand> commands_; ///< Recent clicks awaiting transfer to the network pump.
};
