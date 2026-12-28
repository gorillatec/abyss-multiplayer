/// Lower-left HUD feed and one native edit box. History belongs to the lobby, widgets to a world.
class PartyChat {
    friend class FightAlert;
    using Color = std::array<float, 4>;
    static constexpr float Width = 716, Bottom = 46, Inset = 30, Inner = Width - 2 * Inset;
    static constexpr Color Ink{1.f, .96f, .86f, 1.f};
    static constexpr std::size_t HistoryLimit = 100;
    static constexpr ULONGLONG FadeMs = 550;
    ChatSettings settings_;
    float height_{};
    bool fading_{};
    ULONGLONG next_layout_{};
    struct Entry { ChatLine line; ULONGLONG at; };
    std::deque<Entry> history_;
    FWeakObjectPtr shell_, controller_, editor_, scroll_, hint_, size_;
    bool previous_cursor_{}, dirty_{};
    ULONGLONG expires_{}, next_send_{};

    static UObject* text(UObject* tree, const std::wstring& value, int size, Color color, float wrap = 0) {
        auto* widget = menu_ui::make_widget(tree, L"/Script/UMG.TextBlock");
        if (!widget || !menu_ui::set_font(widget, size) || !menu_ui::ink(widget, color) ||
            !menu_ui::set_text(widget, L"/Script/UMG.TextBlock:SetText", L"InText", value)) return nullptr;
        menu_ui::shadow(widget);
        if (wrap) {
            const auto extent = widget->GetClassPrivate()->GetPropertiesSize();
            if (auto* width = scalar(widget, L"WrapTextAt", L"FloatProperty", sizeof(float), extent))
                *width->ContainerPtrToValuePtr<float>(widget) = wrap;
            if (auto* policy = scalar(widget, L"WrappingPolicy", L"EnumProperty", 1, extent))
                *policy->ContainerPtrToValuePtr<std::uint8_t>(widget) = 1; // Allow wrapping a long unbroken word.
            menu_ui::set(widget, L"/Script/UMG.TextBlock:SetAutoWrapText", L"InAutoTextWrap", L"BoolProperty", true);
        }
        return widget;
    }

    static UObject* message(UObject* tree, const ChatLine& line, bool expanded) {
        const auto color = line.host ? Color{1, .82f, .42f, 1} : line.local ? Color{.62f, .94f, .84f, 1} : Ink;
        const auto stamp = expanded ? line.time + L"   " : std::wstring{};
        return text(tree, stamp + line.name + L"  ·  " + line.text, 17, color, Inner - (expanded ? 36 : 0));
    }

    static bool add_line(UObject* tree, UObject* list, const ChatLine& line, bool expanded) {
        auto* slot = menu_ui::add(list, message(tree, line, expanded));
        return menu_ui::set(slot, L"/Script/UMG.ScrollBoxSlot:SetPadding", L"InPadding",
                            L"StructProperty", expanded ? Color{2, 7, 12, 7} : Color{0, 4, 0, 4});
    }

    static float scroll_end(UObject* list) {
        auto* call = function(L"/Script/UMG.ScrollBox:GetScrollOffsetOfEnd", 1, sizeof(float));
        if (!call || !scalar(call, L"ReturnValue", L"FloatProperty", sizeof(float), sizeof(float))) return 0;
        float end{};
        list->ProcessEvent(call, &end);
        return end;
    }

    /// A new message must not snap a reader away from older lines.
    void append(ChatLine line, ULONGLONG now) {
        auto* list = scroll_.Get();
        const bool follow = list && (!editing() || menu_ui::list_scroll_offset(list) >= scroll_end(list) - 8);
        if (history_.size() == HistoryLimit) {
            history_.pop_front();
            if (list && editing()) menu_ui::no_args(menu_ui::child_at(list, 0), L"/Script/UMG.Widget:RemoveFromParent");
        }
        history_.push_back({std::move(line), now});
        expires_ = now + settings_.seconds * 1000ull;
        if (fading_ && visible()) {
            fade(1.f);
            fading_ = false;
        }
        if (list) {
            add_line(object_field(shell_.Get(), L"WidgetTree"), list, history_.back().line, editing());
            if (follow) menu_ui::no_args(list, L"/Script/UMG.ScrollBox:ScrollToEnd");
        } else dirty_ = true;
    }

    void fade(float alpha) {
        menu_ui::set(shell_.Get(), L"/Script/UMG.Widget:SetRenderOpacity", L"InOpacity", L"FloatProperty", alpha);
    }

    static float vertical(UObject* widget, const wchar_t* method) {
        std::array<float, 2> out{};
        auto* call = function(method, 1, sizeof(out));
        if (widget && call && scalar(call, L"ReturnValue", L"StructProperty", sizeof(out), call->GetParmsSize()))
            widget->ProcessEvent(call, &out);
        return std::isfinite(out[1]) ? out[1] : 0.f;
    }

    static float gauge_bottom(UObject* pc) {
        auto* hud = object_field(pc, L"WBP_HUDLayout");
        auto* gauge = object_field(hud, L"WBP_NPCHPGauge0");
        auto* panel = animation_object(gauge, L"/Script/UMG.Widget:GetParent");
        if (!panel) return 162; // Authored top of NPC_GaugePanel, just below the player's health.
        const auto top = vertical(object_field(panel, L"Slot"), L"/Script/UMG.CanvasPanelSlot:GetPosition");
        const auto height = vertical(panel, L"/Script/UMG.Widget:GetDesiredSize");
        return std::max(162.f, top) + std::max(0.f, height);
    }

    // Trim whole rows after Slate wraps text. Opening the scrollback still shows all 100 lines.
    void trim_feed() {
        auto* list = scroll_.Get();
        if (!list || editing()) return;
        float overflow = scroll_end(list);
        for (std::size_t n = 1; n < HistoryLimit && overflow > 1 && menu_ui::child_at(list, 1); ++n) {
            auto* first = menu_ui::child_at(list, 0);
            const auto h = vertical(first, L"/Script/UMG.Widget:GetDesiredSize");
            if (h <= 0) break;
            menu_ui::no_args(first, L"/Script/UMG.Widget:RemoveFromParent");
            overflow -= h + 8; // Four units of padding above and below.
        }
    }

    /// The feed grows from the lower left. Keep an unusually tall party clear of the input as well.
    void layout(UObject* pc, ULONGLONG now) {
        next_layout_ = now + 250;
        auto* size = size_.Get();
        if (!size) return;
        const auto available = menu_ui::viewport_units(pc)[1] - Bottom - gauge_bottom(pc) - 30;
        if (height_ > 0) trim_feed(); // The first desired sizes arrive one Slate layout pass after mounting.
        const auto height = std::max(320.f, available);
        if (height_ == height) return;
        height_ = height;
        using Pair = std::array<float, 2>;
        menu_ui::set(object_field(size, L"Slot"), L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition",
                     L"StructProperty", Pair{available < 320.f ? 422.f : 52.f, -Bottom});
        if (editing()) {
            menu_ui::set(size, L"/Script/UMG.SizeBox:SetHeightOverride", L"InHeightOverride", L"FloatProperty", height);
            menu_ui::set(object_field(scroll_.Get(), L"Slot"), L"/Script/UMG.CanvasPanelSlot:SetSize", L"InSize",
                         L"StructProperty", Pair{Inner, height - 188});
            menu_ui::set(object_field(editor_.Get(), L"Slot"), L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition",
                         L"StructProperty", Pair{Inset, height - 86});
        } else {
            menu_ui::set(size, L"/Script/UMG.SizeBox:SetMaxDesiredHeight", L"InMaxDesiredHeight", L"FloatProperty", height);
            menu_ui::no_args(scroll_.Get(), L"/Script/UMG.ScrollBox:ScrollToEnd");
        }
    }

    static bool position(UObject* root, UObject* size) {
        auto* slot = menu_ui::add(root, size);
        return slot &&
            menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetAnchors", L"InAnchors", L"StructProperty", Color{0, 1, 0, 1}) &&
            menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetAlignment", L"InAlignment", L"StructProperty",
                         std::array<float, 2>{0, 1}) &&
            menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition", L"StructProperty",
                         std::array<float, 2>{52, -Bottom}) &&
            menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetAutoSize", L"InbAutoSize", L"BoolProperty", true) &&
            menu_ui::set(size, L"/Script/UMG.SizeBox:SetWidthOverride", L"InWidthOverride", L"FloatProperty", Width);
    }

    bool mount(UObject* pc, bool editing, ULONGLONG now) {
        auto* shell = menu_ui::create_shell(pc);
        auto* tree = object_field(shell, L"WidgetTree");
        const auto make = [tree](const wchar_t* type) { return menu_ui::make_widget(tree, type); };
        auto* root = make(L"/Script/UMG.CanvasPanel");
        auto* size = make(L"/Script/UMG.SizeBox");
        auto* layers = make(L"/Script/UMG.Overlay");
        auto* shade = make(L"/Script/UMG.Image");
        if (!shell || !shade || !menu_ui::set_root(shell, root) || !position(root, size) || !menu_ui::add(size, layers))
            return false;
        menu_ui::stock_brush(menu_ui::image_brush(shade),
            "/Game/MadeInAbyss/UI/HUD/Textures/SPR_MoneyPlate.SPR_MoneyPlate", {.32f,.4f,.32f,.4f});
        const auto layer = [&](UObject* child) {
            auto* slot = menu_ui::add(layers, child);
            if (!menu_ui::set(slot, L"/Script/UMG.OverlaySlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                              L"ByteProperty", std::uint8_t{0}) ||
                !menu_ui::set(slot, L"/Script/UMG.OverlaySlot:SetVerticalAlignment", L"InVerticalAlignment",
                              L"ByteProperty", std::uint8_t{0})) return static_cast<UObject*>(nullptr);
            return slot;
        };
        if (!layer(shade) || !menu_ui::set(shade, L"/Script/UMG.Image:SetColorAndOpacity", L"InColorAndOpacity",
                                            L"StructProperty", Color{.012f,.021f,.02f,1.f - settings_.transparency / 100.f})) return false;
        auto* list = make(L"/Script/UMG.ScrollBox");
        UObject *input{}, *hint{};
        if (editing) {
            auto* board = make(L"/Script/UMG.CanvasPanel");
            input = make(L"/Script/UMG.EditableTextBox");
            hint = text(tree, L"", 15, {1,.81f,.44f,1});
            if (!layer(board) ||
                !menu_ui::place(board, text(tree, L"Party Chat", 21, Ink), Inset + 60, 21, 188, 42) ||
                !menu_ui::place(board, hint, 270, 28, 416, 32) ||
                !menu_ui::place(board, list, Inset, 79, Inner, 280) ||
                !menu_ui::place(board, input, Inset, 382, Inner, 56) || !menu_ui::set_font(input, 17)) return false;
            auto* flowers = make(L"/Script/UMG.Image");
            if (menu_ui::stock_brush(menu_ui::image_brush(flowers),
                "/Game/MadeInAbyss/UI/HUD/Textures/SPR_HUD_Tokosie.SPR_HUD_Tokosie", {}, false))
                menu_ui::place(board, flowers, Inset, 27, 49, 29);
            menu_ui::style_editor(input, true);
            menu_ui::input_flag(input, L"ClearKeyboardFocusOnCommit", false);
            menu_ui::set_text(input, L"/Script/UMG.EditableTextBox:SetHintText", L"InText", L"Message your party");
            menu_ui::set(hint, L"/Script/UMG.TextLayoutWidget:SetJustification", L"InJustification", L"ByteProperty",
                         std::uint8_t{2});
            for (const auto& entry : history_) if (!add_line(tree, list, entry.line, true)) return false;
        } else {
            if (!menu_ui::set(layer(list), L"/Script/UMG.OverlaySlot:SetPadding", L"InPadding",
                              L"StructProperty", Color{Inset, 14, Inset, 14})) return false;
            menu_ui::set_list_scrolling(list, false);
            auto first = history_.size();
            auto after = now;
            while (first && (!settings_.seconds || after < history_[first-1].at + settings_.seconds * 1000ull)) {
                --first;
                after = history_[first].at;
            }
            for (auto i = first; i < history_.size(); ++i)
                if (!add_line(tree, list, history_[i].line, false)) return false;
            menu_ui::set(shell, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", std::uint8_t{3});
        }
        if (!menu_ui::set(shell, L"/Script/UMG.UserWidget:AddToViewport", L"ZOrder", L"IntProperty",
                          std::int32_t{40})) return false;
        shell_ = shell;
        controller_ = pc;
        size_ = size;
        scroll_ = list;
        if (editing) {
            const auto cursor = menu_ui::cursor_visible(pc);
            if (!cursor || !menu_ui::set_input_mode(pc, input, true)) { detach(false); return false; }
            previous_cursor_ = *cursor;
            editor_ = input;
            hint_ = hint;
            menu_ui::set_cursor_visible(pc, true);
            menu_ui::no_args(input, L"/Script/UMG.Widget:SetKeyboardFocus");
            menu_ui::no_args(list, L"/Script/UMG.ScrollBox:ScrollToEnd");
        }
        layout(pc, now);
        return true;
    }

public:
    bool editing() const { return editor_.Get() != nullptr; }
    bool visible() const { return shell_.Get() != nullptr; }
    bool needs_tick() const { return visible() || (dirty_ && !history_.empty()); }

    void detach(bool restore) {
        auto* pc = controller_.Get();
        const bool owned = editing();
        menu_ui::no_args(shell_.Get(), L"/Script/UMG.Widget:RemoveFromParent");
        shell_ = controller_ = editor_ = scroll_ = hint_ = size_ = FWeakObjectPtr{};
        height_ = 0;
        fading_ = false;
        if (restore && owned && usable(pc)) {
            menu_ui::set_input_mode(pc, nullptr, false);
            menu_ui::set_cursor_visible(pc, previous_cursor_);
        }
        dirty_ = true;
    }

    void reset() {
        detach(true);
        history_.clear();
        expires_ = next_send_ = 0;
    }

    std::wstring tick(UObject* pc, bool allowed, ChatKey key, std::vector<ChatLine> incoming, ULONGLONG now,
                      ChatSettings settings) {
        if (settings_ != settings) {
            settings_ = settings;
            if (visible()) detach(true);
            dirty_ = true;
            if (!history_.empty()) expires_ = history_.back().at + settings_.seconds * 1000ull;
        }
        if (visible() && !editing() && settings_.seconds && now >= expires_) detach(false);
        if (visible() && (!allowed || controller_.Get() != pc)) detach(pc && pc == controller_.Get());
        for (auto& line : incoming) append(std::move(line), now);
        if (!settings_.show) { dirty_ = false; return {}; }
        if (!allowed) return {};
        if (visible() && now >= next_layout_) layout(pc, now);
        if (!editing() && (key == ChatKey::enter || key == ChatKey::older)) {
            detach(false);
            if (!mount(pc, true, now)) return {};
            if (key == ChatKey::enter) return {};
        }
        if (editing()) {
            if (key == ChatKey::cancel) detach(true);
            else if (key == ChatKey::enter) {
                auto value = menu_ui::entry_text(editor_.Get());
                const auto first = value.find_first_not_of(L' ');
                if (first == value.npos) { detach(true); return {}; }
                value = value.substr(first, value.find_last_not_of(L' ') - first + 1);
                if (now < next_send_ || !valid_chat_text(value)) {
                    menu_ui::set_text(hint_.Get(), L"/Script/UMG.TextBlock:SetText", L"InText",
                        now < next_send_ ? L"Wait a moment before sending." : L"Use one line of up to 160 characters.");
                    menu_ui::no_args(editor_.Get(), L"/Script/UMG.Widget:SetKeyboardFocus");
                    return {};
                }
                next_send_ = now + 650;
                detach(true);
                return value;
            } else if (key == ChatKey::older || key == ChatKey::newer) {
                auto* list = scroll_.Get();
                const float next = menu_ui::list_scroll_offset(list) + (height_ - 225.f) * (key == ChatKey::older ? -1.f : 1.f);
                menu_ui::set(list, L"/Script/UMG.ScrollBox:SetScrollOffset", L"NewScrollOffset", L"FloatProperty",
                             std::clamp(next, 0.f, scroll_end(list)));
            }
            return {};
        }
        if (visible() && settings_.seconds && now + FadeMs > expires_) {
            fading_ = true;
            fade(static_cast<float>(expires_ - now) / FadeMs);
        }
        if (!dirty_) return {};
        dirty_ = false;
        if (!history_.empty() && (!settings_.seconds || now < expires_)) mount(pc, false, now);
        return {};
    }
};

/// A passive, non-focusable invitation below the minimap. Dismissing the
/// alert leaves the same encounter available from the multiplayer menu.
class FightAlert {
    FWeakObjectPtr view_, owner_;
    std::uint64_t shown_{}, dismissed_{};
    ULONGLONG until_{}, retry_{};
    bool yes_{}, no_{};

    void hide() {
        if (auto* panel=view_.Get(); usable(panel))
            menu_ui::no_args(panel,L"/Script/UMG.Widget:RemoveFromParent");
        view_=owner_=FWeakObjectPtr{};
    }

    bool mount(UObject* pc, std::uint16_t id) {
        using Color=std::array<float,4>;
        auto* shell=menu_ui::create_shell(pc);
        auto* tree=object_field(shell,L"WidgetTree");
        if (!tree) return false;
        auto* root=menu_ui::make_widget(tree,L"/Script/UMG.CanvasPanel");
        auto* card=menu_ui::make_widget(tree,L"/Script/UMG.CanvasPanel");
        auto* shade=menu_ui::make_widget(tree,L"/Script/UMG.Image");
        if (!root || !card || !shade || !menu_ui::set_root(shell,root)) return false;
        auto* slot=menu_ui::add(root,card);
        if (!slot || !menu_ui::set(slot,L"/Script/UMG.CanvasPanelSlot:SetAnchors",L"InAnchors",
                                   L"StructProperty",Color{1,.39f,1,.39f}) ||
            !menu_ui::set(slot,L"/Script/UMG.CanvasPanelSlot:SetAlignment",L"InAlignment",
                          L"StructProperty",std::array<float,2>{1,0}) ||
            !menu_ui::set(slot,L"/Script/UMG.CanvasPanelSlot:SetPosition",L"InPosition",
                          L"StructProperty",std::array<float,2>{-34,0}) ||
            !menu_ui::set(slot,L"/Script/UMG.CanvasPanelSlot:SetSize",L"InSize",
                          L"StructProperty",std::array<float,2>{366,106})) return false;
        menu_ui::stock_brush(menu_ui::image_brush(shade),
            "/Game/MadeInAbyss/UI/HUD/Textures/SPR_MoneyPlate.SPR_MoneyPlate",{.32f,.4f,.32f,.4f});
        const auto name=id==0 ? L"Downed" : id==1650 ? L"Ozen" : id==1660 ? L"Bondrewd" : id==1670 ? L"Detchuanga" :
                        id==1680 ? L"Tiare" : L"Interference Unit";
        constexpr Color gold{1.f,.87f,.38f,1.f}, white{1.f,.97f,.87f,1.f};
        if (!menu_ui::place(card,shade,0,0,366,106) ||
            !menu_ui::set(shade,L"/Script/UMG.Image:SetColorAndOpacity",L"InColorAndOpacity",
                          L"StructProperty",Color{.015f,.022f,.018f,.9f}) ||
            !menu_ui::place(card,PartyChat::text(tree,name,19,gold),28,14,310,38) ||
            !menu_ui::place(card,PartyChat::text(tree,id ? L"[Y]  Join Fight" : L"Your party is still fighting",15,white),28,56,id ? 151 : 310,33) ||
            (id && !menu_ui::place(card,PartyChat::text(tree,L"[N]  Decline",15,white),205,56,140,33)) ||
            !menu_ui::set(shell,L"/Script/UMG.Widget:SetVisibility",L"InVisibility",L"EnumProperty",std::uint8_t{3}) ||
            !menu_ui::set(shell,L"/Script/UMG.UserWidget:AddToViewport",L"ZOrder",L"IntProperty",std::int32_t{39}))
            return false;
        view_=shell;
        owner_=pc;
        return true;
    }
public:
    static constexpr std::uint64_t Down = 1ull << 56; // Local UI state, outside the ticket space.
    void reset() { hide(); shown_=dismissed_=until_=retry_=0; }
    bool visible() const { return view_.Get()!=nullptr; }
    bool tick(UObject* pc, std::uint64_t offer, ULONGLONG now) {
        if (offer!=shown_ || owner_.Get()!=pc) hide();
        if (!offer || offer==dismissed_ || !pc) { if (visible()) hide(); return false; }
        if (offer!=shown_) { shown_=offer; until_=now+15000; retry_=0; }
        if (offer != Down && now>=until_) { hide(); dismissed_=offer; return false; }
        const bool new_panel=!visible();
        if (new_panel) {
            if (now<retry_) return false;
            retry_=now+750;
            if (!mount(pc,static_cast<std::uint16_t>(offer))) return false;
        }
        if (offer == Down) return false;
        const bool y=(GetAsyncKeyState('Y')&0x8000)!=0, n=(GetAsyncKeyState('N')&0x8000)!=0;
        const bool accept=y && !yes_, decline=n && !no_;
        yes_=y; no_=n;
        if (new_panel || (!accept && !decline)) return false;
        DWORD pid{};
        GetWindowThreadProcessId(GetForegroundWindow(),&pid);
        if (pid!=GetCurrentProcessId() || (GetAsyncKeyState(VK_CONTROL)&0x8000) ||
            (GetAsyncKeyState(VK_MENU)&0x8000)) return false;
        hide();
        dismissed_=offer;
        return accept && !n;
    }
};
