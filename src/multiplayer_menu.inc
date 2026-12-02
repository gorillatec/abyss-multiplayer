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

/// Uses the stock color struct for legible labels over the parchment art.
bool ink(UObject* widget) {
    auto* call = function(L"/Script/UMG.TextBlock:SetColorAndOpacity", 1, 64);
    auto* member = call ? call->GetPropertyByNameInChain(L"InColorAndOpacity") : nullptr;
    if (!member || member->GetClass().GetFName().ToString() != L"StructProperty" ||
        member->GetOffset_Internal() != 0 || member->GetElementSize() != call->GetParmsSize()) return false;
    auto* type = static_cast<FStructProperty*>(member)->GetStruct().Get();
    constexpr std::array<float, 4> color{0.075f, 0.043f, 0.021f, 1.0f};
    auto* field = type ? scalar(type, L"SpecifiedColor", L"StructProperty", sizeof(color), call->GetParmsSize()) : nullptr;
    if (!field) return false;
    alignas(16) std::array<std::byte, 64> frame{}; // Zero is the stock "specified color" rule.
    std::memcpy(field->ContainerPtrToValuePtr<void>(frame.data()), color.data(), sizeof(color));
    widget->ProcessEvent(call, frame.data());
    return true;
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
    /// Keeps each click mapped to either a session action or a local row selection.
    enum class Control { pick_slot, pick_player, invite, leave, save, new_slot, load, new_server,
                         teleport, teleport_all, pvp, confirm, cancel, close };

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
        commands_.clear();
        menu_ui::no_args(shell, L"/Script/UMG.Widget:RemoveFromParent");
        if (usable(owner)) {
            menu_ui::set_input_mode(owner, nullptr, false);
            menu_ui::set_cursor_visible(owner, previous_cursor_);
        }
    }

    /// Creates or removes the menu on a proven local player tick.
    void tick(UObject* controller, bool toggle, bool cancel, const MenuView& view, void (*log)(const char*)) {
        if (shell_.Get() && controller_.Get() != controller) close();
        if ((toggle || cancel) && shell_.Get()) {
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
        switch (control) {
        case Control::pick_slot: selected_slot_ = found->second.id; update_controls(); return;
        case Control::pick_player: selected_player_ = found->second.id; update_controls(); return;
        case Control::close: close(); return;
        case Control::cancel: pending_.reset(); update_controls(); return;
        case Control::confirm:
            if (pending_ && commands_.size() < 8) commands_.push_back(std::move(*pending_));
            pending_.reset();
            update_controls();
            return;
        case Control::invite: send(MenuAction::invite); return;
        case Control::leave: confirm(MenuAction::leave); return;
        case Control::save: confirm(MenuAction::save, selected_slot_); return;
        case Control::new_slot: send(MenuAction::save, 0, name()); return;
        case Control::load: confirm(MenuAction::load, selected_slot_); return;
        case Control::new_server: confirm(MenuAction::new_server, 0, name()); return;
        case Control::teleport: send(MenuAction::teleport, selected_player_); return;
        case Control::teleport_all: confirm(MenuAction::teleport_all); return;
        case Control::pvp: send(MenuAction::pvp); return;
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
    bool place(UObject* widget, float x, float y, float width, float height) {
        auto* slot = menu_ui::add(canvas_, widget);
        return menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition", L"StructProperty",
                            std::array<float, 2>{x, y}) &&
               menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetSize", L"InSize", L"StructProperty",
                            std::array<float, 2>{width, height});
    }

    /// Prepares a stock-font label for a canvas position or native button.
    UObject* label(std::wstring text, int size) {
        auto* widget = create(L"/Script/UMG.TextBlock");
        return widget && menu_ui::set_font(widget, size) && menu_ui::ink(widget) &&
               menu_ui::set_text(widget, L"/Script/UMG.TextBlock:SetText", L"InText", text) ? widget : nullptr;
    }

    /// Creates a clickable stock-styled button and records what it does.
    UObject* button(Control control, const std::wstring& caption, std::uint64_t id = 0) {
        auto* widget = create(L"/Script/UMG.Button");
        auto* text = label(caption, 18);
        if (!menu_ui::add(widget, text) || !menu_ui::bind_click(widget)) return nullptr;
        menu_ui::set_button_style(widget);
        buttons_.emplace(widget, Button{control, id, text, caption, caption});
        return widget;
    }

    /// Uses a stock scroll box per list. The design scales to the viewport through UMG.
    bool build() {
        auto* paper = create(L"/Script/UMG.Image");
        if (!paper || !menu_ui::set_parchment(paper) || !place(paper, 0, 0, 1020, 640)) return false;
        if (!place(label(L"Multiplayer", 34), 64, 54, 580, 44) ||
            !place(label(L"Save slots", 24), 64, 130, 430, 32)) return false;
        players_title_ = label(L"Players", 24);
        saves_ = create(L"/Script/UMG.ScrollBox");
        players_ = create(L"/Script/UMG.ScrollBox");
        entry_ = create(L"/Script/UMG.EditableTextBox");
        server_ = label(L"", 16);
        status_ = label(L"", 16);
        if (!place(server_, 65, 100, 880, 25) || !place(players_title_, 526, 130, 220, 32) ||
            !place(saves_, 64, 176, 426, 238) || !place(players_, 526, 176, 430, 238) ||
            !place(entry_, 64, 478, 426, 38) || !place(status_, 65, 526, 890, 31)) return false;
        if (!menu_ui::set_font(entry_, 16) ||
            !menu_ui::set_text(entry_, L"/Script/UMG.EditableTextBox:SetHintText", L"InText", L"Slot or server name (optional)")) return false;
        return place(button(Control::close, L"Close"), 861, 57, 95, 35) &&
               place(button(Control::invite, L"Invite Friends"), 766, 127, 190, 38) &&
               place(button(Control::new_slot, L"New save"), 64, 423, 130, 40) &&
               place(button(Control::save, L"Save"), 205, 423, 135, 40) &&
               place(button(Control::load, L"Load"), 351, 423, 139, 40) &&
               place(button(Control::teleport, L"Teleport to me"), 526, 423, 204, 40) &&
               place(button(Control::teleport_all, L"Teleport everyone"), 741, 423, 215, 40) &&
               place(button(Control::pvp, L"PvP"), 526, 478, 204, 38) &&
               place(button(Control::new_server, L"New server"), 741, 478, 215, 38) &&
               place(button(Control::leave, L"Leave"), 64, 558, 130, 35) &&
               place(button(Control::cancel, L"Cancel"), 674, 558, 130, 35) &&
               place(button(Control::confirm, L"Confirm"), 815, 558, 141, 35);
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
            std::erase_if(buttons_, [](const auto& item) { return item.second.control == Control::pick_slot; });
            menu_ui::no_args(saves_, L"/Script/UMG.PanelWidget:ClearChildren");
            for (const auto& slot : view.slots) {
                auto caption = slot.name;
                if (slot.level) caption += L"  ·  Map " + std::to_wstring(slot.level);
                menu_ui::add(saves_, button(Control::pick_slot, caption, slot.id));
            }
            if (view.slots.empty()) menu_ui::add(saves_, label(L"No saved checkpoints", 18));
            if (std::ranges::none_of(view.slots, [&](const MenuSlot& row) { return row.id == selected_slot_; })) {
                selected_slot_ = 0;
            }
        }
        if (!previous_ || previous_->players != view.players) {
            std::erase_if(buttons_, [](const auto& item) { return item.second.control == Control::pick_player; });
            menu_ui::no_args(players_, L"/Script/UMG.PanelWidget:ClearChildren");
            for (const auto& player : view.players) {
                auto caption = player.name + (player.host ? L"  ·  Host" : L"");
                if (player.local) caption += L"  ·  You";
                menu_ui::add(players_, button(Control::pick_player, caption, player.id));
            }
            if (std::ranges::none_of(view.players, [&](const MenuPlayer& row) { return row.id == selected_player_ && !row.local; })) {
                selected_player_ = 0;
            }
            menu_ui::set_text(players_title_, L"/Script/UMG.TextBlock:SetText", L"InText",
                              L"Players  " + std::to_wstring(view.players.size()) + L" / " + std::to_wstring(MaxPlayers));
        }
        if (!previous_ || previous_->server_name != view.server_name) {
            menu_ui::set_text(server_, L"/Script/UMG.TextBlock:SetText", L"InText", view.server_name);
        }
        previous_ = view;
        update_controls();
    }

    /// Refreshes native availability, the selected rows, and the inline confirmation prompt.
    void update_controls() {
        if (!previous_) return;
        const auto& view = *previous_;
        const bool host = view.host_world_ready;
        const bool guests = view.players.size() > 1;
        for (auto& [widget, item] : buttons_) {
            auto caption = item.label;
            bool enabled = !pending_;
            switch (item.control) {
            case Control::invite: enabled &= view.can_invite; break;
            case Control::leave: enabled &= view.connected; break;
            case Control::new_server: enabled &= view.can_create; break;
            case Control::new_slot: enabled &= host; break;
            case Control::save:
            case Control::load: enabled &= host && selected_slot_; break;
            case Control::teleport: enabled &= host && selected_player_; break;
            case Control::teleport_all: enabled &= host && guests; break;
            case Control::pvp:
                enabled &= host;
                caption = view.pvp_enabled ? L"PvP on" : L"PvP off";
                break;
            case Control::pick_slot: if (item.id == selected_slot_) caption = L"> " + caption; break;
            case Control::pick_player:
                enabled &= host && std::ranges::any_of(view.players, [&](const MenuPlayer& row) {
                    return row.id == item.id && !row.local;
                });
                if (item.id == selected_player_) caption = L"> " + caption;
                break;
            case Control::confirm:
            case Control::cancel: enabled = pending_.has_value(); break;
            case Control::close: enabled = true; break;
            }
            if (item.enabled != enabled) {
                item.enabled = enabled;
                menu_ui::set(widget, L"/Script/UMG.Widget:SetIsEnabled", L"bInIsEnabled", L"BoolProperty", enabled);
            }
            if (caption != item.displayed) {
                menu_ui::set_text(item.text, L"/Script/UMG.TextBlock:SetText", L"InText", caption);
                item.displayed = std::move(caption);
            }
        }
        auto status = view.status;
        if (pending_) {
            switch (pending_->action) {
            case MenuAction::leave: status = L"Leave the current Steam lobby?"; break;
            case MenuAction::save: status = L"Replace the selected checkpoint slot?"; break;
            case MenuAction::load: status = L"Restore the party's checkpoint positions and gauges?"; break;
            case MenuAction::new_server: status = L"Start a fresh lobby? The current party will disconnect."; break;
            case MenuAction::teleport_all: status = L"Bring everyone to the host?"; break;
            default: break;
            }
        }
        menu_ui::set_text(status_, L"/Script/UMG.TextBlock:SetText", L"InText", status);
    }

    /// Stores a pending operation locally until the player clicks Confirm.
    void confirm(MenuAction action, std::uint64_t selection = 0, std::wstring text = {}) {
        pending_ = MenuCommand{action, selection, std::move(text)};
        update_controls();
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
    UObject* status_{}; ///< Action result or confirmation.
    PeerId selected_player_{}; ///< Selected remote Steam identity.
    std::uint64_t selected_slot_{}; ///< Selected local checkpoint slot.
    std::unordered_map<UObject*, Button> buttons_; ///< Contains only current native buttons.
    std::optional<MenuView> previous_; ///< Last snapshot rendered in the game.
    std::optional<MenuCommand> pending_; ///< Operation waiting for local confirmation.
    std::vector<MenuCommand> commands_; ///< Recent clicks awaiting transfer to the network pump.
};
