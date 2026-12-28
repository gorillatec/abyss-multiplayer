/// Prepends a real system-menu plate after Construct has collected the game's own buttons.
/// Multiplayer never enters SysMenuButtons or FuncIdxList, so it cannot dispatch a stock action.
class PauseMultiplayerMenu {
    static constexpr auto Plate = L"/Game/MadeInAbyss/UI/HUD/WBP_SysMenuButton.WBP_SysMenuButton_C";
    static constexpr float RowHeight = 40.f, Gap = 16.f; ///< Retail plate and spacer heights.

public:
    UObject* root() const { return layout_.Get(); }
    void animate() {
        if (!row_.Get()) return;
        motion_.update();
        if (opening_.pending) choose_first();
    }
    UObject* owner() const {
        auto* player = owner_.Get();
        return player && root() && player->GetWorld() == root()->GetWorld() ? player : nullptr;
    }

    /// Park the native cursor on the adjoining plate until the player exits the extra row.
    bool before_key(UObject* receiver, UFunction* event, void* frame, bool& activate) {
        if (receiver != root() || !interactive()) return false;
        if (opening_.pending) choose_first();
        opening_ = {};
        auto* cursor = object_field(receiver, L"ListCursor");
        const auto current = menu_ui::cursor_value(cursor, L"/Script/MadeInAbyss.ListCursor:GetListIndex");
        if (selected_ && current != parked_index_) select(false, false);
        const auto direction = stock_menu_assignment(event, frame, true);
        if (direction == 1 || direction == 2) {
            const auto last = menu_ui::cursor_value(cursor, L"/Script/MadeInAbyss.ListCursor:GetListSize") - 1;
            if (current < 0 || current > last) return false;
            const bool up = direction == 1;
            if (!selected_ && current != (up ? 0 : last)) return false;
            if (!handle_stock_options_reply(event, frame)) return false;
            if (stock_menu_repeat(event, frame)) return true;
            const int neighbor = up ? last : 0;
            const bool parked = current == neighbor;
            const bool entering = !selected_; // SetListFocus can synchronously clear selected_.
            if (entering || parked || menu_ui::focus_choice(cursor, receiver, neighbor)) {
                select(entering, parked);
                play_menu_sound(2);
            }
            return true;
        }
        if (!selected_ || stock_menu_assignment(event, frame, false) != 1 ||
            !handle_stock_options_reply(event, frame)) return false;
        activate = !stock_menu_repeat(event, frame);
        return true;
    }

    /// Filter globally observed events by name before doing any widget lookups.
    bool after_event(UObject* receiver, UFunction* notify, void*, void (*log)(const char*)) {
        if (!receiver || !notify) return false;
        static const FName construct(L"Construct", FNAME_Add), destruct(L"Destruct", FNAME_Add);
        static const FName layout(L"WBP_SysMenuLayout_C", FNAME_Add);
        static const FName changed(L"SetListFocus", FNAME_Add);
        static const FName click(L"InvalidateLayoutAndVolatility", FNAME_Add), hover(L"ResetCursor", FNAME_Add);
        const auto name = notify->GetNamePrivate();
        if (name == construct && receiver->GetClassPrivate()->GetNamePrivate() == layout && receiver != root()) {
            clear();
            const bool attached = attach(receiver);
            if (!attached) clear();
            if (log) log(attached ? "Multiplayer attached to the system menu." : "Could not attach the system menu row.");
        } else if (name == changed && (selected_ || opening_.pending) && receiver == root()) {
            if (opening_.pending) { choose_first(); return false; }
            if (!opening_.stationary(owner())) select(false, false);
            else if (selected_) sync_stock(false);
        } else if (name == destruct && receiver == root()) {
            clear();
        } else if ((name == click || name == hover) && receiver == button_.Get() && interactive()) {
            if (notify == menu_ui::click_method()) { opening_ = {}; return true; }
            if (notify == menu_ui::highlight_method()) {
                if (opening_.stationary(owner())) return false;
                const bool hovered = menu_ui::button_state(receiver, L"/Script/UMG.Widget:IsHovered");
                if (hovered && !selected_) play_menu_sound(2);
                select(hovered);
            }
        }
        return false;
    }

    /// Hide the underlying list while F6 owns input, preserving its precise hit-test mode.
    void suspend_panel(bool suspend) {
        auto* box = box_.Get();
        if (!box || suspend == suspended_.has_value()) return;
        if (!suspend) {
            visibility(box, *suspended_);
            suspended_.reset();
        } else if (auto prior = visibility_of(box); prior && visibility(box, 2)) {
            opening_ = {};
            suspended_ = prior;
        }
    }

    /// Resume the game's key routing after the overlay closes.
    void restore_focus() const {
        if (!interactive()) return;
        menu_ui::set_input_mode(owner(), root(), true);
        menu_ui::no_args(root(), L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// Undo only changes made to this layout, including interrupted closes during map travel.
    void clear() {
        suspend_panel(false);
        select(false);
        menu_ui::no_args(row_.Get(), L"/Script/UMG.Widget:RemoveFromParent");
        for (auto& changed : hit_tests_) if (auto* widget = changed.Get()) visibility(widget, 3);
        if (auto* slot = slot_.Get()) fit(slot, 0.f);
        *this = {};
    }

private:
    /// Create the stock plate and a non-focusable transparent click target above it.
    bool attach(UObject* layout) {
        auto* player = animation_object(layout, L"/Script/UMG.Widget:GetOwningPlayer");
        auto* tree = object_field(layout, L"WidgetTree");
        auto* box = object_field(layout, L"SysMenuBox");
        auto* slot = object_field(box, L"Slot");
        if (!menu_ui::is_a(player, L"/Script/Engine.PlayerController") || !locally_controlled(player) ||
            !menu_ui::is_a(box, L"/Script/UMG.VerticalBox") || !menu_ui::is_a(slot, L"/Script/UMG.CanvasPanelSlot")) return false;
        const auto data = menu_ui::struct_storage(slot, slot, slot->GetClassPrivate()->GetPropertiesSize(),
                                                  L"LayoutData", L"/Script/UMG.AnchorData");
        if (!data.type || data.type->GetStructureSize() != sizeof(float) * 10) return false;
        std::memcpy(offsets_.data(), data.data, sizeof(offsets_));

        auto* plate = menu_ui::create_shell(player, Plate);
        auto* row = menu_ui::make_widget(tree, L"/Script/UMG.Overlay");
        auto* button = menu_ui::make_widget(tree, L"/Script/UMG.Button");
        if (!plate || !menu_ui::add(row, plate) || !menu_ui::input_flag(button, L"IsFocusable", false) ||
            !menu_ui::set(button, L"/Script/UMG.Button:SetBackgroundColor", L"InBackgroundColor",
                          L"StructProperty", std::array<float, 4>{}) ||
            !menu_ui::bind_button_signal(button, L"OnClicked", menu_ui::click_method())) return false;
        auto* layer = menu_ui::add(row, button);
        if (!menu_ui::set(layer, L"/Script/UMG.OverlaySlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                          L"ByteProperty", std::uint8_t{0}) ||
            !menu_ui::set(layer, L"/Script/UMG.OverlaySlot:SetVerticalAlignment", L"InVerticalAlignment",
                          L"ByteProperty", std::uint8_t{0})) return false;
        menu_ui::bind_button_signal(button, L"OnHovered", menu_ui::highlight_method());
        menu_ui::bind_button_signal(button, L"OnUnhovered", menu_ui::highlight_method());
        layout_ = layout;
        owner_ = player;
        box_ = box;
        row_ = row;
        plate_ = plate;
        button_ = button;
        if (!menu_ui::prepend_choice(box, row, Plate, true, Gap, stock_plates_)) return false;
        auto* rename = plate->GetFunctionByNameInChain(L"ChangeButtonnText"); // Retail spelling, also updates BtnText.
        if (!usable(rename) || rename->GetNumParms() != 1 ||
            !menu_ui::send_text(plate, rename, L"NewText", L"Multiplayer") ||
            !menu_ui::set(object_field(plate, L"SysMenuBtn"), L"/Script/UMG.Widget:SetRenderOpacity",
                          L"InOpacity", L"FloatProperty", 1.f)) return false;
        motion_.bind(object_field(stock_plates_.front().Get(), L"SysMenuBtn"), row);
        slot_ = slot;
        if (!fit(slot, RowHeight + Gap)) return false;
        std::size_t index{};
        for (auto* widget : {box, animation_object(box, L"/Script/UMG.Widget:GetParent"), layout}) {
            if (visibility_of(widget) == 3 && visibility(widget, 4)) hit_tests_[index++] = widget;
        }
        opening_.start(player);
        // Paint the added first row during construction, before the stock fade.
        select(true);
        choose_first();
        return true;
    }

    /// The retail box is bottom anchored. Extend upward without changing the last row's baseline.
    bool fit(UObject* slot, float extra) const {
        return menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition", L"StructProperty",
                            std::array{offsets_[0], offsets_[1] - extra}) &&
               menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetSize", L"InSize", L"StructProperty",
                            std::array{offsets_[2], offsets_[3] + extra});
    }

    bool interactive() const {
        return !suspended_ && motion_.last_opacity > .1f && owner() && button_.Get() && !object_field(root(), L"SubWindow") &&
               menu_ui::button_state(root(), L"/Script/MadeInAbyss.PauseUserWidget:GetWidgetPadEnabled");
    }

    /// Use the same focus and unfocus animations as the other system plates.
    static void focus(UObject* plate, bool enabled) {
        auto* call = plate ? plate->GetFunctionByNameInChain(L"SetPanelFocus") : nullptr;
        if (!usable(call) || call->GetNumParms() != 1 || call->GetParmsSize() != 1) return;
        auto* field = scalar(call, L"bFlag", L"BoolProperty", 1, 1);
        if (!field) return;
        std::uint8_t args{};
        static_cast<FBoolProperty*>(field)->SetPropertyValueInContainer(&args, enabled);
        plate->ProcessEvent(call, &args);
    }

    void choose_first() {
        if (opening_.stock_plate(root()) >= 0 && opening_.take(owner(), root(), button_.Get())) {
            if (selected_) sync_stock(false);
            else select(true);
        }
    }

    void sync_stock(bool restore_stock) {
        auto* layout = root();
        parked_index_ = selected_ ? menu_ui::cursor_value(object_field(layout, L"ListCursor"),
                                                        L"/Script/MadeInAbyss.ListCursor:GetListIndex") : -1;
        const int index = opening_.stock_plate(layout);
        if ((selected_ || restore_stock) && index >= 0 && index < static_cast<int>(stock_plates_.size())) {
            focus(stock_plates_[static_cast<std::size_t>(index)].Get(), !selected_);
        }
    }

    void select(bool selected, bool restore_stock = true) {
        if (selected_ == selected) return;
        selected_ = selected;
        sync_stock(restore_stock);
        focus(plate_.Get(), selected);
    }

public:
    static std::optional<std::uint8_t> visibility_of(UObject* widget) {
        auto* field = widget ? scalar(widget, L"Visibility", L"EnumProperty", 1,
                                       widget->GetClassPrivate()->GetPropertiesSize()) : nullptr;
        if (!field) return std::nullopt;
        return *field->ContainerPtrToValuePtr<std::uint8_t>(widget);
    }

    static bool visibility(UObject* widget, std::uint8_t value) {
        return menu_ui::set(widget, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", value);
    }

private:
    FWeakObjectPtr layout_, owner_, box_, slot_, row_, plate_, button_; ///< Owned by the widget tree.
    std::array<FWeakObjectPtr, 6> stock_plates_{}; ///< OldIndex uses physical plates even when actions are hidden.
    menu_ui::PlateMotion motion_; ///< Follow Options even when the native submenu animates locally.
    menu_ui::OpeningChoice opening_;
    std::array<FWeakObjectPtr, 3> hit_tests_{}; ///< Containers changed to SelfHitTestInvisible.
    std::array<float, 4> offsets_{}; ///< Original system-list position and size.
    std::optional<std::uint8_t> suspended_; ///< Visibility before the server overlay opened.
    int parked_index_{-1}; ///< An external mouse selection can move the live cursor without an unhover event.
    bool selected_{}; ///< The injected row has focus instead of the parked stock cursor.
};

/// Stock OnKeyDown and PCControls both resolve a logical cursor through the action list.
/// Keep the physical plates intact, just as the game's optional Give Up filter does.
class StockLoadFilter {
    struct Menu {
        FWeakObjectPtr root;
        bool filtered{};
        std::uint8_t plate_mode{}, gap_mode{};
    } pause_, death_;

    static FScriptArray* array(UObject* widget, const wchar_t* name, bool objects) {
        if (!widget) return nullptr;
        auto* field = scalar(widget, name, L"ArrayProperty", sizeof(FScriptArray),
                             widget->GetClassPrivate()->GetPropertiesSize());
        auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        if (!inner || inner->GetClass().GetFName().ToString() != (objects ? L"ObjectProperty" : L"IntProperty") ||
            inner->GetElementSize() != (objects ? sizeof(UObject*) : sizeof(int))) return nullptr;
        auto* list = field->ContainerPtrToValuePtr<FScriptArray>(widget);
        return list->Num() > 0 && list->Num() <= 6 && list->Num() <= list->Max() && list->GetData() ? list : nullptr;
    }

    static UObject* child(UObject* panel, const wchar_t* name, int index) {
        auto* list = array(panel, name, true);
        auto* widget = list && index < list->Num() ? static_cast<UObject**>(list->GetData())[index] : nullptr;
        return usable(widget) ? widget : nullptr;
    }

    static void sync(Menu& menu, bool death, bool hide) {
        if (menu.filtered == hide) return;
        auto* root = menu.root.Get();
        if (!root) return;
        auto* actions = array(root, death ? L"FuncIndex" : L"FuncIdxList", false);
        auto* cursor = object_field(root, L"ListCursor");
        if (!actions || !cursor) return;
        const int count = actions->Num();
        const auto* ids = static_cast<const int*>(actions->GetData());
        if (ids[0] != 0 || (hide && (count < 2 || ids[1] != 1)) ||
            (!hide && (count >= (death ? 3 : 6) || (count > 1 && ids[1] == 1)))) return;
        auto* panel = death ? object_field(root, L"WBP_GameOverChoicePanel") : root;
        auto* plate = child(panel, death ? L"ChoicePlates" : L"SysMenuButtons", 1);
        // HideButton offsets by the leading decorative spacer. HidePlate uses the plate index directly.
        auto* gap = child(panel, death ? L"ChoiceSpacers" : L"ButtonSpacers", death ? 1 : 2);
        const auto plate_mode = PauseMultiplayerMenu::visibility_of(plate);
        const auto gap_mode = PauseMultiplayerMenu::visibility_of(gap);
        const int index = menu_ui::cursor_value(cursor, L"/Script/MadeInAbyss.ListCursor:GetListIndex");
        auto* init = function(L"/Script/MadeInAbyss.ListCursor:Initialize", 3, 12);
        if (!plate_mode || !gap_mode || index < 0 || index >= count || !init || init->GetParmsSize() != 12 ||
            menu_ui::cursor_value(cursor, L"/Script/MadeInAbyss.ListCursor:GetListSize") != count) return;

        if (hide) {
            menu.plate_mode = *plate_mode;
            menu.gap_mode = *gap_mode;
            actions->Remove(1, 1, sizeof(int), alignof(int));
        } else {
            actions->Insert(1, 1, sizeof(int), alignof(int));
            static_cast<int*>(actions->GetData())[1] = 1;
        }
        menu.filtered = hide;
        // Both Blueprints initialize one page. Preserve the focused action across a session change.
        std::array<int, 3> args{actions->Num(), actions->Num(), index == 0 ? 0 : index + (hide ? -1 : 1)};
        cursor->ProcessEvent(init, args.data());
        PauseMultiplayerMenu::visibility(plate, hide ? 1 : menu.plate_mode);
        PauseMultiplayerMenu::visibility(gap, hide ? 1 : menu.gap_mode);
        if (hide && index == 1) {
            if (!death) menu_ui::focus_choice(cursor, root, 0);
            else if (auto* focus = root->GetFunctionByNameInChain(L"SetPlateFocus");
                     usable(focus) && focus->GetNumParms() == 1 && focus->GetParmsSize() == sizeof(int)) {
                int first{};
                root->ProcessEvent(focus, &first);
            }
        }
    }

public:
    void after_event(UObject* widget, UFunction* event, bool running) {
        if (!widget || !event) return;
        static const FName construct(L"Construct", FNAME_Add), destruct(L"Destruct", FNAME_Add);
        const auto name = event->GetNamePrivate();
        if (name != construct && name != destruct) return;
        static const FName pause(L"WBP_SysMenuLayout_C", FNAME_Add), death(L"WBP_GameOver_C", FNAME_Add);
        const auto type = widget->GetClassPrivate()->GetNamePrivate();
        if (type != pause && type != death) return;
        auto& menu = type == death ? death_ : pause_;
        if (name == destruct && widget != menu.root.Get()) return;
        if (name == destruct || widget != menu.root.Get()) {
            sync(menu, type == death, false);
            menu = {};
        }
        if (name == construct) {
            menu.root = widget;
            sync(menu, type == death, running);
        }
    }

    UObject* game_over() const { return death_.root.Get(); }

    void update(bool running) {
        sync(pause_, false, running);
        sync(death_, true, running);
    }
};
