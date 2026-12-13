/// One same-map presence projected by the stock map widgets.
struct PlayerMapPin {
    PeerId peer{};
    Pose pose{};
    UObject* texture{}; ///< Locally generated portrait, when ready.
    bool rescue{}; ///< An active downed state from this peer's current appearance.

    /// WBP_MiniMapIconPlate keeps important icons on the rim along their rotated map bearing.
    bool fit_minimap(std::array<float, 2>& at, float range) const {
        const float squared = at[0] * at[0] + at[1] * at[1];
        if (!std::isfinite(squared) || !(range > 0.f)) return false;
        if (squared <= range * range) return true;
        if (!rescue) return false;
        const float scale = range / std::sqrt(squared);
        at[0] *= scale;
        at[1] *= scale;
        return true;
    }

    /// SPR_MapDetailPlayer points up at zero degrees in Slate's screen coordinates.
    float bearing(const std::array<float, 2>& at, const std::array<float, 2>& from = {}) const {
        if (!rescue) return 0.f;
        const float x = at[0] - from[0], y = at[1] - from[1];
        return x == 0.f && y == 0.f ? 0.f : std::atan2(x, -y) / DegreesToRadians;
    }
};

/// Painted brush size of the stock WBP_MapStampDetailMap stamp on both maps.
constexpr std::array PlayerMapStampSize{52.0f, 48.0f};

/// Owns one inert icon in an existing map canvas without modifying the game's saved stamps.
class PlayerMapMarker {
    FWeakObjectPtr canvas_, image_, slot_, texture_;
    bool fallback_{}; ///< Reuse the stock arrow while a portrait is being prepared.
    bool rescue_{};
    float bearing_{};
    ULONGLONG pulse_at_{};
    std::array<float, 2> center_{};
    std::array<float, 2> size_{};

    /// Apply a new portrait through the stock UImage API so Slate updates its cached brush.
    static bool style(UObject* image, UObject* texture, bool rescue) {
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
        const std::array<float, 4> color = rescue ? std::array{1.f, 0.04f, 0.06f, 1.f} :
            menu_ui::is_a(texture, L"/Script/Paper2D.PaperSprite") ?
            std::array{0.44f, 0.82f, 1.0f, 1.0f} : std::array{1.0f, 1.0f, 1.0f, 1.0f};
        return menu_ui::set(image, L"/Script/UMG.Image:SetColorAndOpacity", L"InColorAndOpacity", L"StructProperty", color);
    }

public:
    /// Remove only the widget created by this marker.
    void clear() {
        menu_ui::no_args(image_.Get(), L"/Script/UMG.Widget:RemoveFromParent");
        canvas_ = image_ = slot_ = texture_ = FWeakObjectPtr{};
        size_ = {};
        fallback_ = rescue_ = false;
        pulse_at_ = 0;
        bearing_ = 0.f;
    }

    /// Place a centered icon in the supplied stock canvas coordinates.
    bool place(UObject* canvas, UObject* tree, std::array<float, 2> center, std::array<float, 2> size,
               const PlayerMapPin& pin, float bearing) {
        auto* texture = pin.rescue ? nullptr : pin.texture;
        if (!usable(canvas) || !usable(tree) || !std::isfinite(bearing) ||
            !std::isfinite(center[0]) || !std::isfinite(center[1]) ||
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
            if (!image || !menu_ui::stock_brush(menu_ui::image_brush(image), fallback, {}, false) || !style(image, texture, pin.rescue) ||
                !menu_ui::set(image, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty",
                              std::uint8_t{3})) return false; // ESlateVisibility::HitTestInvisible.
            slot = menu_ui::add(canvas, image);
            image_ = image;
            if (!menu_ui::is_a(slot, L"/Script/UMG.CanvasPanelSlot") ||
                !menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetAlignment", L"InAlignment", L"StructProperty",
                              std::array{0.5f, 0.5f}) ||
                !menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetZOrder", L"InZOrder", L"IntProperty", pin.rescue ? 6 : 5)) {
                clear();
                return false;
            }
            canvas_ = canvas;
            slot_ = slot;
            texture_ = texture;
            fallback_ = use_fallback;
            rescue_ = pin.rescue;
        }
        if (texture_.Get() != texture || rescue_ != pin.rescue) {
            if (!style(image, texture, pin.rescue)) return false;
            if (rescue_ != pin.rescue && !menu_ui::set(slot, L"/Script/UMG.CanvasPanelSlot:SetZOrder",
                    L"InZOrder", L"IntProperty", pin.rescue ? 6 : 5)) return false;
            texture_ = texture;
            fallback_ = use_fallback;
            rescue_ = pin.rescue;
        }
        if (bearing_ != bearing) {
            if (!menu_ui::set(image, L"/Script/UMG.Widget:SetRenderTransformAngle", L"Angle", L"FloatProperty", bearing))
                return false;
            bearing_ = bearing;
        }
        // Pulse the existing arrow at most 20 times per second. Restore full opacity on revival.
        if (rescue_ || pulse_at_) {
            const auto now = game_time_ms();
            if (!rescue_ || now >= pulse_at_) {
                const float opacity = rescue_ ? 0.8f + 0.2f * std::cos(static_cast<float>(now % 1000) * 0.36f * DegreesToRadians) : 1.f;
                if (!menu_ui::set(image, L"/Script/UMG.Widget:SetRenderOpacity", L"InOpacity", L"FloatProperty", opacity))
                    return false;
                pulse_at_ = rescue_ ? now + 50 : 0;
            }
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
