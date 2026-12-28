namespace menu_ui {

/// The opening animation can put a stock row beneath a stationary mouse. Let the
/// first real pointer move, click or navigation key take over from the default.
struct OpeningChoice {
    std::optional<std::array<float, 2>> pointer;
    bool pending{};

    void start(UObject* player) {
        pointer = pointer_position(player);
        pending = true;
    }

    bool stationary(UObject* player) {
        if (!pending && !pointer) return false;
        const auto now = pointer_position(player);
        if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000) && (pointer ? pointer == now : pending)) return true;
        *this = {};
        return false;
    }

    // Both cooked panels start at -1. SetListFocus resolves the physical plate after filtering.
    static int stock_plate(UObject* panel) {
        auto* index = panel ? scalar(panel, L"OldIndex", L"IntProperty", sizeof(int),
                                     panel->GetClassPrivate()->GetPropertiesSize()) : nullptr;
        return index ? *index->ContainerPtrToValuePtr<int>(panel) : -1;
    }

    bool take(UObject* player, UObject* layout, UObject* button) {
        auto* cursor = object_field(layout, L"ListCursor");
        const auto index = cursor_value(cursor, L"/Script/MadeInAbyss.ListCursor:GetListIndex");
        if (index < 0 || index >= cursor_value(cursor, L"/Script/MadeInAbyss.ListCursor:GetListSize")) return false;
        pending = false;
        if (!button_state(button, L"/Script/UMG.Widget:GetIsEnabled")) {
            pointer.reset();
            return false;
        }
        pointer = pointer_position(player);
        return true;
    }
};

} // namespace menu_ui

/// Inserts the multiplayer choice into the stock title list without adding a native menu index.
class TitleMultiplayerMenu {
    using Log = void (*)(const char*);
    static constexpr auto TitleLayoutClass = L"/Game/MadeInAbyss/Maps/Title/WBP_TitleLayout.WBP_TitleLayout_C";
    static constexpr auto TitlePlateClass = L"/Game/MadeInAbyss/Maps/Title/WBP_ChoicePlateTitle.WBP_ChoicePlateTitle_C";
    static constexpr std::array<float, 2> PlateSize{420.0f, 70.0f}; ///< Stock title row dimensions.
    static constexpr float RowGap = -14.0f; ///< Stock spacers overlap the plates' transparent edges.
    enum class TitleSound : std::uint8_t { ok = 0, cursor_move = 2 }; ///< Stock ESystemSeKind values.

public:
    /// Recognizes the retail title layout, including when it owns an active subpage.
    static bool matches(UObject* widget) {
        static const FName type(L"WBP_TitleLayout_C", FNAME_Add);
        constexpr auto template_flags = static_cast<EObjectFlags>(RF_ClassDefaultObject | RF_ArchetypeObject);
        return usable(widget) && !widget->HasAnyFlags(template_flags) &&
               widget->GetClassPrivate()->GetNamePrivate() == type;
    }

    /// Adds a stock-styled title row without changing the native panel's choice indices.
    bool attach(UObject* layout, Log log = nullptr) {
        if (root() == layout && button_.Get()) return true;
        if (!matches(layout)) return false;
        if (root() != layout) {
            clear();
            root_ = layout;
        }
        seen_in_viewport_ |= in_viewport(layout);
        auto* player = local_title_owner(layout);
        if (!player) return failed(log, "Title Multiplayer is waiting for a local title controller.");
        owner_ = player; // F6 can open with the native owner even if the button cannot be inserted.
        owner_world_ = player->GetWorld();
        auto* panel = object_field(layout, L"WBP_TitleMenuPanel");
        auto* box = object_field(panel, L"PlateBox");
        auto* tree = object_field(layout, L"WidgetTree");
        if (!menu_ui::is_a(box, L"/Script/UMG.VerticalBox") || !tree) {
            return failed(log, "Title Multiplayer is waiting for the stock title menu panel and widget tree.");
        }
        box_ = box;

        auto* panel_slot = object_field(panel, L"Slot");
        auto* box_slot = object_field(box, L"Slot");
        const auto panel_geometry = canvas_offsets(panel_slot);
        const auto box_geometry = canvas_offsets(box_slot);
        if (!panel_geometry || !box_geometry) return failed(log, "Title Multiplayer could not read the stock title canvas slots.");
        auto* row = menu_ui::make_widget(tree, L"/Script/UMG.SizeBox");
        auto* layers = menu_ui::make_widget(tree, L"/Script/UMG.Overlay");
        auto* click = menu_ui::make_widget(tree, L"/Script/UMG.Button");
        auto* text = menu_ui::make_widget(tree, L"/Script/UMG.TextBlock");
        auto* normal = menu_ui::make_widget(tree, L"/Script/UMG.Image");
        auto* highlight = menu_ui::make_widget(tree, L"/Script/UMG.Image");
        constexpr auto normal_sprite = "/Game/MadeInAbyss/UI/HUD/Textures/SPR_MoneyPlate.SPR_MoneyPlate";
        constexpr auto highlight_sprite =
            "/Game/MadeInAbyss/UI/HUD/Textures/SPR_HUD_ChoicePlateTitleCsr.SPR_HUD_ChoicePlateTitleCsr";
        if (!menu_ui::add(row, layers) ||
            !add_backing(layers, normal, normal_sprite, {80.0f, 48.0f}, {0.031896f, 0.031896f, 0.031896f, 1.0f}) ||
            !add_backing(layers, highlight, highlight_sprite, {56.0f, 40.0f}, {0.723055f, 1.0f, 0.015209f, 1.0f}) ||
            !menu_ui::set(row, L"/Script/UMG.SizeBox:SetWidthOverride", L"InWidthOverride",
                         L"FloatProperty", PlateSize[0]) ||
            !menu_ui::set(row, L"/Script/UMG.SizeBox:SetHeightOverride", L"InHeightOverride",
                         L"FloatProperty", PlateSize[1]) ||
            !menu_ui::set_font(text, 18) ||
            !menu_ui::ink(text, std::array<float, 4>{1, 1, 1, 1}) ||
            !menu_ui::set_text(text, L"/Script/UMG.TextBlock:SetText", L"InText", L"Multiplayer") ||
            !menu_ui::show(highlight, false)) {
            return failed(log, "Title Multiplayer could not build the title label and stock cursor.");
        }
        auto* label_slot = menu_ui::add(layers, text);
        constexpr auto center = std::uint8_t{2};
        if (!label_slot ||
            !menu_ui::set(label_slot, L"/Script/UMG.OverlaySlot:SetHorizontalAlignment",
                          L"InHorizontalAlignment", L"ByteProperty", center) ||
            !menu_ui::set(label_slot, L"/Script/UMG.OverlaySlot:SetVerticalAlignment",
                          L"InVerticalAlignment", L"ByteProperty", center)) {
            return failed(log, "Title Multiplayer could not center the title label.");
        }
        auto* cursor = make_title_cursor(tree);
        if (cursor && (!fill_overlay(menu_ui::add(layers, cursor)) || !menu_ui::show(cursor, false))) {
            remove(cursor);
            cursor = nullptr;
        }
        if (!cursor && log) log("Title Multiplayer could not draw the stock title cursor border.");
        if (!menu_ui::input_flag(click, L"IsFocusable", false) ||
            !fill_overlay(menu_ui::add(layers, click)) ||
            !menu_ui::set(click, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor",
                          L"StructProperty", std::array<float, 4>{}) ||
            !menu_ui::bind_button_signal(click, L"OnHovered", menu_ui::highlight_method()) ||
            !menu_ui::bind_button_signal(click, L"OnUnhovered", menu_ui::highlight_method()) ||
            !menu_ui::bind_button_signal(click, L"OnClicked", menu_ui::click_method())) {
            return failed(log, "Title Multiplayer could not bind input to the new title choice.");
        }

        if (!menu_ui::prepend_choice(box, row, TitlePlateClass, false, RowGap, stock_plates_)) {
            remove(row);
            return failed(log, "Title Multiplayer could not slot the new choice into the stock title menu.");
        }
        root_ = layout;
        owner_ = player;
        box_ = box;
        added_ = row;
        motion_.bind(stock_plates_.front().Get(), row);
        button_ = click;
        highlight_ = highlight;
        selection_cursor_ = cursor;
        label_ = text;
        allow_child_clicks({box, animation_object(box, L"/Script/UMG.Widget:GetParent"), panel,
                            animation_object(panel, L"/Script/UMG.Widget:GetParent"), layout});
        panel_slot_ = panel_slot;
        box_slot_ = box_slot;
        panel_size_ = {(*panel_geometry)[2], (*panel_geometry)[3]};
        panel_position_ = {(*panel_geometry)[0], (*panel_geometry)[1]};
        box_size_ = {(*box_geometry)[2], (*box_geometry)[3]};
        constexpr float extra_row = PlateSize[1] + RowGap;
        set_position(panel_slot, {panel_position_[0], panel_position_[1] - extra_row});
        set_size(panel_slot, {panel_size_[0], panel_size_[1] + extra_row});
        set_size(box_slot, {box_size_[0], box_size_[1] + extra_row});
        previous_cursor_ = menu_ui::cursor_visible(player);
        if (previous_cursor_) menu_ui::set_cursor_visible(player, true);
        opening_.start(player);
        // Paint the added first row during construction, before the stock fade.
        select(true);
        choose_first();
        last_failure_ = nullptr;
        if (log) log("Multiplayer entry attached to the stock title screen.");
        return true;
    }

    /// Looks for a missed title Construct or ownership assigned after that event.
    bool retry(std::uint64_t now, Log log = nullptr) {
        if (now < next_probe_) return button_.Get() != nullptr;
        if (auto* layout = root()) {
            if ((seen_in_viewport_ && !in_viewport(layout)) || (owner_.Get() && !owner())) {
                clear();
            } else if (button_.Get()) {
                seen_in_viewport_ |= in_viewport(layout);
                next_probe_ = now + 500;
                return true;
            } else if (attempts_ < 24) {
                ++attempts_;
                next_probe_ = now + 500;
                return attach(layout, log);
            }
        }
        next_probe_ = now + 500;
        if (root() || attempts_ >= 24 || !find(TitleLayoutClass)) return false;
        ++attempts_;
        std::vector<UObject*> layouts;
        UObjectGlobals::FindAllOf(L"WBP_TitleLayout_C", layouts);
        for (auto* layout : layouts) {
            if (!matches(layout) || !in_viewport(layout) || !local_title_owner(layout)) continue;
            const auto attached = attach(layout, log);
            next_probe_ = now + 500;
            return attached;
        }
        return false;
    }

    /// Restores the native list and pointer after the title layout is removed.
    void clear() {
        suspend_panel(false);
        select(false);
        remove(version_.Get());
        remove(added_.Get());
        for (const auto& widget : hit_test_changed_) set_visibility(widget.Get(), 3);
        set_position(panel_slot_.Get(), panel_position_);
        set_size(panel_slot_.Get(), panel_size_);
        set_size(box_slot_.Get(), box_size_);
        if (previous_cursor_ && owner()) menu_ui::set_cursor_visible(owner(), *previous_cursor_);
        *this = {};
    }

    UObject* root() const { return root_.Get(); }
    UObject* owner() const {
        auto* player = owner_.Get();
        auto* world = owner_world_.Get();
        return player && world && player->GetWorld() == world ? player : nullptr;
    }
    /// A suspended title must still pump the overlay through its last fade frame.
    bool available() const { return suspended() || interactive(); }

    /// Opposite the copyright on the title's 90% safe area. No focus, link or menu index.
    bool version_attached() const { return tried_version_; }
    void set_version(const std::wstring& value) {
        tried_version_ = true;
        if (value.empty()) return;
        auto* text = version_.Get();
        if (!text) {
            auto* tree = object_field(root(), L"WidgetTree");
            auto* panel = object_field(tree, L"RootWidget");
            if (!menu_ui::is_a(panel, L"/Script/UMG.CanvasPanel")) return;
            text = menu_ui::make_widget(tree, L"/Script/UMG.TextBlock");
            if (!menu_ui::set_font(text, 14) || !menu_ui::ink(text, {1, 1, 1, .92f}) ||
                !set_visibility(text, 2)) return;
            menu_ui::shadow(text);
            auto* slot = menu_ui::add(panel, text);
            if (!menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetAnchors", L"InAnchors", L"StructProperty",
                              std::array<float, 4>{.05f, .95f, .05f, .95f})) {
                remove(text);
                return;
            }
            set_position(slot, {0, -60});
            set_size(slot, {815, 54});
            version_ = text;
        }
        menu_ui::set_text(text, L"/Script/UMG.TextBlock:SetText", L"InText", value);
    }
    void show_version(bool visible) {
        if (visible != version_visible_ && version_.Get() && set_visibility(version_.Get(), visible ? 3 : 2))
            version_visible_ = visible;
    }
    void animate() {
        if (!added_.Get()) return;
        motion_.update();
        if (opening_.pending) choose_first();
    }
    bool suspended() const { return panel_visibility_.has_value(); }

    /// Hide only the panel polled by PCControls while the multiplayer overlay owns input.
    void suspend_panel(bool suspend) {
        if (suspend == panel_visibility_.has_value()) return;
        if (!suspend) {
            const auto previous = *panel_visibility_;
            panel_visibility_.reset();
            auto* panel = std::exchange(suspended_panel_, FWeakObjectPtr{}).Get();
            if (usable(panel)) set_visibility(panel, previous);
            return;
        }
        opening_ = {};
        auto* panel = object_field(root(), L"WBP_TitleMenuPanel");
        if (!usable(panel)) return;
        auto* field = scalar(panel, L"Visibility", L"EnumProperty", 1,
                             panel->GetClassPrivate()->GetPropertiesSize());
        if (!field) return;
        const auto previous = *field->ContainerPtrToValuePtr<std::uint8_t>(panel);
        if (previous == 1 || previous == 2) return; // Already collapsed or hidden by the game.
        suspended_panel_ = panel;
        if (suspended_panel_.Get() == panel && set_visibility(panel, 2)) panel_visibility_ = previous;
    }

    /// Routes the click and hover of the extra row without touching the stock save cursor.
    bool button_event(UObject* receiver, UFunction* event) {
        static const FName changed(L"SetListFocus", FNAME_Add);
        if ((selected_ || opening_.pending) && event && event->GetNamePrivate() == changed &&
            receiver == object_field(root(), L"WBP_TitleMenuPanel")) {
            if (opening_.pending) { choose_first(); return false; }
            if (!opening_.stationary(owner())) select(false, false);
            else if (selected_) sync_stock(false);
        }
        if (!receiver || receiver != button_.Get() || panel_visibility_) return false;
        if (event == menu_ui::click_method()) { opening_ = {}; return interactive(); }
        if (event == menu_ui::highlight_method() && interactive()) {
            if (opening_.stationary(owner())) return false;
            const bool hovered = menu_ui::button_state(receiver, L"/Script/UMG.Widget:IsHovered");
            if (hovered && !selected_) play_sound(TitleSound::cursor_move);
            select(hovered);
        }
        return false;
    }

    /// Handles keys while the injected choice has focus and lets native navigation handle other keys.
    bool before_key(UObject* receiver, UFunction* event, void* frame, bool& activate) {
        if (!title_key(receiver, event) || !button_.Get()) return false;
        before_ = -1;
        if (!interactive()) return false;
        if (opening_.pending) choose_first();
        opening_ = {};
        if (selected_ && stock_index() != parked_index_) select(false, false);
        const auto direction = key_assignment(receiver, event, frame, true);
        if (direction == 1 || direction == 2) { // EDPadAssign::PAD_LU / PAD_LD.
            auto* cursor = object_field(receiver, L"ListCursor");
            const int last = menu_ui::cursor_value(cursor, L"/Script/MadeInAbyss.ListCursor:GetListSize") - 1;
            const int current = stock_index();
            if (current < 0 || current > last || (!selected_ && current != (direction == 1 ? 0 : last))) return false;
            if (!handle_stock_options_reply(event, frame)) return false;
            if (stock_menu_repeat(event, frame)) return true;
            const int neighbor = direction == 1 ? last : 0;
            const bool parked = current == neighbor;
            const bool entering = !selected_; // SetListFocus can synchronously clear selected_.
            if (entering || parked ||
                menu_ui::focus_choice(cursor, object_field(receiver, L"WBP_TitleMenuPanel"), neighbor)) {
                select(entering, parked);
                play_sound(TitleSound::cursor_move);
            }
            return true;
        }
        if (!selected_) {
            if (!direction) before_ = stock_index(); // Only unrecognized bindings need the post-key fallback.
            return false;
        }
        const auto button = key_assignment(receiver, event, frame, false);
        if ((button == 1 || button == 12) && handle_stock_options_reply(event, frame)) { // PAD_OK / PAD_START.
            activate = !stock_menu_repeat(event, frame);
            return true;
        }
        return false;
    }

    /// Recognizes movement across the inserted row after the game's own bindings move its cursor.
    void after_key(UObject* receiver, UFunction* event, void*) {
        if (!title_key(receiver, event) || !button_.Get() || !interactive()) return;
        const int before = std::exchange(before_, -1);
        if (selected_ || before < 0) return;
        const int after = stock_index();
        if (before == after || (before != 0 && after != 0)) return;
        const int last = menu_ui::cursor_value(object_field(receiver, L"ListCursor"),
                                               L"/Script/MadeInAbyss.ListCursor:GetListSize") - 1;
        if (last > 0 && (before == last || after == last)) {
            select(true);
            play_sound(TitleSound::cursor_move);
        }
    }

    /// Returns input to the native title layout after F6 closes.
    void restore_focus() const {
        if (!owner() || !interactive()) return;
        menu_ui::set_input_mode(owner(), root(), true);
        menu_ui::no_args(root(), L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// The stock title uses OK for accepting a normal menu row.
    static void play_confirm_sound() { play_sound(TitleSound::ok); }

private:
    void choose_first() {
        if (stock_index() >= 0 && opening_.take(owner(), root(), button_.Get())) {
            if (selected_) sync_stock(false);
            else select(true);
        }
    }

    /// Plays the game's native cue only for input handled by the injected row.
    static void play_sound(TitleSound sound) {
        play_menu_sound(static_cast<std::uint8_t>(sound));
    }

    /// Reports an attachment failure once while that condition persists.
    bool failed(Log log, const char* reason) {
        if (log && last_failure_ != reason) {
            log(reason);
            last_failure_ = reason;
        }
        return false;
    }

    static bool title_world(UObject* object) {
        auto* world = usable(object) ? object->GetWorld() : nullptr;
        return usable(world) && world->GetPathName().starts_with(L"/Game/MadeInAbyss/Maps/Title/");
    }

    static bool in_viewport(UObject* layout) {
        return usable(layout) && menu_ui::button_state(layout, L"/Script/UMG.UserWidget:IsInViewport");
    }

    /// Stock title logic can obtain its local player before the widget's owner is assigned.
    static UObject* local_title_owner(UObject* layout) {
        auto* direct = animation_object(layout, L"/Script/UMG.Widget:GetOwningPlayer");
        if (title_world(direct) && locally_controlled(direct)) return direct;
        if (!title_world(layout)) return nullptr;
        auto* player = local_player_controller(layout);
        return title_world(player) && locally_controlled(player) ? player : nullptr;
    }

    /// Keeps each image at its authored Slate dimensions.
    static bool set_title_brush(UObject* image, std::string_view sprite,
                                const std::array<float, 2>& size, bool sliced) {
        const auto brush = menu_ui::image_brush(image);
        const float inset = sliced ? 0.5f : 0.0f;
        if (!menu_ui::stock_brush(brush, sprite, {inset, 0.0f, inset, 0.0f}, sliced)) return false;
        const auto dimensions = menu_ui::struct_storage(brush.type, brush.data, brush.type->GetStructureSize(),
                                                        L"ImageSize", L"/Script/CoreUObject.Vector2D");
        if (!dimensions.type || dimensions.type->GetStructureSize() != sizeof(size)) return false;
        std::memcpy(dimensions.data, size.data(), sizeof(size));
        return true;
    }

    /// Uses the stock title plate's sliced brush, inset, tint, and centered height.
    static bool add_backing(UObject* layers, UObject* image, std::string_view sprite,
                            const std::array<float, 2>& size, const std::array<float, 4>& tint) {
        if (!set_title_brush(image, sprite, size, true)) return false;
        auto* slot = menu_ui::add(layers, image);
        return menu_ui::set(image, L"/Script/UMG.Image:SetColorAndOpacity", L"InColorAndOpacity",
                            L"StructProperty", tint) &&
               menu_ui::set(slot, L"/Script/UMG.OverlaySlot:SetPadding", L"InPadding",
                            L"StructProperty", std::array<float, 4>{25.0f, 0.0f, 25.0f, 0.0f}) &&
               menu_ui::set(slot, L"/Script/UMG.OverlaySlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                            L"ByteProperty", std::uint8_t{0}) &&
               menu_ui::set(slot, L"/Script/UMG.OverlaySlot:SetVerticalAlignment", L"InVerticalAlignment",
                            L"ByteProperty", std::uint8_t{2});
    }

    /// Reuses the three authored sprites around the title plate's selected state.
    static UObject* make_title_cursor(UObject* tree) {
        constexpr auto side = "/Game/MadeInAbyss/UI/HUD/Textures/SPR_ListCsr2.SPR_ListCsr2";
        constexpr auto center = "/Game/MadeInAbyss/UI/HUD/Textures/SPR_ListCsr2P.SPR_ListCsr2P";
        auto* row = menu_ui::make_widget(tree, L"/Script/UMG.HorizontalBox");
        auto* left = menu_ui::make_widget(tree, L"/Script/UMG.Image");
        auto* middle = menu_ui::make_widget(tree, L"/Script/UMG.Image");
        auto* right = menu_ui::make_widget(tree, L"/Script/UMG.Image");
        if (!set_title_brush(left, side, {56.0f, 70.0f}, false) ||
            !set_title_brush(middle, center, {32.0f, 70.0f}, false) ||
            !set_title_brush(right, side, {56.0f, 70.0f}, false) ||
            !menu_ui::set(right, L"/Script/UMG.Widget:SetRenderScale", L"Scale", L"StructProperty",
                          std::array<float, 2>{-1.0f, 1.0f}) || !menu_ui::add(row, left)) return nullptr;
        auto* middle_slot = menu_ui::add(row, middle);
        // UE4.25 FSlateChildSize stores the weight followed by ESlateSizeRule and padding.
        struct ChildSize {
            float weight{1.0f};
            std::uint8_t rule{1}; ///< Fill.
            std::array<std::byte, 3> padding{};
        };
        if (!menu_ui::set(middle_slot, L"/Script/UMG.HorizontalBoxSlot:SetSize", L"InSize",
                          L"StructProperty", ChildSize{}) || !menu_ui::add(row, right)) return nullptr;
        return row;
    }

    /// Makes the transparent click area fill the fixed row.
    static bool fill_overlay(UObject* slot) {
        return menu_ui::set(slot, L"/Script/UMG.OverlaySlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                            L"ByteProperty", std::uint8_t{0}) &&
               menu_ui::set(slot, L"/Script/UMG.OverlaySlot:SetVerticalAlignment", L"InVerticalAlignment",
                            L"ByteProperty", std::uint8_t{0});
    }

    static bool set_visibility(UObject* widget, std::uint8_t value) {
        return menu_ui::set(widget, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", value);
    }

    /// Allows mouse input through stock title containers that do not participate in hit tests.
    void allow_child_clicks(const std::array<UObject*, 5>& containers) {
        std::size_t count{};
        for (auto* widget : containers) {
            auto* field = widget ? scalar(widget, L"Visibility", L"EnumProperty", 1,
                                           widget->GetClassPrivate()->GetPropertiesSize()) : nullptr;
            if (field && *field->ContainerPtrToValuePtr<std::uint8_t>(widget) == 3 &&
                set_visibility(widget, 4)) hit_test_changed_[count++] = widget;
        }
    }

    static void remove(UObject* widget) {
        menu_ui::no_args(widget, L"/Script/UMG.Widget:RemoveFromParent");
    }

    static void set_size(UObject* slot, const std::array<float, 2>& value) {
        menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetSize", L"InSize", L"StructProperty", value);
    }

    static void set_position(UObject* slot, const std::array<float, 2>& value) {
        menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition", L"StructProperty", value);
    }

    static std::optional<std::array<float, 4>> canvas_offsets(UObject* slot) {
        if (!menu_ui::is_a(slot, L"/Script/UMG.CanvasPanelSlot")) return std::nullopt;
        const auto layout = menu_ui::struct_storage(slot, slot, slot->GetClassPrivate()->GetPropertiesSize(),
                                                      L"LayoutData", L"/Script/UMG.AnchorData");
        if (!layout.type || layout.type->GetStructureSize() != sizeof(float) * 10) return std::nullopt;
        // Fixed title anchors store width and height in the Right and Bottom offsets.
        const auto* offsets = static_cast<const float*>(layout.data);
        return std::array{offsets[0], offsets[1], offsets[2], offsets[3]};
    }

    bool interactive() const {
        auto* layout = root();
        auto* box = box_.Get();
        if (!layout || stock_menu_flag(layout, L"bCheckSkip") ||
            !menu_ui::button_state(layout, L"/Script/MadeInAbyss.PauseUserWidget:GetWidgetPadEnabled")) return false;
        if (auto* subpage = object_field(layout, L"SubWidget"); subpage && in_viewport(subpage)) return false;
        if (!box) return true; // F6 still works when a different title layout prevents inserting the row.
        auto* opacity = scalar(box, L"RenderOpacity", L"FloatProperty", sizeof(float),
                               box->GetClassPrivate()->GetPropertiesSize());
        return opacity && *opacity->ContainerPtrToValuePtr<float>(box) > 0.1f;
    }

    bool title_key(UObject* receiver, UFunction* event) const {
        static const FName on_key(L"OnKeyDown", FNAME_Add);
        return receiver && receiver == root() && event && event->GetNamePrivate() == on_key;
    }

    int stock_index() const {
        return menu_ui::OpeningChoice::stock_plate(object_field(root(), L"WBP_TitleMenuPanel"));
    }

    void sync_stock(bool restore_stock) {
        const int index = stock_index();
        parked_index_ = selected_ ? index : -1;
        if ((selected_ || restore_stock) && index >= 0 && index < static_cast<int>(stock_plates_.size())) {
            set_focus(stock_plates_[static_cast<std::size_t>(index)].Get(), !selected_);
        }
    }

    /// Plays the title plate's own focus animations when focus crosses the new row.
    void select(bool selected, bool restore_stock = true) {
        if (selected_ == selected) return;
        selected_ = selected;
        sync_stock(restore_stock);
        menu_ui::show(highlight_.Get(), selected);
        menu_ui::show(selection_cursor_.Get(), selected);
        menu_ui::ink(label_.Get(), selected ? std::array<float, 4>{0, 0, 0, 1}
                                            : std::array<float, 4>{1, 1, 1, 1});
    }

    static void set_focus(UObject* plate, bool focused) {
        if (!usable(plate)) return;
        auto* call = plate->GetFunctionByNameInChain(L"SetPanelFocus");
        if (!usable(call) || call->GetNumParms() != 1 || call->GetParmsSize() != 1) return;
        auto* flag = scalar(call, L"bFlag", L"BoolProperty", 1, call->GetParmsSize());
        if (!flag) return;
        // Stock opacity animations retain their last key while the sequence player is still active.
        auto* stop = function(L"/Script/UMG.UserWidget:StopAnimation", 1, 8);
        auto* animation_arg = stop ? scalar(stop, L"InAnimation", L"ObjectProperty", sizeof(UObject*),
                                          stop->GetParmsSize()) : nullptr;
        if (animation_arg) {
            const auto opposite = focused ? std::array{L"CsrOff", L"Nml"} : std::array{L"CsrOn", L"Focus"};
            for (const auto* name : opposite) {
                auto* animation = object_field(plate, name);
                if (!animation) continue;
                alignas(8) std::array<std::byte, 8> params{};
                *animation_arg->ContainerPtrToValuePtr<UObject*>(params.data()) = animation;
                plate->ProcessEvent(stop, params.data());
            }
        }
        std::uint8_t frame{};
        static_cast<FBoolProperty*>(flag)->SetPropertyValueInContainer(&frame, focused);
        plate->ProcessEvent(call, &frame);
    }

    /// Uses the exact button and d-pad bindings as the native title Blueprint.
    static std::uint8_t key_assignment(UObject* layout, UFunction* event, void* incoming, bool direction) {
        if (!incoming || !stock_options_can_copy_input()) return 0;
        alignas(16) std::array<std::byte, 64> frame{};
        auto* call = direction ? function(L"/Script/MadeInAbyss.UIUtilities:SelectDPadAssignWithMask", 3,
                                          frame.size(), true)
                               : function(L"/Script/MadeInAbyss.PauseUserWidget:WidgetPressedButtonAssign", 4,
                                          frame.size());
        auto* receiver = direction ? find(L"/Script/MadeInAbyss.Default__UIUtilities") : layout;
        if (!call || !usable(receiver) || (direction && receiver->GetClassPrivate() != call->GetOuterPrivate())) return 0;
        const auto bytes = call->GetParmsSize();
        constexpr auto key_type = L"/Script/SlateCore.KeyEvent";
        const auto source = menu_ui::struct_storage(event, incoming, event->GetParmsSize(), L"InKeyEvent", key_type);
        const auto target = menu_ui::struct_storage(call, frame.data(), bytes,
                                                    direction ? L"KeyEvent" : L"InKeyEvent", key_type);
        auto* mask = scalar(call, L"MaskFlag", L"IntProperty", sizeof(int), bytes);
        auto* assign = scalar(call, direction ? L"DPadAssign" : L"ButtonAssign", L"EnumProperty", 1, bytes);
        if (!source.field || !target.field || !mask || !assign) return 0;
        *mask->ContainerPtrToValuePtr<int>(frame.data()) = direction ? 3 : 2049;
        target.field->InitializeValue(target.data);
        target.field->CopyCompleteValue(target.data, source.data);
        receiver->ProcessEvent(call, frame.data());
        target.field->DestroyValue(target.data);
        return *assign->ContainerPtrToValuePtr<std::uint8_t>(frame.data());
    }

    FWeakObjectPtr root_, owner_, owner_world_, box_, added_, button_, highlight_, selection_cursor_, label_;
    FWeakObjectPtr version_;
    bool tried_version_{}, version_visible_{};
    FWeakObjectPtr panel_slot_, box_slot_;
    std::array<FWeakObjectPtr, 4> stock_plates_{};
    menu_ui::PlateMotion motion_; ///< Follow Start New Game throughout the title animation.
    menu_ui::OpeningChoice opening_;
    std::array<FWeakObjectPtr, 5> hit_test_changed_{};
    std::array<float, 2> panel_size_{}, panel_position_{}, box_size_{};
    std::optional<bool> previous_cursor_;
    FWeakObjectPtr suspended_panel_; ///< Only restore the exact panel hidden on entry.
    std::optional<std::uint8_t> panel_visibility_; ///< Stock ESlateVisibility before F6 opened.
    const char* last_failure_{};
    std::uint64_t next_probe_{};
    unsigned attempts_{};
    int before_{-1};
    int parked_index_{-1}; ///< Detect a stock selection made while the added row held keyboard focus.
    bool selected_{};
    bool seen_in_viewport_{};
};
