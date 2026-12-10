/// Extends the retail Settings tree while leaving its four native option indices intact.
class SettingsMultiplayerTab {
    using Anchors = std::array<float, 10>;
    using ChildSize = std::array<std::byte, 8>;
    static constexpr const wchar_t* PlateNames[] = {
        L"WBP_OptionTabPlate_00", L"WBP_OptionTabPlate_01",
        L"WBP_OptionTabPlate_02", L"WBP_OptionTabPlate_03"
    };
    static constexpr std::string_view FocusArt =
        "/Game/MadeInAbyss/UI/Option/Textures/SPR_OptionTabPlateFocus.SPR_OptionTabPlateFocus";

    /// Holds original stock layout values for this live widget, including when it is reused.
    struct Plate {
        FWeakObjectPtr widget;
        FWeakObjectPtr row_slot;
        FWeakObjectPtr inner_slot;
        ChildSize size{};
        Anchors layout{};
    };

public:
    /// Recognizes just the stock PC Settings screen, independent of which stock menu opened it.
    static bool matches(UObject* widget) {
        static const FName name(L"WBP_OptionLayout_C", FNAME_Add);
        return widget && widget->GetClassPrivate() && widget->GetClassPrivate()->GetNamePrivate() == name;
    }

    /// Appends a clickable tab and fits the original plates into the same row.
    bool attach(UObject* layout) {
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
            auto* row_slot = object_field(widget, L"Slot");
            auto* canvas = object_field(object_field(widget, L"WidgetTree"), L"RootWidget");
            auto* overlay = first_child(canvas);
            auto* inner_slot = object_field(overlay, L"Slot");
            if (!owner || (row && row != owner) || !menu_ui::is_a(owner, L"/Script/UMG.HorizontalBox") ||
                !read_struct(row_slot, L"Size", L"/Script/UMG.SlateChildSize", plates[i].size) ||
                !read_struct(inner_slot, L"LayoutData", L"/Script/UMG.AnchorData", plates[i].layout)) return false;
            row = owner;
            plates[i].widget = widget;
            plates[i].row_slot = row_slot;
            plates[i].inner_slot = inner_slot;
        }

        auto* button = menu_ui::make_widget(tree, L"/Script/UMG.Button");
        auto* label = menu_ui::make_widget(tree, L"/Script/UMG.TextBlock");
        auto* page = menu_ui::make_widget(tree, L"/Script/UMG.SizeBox");
        auto* caption = menu_ui::add(button, label);
        if (!caption || !page || !menu_ui::set_button_style(button) || !menu_ui::set_font(label, 22) ||
            !menu_ui::set_text(label, L"/Script/UMG.TextBlock:SetText", L"InText", L"Multiplayer Options") ||
            !menu_ui::bind_button_signal(button, L"OnClicked", menu_ui::click_method())) return false;
        menu_ui::set_button_padding(caption, {8, 4, 8, 4});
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
        caption_ = label;
        page_ = page;
        plates_ = plates;
        menu_ui::show(page, false);
        auto* page_slot = menu_ui::add(list_parent, page);
        auto* new_slot = menu_ui::add(row, button);
        ChildSize fill{};
        const float weight = 1.0f;
        std::memcpy(fill.data(), &weight, sizeof(weight));
        fill[sizeof(weight)] = std::byte{1}; // ESlateSizeRule::Fill.
        constexpr Anchors stretch{0, 0, 0, 0, 0, 0, 1, 1, 0, 0};
        constexpr std::array<float, 4> gap{8, 0, 0, 0};
        bool fitted = set_layout(page_slot, list_layout) && set_size(new_slot, fill) &&
            menu_ui::set(new_slot, L"/Script/UMG.HorizontalBoxSlot:SetPadding", L"InPadding", L"StructProperty", gap);
        for (const auto& plate : plates_) {
            fitted = fitted && set_size(plate.row_slot.Get(), fill) && set_layout(plate.inner_slot.Get(), stretch);
        }
        if (!fitted) clear();
        return fitted;
    }

    /// Switches content and art without setting a fifth value on the game's category enum.
    void select(bool selected, bool restore_focus = true) {
        if (selected_ == selected || !root_.Get()) return;
        selected_ = selected;
        set_stock_focus(!selected);
        auto* button = button_.Get();
        menu_ui::set_button_art(button, selected ? FocusArt : menu_ui::OptionTab,
                                FocusArt, menu_ui::OptionTabMargins, false);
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
            set_size(plate.row_slot.Get(), plate.size);
            set_layout(plate.inner_slot.Get(), plate.layout);
        }
        menu_ui::no_args(button_.Get(), L"/Script/UMG.Widget:RemoveFromParent");
        menu_ui::no_args(page_.Get(), L"/Script/UMG.Widget:RemoveFromParent");
        *this = {};
    }

    UObject* root() const { return root_.Get(); }
    UObject* page() const { return page_.Get(); }
    bool selected() const { return selected_; }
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

    static bool set_size(UObject* slot, const ChildSize& size) {
        return menu_ui::set(slot, L"/Script/UMG.HorizontalBoxSlot:SetSize", L"InSize", L"StructProperty", size);
    }

    static bool set_layout(UObject* slot, const Anchors& layout) {
        return menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetLayout", L"InLayoutData",
                            L"StructProperty", layout);
    }

    void refresh_visibility(UObject* widget, std::uint8_t& stored) const {
        auto* field = widget ? scalar(widget, L"Visibility", L"EnumProperty", 1,
                                      widget->GetClassPrivate()->GetPropertiesSize()) : nullptr;
        if (!field) return;
        if (selected_) stored = *field->ContainerPtrToValuePtr<std::uint8_t>(widget);
        menu_ui::set(widget, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty",
                     selected_ ? std::uint8_t{1} : stored);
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

    FWeakObjectPtr root_, panel_, button_, caption_, page_;
    std::array<Plate, 4> plates_{};
    bool selected_{};
    std::uint8_t list_visibility_{}, footer_visibility_{};
};
