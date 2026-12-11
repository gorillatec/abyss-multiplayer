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
    if (!usable(button)) return false;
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
    static constexpr std::size_t VisibleServerRows = 6;
    static constexpr std::size_t VisiblePlayerRows = 4; ///< Default roster height.
    static constexpr std::size_t VisibleBanRows = 5; ///< Independent ban popup height.
    static constexpr std::size_t VisiblePublicRows = 7;
    static constexpr float RowHeight = 46.0f; ///< Row artwork height in menu units.
    static constexpr float SaveRowHeight = 63.0f; ///< Three rows fill roughly the same area as four player rows.
    static constexpr float RowGap = 7.0f; ///< Spacing between adjacent list rows.
    static constexpr float RowPitch = RowHeight + RowGap;
    static constexpr float SaveRowPitch = SaveRowHeight + RowGap;
    static constexpr float ListsTop = 210.0f; ///< Canvas position used to anchor row dropdowns.
    static constexpr float ServerListTop = 163.0f;
    static constexpr float ServerRowWidth = 856.0f;
    static constexpr float PublicRowWidth = 548.0f;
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
                         show_load, show_new, show_options, back, join, refresh_public, pick_server, start_server,
                         server_options, duplicate_server, delete_server, server_pvp, server_visibility,
                         new_server, new_visibility,
                         join_public, teleport, teleport_all, heal, kick, ban, dismiss_actions,
                         banned_list, close_bans, unban, pvp, carry_dead, confirm, cancel, close };

    /// Chooses the stock brush and text alignment for a control.
    enum class Art { action, slot, orange, red };

    /// Each row dropdown has the same parchment layout and owns four actions.
    enum class Page { landing, load, create_server, options, server_options };
    enum class Dropdown { none, player, save, hosted_server };
    struct ActionStyle {
        Control control;
        const wchar_t* caption;
        Art art;
    };
    struct DropdownCard {
        UObject* panel{};
        std::array<UObject*, 4> options{};
    };
    struct ServerRow {
        UObject* button{};
        UObject* detail{};
        std::uint64_t runtime_hundredths{};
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
    void close(bool discard_commands = true) {
        auto* shell = shell_.Get();
        auto* owner = controller_.Get();
        const bool embedded = std::exchange(embedded_, false);
        shell_ = FWeakObjectPtr{};
        controller_ = FWeakObjectPtr{};
        buttons_.clear();
        server_order_.clear();
        server_rows_.clear();
        first_public_ = nullptr;
        previous_.reset();
        pending_.reset();
        modal_default_ = nullptr;
        return_focus_ = FWeakObjectPtr{};
        dropdown_focus_ = FWeakObjectPtr{};
        dropdown_ = Dropdown::none;
        action_target_ = 0;
        bans_open_ = false;
        page_ = Page::landing;
        options_server_ = 0;
        new_public_ = false;
        join_requested_ = false;
        exit_requested_ = false;
        invite_shimmer_next_ = 0;
        invite_stars_.fill(nullptr);
        pvp_fade_started_ = 0;
        if (discard_commands) commands_.clear(); // A normal button close still delivers accepted clicks.
        menu_ui::no_args(shell, L"/Script/UMG.Widget:RemoveFromParent");
        if (usable(owner)) {
            if (!embedded) menu_ui::set_input_mode(owner, nullptr, false);
            menu_ui::set_cursor_visible(owner, previous_cursor_);
        }
    }

    /// Mounts the shared controls in the stock Options page without replacing its input mode.
    bool open_in_options(UObject* controller, UObject* panel, const std::shared_ptr<const MenuView>& view) {
        if (visible()) close();
        return open_or_reset(controller, view, panel);
    }

    /// Creates or removes the menu on a proven local player tick.
    void tick(UObject* controller, bool toggle, bool close_requested, bool escape,
              const std::shared_ptr<const MenuView>& view, void (*log)(const char*)) {
        if (shell_.Get() && controller_.Get() != controller) close();
        close_requested = close_requested || exit_requested_;
        if (close_requested || ((toggle || escape) && shell_.Get())) {
            if (escape && !toggle && !close_requested) {
                if (pending_) { dismiss_dialog(); return; }
                if (bans_open_) { show_bans(false); return; }
                if (dropdown_ != Dropdown::none) { dismiss_actions(); return; }
                if (!embedded_ && page_ != Page::landing) { go_back(); return; }
            }
            close(false);
            return;
        }
        if (!shell_.Get()) {
            if (!toggle || stock_menu_flag(controller, L"bIsEventPlay") ||
                stock_menu_flag(controller, L"bShowedMenu") || stock_menu_flag(controller, L"bOpenedSystemMenu")) return;
            if (!open_or_reset(controller, view, nullptr, log)) {
                if (log) log("Could not build the multiplayer menu using the stock UMG assets.");
                return;
            }
            if (log) log("Opened the stock-styled multiplayer menu.");
        }
        if (previous_ != view) refresh(view);
        if (pvp_fade_started_) animate_pvp(game_time_ms());
        if (shell_.Get() && page_ == Page::landing && view->pending_invite && !pending_ && !view->joining_public) {
            animate_invite(game_time_ms());
        }
    }

    /// Handles only this menu's native button bindings.
    void button_event(UObject* object, UFunction* method) {
        if (!shell_.Get() || buttons_.empty() || exit_requested_) return;
        const auto found = buttons_.find(object);
        if (found == buttons_.end()) return;
        if (found->second.contrast_on_highlight && method == menu_ui::highlight_method()) {
            update_button_ink(object, found->second);
            return;
        }
        if (!found->second.enabled || method != menu_ui::click_method()) return;
        const auto control = found->second.control;
        if (pending_ && control != Control::cancel && control != Control::confirm) return;
        switch (control) {
        case Control::pick_slot:
        case Control::pick_empty: open_slot_actions(object, found->second.id); return;
        case Control::pick_player: open_player_actions(object, found->second.id); return;
        case Control::pick_server: open_server_actions(object, found->second.id); return;
        case Control::close: exit_requested_ = true; return;
        case Control::back: go_back(); return;
        case Control::show_load: show_load(); return;
        case Control::show_new: show_page(Page::create_server, new_entry_); return;
        case Control::show_options: show_page(Page::options, options_back_); return;
        case Control::cancel: dismiss_dialog(); return;
        case Control::confirm:
            if (pending_) send(pending_->action, pending_->selection, std::move(pending_->name));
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
        case Control::start_server:
            if (previous_ && previous_->connected) confirm_row_action(MenuAction::start_server);
            else {
                send(MenuAction::start_server, action_target_);
                dismiss_actions();
            }
            return;
        case Control::server_options:
            options_server_ = action_target_;
            dismiss_actions(false);
            show_page(Page::server_options, server_options_back_);
            return;
        case Control::duplicate_server: confirm_row_action(MenuAction::duplicate_server); return;
        case Control::delete_server: confirm_row_action(MenuAction::delete_server); return;
        case Control::server_pvp: send(MenuAction::toggle_server_pvp, options_server_); return;
        case Control::server_visibility: send(MenuAction::toggle_server_visibility, options_server_); return;
        case Control::new_visibility:
            new_public_ = !new_public_;
            update_controls();
            return;
        case Control::new_server: {
            const auto action = new_public_ ? MenuAction::new_public_server : MenuAction::new_server;
            auto server_name = menu_ui::name_text(new_entry_);
            if (previous_ && previous_->connected) confirm(object, action, 0, std::move(server_name));
            else send(action, 0, std::move(server_name));
            return;
        }
        case Control::join: join_or_focus(); return;
        case Control::refresh_public: search_public_servers(); return;
        case Control::join_public: confirm(object, MenuAction::join_public, found->second.id); return;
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

    /// Tells the network pump when a Steam search can actually update the visible page.
    bool on_landing_page() const { return page_ == Page::landing && !embedded_; }

private:
    /// Discards a partial widget tree before another F6 press can reuse it.
    bool open_or_reset(UObject* controller, const std::shared_ptr<const MenuView>& view, UObject* panel,
                       void (*log)(const char*) = nullptr) {
        try {
            if (open(controller, view, panel)) return true;
        } catch (const std::exception& error) {
            if (log) log(error.what());
        } catch (...) {
            if (log) log("Multiplayer menu construction stopped unexpectedly.");
        }
        close();
        return false;
    }

    /// Switches to black only while the yellow stock artwork is active.
    void update_button_ink(UObject* widget, Button& item) {
        if (!item.contrast_on_highlight) return;
        const bool highlight = item.enabled &&
            (widget == modal_default_ || menu_ui::button_state(widget, L"/Script/UMG.Widget:IsHovered") ||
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
                    Art art = Art::action, bool interactive = true, UObject* content = nullptr) {
        auto* widget = create(L"/Script/UMG.Button");
        const bool tinted = art == Art::orange || art == Art::red;
        const bool stock_row = art == Art::slot && control != Control::banned_list;
        const bool row = stock_row || tinted;
        auto* text = content ? nullptr : label(caption, row ? 13 : 14, art == Art::action || art == Art::red, !row);
        auto* slot = menu_ui::add(widget, content ? content : text);
        const auto padding = content ? std::array<float, 4>{} : row ?
            std::array<float, 4>{20, 8, 20, 8} : std::array<float, 4>{17, 8, 17, 8};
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

    /// Keeps names and numeric details in independent columns inside a single focusable row.
    UObject* add_detail_row(UObject* list, Control control, std::uint64_t id, const std::wstring& name,
                            const std::wstring& detail, float width, UObject** detail_widget = nullptr) {
        auto* content = create(L"/Script/UMG.CanvasPanel");
        auto* count = label(detail, 14);
        const bool party_icon = control == Control::join_public;
        constexpr float detail_width = 118.0f;
        const float detail_right = width - (party_icon ? 57.0f : 22.0f);
        if (!place(label(name, 15), 20, 12, detail_right - detail_width - 32, 28, content) ||
            !place(count, detail_right - detail_width, 13, detail_width, 27, content)) return nullptr;
        menu_ui::set(count, L"/Script/UMG.TextLayoutWidget:SetJustification", L"InJustification",
                     L"ByteProperty", std::uint8_t{2});
        if (party_icon) {
            auto* rear = create(L"/Script/UMG.Image");
            auto* front = create(L"/Script/UMG.Image");
            if (menu_ui::set_player_icon(rear) && menu_ui::set_player_icon(front)) {
                place(rear, width - 51, 10, 18, 19, content);
                place(front, width - 39, 16, 18, 19, content);
            } else {
                place(label(L"Players", 11), width - 55, 15, 50, 22, content);
            }
        }
        menu_ui::set(content, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", std::uint8_t{3});
        auto* row = button(control, name, id, Art::slot, true, content);
        add_list_item(list, row, RowHeight);
        if (detail_widget) *detail_widget = count;
        return row;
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
        cancel_button_ = button(Control::cancel, L"Back");
        confirm_button_ = button(Control::confirm, L"Confirm");
        return dialog_ &&
               paper && menu_ui::set_parchment(paper) && place(paper, 282, 196, 456, 248, dialog_) &&
               place(dialog_title_, 326, 246, 368, 38, dialog_) &&
               place(dialog_text_, 326, 291, 368, 60, dialog_) &&
               place(cancel_button_, 326, 367, 128, 43, dialog_) &&
               place(confirm_button_, 529, 367, 165, 43, dialog_);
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

    /// Row action cards share the same outside-click surface and layering.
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
                   {Control::delete_slot, L"Delete", Art::red}}}) &&
               build_action_card(server_actions_, {{{Control::start_server, L"Start Server", Art::slot},
                   {Control::server_options, L"Server Options", Art::slot}, {Control::duplicate_server, L"Duplicate", Art::slot},
                   {Control::delete_server, L"Delete", Art::red}}});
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

    /// Places the Steam browser alongside the five landing actions.
    bool build_landing(UObject* panel) {
        public_list_ = create(L"/Script/UMG.ScrollBox");
        menu_ui::set_list_focus_scroll(public_list_);
        public_status_ = label(L"", 14);
        landing_server_ = label(L"", 14);
        invite_status_ = label(L"Steam invite pending", 14);
        join_button_ = button(Control::join, L"Join");
        load_button_ = button(Control::show_load, L"Load Server");
        new_button_ = button(Control::show_new, L"New Server");
        options_button_ = button(Control::show_options, L"Multiplayer Options");
        exit_button_ = button(Control::close, L"Exit Menu");
        if (!place(label(L"Multiplayer", 31), 64, 82, 286, 54, panel) ||
            !place(landing_server_, 66, 139, 294, 31, panel) ||
            !place(invite_status_, 66, 291, 270, 26, panel) ||
            !place(join_button_, 64, 325, 276, 44, panel) ||
            !place(load_button_, 64, 378, 276, 44, panel) ||
            !place(new_button_, 64, 431, 276, 44, panel) ||
            !place(options_button_, 64, 484, 276, 44, panel) ||
            !place(exit_button_, 64, 537, 276, 44, panel) ||
            !place(label(L"Public Servers", 22), 384, 91, 390, 39, panel) ||
            !place(button(Control::refresh_public, L"Refresh"), 824, 87, 132, 42, panel) ||
            !place(public_list_, 384, 150, 572, VisiblePublicRows * RowPitch, panel) ||
            !place(public_status_, 385, 543, 565, 43, panel)) return false;

        constexpr std::array<float, 3> star_x{290, 310, 320};
        constexpr std::array<float, 3> star_y{335, 345, 333};
        for (std::size_t index = 0; index < invite_stars_.size(); ++index) {
            auto* star = create(L"/Script/UMG.Image");
            if (menu_ui::set_invite_star(star) && place(star, star_x[index], star_y[index], 8, 8, panel)) {
                invite_stars_[index] = star;
            }
        }
        return true;
    }

    bool build_load(UObject* panel) {
        server_saves_ = create(L"/Script/UMG.ScrollBox");
        menu_ui::set_list_focus_scroll(server_saves_);
        server_save_status_ = label(L"No hosted servers", 15);
        load_back_ = button(Control::back, L"Back");
        return place(label(L"Load Server", 26), 64, 82, 678, 48, panel) &&
               place(label(L"Server", 14), 84, 130, 400, 28, panel) &&
               place(label(L"Total runtime", 14), 795, 130, 128, 28, panel) &&
               place(server_saves_, 64, ServerListTop, 892, VisibleServerRows * RowPitch, panel) &&
               place(server_save_status_, 83, 180, 420, 32, panel) &&
               place(load_back_, 64, 536, 144, 46, panel);
    }

    bool build_new(UObject* panel) {
        new_entry_ = create(L"/Script/UMG.EditableTextBox");
        auto* back = button(Control::back, L"Back");
        return menu_ui::set_font(new_entry_, 15) &&
               menu_ui::set_text(new_entry_, L"/Script/UMG.EditableTextBox:SetHintText", L"InText", L"Server name (optional)") &&
               place(label(L"New Server", 26), 64, 82, 678, 48, panel) &&
               place(label(L"Server name", 15), 64, 171, 320, 32, panel) &&
               place(new_entry_, 64, 204, 550, 48, panel) &&
               place(button(Control::new_visibility, L"Invite-only"), 64, 281, 264, 47, panel) &&
               place(back, 64, 536, 144, 46, panel) &&
               place(button(Control::new_server, L"Start Server"), 758, 536, 198, 46, panel);
    }

    bool build_server_options(UObject* panel) {
        server_options_title_ = label(L"", 16);
        server_options_back_ = button(Control::back, L"Back");
        return place(label(L"Server Options", 26), 64, 82, 678, 48, panel) &&
               place(server_options_title_, 64, 145, 695, 35, panel) &&
               place(button(Control::server_visibility, L"Invite-only"), 64, 202, 264, 47, panel) &&
               place(button(Control::server_pvp, L"PvP off"), 64, 263, 264, 47, panel) &&
               place(server_options_back_, 64, 536, 144, 46, panel);
    }

    /// Keeps both visual states independent of the host-only input button.
    bool build_pvp(UObject* panel) {
        auto* gray = create(L"/Script/UMG.Image");
        pvp_color_ = create(L"/Script/UMG.Image");
        auto* action = button(Control::pvp, L"PvP off");
        if (!gray || !pvp_color_ || !action ||
            !menu_ui::set_option_tab_image(gray) || !menu_ui::set_option_tab_image(pvp_color_)) return false;
        menu_ui::enable(gray, false); // Slate applies its stock desaturation to the original artwork.
        for (auto* layer : {gray, pvp_color_}) {
            if (!menu_ui::set(layer, L"/Script/UMG.Widget:SetVisibility", L"InVisibility",
                              L"EnumProperty", std::uint8_t{3}) || !place(layer, 526, 495, 184, 45, panel)) return false;
        }
        return menu_ui::set(action, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor",
                            L"StructProperty", std::array<float, 4>{0, 0, 0, 0}) &&
               place(action, 526, 495, 184, 45, panel);
    }

    /// Reuses the checkpoint and host administration widgets in Multiplayer Options.
    bool build_options(UObject* panel) {
        if (!place(label(L"Multiplayer Options", 26), 64, 81, 580, 45, panel) ||
            !place(label(L"Save checkpoints", 19), 64, 165, 430, 35, panel)) return false;
        players_title_ = label(L"Players", 19);
        saves_ = create(L"/Script/UMG.ScrollBox");
        players_ = create(L"/Script/UMG.ScrollBox");
        entry_ = create(L"/Script/UMG.EditableTextBox");
        server_ = label(L"", 14);
        if (!place(server_, 65, 128, 720, 30, panel) || !place(players_title_, 526, 165, 228, 35, panel) ||
            !place(saves_, 64, ListsTop, 426, VisibleSaveRows * SaveRowPitch, panel) ||
            !place(players_, 526, ListsTop, 430, VisiblePlayerRows * RowPitch, panel) ||
            !place(entry_, 64, 495, 426, 45, panel)) return false;
        if (!menu_ui::set_font(entry_, 14) ||
            !menu_ui::set_text(entry_, L"/Script/UMG.EditableTextBox:SetHintText", L"InText", L"Checkpoint name (optional)")) return false;
        ban_toggle_ = button(Control::banned_list, L"Banned list", 0, Art::slot);
        auto* carry_dead = button(Control::carry_dead, L"Carry fallen allies off");
        if (!carry_dead) return false;
        menu_ui::set_text(carry_dead, L"/Script/UMG.Widget:SetToolTipText", L"InToolTipText",
                          L"Allow Corpse-Weepers to pick up dead players and companions.");
        options_back_ = button(embedded_ ? Control::close : Control::back, embedded_ ? L"Close" : L"Back");
        return place(options_back_, 824, 83, 132, 46, panel) &&
               place(button(Control::invite, L"Invite Friends"), 764, 159, 192, 46, panel) &&
               place(button(Control::new_slot, L"New save"), 64, 432, 148, 48, panel) &&
               place(carry_dead, 224, 432, 266, 48, panel) &&
               place(button(Control::teleport_all, L"Teleport everyone"), 526, 432, 430, 48, panel) &&
               build_pvp(panel) &&
               place(button(Control::leave, L"Leave Lobby"), 64, 553, 137, 46, panel) &&
               place(ban_toggle_, 217, 555, 150, 42, panel);
    }

    /// Uses a shared, stock parchment and switches whole page canvases.
    bool build() {
        auto* paper = create(L"/Script/UMG.Image");
        if (!paper || !menu_ui::set_parchment(paper) || !place(paper, 0, 0, 1020, 640)) return false;
        for (auto*& panel : pages_) {
            panel = create(L"/Script/UMG.CanvasPanel");
            if (!place(panel, 0, 0, 1020, 640)) return false;
        }
        return build_landing(pages_[0]) && build_load(pages_[1]) && build_new(pages_[2]) &&
               build_options(pages_[3]) && build_server_options(pages_[4]) && build_actions() && build_bans() && build_dialog();
    }

    /// Opens a stock controller-owned shell and takes focus only after construction succeeds.
    bool open(UObject* controller, const std::shared_ptr<const MenuView>& view, UObject* panel = nullptr) {
        auto* shell = menu_ui::create_shell(controller);
        if (!shell) return false;
        shell_ = shell;
        embedded_ = panel != nullptr;
        page_ = embedded_ ? Page::options : Page::landing;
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
        update_page_visibility();
        refresh(view);
        if (panel) {
            if (!menu_ui::add(panel, shell)) return false;
            controller_ = controller;
            previous_cursor_ = *cursor;
            menu_ui::set_cursor_visible(controller, true);
            focus(options_back_);
            return true;
        }
        if (!menu_ui::set(shell, L"/Script/UMG.UserWidget:AddToViewport", L"ZOrder", L"IntProperty", std::int32_t{75})) {
            return false;
        }
        previous_cursor_ = *cursor;
        controller_ = controller;
        if (!menu_ui::set_cursor_visible(controller, true) ||
            !menu_ui::set_input_mode(controller, landing_focus(), true)) return false;
        search_public_servers();
        return true;
    }

    /// Rebuilds only a list that actually changed, so unrelated updates preserve scrolling.
    void refresh(const std::shared_ptr<const MenuView>& snapshot) {
        const auto& view = *snapshot;
        if (page_ == Page::landing && previous_ && !previous_->connected && view.connected && join_requested_) {
            close(false);
            return;
        }
        if (view.public_join_failed) join_requested_ = false;
        if (page_ == Page::load && (!previous_ || previous_->hosted_servers != view.hosted_servers)) {
            refresh_server_saves(view.server_list());
        }
        if (!previous_ || previous_->slots != view.slots) {
            if (dropdown_ == Dropdown::save) dismiss_actions(false);
            std::erase_if(buttons_, [](const auto& item) {
                return item.second.control == Control::pick_slot || item.second.control == Control::pick_empty;
            });
            menu_ui::no_args(saves_, L"/Script/UMG.PanelWidget:ClearChildren");
            const auto& slots = view.slot_list();
            for (const auto& slot : slots) {
                auto caption = slot.name;
                if (slot.level) caption += L"  ·  Map " + std::to_wstring(slot.level);
                add_row(saves_, Control::pick_slot, caption, slot.id);
            }
            for (auto index = slots.size(); index < VisibleSaveRows; ++index) {
                add_row(saves_, Control::pick_empty, L"Empty save slot", 0, index == slots.size());
            }
            menu_ui::set_list_scrolling(saves_, slots.size() > VisibleSaveRows);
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
            menu_ui::set_text(landing_server_, L"/Script/UMG.TextBlock:SetText", L"InText", view.server_name);
        }
        if (bans_open_ && !view.can_manage_bans) {
            bans_open_ = false;
            menu_ui::show(ban_dialog_, false);
        }
        if (bans_open_ && (!previous_ || previous_->bans != view.bans)) refresh_bans(view.bans);
        if (!previous_ || previous_->public_lobbies != view.public_lobbies) {
            refresh_public_list(view.public_lobbies);
        }
        update_public_status(view);
        if (!previous_ || previous_->pvp_enabled != view.pvp_enabled) {
            set_pvp_visual(view.pvp_enabled, previous_ != nullptr);
        }
        previous_ = snapshot;
        update_controls();
        if (page_ == Page::server_options) {
            if (auto* saved = server_save(options_server_)) {
                menu_ui::set_text(server_options_title_, L"/Script/UMG.TextBlock:SetText", L"InText", saved->name);
            } else {
                options_server_ = 0;
                show_load();
            }
        }
    }

    void update_page_visibility() {
        for (std::size_t index = 0; index < pages_.size(); ++index) {
            menu_ui::show(pages_[index], index == static_cast<std::size_t>(page_));
        }
    }

    static void focus(UObject* widget) {
        menu_ui::no_args(widget, L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    UObject* landing_focus() const {
        for (auto* button : {join_button_, load_button_, new_button_, options_button_}) {
            const auto item = buttons_.find(button);
            if (item != buttons_.end() && item->second.enabled) return button;
        }
        return exit_button_;
    }

    UObject* load_focus() const {
        const auto row = server_order_.empty() ? server_rows_.end() : server_rows_.find(server_order_.front());
        return row == server_rows_.end() ? load_back_ : row->second.button;
    }

    /// Build the unbounded list only when it is needed, then resolve focus against the new rows.
    void show_load(std::uint64_t selected = 0) {
        if (!previous_) return;
        refresh_server_saves(previous_->server_list());
        const auto row = server_rows_.find(selected);
        show_page(Page::load, row == server_rows_.end() ? load_focus() : row->second.button);
    }

    void show_page(Page next, UObject* focused = nullptr) {
        page_ = next;
        update_page_visibility();
        update_controls();
        if (page_ == Page::server_options) {
            if (auto* saved = server_save(options_server_)) {
                menu_ui::set_text(server_options_title_, L"/Script/UMG.TextBlock:SetText", L"InText", saved->name);
            }
        }
        if (page_ == Page::landing) {
            search_public_servers();
            if (const auto selected = buttons_.find(focused); selected == buttons_.end() || !selected->second.enabled) {
                focused = landing_focus();
            }
        }
        focus(focused);
    }

    void go_back() {
        switch (page_) {
        case Page::load: show_page(Page::landing, load_button_); return;
        case Page::create_server: show_page(Page::landing, new_button_); return;
        case Page::options: show_page(Page::landing, options_button_); return;
        case Page::server_options: show_load(options_server_); return;
        case Page::landing: exit_requested_ = true; return;
        }
    }

    const MenuServerSave* server_save(std::uint64_t id) const {
        if (!previous_) return nullptr;
        const auto& saves = previous_->server_list();
        const auto saved = std::ranges::find(saves, id, &MenuServerSave::id);
        return saved == saves.end() ? nullptr : &*saved;
    }

    static std::wstring runtime_hours(std::uint64_t seconds) {
        const auto hundredths = seconds % 3600 / 36;
        auto label = std::to_wstring(seconds / 3600) + L".";
        if (hundredths < 10) label += L"0";
        return label + std::to_wstring(hundredths) + L" h";
    }

    void refresh_server_saves(const std::vector<MenuServerSave>& saves) {
        const bool same_rows = !saves.empty() && std::ranges::equal(saves, server_order_,
            [this](const MenuServerSave& saved, std::uint64_t id) {
                if (saved.id != id) return false;
                const auto row = server_rows_.find(id);
                if (row == server_rows_.end()) return false;
                const auto button = buttons_.find(row->second.button);
                return button != buttons_.end() && button->second.label == saved.name;
            });
        if (same_rows) {
            for (const auto& saved : saves) {
                auto& row = server_rows_.at(saved.id);
                const auto runtime = saved.runtime_seconds / 36;
                if (row.runtime_hundredths == runtime) continue;
                if (menu_ui::set_text(row.detail, L"/Script/UMG.TextBlock:SetText", L"InText",
                                      runtime_hours(saved.runtime_seconds))) row.runtime_hundredths = runtime;
            }
            return;
        }

        std::optional<std::uint64_t> focused;
        for (const auto& [id, row] : server_rows_) {
            if (!menu_ui::button_state(row.button, L"/Script/UMG.Widget:HasKeyboardFocus")) continue;
            focused = id;
            break;
        }
        if (dropdown_ == Dropdown::hosted_server) {
            focused = action_target_;
            dismiss_actions(false);
        }
        std::erase_if(buttons_, [](const auto& item) { return item.second.control == Control::pick_server; });
        menu_ui::no_args(server_saves_, L"/Script/UMG.PanelWidget:ClearChildren");
        server_order_.clear();
        server_rows_.clear();
        for (const auto& saved : saves) {
            ServerRow row;
            row.button = add_detail_row(server_saves_, Control::pick_server, saved.id, saved.name,
                                        runtime_hours(saved.runtime_seconds), ServerRowWidth, &row.detail);
            if (row.button) {
                row.runtime_hundredths = saved.runtime_seconds / 36;
                server_rows_.emplace(saved.id, row);
                server_order_.push_back(saved.id);
            }
        }
        menu_ui::show(server_save_status_, saves.empty());
        menu_ui::set_list_scrolling(server_saves_, server_order_.size() > VisibleServerRows);
        if (focused && page_ == Page::load && !pending_) {
            const auto row = server_rows_.find(*focused);
            focus(row == server_rows_.end() ? load_focus() : row->second.button);
        }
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
        open_actions(source, Dropdown::player, peer, 956.0f, players_, ListsTop, index, RowPitch, RowHeight,
                     VisiblePlayerRows, row->local ? 1 : 0);
    }

    /// Slot zero represents the next empty save row.
    void open_slot_actions(UObject* source, std::uint64_t slot) {
        if (!previous_ || !previous_->host_world_ready) return;
        const auto& slots = previous_->slot_list();
        const auto row = std::ranges::find(slots, slot, &MenuSlot::id);
        if (slot && row == slots.end()) return;
        open_actions(source, Dropdown::save, slot, 490.0f, saves_, ListsTop, static_cast<float>(row - slots.begin()),
                     SaveRowPitch, SaveRowHeight, VisibleSaveRows, 0);
    }

    void open_server_actions(UObject* source, std::uint64_t id) {
        const auto row = std::ranges::find(server_order_, id);
        if (!previous_ || row == server_order_.end()) return;
        open_actions(source, Dropdown::hosted_server, id, 938.0f, server_saves_, ServerListTop,
                     static_cast<float>(row - server_order_.begin()), RowPitch, RowHeight, VisibleServerRows,
                     previous_->can_start_server ? 0 : 1);
    }

    /// Anchors either stock dropdown to the clicked row and focuses its first available action.
    void open_actions(UObject* source, Dropdown target, std::uint64_t id, float right, UObject* list, float top, float index,
                      float pitch, float height, std::size_t visible, std::size_t focus) {
        auto& card = target == Dropdown::player ? player_actions_ : target == Dropdown::save ? slot_actions_ : server_actions_;
        const auto row_top = std::clamp(top + index * pitch - menu_ui::list_scroll_offset(list),
                                        top, top + visible * pitch - height);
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
        menu_ui::show(server_actions_.panel, false);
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

    /// Preserves keyboard selection when Steam refreshes a row's name or player count.
    void refresh_public_list(const std::vector<MenuPublicLobby>& lobbies) {
        std::optional<std::uint64_t> focused;
        for (const auto& [widget, item] : buttons_) {
            if (item.control == Control::join_public && menu_ui::button_state(widget, L"/Script/UMG.Widget:HasKeyboardFocus")) {
                focused = item.id;
                break;
            }
        }
        std::erase_if(buttons_, [](const auto& item) { return item.second.control == Control::join_public; });
        menu_ui::no_args(public_list_, L"/Script/UMG.PanelWidget:ClearChildren");
        first_public_ = nullptr;
        for (const auto& lobby : lobbies) {
            const std::wstring title = lobby.name.empty() ? L"Unnamed server" : lobby.name;
            auto* row = add_detail_row(public_list_, Control::join_public, lobby.id, title,
                                       std::to_wstring(lobby.players), PublicRowWidth);
            if (!row) continue;
            if (!first_public_) first_public_ = row;
            if (focused == lobby.id) focus(row);
        }
        menu_ui::set_list_scrolling(public_list_, lobbies.size() > VisiblePublicRows);
    }

    /// Shows the outcome of the latest search or join attempt.
    void update_public_status(const MenuView& view) {
        const wchar_t* status = L"";
        if (view.joining_public) status = L"Joining server...";
        else if (view.public_join_failed) status = L"Could not join that server. Refresh and try again.";
        else if (view.public_search == MenuLobbySearch::searching && view.public_lobbies.empty()) status = L"Searching Steam...";
        else if (view.public_search == MenuLobbySearch::failed) status = L"Steam search failed. Try Refresh.";
        else if (view.connected) status = L"Leave the current lobby to join a public server.";
        else if (view.public_search == MenuLobbySearch::ready && view.public_lobbies.empty()) {
            status = L"No compatible public servers found.";
        }
        menu_ui::set_text(public_status_, L"/Script/UMG.TextBlock:SetText", L"InText", status);
    }

    void search_public_servers() {
        send(MenuAction::browse_public);
        if (previous_->public_lobbies.empty()) {
            menu_ui::set_text(public_status_, L"/Script/UMG.TextBlock:SetText", L"InText", L"Searching Steam...");
        }
    }

    static bool can_join_public(const MenuView& view) {
        return view.can_browse_public && !view.joining_public && !view.connected &&
               (view.public_search == MenuLobbySearch::ready || view.public_search == MenuLobbySearch::searching);
    }

    /// A Steam invite takes precedence over selecting a public server.
    void join_or_focus() {
        if (previous_->pending_invite) {
            send(MenuAction::accept_invite);
            return;
        }
        menu_ui::no_args(public_list_, L"/Script/UMG.ScrollBox:ScrollToStart");
        focus(first_public_);
    }

    void animate_invite(ULONGLONG now) {
        if (now < invite_shimmer_next_) return;
        invite_shimmer_next_ = now + 48;
        constexpr float period = 3300.0f;
        for (std::size_t index = 0; index < invite_stars_.size(); ++index) {
            if (!invite_stars_[index]) continue;
            const auto phase = (static_cast<float>(now % 3300) - 140.0f * static_cast<float>(index)) / period;
            const auto pulse = std::pow(std::max(0.0f, std::sin(phase * 6.2831853f)), 10.0f);
            menu_ui::set(invite_stars_[index], L"/Script/UMG.Widget:SetRenderOpacity", L"InOpacity",
                         L"FloatProperty", 0.1f + 0.5f * pulse);
        }
    }

    /// Updates only options that changed and keeps the base controls out of popup navigation.
    void update_controls() {
        if (!previous_) return;
        const auto& view = *previous_;
        const bool host = view.host_world_ready;
        const bool guests = std::ranges::any_of(view.players, &MenuPlayer::manageable);
        const bool base = !pending_ && dropdown_ == Dropdown::none && !bans_open_;
        const bool saves = !pending_ && host && dropdown_ == Dropdown::save;
        const bool hosted_actions = !pending_ && dropdown_ == Dropdown::hosted_server && server_save(action_target_);
        const bool browse = can_join_public(view);
        const bool invite_pending = view.pending_invite && !view.joining_public;
        const auto* saved = page_ == Page::server_options ? server_save(options_server_) : nullptr;
        const auto target = dropdown_ == Dropdown::player ?
            std::ranges::find(view.players, action_target_, &MenuPlayer::id) : view.players.end();
        const bool player = !pending_ && host && target != view.players.end();
        for (auto& [widget, item] : buttons_) {
            auto caption = item.label;
            bool enabled = base;
            switch (item.control) {
            case Control::invite: enabled &= view.can_invite; break;
            case Control::leave: enabled &= view.connected; break;
            case Control::show_new:
            case Control::new_server: enabled &= view.can_create; break;
            case Control::join: enabled &= invite_pending || (browse && first_public_); break;
            case Control::refresh_public:
                enabled &= view.can_browse_public && !view.joining_public && view.public_search != MenuLobbySearch::searching;
                break;
            case Control::join_public: enabled &= browse; break;
            case Control::start_server: enabled = hosted_actions && view.can_start_server; break;
            case Control::server_options:
            case Control::delete_server:
            case Control::duplicate_server: enabled = hosted_actions; break;
            case Control::server_pvp:
                enabled &= saved != nullptr;
                caption = saved && saved->pvp ? L"PvP on" : L"PvP off";
                break;
            case Control::server_visibility:
                enabled &= saved != nullptr;
                caption = saved && saved->public_lobby ? L"Public" : L"Invite-only";
                break;
            case Control::new_visibility:
                caption = new_public_ ? L"Public" : L"Invite-only";
                break;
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
                enabled &= view.can_change_rules;
                caption = view.pvp_enabled ? L"PvP on" : L"PvP off";
                break;
            case Control::carry_dead:
                enabled &= view.can_change_rules;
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
            case Control::confirm: enabled = can_confirm(view); break;
            case Control::cancel: enabled = pending_.has_value(); break;
            case Control::pick_server:
            case Control::show_load:
            case Control::show_options:
            case Control::close:
            case Control::back: break;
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
        menu_ui::enable(new_entry_, base);
        menu_ui::show(invite_status_, invite_pending);
        for (auto* star : invite_stars_) {
            if (!star) continue;
            menu_ui::set(star, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty",
                         static_cast<std::uint8_t>(invite_pending && base ? 3 : 1));
        }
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

    bool can_confirm(const MenuView& view) const {
        if (!pending_) return false;
        switch (pending_->action) {
        case MenuAction::join_public:
            return can_join_public(view) &&
                   std::ranges::find(view.public_lobbies, pending_->selection, &MenuPublicLobby::id) != view.public_lobbies.end();
        case MenuAction::start_server: return view.can_start_server && server_save(pending_->selection);
        case MenuAction::duplicate_server:
        case MenuAction::delete_server: return server_save(pending_->selection) != nullptr;
        case MenuAction::new_server:
        case MenuAction::new_public_server: return view.can_create;
        default: return true;
        }
    }

    /// Joins from the primary action and keeps Back selected for local data changes.
    void confirm(UObject* source, MenuAction action, std::uint64_t selection = 0, std::wstring text = {}) {
        const wchar_t* title{};
        const wchar_t* verb = L"Confirm";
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
            const auto& slots = previous_->slot_list();
            const auto slot = std::ranges::find(slots, selection, &MenuSlot::id);
            if (slot == slots.end()) return;
            title = L"Delete save?";
            description = L"Remove " + slot->name + L" from this lobby's save list.";
            break;
        }
        case MenuAction::join_public: {
            const auto& lobbies = previous_->public_lobbies;
            const auto lobby = std::ranges::find(lobbies, selection, &MenuPublicLobby::id);
            if (lobby == lobbies.end()) return;
            title = L"Join Server?";
            verb = L"Join";
            description = lobby->name.empty() ? L"Unnamed server" : lobby->name;
            description += lobby->pvp ? L"\nPvP on" : L"\nPvP off";
            break;
        }
        case MenuAction::start_server:
        case MenuAction::duplicate_server:
        case MenuAction::delete_server: {
            const auto* saved = server_save(selection);
            if (!saved) return;
            if (action == MenuAction::start_server) {
                title = L"Start Server?";
                verb = L"Start Server";
                description = saved->name + L"\nThe current lobby will close.";
            } else if (action == MenuAction::duplicate_server) {
                title = L"Duplicate Server?";
                verb = L"Duplicate";
                description = L"Create a copy of " + saved->name + L".";
            } else {
                title = L"Delete Server?";
                verb = L"Delete";
                description = L"Remove " + saved->name + L" from Load Server.";
            }
            break;
        }
        case MenuAction::new_server:
        case MenuAction::new_public_server:
            title = L"Start a New Server?";
            verb = L"Start Server";
            description = L"The current lobby will close.";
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
        buttons_.at(confirm_button_).label = verb;
        if (!menu_ui::set_text(dialog_title_, L"/Script/UMG.TextBlock:SetText", L"InText", title) ||
            !menu_ui::set_text(dialog_text_, L"/Script/UMG.TextBlock:SetText", L"InText", description) ||
            !menu_ui::show(dialog_, true)) return;
        pending_ = MenuCommand{action, selection, std::move(text)};
        return_focus_ = source;
        update_controls();
        auto* default_button = action == MenuAction::join_public ? confirm_button_ : cancel_button_;
        if (action == MenuAction::join_public || action == MenuAction::duplicate_server || action == MenuAction::delete_server) {
            modal_default_ = default_button;
            menu_ui::set_button_style(modal_default_, true);
            update_button_ink(modal_default_, buttons_.at(modal_default_));
        }
        focus(default_button);
    }

    /// Returns to the button that opened the popup and keeps the main menu visible.
    void dismiss_dialog() {
        if (auto* previous = std::exchange(modal_default_, nullptr)) {
            menu_ui::set_button_style(previous);
            update_button_ink(previous, buttons_.at(previous));
        }
        pending_.reset();
        menu_ui::show(dialog_, false);
        update_controls();
        auto* source = return_focus_.Get();
        return_focus_ = FWeakObjectPtr{};
        if (!buttons_.contains(source)) {
            if (page_ == Page::load) source = load_focus();
            else if (page_ == Page::options) source = options_back_;
            else source = landing_focus();
        }
        focus(source);
    }

    /// Queues one authorized click for the session owner to validate again.
    void send(MenuAction action, std::uint64_t selection = 0, std::wstring text = {}) {
        if (commands_.size() >= 8) return;
        commands_.push_back({action, selection, std::move(text)});
        if (action == MenuAction::join_public || action == MenuAction::accept_invite) join_requested_ = true;
    }

    /// Reads the optional name from the native keyboard input control.
    std::wstring name() const { return menu_ui::name_text(entry_); }

    FWeakObjectPtr shell_; ///< Native widget lifetime follows the owning local controller.
    FWeakObjectPtr controller_; ///< Controller whose input mode the menu changed.
    bool embedded_{}; ///< The stock Options layout owns input while it hosts these controls.
    bool previous_cursor_{}; ///< Cursor state before entering the menu.
    UObject* tree_{}; ///< Owned by the shell while open.
    UObject* canvas_{}; ///< Root of the fixed-size layout inside the scale box.
    std::array<UObject*, 5> pages_{};
    Page page_{Page::landing};
    UObject* saves_{}; ///< Scrollable checkpoint slot list.
    UObject* players_{}; ///< Scrollable Steam roster.
    UObject* players_title_{}; ///< Current player count.
    UObject* entry_{}; ///< Optional name for newly created slot or server.
    UObject* server_{}; ///< Active lobby name.
    UObject* options_back_{};
    UObject* new_entry_{};
    bool new_public_{};
    UObject* pvp_color_{}; ///< Colored tab that fades over its stock desaturated copy.
    ULONGLONG pvp_fade_started_{}; ///< Zero once the visual state is settled.
    float pvp_from_{}; ///< Opacity at the start of a transition.
    float pvp_to_{}; ///< Opacity for the current lobby rule.
    float pvp_opacity_{}; ///< Last opacity applied to Slate.
    UObject* actions_layer_{}; ///< Outside-click surface shared by both row dropdowns.
    DropdownCard player_actions_; ///< Positioned by the selected player row.
    DropdownCard slot_actions_; ///< Positioned by the selected save row.
    DropdownCard server_actions_;
    UObject* ban_dialog_{}; ///< Host's banned list popup.
    UObject* ban_list_{}; ///< Scrollable names and unban controls.
    UObject* ban_toggle_{}; ///< Small button that opens the banned list.
    UObject* close_bans_{}; ///< Initial focus in the banned list.
    UObject* public_list_{};
    UObject* public_status_{}; ///< Search and join feedback.
    UObject* first_public_{};
    UObject* landing_server_{};
    UObject* invite_status_{};
    UObject* join_button_{};
    std::array<UObject*, 3> invite_stars_{};
    ULONGLONG invite_shimmer_next_{};
    bool join_requested_{};
    bool exit_requested_{}; ///< Button events queue a close for the same tick path as Escape and F6.
    UObject* load_button_{};
    UObject* new_button_{};
    UObject* options_button_{};
    UObject* exit_button_{};
    UObject* load_back_{};
    UObject* server_saves_{};
    UObject* server_save_status_{};
    std::vector<std::uint64_t> server_order_;
    std::unordered_map<std::uint64_t, ServerRow> server_rows_;
    std::uint64_t options_server_{};
    UObject* server_options_title_{};
    UObject* server_options_back_{};
    UObject* dialog_{}; ///< Blocking overlay and independent parchment card.
    UObject* dialog_title_{}; ///< Question above the confirmation details.
    UObject* dialog_text_{}; ///< Short description contained by the popup.
    UObject* cancel_button_{}; ///< The safe default focus while confirming.
    UObject* confirm_button_{}; ///< Accepts the ordinary confirmation.
    UObject* modal_default_{}; ///< Shows the stock highlighted brush on the initial confirmation choice.
    FWeakObjectPtr return_focus_; ///< The button that opened the current popup.
    FWeakObjectPtr dropdown_focus_; ///< The selected row, which may be rebuilt.
    Dropdown dropdown_{}; ///< Identifies the open row dropdown.
    std::uint64_t action_target_{}; ///< The selected Steam account or named checkpoint.
    bool bans_open_{}; ///< The banned list owns input when visible.
    std::unordered_map<UObject*, Button> buttons_; ///< Contains only current native buttons.
    std::shared_ptr<const MenuView> previous_; ///< Immutable snapshot last rendered in the game.
    std::optional<MenuCommand> pending_; ///< Operation waiting for local confirmation.
    std::vector<MenuCommand> commands_; ///< Recent clicks awaiting transfer to the network pump.
};
