/// Draws same-map party positions against the stock minimap atlas and compass.
class PlayerMinimap {
    using Point = std::array<float, 2>;
    using Location = std::array<float, 3>;

    static constexpr auto MinimapClass = L"/Game/MadeInAbyss/UI/HUD/MiniMap/WBP_MiniMap.WBP_MiniMap_C";
    static constexpr auto AtlasClass = L"/Game/MadeInAbyss/UI/Menu/Map/Atlas/WBP_MapAtlasBase.WBP_MapAtlasBase_C";
    static constexpr auto IconPlateClass =
        L"/Game/MadeInAbyss/UI/HUD/MiniMap/WBP_MiniMapIconPlate.WBP_MiniMapIconPlate_C";
    static constexpr auto ProjectionClass =
        L"/Game/MadeInAbyss/UI/Menu/Map/BPFL_MenuScreenMap.BPFL_MenuScreenMap_C";

    std::unordered_map<PeerId, PlayerMapMarker> markers_;
    FWeakObjectPtr canvas_;
    MapId map_{};
    Point east_{}, north_{}; ///< Atlas displacement for one world centimetre along X and Y.
    float range_{}; ///< Radius available to the center of a portrait.

    void hide_markers() {
        for (auto& [peer, marker] : markers_) marker.clear();
        markers_.clear();
        canvas_ = FWeakObjectPtr{};
    }

    template<class Value>
    static std::optional<Value> number(UObject* receiver, const wchar_t* name, std::wstring_view kind) {
        if (!usable(receiver)) return std::nullopt;
        auto* property = scalar(receiver, name, kind, sizeof(Value), receiver->GetClassPrivate()->GetPropertiesSize());
        if (!property) return std::nullopt;
        return *property->ContainerPtrToValuePtr<Value>(receiver);
    }

    static UClass* class_at(const wchar_t* path) {
        auto* object = find(path);
        return usable(object) && object->IsA<UClass>() ? static_cast<UClass*>(object) : nullptr;
    }

    /// Read the same atlas coordinate guide widget that the Blueprint reads every time it draws its icons.
    static UObject* coordinate_guide(UObject* atlas) {
        if (!atlas) return nullptr;
        auto* atlas_type = class_at(AtlasClass);
        if (!atlas_type || !atlas->IsA(atlas_type)) return nullptr;
        auto* guide = atlas->GetFunctionByNameInChain(L"GetMapCoordinateGuide");
        if (!usable(guide) || guide->GetOuterPrivate() != atlas_type || guide->GetNumParms() != 1 || guide->GetParmsSize() != 8)
            return nullptr;
        auto* box = scalar(guide, L"SizeBox", L"ObjectProperty", sizeof(UObject*), guide->GetParmsSize());
        if (!box) return nullptr;
        alignas(8) std::array<std::byte, 8> frame{};
        atlas->ProcessEvent(guide, frame.data());
        auto* widget = *box->ContainerPtrToValuePtr<UObject*>(frame.data());
        return object_field(widget, L"Slot");
    }

    template<class Value>
    static std::optional<Value> getter(UObject* receiver, const wchar_t* method, std::wstring_view kind) {
        auto* call = function(method, 1, sizeof(Value));
        auto* owner = call ? static_cast<UClass*>(call->GetOuterPrivate()) : nullptr;
        if (!call || !usable(receiver) || !usable(owner) || !receiver->IsA(owner)) return std::nullopt;
        auto* result = scalar(call, L"ReturnValue", kind, sizeof(Value), call->GetParmsSize());
        if (!result) return std::nullopt;
        alignas(8) std::array<std::byte, sizeof(Value)> frame{};
        receiver->ProcessEvent(call, frame.data());
        return *result->ContainerPtrToValuePtr<Value>(frame.data());
    }

    /// Holds the retail Blueprint function's shared parameters across calls for one map update.
    struct Projection {
        UObject* library{};
        UFunction* call{};
        FProperty* location{};
        FProperty* projected{};
        alignas(8) std::array<std::byte, 88> frame{};

        bool bind(UObject* minimap, UObject* slot) {
            auto* type = class_at(ProjectionClass);
            if (!type) return false;
            library = type->GetClassDefaultObject().Get();
            if (!usable(library) || library->GetClassPrivate() != type) return false;
            call = library->GetFunctionByNameInChain(L"GetMapIconPosition");
            if (!usable(call) || call->GetOuterPrivate() != type || call->GetNumParms() != 9 ||
                call->GetParmsSize() > frame.size() || !call->HasAnyFunctionFlags(FUNC_Static)) return false;
            const auto extent = call->GetParmsSize();
            location = scalar(call, L"Location", L"StructProperty", sizeof(Location), extent);
            projected = scalar(call, L"Position", L"StructProperty", sizeof(Point), extent);
            auto* context = scalar(call, L"__WorldContext", L"ObjectProperty", sizeof(UObject*), extent);
            if (!location || !projected || !context) return false;
            *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = minimap;
            const auto put = [&]<class Value>(const wchar_t* name, const std::optional<Value>& value, std::wstring_view kind) {
                auto* property = scalar(call, name, kind, sizeof(Value), extent);
                if (!property || !value) return false;
                *property->ContainerPtrToValuePtr<Value>(frame.data()) = *value;
                return true;
            };
            const auto top = number<Location>(minimap, L"LeftTopLocation", L"StructProperty");
            const auto bottom = number<Location>(minimap, L"RightBottomLocation", L"StructProperty");
            const auto forward = number<Location>(minimap, L"DetailActorForward", L"StructProperty");
            const auto scale = number<float>(minimap, L"MapScale", L"FloatProperty");
            const auto position = getter<Point>(slot, L"/Script/UMG.CanvasPanelSlot:GetPosition", L"StructProperty");
            const auto size = getter<Point>(slot, L"/Script/UMG.CanvasPanelSlot:GetSize", L"StructProperty");
            if (!top || !bottom || !forward || !scale || !size ||
                !(std::hypot((*bottom)[0] - (*top)[0], (*bottom)[1] - (*top)[1]) > 1.0f) ||
                !(std::hypot((*forward)[0], (*forward)[1]) > 0.01f) ||
                !std::isfinite(*scale) || *scale <= 0.0f || !((*size)[0] > 0.0f && (*size)[1] > 0.0f))
                return false;
            return put(L"LeftTopLocation", top, L"StructProperty") &&
                   put(L"RightBottomLocation", bottom, L"StructProperty") &&
                   put(L"DetailActorForward", forward, L"StructProperty") &&
                   put(L"MapScale", scale, L"FloatProperty") &&
                   put(L"MapPosition", position, L"StructProperty") &&
                   put(L"MapSize", size, L"StructProperty");
        }

        std::optional<Point> point(const Pose& pose) {
            if (!std::isfinite(pose.x) || !std::isfinite(pose.y) || !std::isfinite(pose.z)) return std::nullopt;
            *location->ContainerPtrToValuePtr<Location>(frame.data()) = {pose.x, pose.y, pose.z};
            *projected->ContainerPtrToValuePtr<Point>(frame.data()) = {};
            library->ProcessEvent(call, frame.data());
            const auto result = *projected->ContainerPtrToValuePtr<Point>(frame.data());
            return std::isfinite(result[0]) && std::isfinite(result[1]) ? std::optional{result} : std::nullopt;
        }
    };

    /// Sample the stock linear XY projection once per layout refresh. Its translation cancels
    /// for relative positions, so no Blueprint calls or UE pointers are needed per peer.
    bool calibrate(UObject* minimap, UObject* plate) {
        auto* slot = coordinate_guide(object_field(minimap, L"MapAtlas"));
        const auto radius = number<float>(plate, L"DistanceEdge", L"FloatProperty");
        const float inset = 0.5f * std::hypot(PlayerMapStampSize[0], PlayerMapStampSize[1]);
        Projection projection;
        if (!slot || !radius || !std::isfinite(*radius) || *radius <= inset || !projection.bind(minimap, slot)) return false;
        constexpr float span = 10000.0f; // A 100 m sample avoids subtracting nearly identical map coordinates.
        const auto zero = projection.point({});
        const auto x = projection.point({span, 0, 0});
        const auto y = projection.point({0, span, 0});
        if (!zero || !x || !y) return false;
        for (std::size_t i = 0; i < 2; ++i) {
            east_[i] = ((*x)[i] - (*zero)[i]) / span;
            north_[i] = ((*y)[i] - (*zero)[i]) / span;
        }
        range_ = *radius - inset;
        return true;
    }

public:
    // The stock map tab calls ResetIcons on close. Ordinary minimap ticks only
    // move the existing icons, so a remote edit needs the same rebuild.
    static bool refresh_stamps(UObject* controller) {
        auto* hud = object_field(controller, L"WBP_HUDLayout");
        auto* minimap = object_field(hud, L"WBP_MiniMap");
        if (!minimap || minimap->GetClassPrivate() != class_at(MinimapClass) ||
            stock_menu_flag(minimap, L"bUnknownArea") || !object_field(minimap, L"MapAtlas") ||
            !object_field(minimap, L"WBP_MiniMapIconPlate") ||
            !object_field(minimap, L"WBP_MiniMapIconPlate_Foreground")) return false;
        auto* reset = minimap->GetFunctionByNameInChain(L"ResetIcons");
        if (!usable(reset) || reset->GetOuterPrivate() != minimap->GetClassPrivate() ||
            !reset->HasAnyFunctionFlags(FUNC_BlueprintEvent) || reset->GetNumParms() || reset->GetParmsSize())
            return false;
        minimap->ProcessEvent(reset, nullptr);
        return true;
    }

    void clear() {
        hide_markers();
        map_ = 0;
    }

    /// Follow the rendered characters and the stock compass angle on every gameplay frame.
    void update(AActor* local_player, MapId map, const Pose& origin, std::span<const PlayerMapPin> pins, bool refresh) {
        if (!usable(local_player) || !map || pins.empty()) {
            clear();
            return;
        }
        if (map_ != map) {
            clear();
            map_ = map;
        }
        auto* hud = object_field(object_field(local_player, L"Controller"), L"WBP_HUDLayout");
        auto* minimap = object_field(hud, L"WBP_MiniMap");
        auto* plate = object_field(minimap, L"WBP_MiniMapIconPlate_Foreground");
        // Indoor scenes and cutscenes may have no map. Don't resolve absent UI Blueprints.
        if (!plate || stock_menu_flag(minimap, L"bUnknownArea")) {
            hide_markers();
            return;
        }
        auto* canvas = object_field(plate, L"IconCanvasPanel");
        auto* tree = object_field(plate, L"WidgetTree");
        const auto angle = getter<float>(object_field(minimap, L"MapAtlasParent"),
            L"/Script/UMG.Widget:GetRenderTransformAngle", L"FloatProperty");
        const bool replacing = canvas_.Get() != canvas;
        if (!canvas || !tree || !angle || !std::isfinite(*angle) ||
            ((replacing || refresh) && (minimap->GetClassPrivate() != class_at(MinimapClass) ||
                plate->GetClassPrivate() != class_at(IconPlateClass) || !calibrate(minimap, plate)))) {
            hide_markers();
            return;
        }
        if (replacing) {
            hide_markers();
            canvas_ = canvas;
        }
        // The foreground plate stays upright while the atlas parent rotates for either compass setting.
        const float sine = std::sin(*angle * DegreesToRadians), cosine = std::cos(*angle * DegreesToRadians);
        std::array<PeerId, MaxGuests> drawn{};
        std::size_t count = 0;
        for (const auto& pin : pins) {
            if (!pin.peer || count == drawn.size()) continue;
            const float x = pin.pose.x - origin.x, y = pin.pose.y - origin.y;
            const float dx = x * east_[0] + y * north_[0], dy = x * east_[1] + y * north_[1];
            const Point center{dx * cosine - dy * sine, dx * sine + dy * cosine};
            const float squared = center[0] * center[0] + center[1] * center[1];
            if (!std::isfinite(squared) || !(range_ > 0.f) || squared > range_ * range_) continue;
            if (markers_[pin.peer].place(canvas, tree, center, PlayerMapStampSize, pin.texture))
                drawn[count++] = pin.peer;
        }
        const auto end = drawn.begin() + count;
        for (auto it = markers_.begin(); it != markers_.end();) {
            if (std::find(drawn.begin(), end, it->first) != end) {
                ++it;
            } else {
                it->second.clear();
                it = markers_.erase(it);
            }
        }
    }
};
