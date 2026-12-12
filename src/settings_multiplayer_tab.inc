/// Extends the retail Settings tree while leaving its four native option indices intact.
class SettingsMultiplayerTab {
    using Anchors = std::array<float, 10>;
    static constexpr float StockRowWidth = 1560.0f; ///< Retail canvas width reserved for the tab plates.
    static constexpr float TabGap = 8.0f;
    static constexpr float TabWidth = (StockRowWidth - 4 * TabGap) / 5;
    static constexpr float TabHeight = 68.0f;
    static constexpr float FocusOffsetY = -8.0f; ///< Y translation in the stock tab's Focus animation.
    static constexpr const wchar_t* PlateNames[] = {
        L"WBP_OptionTabPlate_00", L"WBP_OptionTabPlate_01",
        L"WBP_OptionTabPlate_02", L"WBP_OptionTabPlate_03"
    };
    static constexpr std::string_view FocusArt =
        "/Game/MadeInAbyss/UI/Option/Textures/SPR_OptionTabPlateFocus.SPR_OptionTabPlateFocus";

    /// Holds original stock layout values for this live widget, including when it is reused.
    struct Plate {
        FWeakObjectPtr widget;
        FWeakObjectPtr inner_slot;
        Anchors layout{};
    };

public:
    /// Recognizes just the stock PC Settings screen, independent of which stock menu opened it.
    static bool matches(UObject* widget) {
        static const FName name(L"WBP_OptionLayout_C", FNAME_Add);
        return widget && widget->GetClassPrivate() && widget->GetClassPrivate()->GetNamePrivate() == name;
    }

    /// Appends a clickable tab and fits the original plates into the same row.
    bool attach(UObject* layout, UObject* controller) {
        if (root_.Get() == layout && button_.Get()) return true;
        clear();
        auto* panel = object_field(layout, L"WBP_OptionTabPanel2");
        auto* list = object_field(layout, L"WBP_OptionListPanel");
        auto* list_parent = parent_of(list);
        auto* tree = object_field(layout, L"WidgetTree");
        Anchors list_layout{};
        if (!panel || !menu_ui::is_a(list_parent, L"/Script/UMG.CanvasPanel") || !tree ||
            !read_struct(object_field(list, L"Slot"), L"LayoutData", L"/Script/UMG.AnchorData", list_layout)) return false;

        std::array<Plate, 4> plates;
        UObject* row{};
        for (std::size_t i = 0; i < plates.size(); ++i) {
            auto* widget = object_field(panel, PlateNames[i]);
            auto* owner = parent_of(widget);
            auto* canvas = object_field(object_field(widget, L"WidgetTree"), L"RootWidget");
            auto* overlay = first_child(canvas);
            auto* inner_slot = object_field(overlay, L"Slot");
            if (!owner || (row && row != owner) || !menu_ui::is_a(owner, L"/Script/UMG.HorizontalBox") ||
                !read_struct(inner_slot, L"LayoutData", L"/Script/UMG.AnchorData", plates[i].layout)) return false;
            row = owner;
            plates[i].widget = widget;
            plates[i].inner_slot = inner_slot;
        }

        auto* button = menu_ui::make_widget(tree, L"/Script/UMG.Button");
        auto* label = menu_ui::make_widget(tree, L"/Script/UMG.TextBlock");
        auto* page = menu_ui::make_widget(tree, L"/Script/UMG.SizeBox");
        auto* tab_box = menu_ui::make_widget(tree, L"/Script/UMG.SizeBox");
        auto* caption = menu_ui::add(button, label);
        if (!caption || !page || !menu_ui::add(tab_box, button) ||
            !menu_ui::set(tab_box, L"/Script/UMG.SizeBox:SetWidthOverride", L"InWidthOverride", L"FloatProperty", TabWidth) ||
            !menu_ui::set(tab_box, L"/Script/UMG.SizeBox:SetHeightOverride", L"InHeightOverride", L"FloatProperty", TabHeight) ||
            !menu_ui::set_button_style(button) || !match_stock_font(label, plates[0].widget.Get()) ||
            !menu_ui::set_text(label, L"/Script/UMG.TextBlock:SetText", L"InText", L"Multiplayer Options") ||
            !menu_ui::bind_button_signal(button, L"OnClicked", menu_ui::click_method())) return false;
        menu_ui::set_button_padding(caption, {8, 4, 8, 4});
        // Match the centered TextBlock_Tab translation without moving the plate or its hit area.
        menu_ui::set(label, L"/Script/UMG.Widget:SetRenderTranslation", L"Translation",
                     L"StructProperty", std::array<float, 2>{0, 6});
        menu_ui::set(caption, L"/Script/UMG.ButtonSlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                     L"ByteProperty", std::uint8_t{2});
        menu_ui::set(caption, L"/Script/UMG.ButtonSlot:SetVerticalAlignment", L"InVerticalAlignment",
                     L"ByteProperty", std::uint8_t{2});
        menu_ui::ink(label, {1, 1, 1, 1});
        auto* hover = menu_ui::highlight_method();
        menu_ui::bind_button_signal(button, L"OnHovered", hover);
        menu_ui::bind_button_signal(button, L"OnUnhovered", hover);

        root_ = layout;
        panel_ = panel;
        button_ = button;
        tab_box_ = tab_box;
        caption_ = label;
        page_ = page;
        plates_ = plates;
        menu_ui::show(page, false);
        auto* page_slot = menu_ui::add(list_parent, page);
        auto* new_slot = menu_ui::add(row, tab_box);
        constexpr std::array<float, 4> gap{TabGap, 0, 0, 0};
        bool fitted = set_layout(page_slot, list_layout) &&
            menu_ui::set(new_slot, L"/Script/UMG.HorizontalBoxSlot:SetPadding", L"InPadding", L"StructProperty", gap);
        for (const auto& plate : plates_) {
            auto anchored_size = plate.layout;
            anchored_size[2] = TabWidth; // Fixed stock anchors use the right offset as width.
            fitted = fitted && set_layout(plate.inner_slot.Get(), anchored_size);
        }
        if (!fitted) {
            clear();
            return false;
        }
        // The stock visual tab containers can hide all descendant hit targets.
        auto* tab_overlay = parent_of(row);
        auto* tabs_canvas = parent_of(tab_overlay);
        allow_child_clicks({row, tab_overlay, tabs_canvas, panel, parent_of(panel), layout, list_parent});
        if (const auto cursor = menu_ui::cursor_visible(controller)) {
            cursor_owner_ = controller;
            previous_cursor_ = *cursor;
            menu_ui::set_cursor_visible(controller, true);
        }
        return true;
    }

    /// Switches content and art without setting a fifth value on the game's category enum.
    void select(bool selected, bool restore_focus = true) {
        if (selected_ == selected || !root_.Get()) return;
        selected_ = selected;
        set_stock_focus(!selected);
        auto* button = button_.Get();
        menu_ui::set_button_art(button, selected ? FocusArt : menu_ui::OptionTab,
                                FocusArt, menu_ui::OptionTabMargins, false);
        menu_ui::set(button, L"/Script/UMG.Widget:SetRenderTranslation", L"Translation", L"StructProperty",
                     std::array<float, 2>{0.0f, selected ? FocusOffsetY : 0.0f});
        tint_title();
        auto* list = object_field(root_.Get(), L"WBP_OptionListPanel");
        auto* footer = object_field(root_.Get(), L"WBP_OptionFooter");
        refresh_visibility(list, list_visibility_);
        refresh_visibility(footer, footer_visibility_);
        menu_ui::show(page_.Get(), selected);
        if (!selected && restore_focus) menu_ui::no_args(root_.Get(), L"/Script/UMG.Widget:SetKeyboardFocus");
    }

    /// Removes only added controls and restores the original stock measurements.
    void clear() {
        if (selected_) select(false, false);
        for (const auto& plate : plates_) {
            set_layout(plate.inner_slot.Get(), plate.layout);
        }
        for (const auto& widget : hit_test_changed_) visibility(widget.Get(), 3);
        menu_ui::set_cursor_visible(cursor_owner_.Get(), previous_cursor_);
        menu_ui::no_args(tab_box_.Get(), L"/Script/UMG.Widget:RemoveFromParent");
        menu_ui::no_args(page_.Get(), L"/Script/UMG.Widget:RemoveFromParent");
        *this = {};
    }

    UObject* root() const { return root_.Get(); }
    UObject* page() const { return page_.Get(); }
    bool selected() const { return selected_; }

    /// The stock layout owns input while rebinding a key or displaying a child dialog.
    bool accepts_input() const {
        auto* layout = root();
        auto* panel = panel_.Get();
        if (!layout || !panel || object_field(layout, L"WorkTabPanel") != panel ||
            object_field(layout, L"SubWindow")) return false;
        auto* phase = scalar(layout, L"PadPhase", L"IntProperty", sizeof(int),
                             layout->GetClassPrivate()->GetPropertiesSize());
        if (!phase || *phase->ContainerPtrToValuePtr<int>(layout) != 0) return false;
        auto* body = selected_ ? page() : object_field(layout, L"WBP_OptionListPanel");
        for (auto* widget : {layout, panel, button_.Get(), body}) {
            const auto state = visibility_of(widget);
            if (!state || *state == 1 || *state == 2) return false; // Collapsed or hidden.
        }
        return menu_ui::button_state(layout, L"/Script/MadeInAbyss.PauseUserWidget:GetWidgetPadEnabled");
    }

    /// The retail engine declares the owner query on Widget, which Settings inherits.
    static UObject* owning_player(UObject* layout) {
        return animation_object(layout, L"/Script/UMG.Widget:GetOwningPlayer");
    }

    bool clicked(UObject* receiver, UFunction* event) const {
        return receiver && receiver == button_.Get() && event == menu_ui::click_method();
    }

    /// Checks the stock cursor without modifying it.
    int current_stock_index() const {
        auto* panel = panel_.Get();
        auto* index = panel ? scalar(panel, L"OldIndex", L"IntProperty", sizeof(int),
                                     panel->GetClassPrivate()->GetPropertiesSize()) : nullptr;
        return index ? *index->ContainerPtrToValuePtr<int>(panel) : -1;
    }

    /// Changes text to black when the bright stock highlight is visible.
    void update_hover(UObject* receiver, UFunction* event) const {
        if (receiver && receiver == button_.Get() && event == menu_ui::highlight_method()) tint_title();
    }

private:
    /// Uses the authored Font, including point size and typeface, from the live stock plate.
    static bool match_stock_font(UObject* label, UObject* plate) {
        auto* stock = object_field(plate, L"TextBlock_Tab");
        if (!menu_ui::is_a(label, L"/Script/UMG.TextBlock") ||
            !menu_ui::is_a(stock, L"/Script/UMG.TextBlock")) return false;
        constexpr auto type = L"/Script/SlateCore.SlateFontInfo";
        const auto src = menu_ui::struct_storage(stock, stock, stock->GetClassPrivate()->GetPropertiesSize(),
                                                  L"Font", type);
        const auto dst = menu_ui::struct_storage(label, label, label->GetClassPrivate()->GetPropertiesSize(),
                                                  L"Font", type);
        if (!src.field || !dst.field || src.type != dst.type) return false;
        dst.field->CopyCompleteValue(dst.data, src.data);
        return true;
    }

    /// Copies POD geometry only after checking the exact reflected stock struct.
    template<class Value>
    static bool read_struct(UObject* object, const wchar_t* member, const wchar_t* type, Value& out) {
        if (!usable(object)) return false;
        const auto storage = menu_ui::struct_storage(object, object, object->GetClassPrivate()->GetPropertiesSize(),
                                                     member, type);
        if (!storage.type || storage.type->GetStructureSize() != sizeof(out)) return false;
        std::memcpy(&out, storage.data, sizeof(out));
        return true;
    }

    static UObject* parent_of(UObject* widget) {
        return usable(widget) ? animation_object(widget, L"/Script/UMG.Widget:GetParent") : nullptr;
    }

    static UObject* first_child(UObject* canvas) {
        auto* method = function(L"/Script/UMG.PanelWidget:GetChildAt", 2, 16);
        auto* result = method ? scalar(method, L"ReturnValue", L"ObjectProperty", sizeof(UObject*),
                                       method->GetParmsSize()) : nullptr;
        if (!result || !menu_ui::is_a(canvas, L"/Script/UMG.CanvasPanel")) return nullptr;
        alignas(16) std::array<std::byte, 16> frame{}; // Index zero is the authored tab overlay.
        canvas->ProcessEvent(method, frame.data());
        auto* child = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        return menu_ui::is_a(child, L"/Script/UMG.Overlay") ? child : nullptr;
    }

    static bool set_layout(UObject* slot, const Anchors& layout) {
        return menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetLayout", L"InLayoutData",
                            L"StructProperty", layout);
    }

    static std::optional<std::uint8_t> visibility_of(UObject* widget) {
        auto* field = widget ? scalar(widget, L"Visibility", L"EnumProperty", 1,
                                      widget->GetClassPrivate()->GetPropertiesSize()) : nullptr;
        return field ? std::optional(*field->ContainerPtrToValuePtr<std::uint8_t>(widget)) : std::nullopt;
    }

    static bool visibility(UObject* widget, std::uint8_t value) {
        return menu_ui::set(widget, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", value);
    }

    void refresh_visibility(UObject* widget, std::uint8_t& stored) const {
        const auto current = visibility_of(widget);
        if (!current) return;
        if (selected_) stored = *current;
        visibility(widget, selected_ ? std::uint8_t{1} : stored);
    }

    void allow_child_clicks(const std::array<UObject*, 7>& containers) {
        std::size_t count{};
        for (auto* widget : containers) {
            // HitTestInvisible -> SelfHitTestInvisible. The container stays transparent to input.
            if (visibility_of(widget) == 3 && visibility(widget, 4)) hit_test_changed_[count++] = widget;
        }
    }

    void set_stock_focus(bool visible) const {
        const auto index = current_stock_index();
        if (index < 0 || index >= static_cast<int>(plates_.size())) return;
        auto* plate = plates_[static_cast<std::size_t>(index)].widget.Get();
        constexpr auto path = L"/Game/MadeInAbyss/UI/Option/WBP_OptionTabPlate.WBP_OptionTabPlate_C:SetPanelFocus";
        auto* object = find(path);
        if (!plate || !usable(object) || !object->IsA<UFunction>()) return;
        auto* method = static_cast<UFunction*>(object);
        auto* flag = scalar(method, L"bFlag", L"BoolProperty", 1, method->GetParmsSize());
        if (!flag || method->GetNumParms() != 1 || method->GetParmsSize() != 1) return;
        alignas(8) std::array<std::byte, 1> frame{};
        static_cast<FBoolProperty*>(flag)->SetPropertyValueInContainer(frame.data(), visible);
        plate->ProcessEvent(method, frame.data());
    }

    void tint_title() const {
        const bool highlighted = selected_ || menu_ui::button_state(button_.Get(), L"/Script/UMG.Widget:IsHovered");
        menu_ui::ink(caption_.Get(), highlighted ? std::array<float, 4>{0, 0, 0, 1}
                                                : std::array<float, 4>{1, 1, 1, 1});
    }

    FWeakObjectPtr root_, panel_, button_, tab_box_, caption_, page_, cursor_owner_;
    std::array<Plate, 4> plates_{};
    std::array<FWeakObjectPtr, 7> hit_test_changed_{};
    bool selected_{};
    bool previous_cursor_{};
    std::uint8_t list_visibility_{}, footer_visibility_{};
};
