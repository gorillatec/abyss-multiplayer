namespace menu_ui {

/// Stock UMG geometry and projected labels use the same DPI-scaled units.
std::array<float,2> viewport_units(UObject* pc) {
    constexpr std::array<float,2> fallback{1920,1080};
    auto* screen = function(L"/Script/Engine.PlayerController:GetViewportSize", 2, 8);
    auto* scale = function(L"/Script/UMG.WidgetLayoutLibrary:GetViewportScale", 2, 16, true);
    auto* lib = find(L"/Script/UMG.Default__WidgetLayoutLibrary");
    if (!usable(pc) || !screen || !scale || !usable(lib) || scale->GetOuterPrivate() != lib->GetClassPrivate()) return fallback;
    auto* x = scalar(screen, L"SizeX", L"IntProperty", 4, screen->GetParmsSize());
    auto* y = scalar(screen, L"SizeY", L"IntProperty", 4, screen->GetParmsSize());
    auto* context = scalar(scale, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), scale->GetParmsSize());
    auto* value = scalar(scale, L"ReturnValue", L"FloatProperty", 4, scale->GetParmsSize());
    if (!context || !value || !x || !y) return fallback;
    alignas(16) std::array<std::byte, 16> frame{};
    pc->ProcessEvent(screen, frame.data());
    const int width = *x->ContainerPtrToValuePtr<int>(frame.data());
    const int height = *y->ContainerPtrToValuePtr<int>(frame.data());
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = pc;
    lib->ProcessEvent(scale, frame.data());
    const auto dpi = *value->ContainerPtrToValuePtr<float>(frame.data());
    if (width <= 0 || height <= 0 || !(dpi > 0) || !std::isfinite(dpi)) return fallback;
    return {width / dpi, height / dpi};
}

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

/// Reads the live UMG children in layout order, including spacers and collapsed rows.
UObject* child_at(UObject* panel, int index) {
    if (!usable(panel)) return nullptr;
    auto* call = function(L"/Script/UMG.PanelWidget:GetChildAt", 2, 16);
    const auto size = call ? call->GetParmsSize() : 0;
    auto* arg = call ? scalar(call, L"Index", L"IntProperty", sizeof(int), size) : nullptr;
    auto* result = call ? scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size) : nullptr;
    if (!arg || !result) return nullptr;
    alignas(16) std::array<std::byte, 16> frame{};
    *arg->ContainerPtrToValuePtr<int>(frame.data()) = index;
    panel->ProcessEvent(call, frame.data());
    return *result->ContainerPtrToValuePtr<UObject*>(frame.data());
}

/// Keep the original plates in their native action arrays. Only their vertical box order changes.
template<std::size_t N>
bool prepend_choice(UObject* box, UObject* row, const wchar_t* plate_class, bool system, float gap,
                    std::array<FWeakObjectPtr, N>& plates) {
    const int first = system ? 1 : 0; // The pause list starts with a decorative spacer.
    std::array<UObject*, 2 * N - 1> children{};
    if ((system && !is_a(child_at(box, 0), L"/Script/UMG.Spacer")) ||
        child_at(box, first + static_cast<int>(children.size()))) return false;
    for (std::size_t i = 0; i < children.size(); ++i) {
        auto* child = child_at(box, first + static_cast<int>(i));
        if (!is_a(child, i % 2 ? L"/Script/UMG.Spacer" : plate_class)) return false;
        children[i] = child;
        if (i % 2 == 0) plates[i / 2] = child;
    }

    // Stock plates have separate spacers. Centering our padded pause row shifts it up by half the gap.
    const auto align = [system](UObject* slot, std::uint8_t vertical) {
        return slot && (!system ||
            (set(slot, L"/Script/UMG.VerticalBoxSlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                 L"ByteProperty", std::uint8_t{2}) &&
             set(slot, L"/Script/UMG.VerticalBoxSlot:SetVerticalAlignment", L"InVerticalAlignment",
                 L"ByteProperty", vertical)));
    };
    auto* slot = add(box, row);
    if (!align(slot, 1) || !set(slot, L"/Script/UMG.VerticalBoxSlot:SetPadding", L"InPadding",
                             L"StructProperty", std::array<float, 4>{0, 0, 0, gap})) return false;
    // UE4.25 AddChild reparents the existing child at the end, retaining the widget and its bindings.
    for (std::size_t i = 0; i < children.size(); ++i) {
        auto* moved = add(box, children[i]);
        if (!moved || (i % 2 == 0 && !align(moved, 2))) return false;
    }
    return true;
}

/// Reads the game's logical list size or index after it filters unavailable actions.
int cursor_value(UObject* cursor, const wchar_t* path) {
    auto* call = function(path, 1, sizeof(int));
    if (!cursor || !call || !scalar(call, L"ReturnValue", L"IntProperty", sizeof(int), call->GetParmsSize())) return -1;
    int value{};
    cursor->ProcessEvent(call, &value);
    return value;
}

/// Mouse hover can leave the native cursor anywhere. Move both it and the visible focus together.
bool focus_choice(UObject* cursor, UObject* panel, int index) {
    auto* move = function(L"/Script/MadeInAbyss.ListCursor:SetListIndex", 2, 8);
    auto* focus = panel ? panel->GetFunctionByNameInChain(L"SetListFocus") : nullptr;
    if (!cursor || !move || !usable(focus) || focus->GetNumParms() != 2 || focus->GetParmsSize() > 8) return false;
    auto* target = scalar(move, L"Index", L"IntProperty", sizeof(int), move->GetParmsSize());
    auto* visual = scalar(focus, L"Index", L"IntProperty", sizeof(int), focus->GetParmsSize());
    if (!target || !visual || !scalar(focus, L"Dummy", L"BoolProperty", 1, focus->GetParmsSize())) return false;
    alignas(8) std::array<std::byte, 8> frame{};
    *target->ContainerPtrToValuePtr<int>(frame.data()) = index;
    cursor->ProcessEvent(move, frame.data());
    if (cursor_value(cursor, L"/Script/MadeInAbyss.ListCursor:GetListIndex") != index) return false;
    frame.fill(std::byte{});
    *visual->ContainerPtrToValuePtr<int>(frame.data()) = index;
    panel->ProcessEvent(focus, frame.data());
    return true;
}

/// Match the small shadow behind the white captions used over the Orth illustration.
void shadow(UObject* label) {
    set(label, L"/Script/UMG.TextBlock:SetShadowColorAndOpacity", L"InShadowColorAndOpacity",
        L"StructProperty", std::array<float, 4>{.01f, .008f, .005f, .8f});
    set(label, L"/Script/UMG.TextBlock:SetShadowOffset", L"InShadowOffset", L"StructProperty",
        std::array<float, 2>{1, 1});
}

/// The stage selector and the title draw their artwork at a fixed authored size.
UObject* scale_to(UObject* tree, UObject* child, float w, float h, bool cover = false) {
    auto* scale = make_widget(tree, L"/Script/UMG.ScaleBox");
    auto* size = make_widget(tree, L"/Script/UMG.SizeBox");
    if (!add(scale, size) || !add(size, child) ||
        !set(size, L"/Script/UMG.SizeBox:SetWidthOverride", L"InWidthOverride", L"FloatProperty", w) ||
        !set(size, L"/Script/UMG.SizeBox:SetHeightOverride", L"InHeightOverride", L"FloatProperty", h) ||
        !set(scale, L"/Script/UMG.ScaleBox:SetStretch", L"InStretch", L"ByteProperty",
             static_cast<std::uint8_t>(cover ? 5 : 2))) return nullptr;
    return scale;
}

/// Keep the shield behind the stock art so it still catches clicks in the side margins.
bool mount_server_screen(UObject* shell, UObject* tree, UObject* page, UObject* city, UObject* paper, bool embedded) {
    if (!input_flag(shell, L"bIsFocusable", true)) return false;
    input_flag(shell, L"bCallKeyDownByInputMouseButton", false);
    if (embedded) return set_root(shell, page);
    auto* layers = make_widget(tree, L"/Script/UMG.Overlay");
    auto* shade = make_widget(tree, L"/Script/UMG.Button");
    if (!input_flag(shade, L"IsFocusable", false) ||
        !set(shade, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor",
             L"StructProperty", std::array<float, 4>{.031896f, .031896f, .031896f, 1})) return false;
    if (!page) return false;
    for (auto* child : {shade, city, paper, page}) {
        if (!child) continue;
        auto* slot = add(layers, child);
        if (!set(slot, L"/Script/UMG.OverlaySlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                 L"ByteProperty", std::uint8_t{0}) ||
            !set(slot, L"/Script/UMG.OverlaySlot:SetVerticalAlignment", L"InVerticalAlignment",
                 L"ByteProperty", std::uint8_t{0})) return false;
    }
    return set_root(shell, layers);
}

/// Dispatches an existing parameterless UMG function.
void no_args(UObject* receiver, const wchar_t* path) {
    auto* method = function(path, 0, 0);
    if (usable(receiver) && method) receiver->ProcessEvent(method, nullptr);
}

/// Sets a single native UMG text field.
bool set_text(UObject* widget, const wchar_t* path, const wchar_t* parameter, const std::wstring& label) {
    return send_text(widget, function(path, 1, 32), parameter, label.c_str());
}

/// Read only the actual local edit control, with an initialized FText return value.
std::wstring entry_text(UObject* entry) {
    auto* get = function(L"/Script/UMG.EditableTextBox:GetText", 1, 32);
    auto* text = text_parameter(get, L"ReturnValue");
    if (!usable(entry) || !text) return {};
    alignas(16) std::array<std::byte, 32> frame{};
    text->InitializeValue_InContainer(frame.data());
    entry->ProcessEvent(get, frame.data());
    auto label = text->ContainerPtrToValuePtr<FText>(frame.data())->ToString();
    text->DestroyValue_InContainer(frame.data());
    return label;
}

std::wstring name_text(UObject* entry) {
    auto label = entry_text(entry);
    if (label.size() > 32) {
        label.resize(32);
        if (label.back() >= 0xd800 && label.back() <= 0xdbff) label.pop_back();
    }
    return label;
}

bool place(UObject* panel, UObject* child, float x, float y, float w, float h) {
    auto* slot = add(panel, child);
    return set(slot, L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition",
               L"StructProperty", std::array<float, 2>{x, y}) &&
           set(slot, L"/Script/UMG.CanvasPanelSlot:SetSize", L"InSize",
               L"StructProperty", std::array<float, 2>{w, h});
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
    return native_bool(button, path);
}

/// Cooked InOut tracks bind named stock plates. The extra choice follows the first plate's actual
/// animation, including reverse playback, without starting another menu or firing its delegates.
struct PlateMotion {
    FWeakObjectPtr source, target;
    FProperty *opacity{}, *transform{}, *scale{}; ///< Resolved once on the native UWidget schema.
    std::array<float, 2> last_scale{1.f, 1.f};
    float last_opacity{1.f};

    void bind(UObject* stock, UObject* added) {
        if (!usable(stock) || !usable(added)) return;
        const auto size = stock->GetClassPrivate()->GetPropertiesSize();
        const auto motion = struct_storage(stock, stock, size, L"RenderTransform", L"/Script/UMG.WidgetTransform");
        if (!motion.type) return;
        const auto axes = struct_storage(motion.type, motion.data, motion.type->GetStructureSize(),
                                         L"Scale", L"/Script/CoreUObject.Vector2D");
        opacity = scalar(stock, L"RenderOpacity", L"FloatProperty", sizeof(float), size);
        if (!opacity || !axes.type || axes.type->GetStructureSize() != sizeof(last_scale)) return;
        transform = motion.field;
        scale = axes.field;
        source = stock;
        target = added;
        update();
    }

    /// No reflected calls on settled frames. The stock panel also supplies the parent fade.
    void update() {
        auto* from = source.Get();
        auto* to = target.Get();
        if (!from || !to) return;
        const auto alpha = *opacity->ContainerPtrToValuePtr<float>(from);
        auto* pose = transform->ContainerPtrToValuePtr<void>(from);
        const auto axes = *scale->ContainerPtrToValuePtr<std::array<float, 2>>(pose);
        if (alpha != last_opacity) {
            last_opacity = alpha;
            set(to, L"/Script/UMG.Widget:SetRenderOpacity", L"InOpacity", L"FloatProperty", alpha);
        }
        if (axes != last_scale) {
            last_scale = axes;
            set(to, L"/Script/UMG.Widget:SetRenderScale", L"Scale", L"StructProperty", axes);
        }
    }
};

} // namespace menu_ui

/// Owns one visible page and, when needed, one modal in the stock widget tree.
class MultiplayerMenu {
    using Color = std::array<float, 4>;
    using View = std::shared_ptr<const MenuView>;
    static constexpr Color Ink{.084376f, .057805f, .05448f, 1};
    static constexpr Color Ivory{1, .96f, .82f, 1};
    static constexpr Color Accent{.83f, .98f, .35f, 1};
    static constexpr float Width = 1080, Height = 660;
    static constexpr float Left = 90, Right = Width - Left, Body = Right - Left;
    static constexpr float RowHeight = 54, Pitch = 62;
    static constexpr std::size_t ListRows = 6;

    enum class Page { home, load, create, options, checkpoints, server_options, bans, chat };
    enum class Control {
        join, join_public, refresh_public, show_load, show_new, show_options, close, back,
        new_visibility, new_server, pick_server, start_server, server_options, server_visibility,
        server_pvp, duplicate_server, delete_server, invite, show_checkpoints, pick_slot, new_slot,
        save, load, duplicate, delete_slot, pick_player, teleport, teleport_to_player, teleport_all,
        heal, kick, ban, grant_admin, revoke_admin,
        leave, banned_list, unban, pvp, carry_dead, festive_hats, cancel, confirm,
        chat_settings, chat_display, chat_transparency, chat_delay, join_fight
    };
    enum class Style { normal, travel, amber, danger, list };

    /// Commands carry stable lobby, player or save IDs across a Steam refresh.
    struct Choice {
        Control control{};
        std::uint64_t id{};
    };

    /// Native pointers belong to the currently mounted page or dialog.
    struct Button {
        Control control{};
        std::uint64_t id{};
        bool enabled{};
        UObject* content{}; ///< Text label for an action, canvas for a list row.
        Style style{};
        bool popup{};
        float x{}, y{}; ///< Center in the current panel, before scroll translation.
    };

    /// Animate a mounted UMG layer on real time, even when the stock pause screen stops world ticks.
    struct Fade {
        ULONGLONG last{};
        float progress{1.f}; ///< Normalized timeline position, retained when reversing an unfinished fade.
        bool moving{}, exiting{};

        static void paint(UObject* widget, float opacity) {
            menu_ui::set(widget, L"/Script/UMG.Widget:SetRenderOpacity", L"InOpacity", L"FloatProperty", opacity);
        }

        void enter(UObject* widget) {
            *this = {game_time_ms(), 0.f, true, false};
            paint(widget, 0.f);
        }

        void leave() {
            if (exiting) return;
            last = game_time_ms();
            moving = exiting = true;
        }

        float eased() const { return progress * progress * (3.f - 2.f * progress); }

        /// InOut uses flat endpoint tangents. The stock Yes/No opacity track is linear.
        bool advance(UObject* widget, float duration, bool linear = false) {
            if (!moving) return false;
            const auto now = game_time_ms();
            const auto dt = static_cast<float>(now - last) / duration;
            last = now;
            progress = std::clamp(progress + (exiting ? -dt : dt), 0.f, 1.f);
            paint(widget, linear ? progress : eased());
            moving = exiting ? progress > 0.f : progress < 1.f;
            return exiting && !moving;
        }
    };

public:
    /// Releases all Slate controls together, including references to old list rows.
    void close(bool discard_commands = true, bool restore_controls = true) {
        auto* shell = shell_.Get();
        auto* controller = controller_.Get();
        const bool release_input = owns_input_;
        const bool cursor = previous_cursor_;
        auto commands = discard_commands ? std::vector<MenuCommand>{} : take_commands();
        *this = MultiplayerMenu{};
        commands_ = std::move(commands);
        menu_ui::no_args(shell, L"/Script/UMG.Widget:RemoveFromParent");
        if (restore_controls && usable(controller)) {
            if (release_input) menu_ui::set_input_mode(controller, nullptr, false);
            menu_ui::set_cursor_visible(controller, cursor);
        }
    }

    // Travel can remove a viewport widget without delivering our close action.
    // Embedded Settings pages never take ownership of the controller input mode.
    bool detached() const {
        if (!owns_input_) return false;
        auto* widget = shell_.Get();
        return !usable(widget) || !usable(controller_.Get()) ||
               checked_native_bool(widget, L"/Script/UMG.UserWidget:IsInViewport") == false;
    }

    // A replacement stock screen may already own this same controller.
    void close_external(bool stock_screen) {
        auto* pc = controller_.Get();
        const bool gameplay = !stock_screen && usable(pc) && locally_controlled(pc) &&
            !stock_menu_flag(pc, L"bOpenedSystemMenu") && !stock_menu_flag(pc, L"bShowedMenu") &&
            !stock_menu_flag(pc, L"bIsChgMapBusy") && !stock_menu_flag(pc, L"bIsEventPlay");
        close(true, gameplay);
    }

    bool visible() const { return shell_.Get() && controller_.Get(); }
    UObject* shell() const { return shell_.Get(); }
    bool editing() const {
        return entry_ && !popup_ && (menu_ui::button_state(entry_, L"/Script/UMG.Widget:HasKeyboardFocus") ||
            menu_ui::button_state(entry_, L"/Script/UMG.Widget:HasFocusedDescendants"));
    }

    /// Consume one stock input on the next tick, outside the engine's key dispatch.
    void key(std::uint8_t direction, std::uint8_t button) {
        if (painting_ || leaving() || click_ || direction_ || back_requested_) return;
        keyboard_pointer_ = menu_ui::pointer_position(controller_.Get());
        if (direction) direction_ = direction;
        else if (button == 2) back_requested_ = true;
        else if (button == 1) {
            if (editing()) { focus(page_focus_); return; }
            const auto item = buttons_.find(cursor_);
            if (item != buttons_.end() && item->second.enabled && item->second.popup == (popup_ != nullptr))
                click_ = Choice{item->second.control, item->second.id};
        }
    }
    bool on_landing_page() const { return visible() && page_ == Page::home && view_ && !view_->connected; }
    bool take_settings_exit() { return std::exchange(exit_settings_, false); }
    std::vector<MenuCommand> take_commands() { return std::exchange(commands_, {}); }

    /// The Settings tab owns input while displaying the same host controls.
    bool open_in_options(UObject* controller, UObject* panel, const View& view) {
        if (shell_.Get()) close();
        return open(controller, panel, view);
    }

    /// ProcessEvent callbacks enqueue a choice. Only the game-thread tick changes the tree.
    void button_event(UObject* object, UFunction* method) {
        if (painting_ || leaving() || !shell_.Get()) return;
        const auto found = buttons_.find(object);
        if (found == buttons_.end()) return;
        const auto& item = found->second;
        if (!item.enabled || item.popup != (popup_ != nullptr)) return;
        if (method == menu_ui::click_method()) {
            keyboard_pointer_.reset();
            if (!click_) click_ = Choice{item.control, item.id};
        } else if (method == menu_ui::highlight_method() && !editing()) {
            if (menu_ui::button_state(object, L"/Script/UMG.Widget:IsHovered")) {
                // Scrolling and page rebuilds can move a new row under a stationary pointer.
                if (keyboard_pointer_ && keyboard_pointer_ == menu_ui::pointer_position(controller_.Get())) return;
                keyboard_pointer_.reset();
                hover_ = object;
            }
        }
    }

    /// Steam publishes immutable snapshots. Unchanged frames never rebuild widgets.
    void tick(UObject* controller, bool toggle, bool close_requested, bool escape,
              const View& view, void (*log)(const char*), bool from_pause = false) {
        if (!view || painting_) return;
        if (shell_.Get() && controller_.Get() != controller) close();
        if (close_requested) { // Travel and teardown must release references immediately.
            close(false);
            return;
        }
        if (!visible()) {
            if (!toggle || stock_menu_flag(controller, L"bIsEventPlay") ||
                (!from_pause && (stock_menu_flag(controller, L"bShowedMenu") ||
                                  stock_menu_flag(controller, L"bOpenedSystemMenu")))) return;
            if (!open(controller, nullptr, view)) {
                if (log) log("Could not build the server menu.");
            } else if (log) log("Opened the multiplayer server menu.");
            return;
        }
        try {
            if (toggle) shell_fade_.leave();
            if (animate()) return;
            const auto choice = std::exchange(click_, std::nullopt);
            const auto direction = std::exchange(direction_, std::uint8_t{});
            const auto cancel = std::exchange(back_requested_, false);
            if (on_landing_page() && (choice || direction || hover_)) home_navigated_ = true;
            if (view_ != view && (!popup_ || deferred_ != view)) sync(view);
            if (!visible() || leaving()) return;
            auto* hovered = std::exchange(hover_, nullptr);
            if (escape || cancel) {
                play_menu_sound(1);
                back();
            } else if (choice && enabled(*choice)) {
                const auto op = choice->control;
                play_menu_sound(op == Control::back || op == Control::cancel || op == Control::close ? 1 : 0);
                activate(*choice);
            } else if (direction) move_cursor(direction);
            else if (hovered && cursor_ != hovered && buttons_.contains(hovered)) {
                focus(hovered);
                play_menu_sound(2);
            }
            if (!visible()) return;
            if (stars_[0]) shimmer();
        } catch (...) {
            close(false);
            if (log) log("Closed the server menu after a widget update failed.");
        }
    }

private:
    /// Publishes a command once. Steam and the host verify permission again before acting.
    void send(MenuAction action, std::uint64_t id = 0, std::wstring name = {}) {
        if (commands_.size() >= 8) return;
        commands_.push_back({action, id, std::move(name)});
        if (action == MenuAction::accept_invite || action == MenuAction::join_public) joining_ = true;
    }

    /// A removed row or a disabled operation can never consume the previous frame's click.
    bool enabled(Choice choice) const {
        for (const auto& [widget, item] : buttons_) {
            if (item.control == choice.control && item.id == choice.id &&
                item.enabled && item.popup == (popup_ != nullptr)) return true;
        }
        return false;
    }

    UObject* create(const wchar_t* type) { return menu_ui::make_widget(tree_, type); }

    /// Layout coordinates are scaled as a single unit at all viewport resolutions.
    bool place(UObject* panel, UObject* child, float x, float y, float w, float h) {
        return menu_ui::place(panel, child, x, y, w, h);
    }

    static bool caption(UObject* label, const std::wstring& value) {
        return menu_ui::set_text(label, L"/Script/UMG.TextBlock:SetText", L"InText", value);
    }

    /// Use the game's System typeface with clipped, independently aligned columns.
    UObject* label(const std::wstring& value, int size, Color color = Ivory, std::uint8_t align = 0) {
        auto* text = create(L"/Script/UMG.TextBlock");
        if (!text || !menu_ui::set_font(text, size) || !menu_ui::ink(text, color) || !caption(text, value)) return nullptr;
        menu_ui::set(text, L"/Script/UMG.Widget:SetClipping", L"InClipping", L"EnumProperty", std::uint8_t{1});
        if (align) menu_ui::set(text, L"/Script/UMG.TextLayoutWidget:SetJustification", L"InJustification",
                                L"ByteProperty", align);
        return text;
    }

    /// Keep player and server names inside their own column without shrinking the role or population.
    UObject* fitted_name(const std::wstring& name, int size, bool center = false) {
        auto* text = label(name, size, Ink, center ? 1 : 0);
        auto* box = create(L"/Script/UMG.ScaleBox");
        auto* slot = menu_ui::add(box, text);
        if (!slot || !menu_ui::set(box, L"/Script/UMG.ScaleBox:SetStretchDirection", L"InStretchDirection",
                                   L"ByteProperty", std::uint8_t{1})) return text;
        menu_ui::set(slot, L"/Script/UMG.ScaleBoxSlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                     L"ByteProperty", static_cast<std::uint8_t>(center ? 2 : 1));
        menu_ui::set(slot, L"/Script/UMG.ScaleBoxSlot:SetVerticalAlignment", L"InVerticalAlignment",
                     L"ByteProperty", std::uint8_t{2});
        return box;
    }

    /// Draws the popup shade with one native solid brush.
    void fill(UObject* panel, float x, float y, float w, float h, Color tint) {
        auto* image = create(L"/Script/UMG.Image");
        if (menu_ui::set(image, L"/Script/UMG.Image:SetColorAndOpacity", L"InColorAndOpacity",
                         L"StructProperty", tint)) place(panel, image, x, y, w, h);
    }

    bool parchment(UObject* panel, float x, float y, float w, float h) {
        auto* paper = create(L"/Script/UMG.Image");
        return paper && menu_ui::set_parchment(paper) && place(panel, paper, x, y, w, h);
    }

    /// Keep each warning color consistent between the action list and its confirmation.
    static Style action_style(Control control) {
        if (control == Control::delete_server || control == Control::delete_slot || control == Control::ban)
            return Style::danger;
        return control == Control::kick ? Style::amber : Style::normal;
    }

    /// Keep status text and ornaments off the pointer path.
    UObject* art(UObject* panel, const char* sprite, float x, float y, float w, float h, Color tint = {1,1,1,1}) {
        auto* image = create(L"/Script/UMG.Image");
        if (!menu_ui::stock_brush(menu_ui::image_brush(image), sprite, {}, false) ||
            !place(panel, image, x, y, w, h)) return nullptr;
        menu_ui::set(image, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", std::uint8_t{3});
        menu_ui::set(image, L"/Script/UMG.Image:SetColorAndOpacity", L"InColorAndOpacity", L"StructProperty", tint);
        return image;
    }

    void title(const std::wstring& name) {
        constexpr auto plate = "/Game/MadeInAbyss/UI/Common/Textures/SPR_StageSelectTitle.SPR_StageSelectTitle";
        art(page_panel_, plate, -47, 4, 348, 120);
        auto* text = label(name, 21, Ivory, 1);
        menu_ui::shadow(text);
        place(page_panel_, text, -36, 63, 308, 43);
    }

    void highlight(UObject* widget, Style style, bool selected) const {
        Color color{1, 1, 1, 1};
        if (style == Style::list) {
            if (page_ == Page::home && menu_ui::set_choice_style(widget, selected)) {
                if (!selected) color[3] = .40f;
            } else menu_ui::set_slot_style(widget, selected);
        } else {
            menu_ui::set_command_style(widget, selected);
            if (style == Style::danger) color = {1, .28f, .32f, 1};
            if (style == Style::amber) color = {1, .7f, .42f, 1};
        }
        menu_ui::set(widget, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor", L"StructProperty", color);
    }

    /// Reuse Orth's animated flowers and focus state without attaching a second input controller.
    static bool stage_focus(UObject* plate, bool selected) {
        auto* call = usable(plate) ? plate->GetFunctionByNameInChain(L"SetPanelFocus") : nullptr;
        if (!usable(call) || call->GetNumParms() != 1 || call->GetParmsSize() != 1 ||
            !scalar(call, L"bFlag", L"BoolProperty", 1, 1)) return false;
        std::uint8_t value = selected;
        plate->ProcessEvent(call, &value);
        return true;
    }

    /// Each button has one native binding. Decorative children never own the click.
    UObject* button(Control control, const std::wstring& name, bool allowed = true,
                    std::uint64_t id = 0, Style style = Style::normal, UObject* content = nullptr) {
        auto* widget = create(L"/Script/UMG.Button");
        if (!menu_ui::input_flag(widget, L"IsFocusable", false)) return nullptr;
        UObject* stage{};
        if (style == Style::travel) {
            constexpr auto type = L"/Game/MadeInAbyss/UI/Common/WBP_SelectPlate.WBP_SelectPlate_C";
            auto* plate = load_stock_class(type) ? menu_ui::create_shell(controller_.Get(), type) : nullptr;
            auto* rename = plate ? plate->GetFunctionByNameInChain(L"SetText") : nullptr;
            if (usable(rename) && rename->GetNumParms() == 1 &&
                menu_ui::send_text(plate, rename, L"Text", name.c_str()) && stage_focus(plate, false)) {
                content = menu_ui::scale_to(tree_, plate, 402, 98);
                if (content) stage = plate;
                if (content) {
                    menu_ui::set(content, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", std::uint8_t{3});
                    menu_ui::set(widget, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor", L"StructProperty", Color{});
                }
            }
            if (!content) style = Style::normal;
        }
        auto* text = content ? nullptr : label(name, 15, Ivory, 1);
        auto* slot = menu_ui::add(widget, content ? content : text);
        if (!slot) return nullptr;
        if (style != Style::travel) highlight(widget, style, false);
        if (text) menu_ui::shadow(text);
        menu_ui::set_button_padding(slot, content ? Color{} : Color{12, 1, 12, 1});
        menu_ui::set(slot, L"/Script/UMG.ButtonSlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                     L"ByteProperty", std::uint8_t{0});
        menu_ui::set(slot, L"/Script/UMG.ButtonSlot:SetVerticalAlignment", L"InVerticalAlignment",
                     L"ByteProperty", static_cast<std::uint8_t>(content ? 0 : 2));
        if (!allowed) menu_ui::enable(widget, false);
        if (!menu_ui::bind_button_signal(widget, L"OnClicked", menu_ui::click_method())) return nullptr;
        if (allowed) menu_ui::bind_button_signal(widget, L"OnHovered", menu_ui::highlight_method());
        buttons_.emplace(widget, Button{control, id, allowed, stage ? stage : content ? content : text, style, popup_ != nullptr});
        if (allowed && !default_focus_) default_focus_ = widget;
        return widget;
    }

    /// Styles and places one menu action. Long captions have the full width of their column.
    UObject* action(Control control, const std::wstring& name, float x, float y, float width,
                    bool allowed = true, Style style = Style::normal, std::uint64_t id = 0) {
        auto* widget = button(control, name, allowed, id, style);
        const float height = style == Style::travel ? 66.f : 48.f;
        if (!place(popup_ ? popup_ : page_panel_, widget, x, y, width, height)) return nullptr;
        auto& item = buttons_.at(widget);
        item.x = x + width / 2;
        item.y = y + height / 2;
        return widget;
    }

    /// One native scroll box per visible page, with no fixed limit on the number of saves.
    void begin_list(float x, float top, float width, std::size_t rows, std::size_t visible = ListRows) {
        list_ = create(L"/Script/UMG.ScrollBox");
        menu_ui::set_list_scrolling(list_, rows > visible);
        place(page_panel_, list_, x, top, width, Pitch * static_cast<float>(visible));
        list_width_ = width - 24;
        list_top_ = top;
        list_right_ = x + width - 24;
    }

    /// Server names, counts, PvP and play time each have their own bounded text area.
    void row(Control control, std::uint64_t id, const std::wstring& name, const std::wstring& detail,
             bool allowed = true, bool party_icon = false, bool pvp = false) {
        auto* content = create(L"/Script/UMG.CanvasPanel");
        const float end = list_width_ - 36;
        const float detail_width = party_icon ? 83.f : 174.f;
        const auto title_width = end - detail_width - (party_icon ? 145.f : 44.f);
        const float y = page_ == Page::home ? 12.f : 14.f;
        place(content, fitted_name(name, 16), 34, y, title_width, 32);
        place(content, label(detail, party_icon ? 14 : 15, Ink, 2), end - detail_width, y + 1, detail_width, 31);
        if (party_icon) {
            place(content, label(pvp ? L"PvP on" : L"PvP off", 13, Ink, 1), end - 186, 15, 68, 27);
            auto* icon = create(L"/Script/UMG.Image");
            if (menu_ui::set_player_icon(icon)) place(content, icon, end - 108, 17, 21, 18);
        }
        menu_ui::set(content, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", std::uint8_t{3});
        auto* item = button(control, name, allowed, id, Style::list, content);
        auto* size = create(L"/Script/UMG.SizeBox");
        if (!item || !menu_ui::add(size, item)) return;
        menu_ui::set(size, L"/Script/UMG.SizeBox:SetHeightOverride", L"InHeightOverride", L"FloatProperty", RowHeight);
        menu_ui::set(menu_ui::add(list_, size), L"/Script/UMG.ScrollBoxSlot:SetPadding", L"InPadding",
                     L"StructProperty", Color{0, 0, 8, Pitch - RowHeight});
        menu_ui::set_text(item, L"/Script/UMG.Widget:SetToolTipText", L"InToolTipText", name);
        if (!first_row_ && allowed) first_row_ = item;
        auto& data = buttons_.at(item);
        data.x = list_right_ - list_width_ / 2;
        data.y = list_top_ + Pitch * static_cast<float>(rows_.size()) + RowHeight / 2;
        rows_.push_back(item);
    }

    /// A single editor is mounted only on pages that take a name.
    void editor(const wchar_t* hint, float x, float y, float width) {
        entry_ = create(L"/Script/UMG.EditableTextBox");
        if (!entry_) return;
        menu_ui::set_font(entry_, 16);
        menu_ui::style_editor(entry_);
        menu_ui::set_text(entry_, L"/Script/UMG.EditableTextBox:SetHintText", L"InText", hint);
        if (!draft_.empty()) menu_ui::set_text(entry_, L"/Script/UMG.EditableTextBox:SetText", L"InText", draft_);
        place(page_panel_, entry_, x, y, width, 48);
    }

    /// Delegates can summon and moderate ordinary guests. Only the host can manage other admins.
    bool can_moderate(const MenuPlayer& player) const {
        return player.manageable && !player.local && !player.host && (view_->hosting || (view_->admin && !player.admin));
    }

    /// WBP_StageSelectOrth places its destination column on the left, leaving the city visible.
    void home() {
        const auto& state = *view_;
        title(L"Multiplayer");
        auto rail = [&](Control control, const wchar_t* name, int index, bool allowed = true, PeerId lobby = 0) {
            return action(control, name, 5, 158 + 73.f * static_cast<float>(index), 268, allowed, Style::travel, lobby);
        };
        const auto count = state.connected ? state.players.size() : state.public_lobbies.size();
        const bool empty = !state.connected && !count;
        const auto visible = std::clamp<std::size_t>(count, 2, 5);
        const float height = empty ? 278.f : 200.f + Pitch * static_cast<float>(visible);
        const float top = (Height - height) / 2;
        constexpr float x = 526, width = 548;
        parchment(page_panel_, x, top, width, height);
        place(page_panel_, label(state.connected ? L"Players" : L"Public Servers", 20, Ink, 1),
              x + 80, top + 28, width - 160, 40);
        art(page_panel_, "/Game/MadeInAbyss/UI/HUD/Textures/SPR_FastTravelLine.SPR_FastTravelLine",
            x + 48, top + 73, width - 96, 6, Ink);
        if (state.connected) {
            if (state.hosting) {
                rail(Control::invite, L"Invite Friends", 0, state.can_invite);
                rail(Control::show_checkpoints, L"Checkpoints", 1, state.host_world_ready);
                rail(Control::show_options, L"Options", 2);
            } else {
                if (state.fight) rail(Control::join_fight, L"Join Fight", 0, state.party_ready, state.fight);
                rail(Control::show_options, L"Options", state.admin ? 1 : 2);
                if (state.admin) {
                    const bool eligible = std::ranges::any_of(state.players, [this](const auto& p) { return can_moderate(p); });
                    rail(Control::teleport_all, L"Teleport Everyone", 2, state.party_ready && eligible);
                }
            }
            rail(Control::leave, L"Leave Lobby", 3);
            rail(Control::close, L"Back", 4);
            place(page_panel_, fitted_name(state.server_name, 15), x + 36, top + 91, 365, 32);
            place(page_panel_, label(std::to_wstring(count) + L" / " + std::to_wstring(MaxPlayers),
                                      15, Ink, 2), x + 403, top + 91, 107, 32);
            begin_list(x + 23, top + 130, width - 39, count, visible);
            for (const auto& player : state.players) {
                const auto role = player.host ? (player.local ? L"Host \u00B7 You" : L"Host") :
                                  player.admin ? (player.local ? L"Admin \u00B7 You" : L"Admin") : player.local ? L"You" : L"";
                const bool ready = state.hosting ? state.host_world_ready : state.admin && state.party_ready;
                row(Control::pick_player, player.id, player.name, role, ready && (player.manageable || player.host || player.local));
            }
            return;
        }

        const bool invite = state.pending_invite && !state.joining_public;
        const bool joinable = can_join(state);
        rail(Control::join, invite ? L"Join Invite" : L"Join", 0, invite || joinable, invite ? state.pending_invite : 0);
        rail(Control::show_load, L"Load Server", 1);
        rail(Control::show_new, L"New Server", 2, state.can_create);
        rail(Control::show_options, L"Options", 3);
        rail(Control::close, L"Back", 4);
        refresh_ = action(Control::refresh_public, L"Refresh", x + 184, top + height - 75, 189, state.can_browse_public);
        if (invite) {
            for (std::size_t i = 0; i < stars_.size(); ++i) {
                auto* star = create(L"/Script/UMG.Image");
                if (menu_ui::set_invite_star(star) && place(page_panel_, star, i ? 230.f : 33.f, 184, 16, 16)) {
                    menu_ui::set(star, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", std::uint8_t{3});
                    stars_[i] = star;
                }
            }
        }
        if (!empty) {
            begin_list(x + 23, top + 92, width - 39, count, visible);
            for (const auto& lobby : state.public_lobbies) {
                const auto population = std::to_wstring(lobby.players) + L" / " + std::to_wstring(lobby.capacity);
                row(Control::join_public, lobby.id, lobby.name.empty() ? L"Unnamed server" : lobby.name,
                    population, joinable, true, lobby.pvp);
            }
        }
        status_ = label(L"", empty ? 16 : 13, Ink, 1);
        place(page_panel_, status_, x + 26, top + (empty ? 122.f : height - 107), width - 52, 36);
        browser_status();
    }

    /// A cached lobby becomes selectable as soon as Steam starts or completes a search.
    static bool can_join(const MenuView& view) {
        return !view.connected && !view.joining_public && view.can_browse_public && !view.public_lobbies.empty() &&
               (view.public_search == PublicLobbySearch::ready || view.public_search == PublicLobbySearch::searching);
    }

    /// Keep status changes independent from the rows while Steam refreshes the same results.
    void browser_status() {
        if (!status_) return;
        const bool searching = view_->public_search == PublicLobbySearch::searching;
        const wchar_t* text = L"";
        if (view_->joining_public) text = L"Joining server\u2026";
        else if (!view_->can_browse_public) text = L"Waiting for Steam\u2026";
        else if (view_->public_join_failed) text = L"Could not join. Refresh and try again.";
        else if (view_->public_search == PublicLobbySearch::failed) text = L"Search failed. Try Refresh.";
        else if (view_->public_lobbies.empty())
            text = view_->public_search == PublicLobbySearch::ready ? L"No public servers found" : L"Searching Steam\u2026";
        caption(status_, text);
        set_enabled(refresh_, view_->can_browse_public && !searching && !view_->joining_public);
    }

    /// One heading and a predictable Back button on every secondary page.
    void header(const std::wstring& name) {
        if (embedded_) place(page_panel_, label(name, 22), Left, 62, 690, 48);
        else title(name);
        back_button_ = action(embedded_ && page_ == Page::options ? Control::close : Control::back,
                              embedded_ && page_ == Page::options ? L"Close" : L"Back", 814, 58, 176);
        default_focus_ = nullptr; // Prefer the first enabled content action. The header is the fallback.
    }

    void load_servers() {
        header(L"Load Server");
        const auto& worlds = view_->server_list();
        if (worlds.empty()) {
            place(page_panel_, label(L"No saved servers yet", 20, Ivory, 1), Left, 269, Body, 43);
            action(Control::show_new, L"New Server", 402, 342, 276, view_->can_create);
            return;
        }
        place(page_panel_, label(L"Server", 16), 124, 148, 432, 34);
        place(page_panel_, label(L"Time played", 16, Ivory, 2), 734, 148, 196, 34);
        begin_list(Left, 191, Body, worlds.size());
        for (const auto& world : worlds) {
            const auto minutes = world.runtime_seconds % 3600 / 60;
            row(Control::pick_server, world.id, world.name, std::to_wstring(world.runtime_seconds / 3600) +
                (minutes < 10 ? L" h  0" : L" h  ") + std::to_wstring(minutes) + L" min");
        }
    }

    /// The game places controls directly on the right side of each parchment strip.
    void option_label(const wchar_t* text, float y) {
        auto* left = create(L"/Script/UMG.Image");
        auto* right = create(L"/Script/UMG.Image");
        const bool paper = menu_ui::set_option_paper(left, false) && menu_ui::set_option_paper(right, true) &&
            place(page_panel_, left, Left, y - 5, Body / 2, 58) &&
            place(page_panel_, right, Left + Body / 2, y - 5, Body / 2, 58);
        place(page_panel_, label(text, 17, paper ? Ink : Ivory), 125, y + 8, 450, 36);
    }

    void create_server() {
        header(L"New Server");
        option_label(L"Server name", 201);
        editor(L"Enter a name", 433, 201, 505);
        option_label(L"Who can join", 286);
        visibility_button_ = action(Control::new_visibility, new_public_ ? L"Public" : L"Invite-only", 681, 286, 257);
        visibility_help_ = label(visibility_hint(), 16, Ivory, 1);
        place(page_panel_, visibility_help_, Left, 374, Body, 38);
        action(Control::new_server, L"Start Server", 410, 463, 260, view_->can_create);
    }

    const wchar_t* visibility_hint() const {
        return new_public_ ? L"Anyone can find and join this server." : L"Only players with a Steam invite can join.";
    }

    /// Use the same settings for a saved world and the running host.
    void options() {
        const bool saved_page = page_ == Page::server_options;
        const auto* saved = saved_page ? server(selected_server_) : nullptr;
        header(saved_page ? L"Server Options" : L"Options");
        if (saved_page && !saved) return;
        if (!saved_page) action(Control::chat_settings, L"Chat Settings", 535, 58, 241);
        const auto& name = saved ? saved->name : view_->server_name;
        if (!name.empty()) place(page_panel_, label(name, 17, Accent, 1), Left, 119, Body, 37);
        if (saved || view_->hosting) {
            const bool editable = (saved || view_->can_change_rules) && !view_->busy;
            const bool public_server = saved ? saved->public_lobby : view_->public_game;
            const auto id = saved ? saved->id : view_->active_server;
            const float y = saved ? 215.f : 170.f;
            auto rule = [&](const wchar_t* key, Control control, const wchar_t* value, float at, bool enabled) {
                option_label(key, at);
                return action(control, value, 689, at, 249, enabled, Style::normal, id);
            };
            rule(L"Who can join", Control::server_visibility, public_server ? L"Public" : L"Invite-only",
                 y, id && !view_->busy);
            rule_button_ = rule(L"PvP", saved ? Control::server_pvp : Control::pvp, L"", y + 66, editable);
            update_rule(saved ? saved->pvp : view_->pvp_enabled);
            const bool festive = saved ? saved->festive_hats : view_->festive_hats;
            rule(L"Festive hats", Control::festive_hats, festive ? L"On" : L"Off", y + 132, editable);
            if (saved) return;
            rule(L"Carry fallen allies", Control::carry_dead, view_->carry_dead_enabled ? L"On" : L"Off",
                 y + 198, view_->can_change_rules);
            action(Control::teleport_all, L"Teleport Everyone", 204, 455, 291,
                   view_->host_world_ready && std::ranges::any_of(view_->players, &MenuPlayer::manageable));
            action(Control::banned_list, L"Banned Players", 585, 455, 291, view_->can_manage_bans);
            action(Control::show_load, L"Load Server", 204, 516, 291);
            action(Control::show_new, L"New Server", 585, 516, 291, view_->can_create);
        } else if (!view_->connected) {
            action(Control::invite, L"Invite Friends", 401, 202, 278, view_->can_invite, Style::travel);
            action(Control::banned_list, L"Banned Players", 401, 280, 278, view_->can_manage_bans, Style::travel);
            action(Control::show_load, L"Server Options", 401, 358, 278, !view_->server_list().empty(), Style::travel);
        } else {
            const auto setting = [&](const wchar_t* key, bool flag, float at) {
                option_label(key, at);
                place(page_panel_, label(flag ? L"On" : L"Off", 17, Ink, 2), 678, at + 8, 246, 36);
            };
            setting(L"PvP", view_->pvp_enabled, 246);
            setting(L"Carry fallen allies", view_->carry_dead_enabled, 324);
        }
    }

    /// These settings are available to every local player, even before joining.
    void chat_settings() {
        header(L"Chat Settings");
        const auto& chat = view_->chat;
        const auto setting = [this](Control control, const wchar_t* title, const std::wstring& value, float y) {
            option_label(title, y);
            action(control, value, 684, y, 254);
        };
        setting(Control::chat_display, L"Show party chat", chat.show ? L"On" : L"Off", 187);
        setting(Control::chat_transparency, L"Background transparency",
                std::to_wstring(chat.transparency) + L"%", 273);
        setting(Control::chat_delay, L"Fade after inactivity",
                chat.seconds ? std::to_wstring(chat.seconds) + L" seconds" : L"Never", 359);
        place(page_panel_, label(L"These settings apply only to you.", 16, Ivory, 1), Left, 461, Body, 40);
        place(page_panel_, label(L"The host keeps a log of messages sent to the party.", 15, Ivory, 1),
              Left, 502, Body, 34);
    }

    void change_chat(Control control, bool previous = false) {
        if (control == Control::chat_display) send(MenuAction::chat_display);
        if (control == Control::chat_transparency) send(MenuAction::chat_transparency, previous);
        if (control == Control::chat_delay) send(MenuAction::chat_delay, previous);
    }

    void checkpoints() {
        header(L"Checkpoints");
        option_label(L"Checkpoint name", 169);
        editor(L"Optional", 369, 169, 329);
        action(Control::new_slot, L"New Save", 730, 169, 208, view_->host_world_ready);
        const auto& slots = view_->slot_list();
        begin_list(Left, 257, Body, slots.size(), 5);
        for (const auto& slot : slots) {
            row(Control::pick_slot, slot.id, slot.name, slot.level ? L"Map " + std::to_wstring(slot.level) : L"",
                view_->host_world_ready);
        }
        for (auto index = slots.size(); index < 3; ++index)
            row(Control::pick_slot, 0, L"Empty save slot", L"", index == slots.size() && view_->host_world_ready);
    }

    void bans() {
        header(L"Banned Players");
        if (view_->bans.empty()) {
            place(page_panel_, label(L"No banned players", 18, Ivory, 1), Left, 312, Body, 43);
            return;
        }
        begin_list(Left, 200, Body, view_->bans.size());
        for (const auto& ban : view_->bans) {
            row(Control::unban, ban.peer, ban.display_name,
                L"Unban", view_->can_manage_bans);
        }
    }

    /// Compact player and save actions share one transient card beside the selected row.
    void actions(Choice choice) {
        /// Size the popup from the visible actions so keyboard focus never lands on a blank row.
        struct Option { Control control; const wchar_t* label; bool enabled; };
        std::array<Option, 7> options{}; // Six player actions plus Back.
        std::size_t count{};
        auto option = [&](Control control, const wchar_t* label, bool enabled = true) {
            options.at(count++) = {control, label, enabled};
        };
        if (choice.control == Control::pick_server) {
            option(Control::start_server, L"Start Server", view_->can_create);
            option(Control::server_options, L"Server Options");
            option(Control::duplicate_server, L"Duplicate", !view_->busy);
            option(Control::delete_server, L"Delete", !view_->busy && view_->active_server != choice.id);
        } else if (choice.control == Control::pick_player) {
            const auto* player = member(choice.id);
            if (!player) return;
            const bool manage = can_moderate(*player);
            if (manage) option(Control::teleport, L"Teleport to Me");
            if (!player->local) option(Control::teleport_to_player, L"Teleport to Player");
            option(Control::heal, L"Heal");
            if (manage) {
                if (view_->hosting) {
                    if (player->admin) option(Control::revoke_admin, L"Remove Admin");
                    else option(Control::grant_admin, L"Make Admin");
                }
                option(Control::kick, L"Kick");
                option(Control::ban, L"Ban");
            }
        } else {
            option(Control::save, L"Save Game");
            if (choice.id) {
                option(Control::load, L"Load Game");
                option(Control::duplicate, L"Duplicate");
                option(Control::delete_slot, L"Delete");
            }
        }
        option(Control::cancel, L"Back");
        const auto* player = choice.control == Control::pick_player ? member(choice.id) : nullptr;
        const auto* saved = choice.control == Control::pick_server ? server(choice.id) : nullptr;
        const auto name = player ? player->name : saved ? saved->name : choice.id ? slot_name(choice.id) : L"New Save";
        const float height = 101 + static_cast<float>(count) * RowHeight;
        const auto it = std::ranges::find(rows_, find_button(choice));
        const auto offset = static_cast<float>(it - rows_.begin()) * Pitch - menu_ui::list_scroll_offset(list_);
        const auto y = std::clamp(list_top_ + offset + 26, 48.0f, Height - height - 74);
        const auto x = list_right_ - 340;
        begin_popup(choice, x, y, 340, height);
        place(popup_, fitted_name(name, 17, true), x + 36, y + 39, 268, 31);
        for (std::size_t index = 0; index < count; ++index) {
            const auto& item = options[index];
            action(item.control, item.label, x + 37, y + 74 + static_cast<float>(index) * RowHeight,
                   266, item.enabled, action_style(item.control), choice.id);
        }
        focus(default_focus_);
    }

    /// A modal disables the page underneath and holds its own focus scope.
    void begin_popup(Choice source, float x, float y, float w, float h) {
        if (popup_) remove_popup();
        keyboard_pointer_ = menu_ui::pointer_position(controller_.Get());
        return_to_ = source;
        popup_ = create(L"/Script/UMG.CanvasPanel");
        menu_ui::enable(page_panel_, false);
        default_focus_ = nullptr;
        if (!place(canvas_, popup_, 0, 0, Width, Height)) throw std::runtime_error("Could not mount menu dialog.");
        popup_fade_.enter(popup_);
        fill(popup_, -Width, -Height, Width * 3, Height * 3, {0,0,0,.42f});
        if (!parchment(popup_, x, y, w, h)) throw std::runtime_error("Could not mount menu parchment.");
    }

    /// Keep the dialog and its input shield in place through the final frame.
    void dismiss() { popup_fade_.leave(); }

    void remove_popup() {
        popup_fade_ = {};
        auto* layer = std::exchange(popup_, nullptr);
        pending_.reset();
        std::erase_if(buttons_, [](const auto& entry) { return entry.second.popup; });
        menu_ui::no_args(layer, L"/Script/UMG.Widget:RemoveFromParent");
        menu_ui::enable(page_panel_, true);
        default_focus_ = page_focus_;
        auto* source = find_button(return_to_);
        focus(source ? source : page_focus_);
    }

    /// Keep the leftmost button selected on every confirmation.
    void confirm(Choice source, MenuAction operation, const wchar_t* question, const std::wstring& detail,
                 const wchar_t* verb, std::wstring name = {}) {
        const bool role = operation == MenuAction::grant_admin || operation == MenuAction::revoke_admin;
        const float extra = role ? 58.0f : 0.0f; // Room for the permission summary below the player's name.
        const auto origin = popup_ ? return_to_ : source;
        begin_popup(origin, 278, 197 - extra / 2, 524, 266 + extra);
        pending_ = MenuCommand{operation, source.id, std::move(name)};
        place(popup_, label(question, 21, Ink, 1), 313, 242 - extra / 2, 454, 43);
        auto* body = label(detail, 15, Ink, 1);
        menu_ui::set(body, L"/Script/UMG.TextBlock:SetAutoWrapText", L"InAutoTextWrap", L"BoolProperty", true);
        place(popup_, body, 322, 292 - extra / 2, 436, 62);
        if (role) {
            const auto summary = operation == MenuAction::grant_admin
                ? L"They can heal, teleport, kick and ban\nuntil they leave this server."
                : L"They will lose access to healing,\nteleporting, kicking and banning.";
            place(popup_, label(summary, 15, Ink, 1), 322, 327, 436, 62);
        }
        auto* cancel = action(Control::cancel, L"Back", 331, 370 + extra / 2, 185, true);
        action(Control::confirm, verb, 550, 370 + extra / 2, 194, true, action_style(source.control));
        focus(cancel);
    }

    void activate(Choice choice) {
        const auto id = choice.id;
        switch (choice.control) {
        case Control::close:
        case Control::back:
        case Control::cancel: back(); return;
        case Control::confirm:
            if (pending_) send(pending_->action, pending_->selection, std::move(pending_->name));
            dismiss();
            return;
        case Control::join:
            if (id) send(MenuAction::accept_invite, id);
            else {
                menu_ui::no_args(list_, L"/Script/UMG.ScrollBox:ScrollToStart");
                focus(first_row_);
            }
            return;
        case Control::refresh_public: search(); return;
        case Control::join_public:
            if (const auto* lobby = public_lobby(id)) {
                confirm(choice, MenuAction::join_public, L"Join server?",
                        lobby->name.empty() ? L"Unnamed server" : lobby->name, L"Join");
            }
            return;
        case Control::show_load: navigate(Page::load, choice); return;
        case Control::show_options: navigate(Page::options, choice); return;
        case Control::chat_settings: navigate(Page::chat, choice); return;
        case Control::chat_display:
        case Control::chat_transparency:
        case Control::chat_delay: change_chat(choice.control); return;
        case Control::show_checkpoints: navigate(Page::checkpoints, choice); return;
        case Control::show_new: new_public_ = false; navigate(Page::create, choice); return;
        case Control::new_visibility:
            new_public_ = !new_public_;
            caption(buttons_.at(visibility_button_).content, new_public_ ? L"Public" : L"Invite-only");
            caption(visibility_help_, visibility_hint());
            return;
        case Control::new_server: {
            const auto operation = new_public_ ? MenuAction::new_public_server : MenuAction::new_server;
            auto name = menu_ui::name_text(entry_);
            if (view_->connected)
                confirm(choice, operation, L"Start a new server?", L"Your current lobby will close. The new server starts with a fresh character.", L"Start Server", std::move(name));
            else send(operation, 0, std::move(name));
            return;
        }
        case Control::pick_server:
        case Control::pick_player:
        case Control::pick_slot: actions(choice); return;
        case Control::start_server:
            if (view_->connected) {
                confirm(choice, MenuAction::start_server, L"Switch servers?", L"Your current lobby will close.", L"Start Server");
            } else {
                send(MenuAction::start_server, id);
                dismiss();
            }
            return;
        case Control::server_options:
            selected_server_ = id;
            navigate(Page::server_options, return_to_);
            return;
        case Control::duplicate_server:
        case Control::delete_server:
            if (const auto* saved = server(id)) {
                if (choice.control == Control::duplicate_server)
                    confirm(choice, MenuAction::duplicate_server, L"Duplicate server?", saved->name, L"Duplicate");
                else confirm(choice, MenuAction::delete_server, L"Delete server?", saved->name, L"Delete");
            }
            return;
        case Control::server_visibility: send(MenuAction::toggle_server_visibility, id); return;
        case Control::server_pvp: send(MenuAction::toggle_server_pvp, id); return;
        case Control::invite: send(MenuAction::invite); return;
        case Control::join_fight: send(MenuAction::join_fight,id); dismiss(); return;
        case Control::leave:
            confirm(choice, MenuAction::leave, view_->hosting ? L"Stop hosting?" : L"Leave lobby?",
                    view_->hosting ? L"End the session and return everyone to the title screen."
                                   : L"Return to the title screen.", L"Leave");
            return;
        case Control::new_slot: send(MenuAction::save, 0, menu_ui::name_text(entry_)); return;
        case Control::save:
            if (id) confirm(choice, MenuAction::save, L"Replace checkpoint?", slot_name(id), L"Save Game");
            else {
                send(MenuAction::save, 0, menu_ui::name_text(entry_));
                dismiss();
            }
            return;
        case Control::load:
            if (const auto* slot = by_id(view_->slot_list(), id))
                confirm(choice, MenuAction::load, slot->world ? L"Load world and players?" : L"Load players only?",
                        slot->name, L"Load Game");
            return;
        case Control::duplicate: confirm(choice, MenuAction::duplicate_slot, L"Duplicate checkpoint?", slot_name(id), L"Duplicate"); return;
        case Control::delete_slot: confirm(choice, MenuAction::delete_slot, L"Delete checkpoint?", slot_name(id), L"Delete"); return;
        case Control::teleport:
        case Control::teleport_to_player:
        case Control::heal:
            send(choice.control == Control::heal ? MenuAction::heal :
                 choice.control == Control::teleport ? MenuAction::teleport : MenuAction::teleport_to_player, id);
            dismiss();
            return;
        case Control::grant_admin:
        case Control::revoke_admin:
            if (const auto* person = member(id); person && view_->hosting && can_moderate(*person)) {
                if (choice.control == Control::grant_admin && !person->admin)
                    confirm(choice, MenuAction::grant_admin, L"Make Admin?", person->name, L"Grant");
                if (choice.control == Control::revoke_admin && person->admin)
                    confirm(choice, MenuAction::revoke_admin, L"Remove Admin?", person->name, L"Remove");
            }
            return;
        case Control::kick:
        case Control::ban:
            if (const auto* person = member(id)) {
                if (choice.control == Control::kick) confirm(choice, MenuAction::kick, L"Kick player?", person->name, L"Kick");
                else confirm(choice, MenuAction::ban, L"Ban player?", person->name, L"Ban");
            }
            return;
        case Control::teleport_all:
            confirm(choice, MenuAction::teleport_all, L"Teleport everyone?",
                    view_->hosting ? L"Bring all eligible guests to you." : L"Bring guests to you. The host and other admins stay where they are.",
                    L"Teleport");
            return;
        case Control::banned_list: navigate(Page::bans, choice); return;
        case Control::unban: send(MenuAction::unban, id); return;
        case Control::pvp: send(MenuAction::pvp); return;
        case Control::carry_dead: send(MenuAction::carry_dead); return;
        case Control::festive_hats: send(MenuAction::festive_hats, id); return;
        }
    }

    /// A new search keeps the existing rows visible until Steam responds.
    void search() {
        if (!view_->can_browse_public) return;
        send(MenuAction::browse_public);
    }

    /// A single flower moves between save, lobby or player rows. It never owns input.
    void mark_row(UObject* content, bool selected) {
        if (!selected) {
            if (flower_) menu_ui::show(flower_, false);
            return;
        }
        if (!flower_) {
            auto* mark = create(L"/Script/UMG.Image");
            if (!menu_ui::set_slot_marker(mark)) return;
            flower_ = mark;
        }
        const bool browser = page_ == Page::home;
        if (!place(content, flower_, browser ? 7.f : list_width_ / 2 - 11, browser ? 15.f : 0.f, 22, 22)) {
            flower_ = nullptr;
            return;
        }
        menu_ui::set(flower_, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", std::uint8_t{3});
    }

    /// Keep keyboard ownership on the persistent menu even when a whole page is replaced.
    void focus(UObject* widget) {
        if (!widget) return;
        auto mark = [&](UObject* target, bool selected) {
            const auto at = buttons_.find(target);
            if (at == buttons_.end()) return;
            const auto& button = at->second;
            if (button.style == Style::travel) stage_focus(button.content, selected);
            else {
                highlight(target, button.style, selected);
                if (button.style == Style::list) mark_row(button.content, selected);
            }
        };
        if (widget != cursor_) {
            mark(cursor_, false);
            cursor_ = widget;
            mark(widget, true);
        }
        menu_ui::no_args(widget == entry_ ? entry_ : shell_.Get(), L"/Script/UMG.Widget:SetFocus");
    }

    /// EDPadAssign uses up/down within a column and left/right between columns.
    void move_cursor(std::uint8_t direction) {
        const auto current = buttons_.find(cursor_);
        if (current == buttons_.end()) { focus(default_focus_); return; }
        const auto control = current->second.control;
        if (page_ == Page::chat && direction >= 3 && control != Control::back) {
            change_chat(control, direction == 3);
            play_menu_sound(2);
            return;
        }
        if (entry_ && !popup_ && ((control == Control::new_visibility && direction == 1) ||
                                  (control == Control::new_slot && direction == 3))) {
            focus(entry_);
            play_menu_sound(2);
            return;
        }
        const bool vertical = direction <= 2;
        const float sign = direction == 1 || direction == 3 ? -1.f : 1.f;
        const float scroll = list_ ? menu_ui::list_scroll_offset(list_) : 0.f;
        auto top = [&](const Button& b) { return b.y - (b.style == Style::list ? scroll : 0.f); };
        const auto& origin = current->second;
        float best = std::numeric_limits<float>::max();
        UObject* next = nullptr;
        for (const auto& [widget, other] : buttons_) {
            if (!other.enabled || other.popup != (popup_ != nullptr) || widget == cursor_) continue;
            const float dx = other.x - origin.x, dy = top(other) - top(origin);
            const float along = sign * (vertical ? dy : dx);
            if (along < 1) continue;
            const float distance = along + 2 * std::abs(vertical ? dx : dy);
            if (distance < best) { best = distance; next = widget; }
        }
        if (!next) return;
        focus(next);
        if (buttons_.at(next).style == Style::list) menu_ui::reveal_row(list_, next);
        play_menu_sound(2);
    }

    UObject* find_button(Choice choice) const {
        for (const auto& [widget, item] : buttons_) {
            if (!item.popup && item.enabled && item.control == choice.control && item.id == choice.id) return widget;
        }
        return nullptr;
    }

    void set_enabled(UObject* widget, bool enabled) {
        const auto item = buttons_.find(widget);
        if (item == buttons_.end() || item->second.enabled == enabled) return;
        item->second.enabled = enabled;
        menu_ui::enable(widget, enabled);
        if (!enabled && widget == cursor_ && page_focus_ != widget) focus(page_focus_);
    }

    template<class Row>
    static const Row* by_id(const std::vector<Row>& rows, std::uint64_t id) {
        const auto row = std::ranges::find(rows, id, &Row::id);
        return row == rows.end() ? nullptr : &*row;
    }

    const MenuServerSave* server(std::uint64_t id) const { return by_id(view_->server_list(), id); }
    const MenuPlayer* member(std::uint64_t id) const { return by_id(view_->players, id); }
    const PublicLobby* public_lobby(std::uint64_t id) const { return by_id(view_->public_lobbies, id); }
    std::wstring slot_name(std::uint64_t id) const {
        const auto* slot = by_id(view_->slot_list(), id);
        return slot ? slot->name : L"";
    }

    /// Save only navigation state, never a pointer to a widget from the previous screen.
    struct History {
        Page page;
        std::optional<Choice> focus;
        float scroll{};
    };

    bool leaving() const { return shell_fade_.exiting || page_fade_.exiting || popup_fade_.exiting; }

    /// Only navigation replaces a page at zero opacity. Steam refreshes keep the current timeline.
    bool animate() {
        if (shell_fade_.advance(shell(), embedded_ ? 300.f : 250.f)) {
            close(false);
            return true;
        }
        if (shell_fade_.exiting) return true;
        if (page_fade_.advance(page_panel_, 125.f)) {
            page_ = destination_.page;
            draft_.clear();
            rebuild();
            page_fade_.enter(page_panel_);
            if (destination_.focus) restore_selection(*destination_.focus, destination_.scroll);
            else focus(page_focus_);
            if (on_landing_page()) search();
            return true;
        }
        if (popup_fade_.advance(popup_, page_fade_.exiting ? 125.f : 200.f, true)) {
            remove_popup();
            return true;
        }
        return leaving();
    }

    /// A page change also retires any open row actions.
    void switch_page(History target) {
        destination_ = target;
        page_fade_.leave();
        if (popup_) popup_fade_.leave();
    }

    void navigate(Page target, Choice source) {
        history_.push_back({page_, source, menu_ui::list_scroll_offset(list_)});
        switch_page({target, std::nullopt});
    }

    void back() {
        if (popup_) { dismiss(); return; }
        if (embedded_ && history_.empty()) {
            exit_settings_ = true; // The original Options layout owns saving and its exit animation.
            return;
        }
        if (history_.empty()) { shell_fade_.leave(); return; }
        switch_page(history_.back());
        history_.pop_back();
    }

    void restore_selection(Choice choice, float offset) {
        if (list_ && offset > 0) {
            menu_ui::set(list_, L"/Script/UMG.ScrollBox:SetScrollOffset", L"NewScrollOffset", L"FloatProperty", offset);
        }
        auto* selected = find_button(choice);
        focus(selected ? selected : page_focus_);
    }

    /// Compare just the visible data. A Steam refresh must not discard a typed name or a prompt.
    bool needs_rebuild(const MenuView& old) const {
        const auto& v = *view_;
        switch (page_) {
        case Page::home:
            if (v.connected) return v.players != old.players || v.can_invite != old.can_invite || v.fight!=old.fight ||
                v.admin != old.admin || v.party_ready != old.party_ready || v.busy != old.busy ||
                v.server_name != old.server_name || v.host_world_ready != old.host_world_ready ||
                (!v.hosting && v.pvp_enabled != old.pvp_enabled);
            return v.public_lobbies != old.public_lobbies || v.pending_invite != old.pending_invite ||
                   v.can_create != old.can_create || v.joining_public != old.joining_public ||
                   v.can_browse_public != old.can_browse_public ||
                   can_join(v) != can_join(old);
        case Page::create: return v.can_create != old.can_create;
        case Page::chat: return v.chat != old.chat;
        case Page::load: return v.hosted_servers != old.hosted_servers || v.can_create != old.can_create ||
                                v.busy != old.busy;
        case Page::server_options: return v.hosted_servers != old.hosted_servers || v.busy != old.busy;
        case Page::checkpoints: return v.slots != old.slots || v.host_world_ready != old.host_world_ready;
        case Page::bans: return v.bans != old.bans || v.can_manage_bans != old.can_manage_bans;
        case Page::options:
            return v.server_name != old.server_name || v.can_change_rules != old.can_change_rules ||
                (!v.hosting && v.pvp_enabled != old.pvp_enabled) ||
                v.can_invite != old.can_invite || v.can_manage_bans != old.can_manage_bans ||
                v.can_create != old.can_create || v.public_game != old.public_game || v.active_server != old.active_server ||
                v.carry_dead_enabled != old.carry_dead_enabled || v.festive_hats != old.festive_hats || v.players != old.players ||
                v.host_world_ready != old.host_world_ready || v.busy != old.busy ||
                v.server_list().empty() != old.server_list().empty();
        }
        return false;
    }

    /// Keep an open dialog and its selection intact while unrelated rows change behind it.
    bool keep_dialog(const MenuView& next) const {
        if (!popup_ || next.busy != view_->busy || next.connected != view_->connected ||
            next.hosting != view_->hosting || next.active_server != view_->active_server) return false;
        if (return_to_.control == Control::join_public) {
            const auto* current = public_lobby(return_to_.id);
            const auto* updated = by_id(next.public_lobbies, return_to_.id);
            return can_join(next) && current && updated && current->name == updated->name;
        }
        if (return_to_.control != Control::pick_server || next.can_create != view_->can_create) return false;
        const auto* current = server(return_to_.id);
        const auto* updated = by_id(next.server_list(), return_to_.id);
        return current && updated && current->name == updated->name;
    }

    void sync(const View& snapshot) {
        if (keep_dialog(*snapshot)) {
            deferred_ = snapshot;
            return;
        }
        deferred_.reset();
        const auto old = std::exchange(view_, snapshot);
        if (joining_ && snapshot->connected) { shell_fade_.leave(); return; }
        if (snapshot->public_join_failed) joining_ = false;
        if (old->connected != snapshot->connected || old->hosting != snapshot->hosting) {
            page_ = embedded_ ? Page::options : Page::home;
            history_.clear();
            draft_.clear();
            rebuild();
            focus(page_focus_);
            if (on_landing_page()) search();
            return;
        }
        if (page_ == Page::server_options && !server(selected_server_)) { back(); return; }
        if (needs_rebuild(*old)) {
            if (entry_) draft_ = menu_ui::name_text(entry_);
            const float scroll = menu_ui::list_scroll_offset(list_);
            Choice saved = return_to_;
            const auto selected = buttons_.find(page_ == Page::home && hover_ ? hover_ : cursor_);
            if (!popup_) saved = selected != buttons_.end()
                ? Choice{selected->second.control, selected->second.id} : Choice{Control::back};
            // Steam may publish its first result after opening. Never steal a deliberate selection.
            const bool prefer_join = on_landing_page() && !home_navigated_ && !popup_ &&
                saved.control == Control::show_load && (can_join(*view_) || view_->pending_invite);
            const bool was_editing = editing();
            rebuild();
            if (was_editing && entry_) focus(entry_);
            else if (prefer_join) focus(page_focus_);
            else restore_selection(saved, scroll);
        } else if (page_ == Page::options && rule_button_ && view_->pvp_enabled != old->pvp_enabled) {
            update_rule(view_->pvp_enabled);
        }
        if (on_landing_page()) browser_status();
    }

    /// Each page is attached only when it is needed. Controls leave the click map with their page.
    void rebuild() {
        painting_ = true;
        auto* old = page_panel_;
        auto* popup = std::exchange(popup_, nullptr);
        popup_fade_ = {};
        buttons_.clear();
        cursor_ = hover_ = flower_ = nullptr;
        rows_.clear();
        pending_.reset();
        page_panel_ = create(L"/Script/UMG.CanvasPanel");
        default_focus_ = first_row_ = entry_ = list_ = refresh_ = status_ = nullptr;
        visibility_button_ = visibility_help_ = rule_button_ = back_button_ = nullptr;
        stars_.fill(nullptr);
        if (!embedded_) {
            const bool city = page_ == Page::home && city_;
            menu_ui::set(city_, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty",
                         static_cast<std::uint8_t>(city ? 3 : 1));
            menu_ui::set(paper_, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty",
                         static_cast<std::uint8_t>(city ? 1 : 3));
        }
        switch (page_) {
        case Page::home: home(); break;
        case Page::chat: chat_settings(); break;
        case Page::create: create_server(); break;
        case Page::load: load_servers(); break;
        case Page::options:
        case Page::server_options: options(); break;
        case Page::bans: bans(); break;
        case Page::checkpoints: checkpoints(); break;
        }
        page_focus_ = default_focus_ ? default_focus_ : back_button_;
        if (auto* owner = controller_.Get()) keyboard_pointer_ = menu_ui::pointer_position(owner);
        if (!page_focus_ || !place(canvas_, page_panel_, 0, 0, Width, Height))
            throw std::runtime_error("Missing server menu controls.");
        if (page_fade_.moving) Fade::paint(page_panel_, page_fade_.eased());
        menu_ui::no_args(popup, L"/Script/UMG.Widget:RemoveFromParent");
        menu_ui::no_args(old, L"/Script/UMG.Widget:RemoveFromParent");
        painting_ = false;
    }

    /// The same paper shell fits the viewport and the game's own Settings pane.
    bool open(UObject* controller, UObject* panel, const View& view) {
        try {
            auto* shell = menu_ui::create_shell(controller);
            const auto cursor = menu_ui::cursor_visible(controller);
            if (!view || !shell || !cursor) return false;
            shell_ = shell;
            tree_ = object_field(shell, L"WidgetTree");
            embedded_ = panel != nullptr;
            page_ = embedded_ ? Page::options : Page::home;
            view_ = view;
            previous_cursor_ = *cursor;
            controller_ = controller;
            canvas_ = create(L"/Script/UMG.CanvasPanel");
            auto* page = menu_ui::scale_to(tree_, canvas_, Width, Height);
            if (!embedded_) {
                constexpr auto city = L"/Game/MadeInAbyss/UI/Event/Pictures/3006/WBP_EvPic3006.WBP_EvPic3006_C";
                constexpr auto paper = L"/Game/MadeInAbyss/UI/Event/WBP_EventBacklogWindow.WBP_EventBacklogWindow_C";
                if (load_stock_class(city))
                    city_ = menu_ui::scale_to(tree_, menu_ui::create_shell(controller, city), 1920, 1080, true);
                if (load_stock_class(paper))
                    paper_ = menu_ui::scale_to(tree_, menu_ui::create_shell(controller, paper), 1920, 1080, true);
            }
            if (!page || !menu_ui::mount_server_screen(shell, tree_, page, city_, paper_, embedded_)) {
                close();
                return false;
            }
            rebuild();
            shell_fade_.enter(shell);
            const bool mounted = embedded_ ? menu_ui::add(panel, shell) != nullptr :
                menu_ui::set(shell, L"/Script/UMG.UserWidget:AddToViewport", L"ZOrder", L"IntProperty", std::int32_t{75});
            if (!mounted) { close(); return false; }
            if (!menu_ui::set_cursor_visible(controller, true) ||
                (!embedded_ && !menu_ui::set_input_mode(controller, shell, true))) {
                close();
                return false;
            }
            owns_input_ = !embedded_;
            hover_ = nullptr;
            home_navigated_ = false;
            keyboard_pointer_ = menu_ui::pointer_position(controller);
            focus(page_focus_);
            if (on_landing_page()) search();
            return true;
        } catch (...) {
            close();
            return false;
        }
    }

    /// Only the pending invitation animates, with two small stock sparkle sprites.
    void shimmer() {
        const auto now = game_time_ms();
        if (now < next_glint_) return;
        next_glint_ = now + 50;
        for (std::size_t i = 0; i < stars_.size(); ++i) {
            if (!stars_[i]) continue;
            const float phase = static_cast<float>((now + 410 * i) % 1700) / 1700.0f;
            const float glow = .52f + .48f * std::sin(phase * 6.2831853f);
            menu_ui::set(stars_[i], L"/Script/UMG.Widget:SetRenderOpacity", L"InOpacity", L"FloatProperty", glow);
        }
    }

    void update_rule(bool enabled) {
        if (rule_button_) caption(buttons_.at(rule_button_).content, enabled ? L"On" : L"Off");
    }

    FWeakObjectPtr shell_, controller_; ///< UE owns these objects and destroys them during travel.
    UObject* tree_{};
    UObject* canvas_{};
    UObject* city_{};
    UObject* paper_{};
    UObject* page_panel_{};
    UObject* popup_{};
    UObject* list_{};
    UObject* first_row_{};
    UObject* entry_{};
    UObject* status_{};
    UObject* refresh_{};
    UObject* rule_button_{};
    UObject* visibility_button_{};
    UObject* visibility_help_{};
    UObject* back_button_{};
    UObject* default_focus_{};
    bool home_navigated_{};
    UObject* page_focus_{};
    bool exit_settings_{};
    UObject* cursor_{}; ///< Current keyboard or pointer selection on the active page.
    UObject* hover_{}; ///< Pending hover on this page, processed after Slate dispatch.
    UObject* flower_{}; ///< One decorative marker owned by the visible list.
    std::optional<std::array<float, 2>> keyboard_pointer_; ///< Ignore synthetic hover while keyboard scrolling.
    std::uint8_t direction_{}; ///< One pending native EDPadAssign.
    bool back_requested_{}; ///< PAD_CANCEL belongs to the topmost menu only.
    std::array<UObject*, 2> stars_{};
    std::unordered_map<UObject*, Button> buttons_;
    std::vector<UObject*> rows_; ///< Visual order in the current native scroll box.
    View view_; ///< Last rendered session snapshot.
    View deferred_; ///< Refresh the list on dismissal without rebuilding an unchanged prompt every frame.
    Page page_{Page::home};
    std::vector<History> history_;
    History destination_{}; ///< Saved focus and scroll target while the old page fades away.
    Fade shell_fade_, page_fade_, popup_fade_; ///< Independent opacity tracks for the three visible layers.
    Choice return_to_{};
    std::optional<Choice> click_;
    std::optional<MenuCommand> pending_;
    std::vector<MenuCommand> commands_;
    std::wstring draft_;
    std::uint64_t selected_server_{};
    float list_width_{}, list_top_{}, list_right_{};
    bool owns_input_{}; // Only after SetInputMode_UIOnlyEx succeeds.
    bool embedded_{}, previous_cursor_{}, new_public_{}, joining_{}, painting_{};
    ULONGLONG next_glint_{};
};
