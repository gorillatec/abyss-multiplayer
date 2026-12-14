/// One same-map presence projected by the stock map widgets.
struct PlayerMapPin {
    PeerId peer{};
    Pose pose{};
    UObject* texture{}; ///< Locally generated portrait, when ready.
};

/// Painted brush size of the stock WBP_MapStampDetailMap stamp on both maps.
constexpr std::array PlayerMapStampSize{52.0f, 48.0f};

/// Owns one inert icon in an existing map canvas without modifying the game's saved stamps.
class PlayerMapMarker {
    FWeakObjectPtr canvas_, image_, slot_, texture_;
    bool fallback_{}; ///< Reuse the stock arrow while a portrait is being prepared.
    std::array<float, 2> center_{};
    std::array<float, 2> size_{};

    /// Apply a new portrait through the stock UImage API so Slate updates its cached brush.
    static bool style(UObject* image, UObject* texture) {
        if (!menu_ui::set(image, L"/Script/UMG.Image:SetBrushResourceObject", L"ResourceObject",
                          L"ObjectProperty", texture)) {
            auto* set_brush = function(L"/Script/UMG.Image:SetBrush", 1, 512);
            const auto current = menu_ui::image_brush(image);
            if (!set_brush || !current.type) return false;
            alignas(16) std::array<std::byte, 512> frame{};
            const auto brush = menu_ui::struct_storage(set_brush, frame.data(), set_brush->GetParmsSize(),
                                                        L"InBrush", L"/Script/SlateCore.SlateBrush");
            const auto* resource = brush.type == current.type ? scalar(brush.type, L"ResourceObject", L"ObjectProperty",
                sizeof(UObject*), brush.type->GetStructureSize()) : nullptr;
            if (!resource) return false;
            brush.field->InitializeValue_InContainer(frame.data());
            brush.field->CopyCompleteValue(brush.data, current.data);
            *resource->ContainerPtrToValuePtr<UObject*>(brush.data) = texture;
            image->ProcessEvent(set_brush, frame.data());
            brush.field->DestroyValue_InContainer(frame.data());
        }
        const auto color = menu_ui::is_a(texture, L"/Script/Paper2D.PaperSprite") ?
            std::array{0.44f, 0.82f, 1.0f, 1.0f} : std::array{1.0f, 1.0f, 1.0f, 1.0f};
        return menu_ui::set(image, L"/Script/UMG.Image:SetColorAndOpacity", L"InColorAndOpacity", L"StructProperty", color);
    }

public:
    /// Remove only the widget created by this marker.
    void clear() {
        menu_ui::no_args(image_.Get(), L"/Script/UMG.Widget:RemoveFromParent");
        canvas_ = image_ = slot_ = texture_ = FWeakObjectPtr{};
        size_ = {};
        fallback_ = false;
    }

    /// Place a centered icon in the supplied stock canvas coordinates.
    bool place(UObject* canvas, UObject* tree, std::array<float, 2> center, std::array<float, 2> size,
               UObject* texture) {
        if (!usable(canvas) || !usable(tree) || !std::isfinite(center[0]) || !std::isfinite(center[1]) ||
            !(size[0] > 0.0f && size[1] > 0.0f) || !std::isfinite(size[0]) || !std::isfinite(size[1])) return false;
        const std::string_view fallback =
            "/Game/MadeInAbyss/UI/Menu/Map/Textures/SPR_MapDetailPlayer.SPR_MapDetailPlayer";
        const bool use_fallback = !usable(texture);
        if (use_fallback && fallback_) texture = texture_.Get();
        if (!usable(texture)) texture = load_typed_asset(fallback, L"/Script/Paper2D.PaperSprite", L"PaperSprite");
        if (!usable(texture)) return false;
        auto* image = image_.Get();
        auto* slot = slot_.Get();
        if (canvas_.Get() != canvas || !usable(image) || !usable(slot)) {
            clear();
            if (!menu_ui::is_a(canvas, L"/Script/UMG.CanvasPanel")) return false;
            image = menu_ui::make_widget(tree, L"/Script/UMG.Image");
            if (!image || !menu_ui::stock_brush(menu_ui::image_brush(image), fallback, {}, false) || !style(image, texture) ||
                !menu_ui::set(image, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty",
                              std::uint8_t{3})) return false; // ESlateVisibility::HitTestInvisible.
            slot = menu_ui::add(canvas, image);
            image_ = image;
            if (!menu_ui::is_a(slot, L"/Script/UMG.CanvasPanelSlot") ||
                !menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetAlignment", L"InAlignment", L"StructProperty",
                              std::array{0.5f, 0.5f}) ||
                !menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetZOrder", L"InZOrder", L"IntProperty", 5)) {
                clear();
                return false;
            }
            canvas_ = canvas;
            slot_ = slot;
            texture_ = texture;
            fallback_ = use_fallback;
        }
        if (texture_.Get() != texture) {
            if (!style(image, texture)) return false;
            texture_ = texture;
            fallback_ = use_fallback;
        }
        if (!size_[0] || center_ != center) {
            if (!menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetPosition", L"InPosition", L"StructProperty", center))
                return false;
            center_ = center;
        }
        if (size_ != size) {
            if (!menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetSize", L"InSize", L"StructProperty", size))
                return false;
            size_ = size;
        }
        return true;
    }
};
