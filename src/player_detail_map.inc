/// Adds party locations to the stock detail atlas while it is displaying the current world.
class PlayerDetailMap {
    static constexpr auto ScreenClass =
        L"/Game/MadeInAbyss/UI/Menu/Map/WBP_MenuScreen_Map.WBP_MenuScreen_Map_C";
    static constexpr auto PanelClass =
        L"/Game/MadeInAbyss/UI/Menu/Map/WBP_MapDetailMapIconPanel.WBP_MapDetailMapIconPanel_C";

    FWeakObjectPtr active_panel_; ///< A different menu instance owns a different icon canvas.
    std::unordered_map<PeerId, PlayerMapMarker> markers_; ///< One widget per visible party member.

    /// Reads a stock integer without modifying the atlas, selected map, or game instance.
    static std::optional<std::int32_t> number(UObject* object, const wchar_t* name) {
        if (!usable(object)) return {};
        auto* field = scalar(object, name, L"IntProperty", sizeof(std::int32_t),
                             object->GetClassPrivate()->GetPropertiesSize());
        return field ? std::optional{*field->ContainerPtrToValuePtr<std::int32_t>(object)} : std::nullopt;
    }

    /// Stays out of the whole-region overview and stock fast travel screen.
    static bool visible(UObject* widget) {
        auto* call = function(L"/Script/UMG.Widget:IsVisible", 1, 8);
        if (!usable(widget) || !call || !widget->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        auto* result = scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize());
        if (!result) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        widget->ProcessEvent(call, frame.data());
        return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    /// Follows the controller's actual map tab and the same selected-map check as its own arrow.
    static UObject* panel(AActor* player) {
        auto* controller = object_field(player, L"Controller");
        if (!controller || !stock_menu_flag(controller, L"bShowedMenu")) return nullptr;
        auto* screen = object_field(object_field(controller, L"MenuWidget"), L"CurrentMenuScreen");
        if (!menu_ui::is_a(screen, ScreenClass)) return nullptr;
        auto* layout = object_field(screen, L"WBP_MapDetailMapLayout");
        auto* panel = object_field(layout, L"WBP_MapDetailMapIconPanel");
        if (!menu_ui::is_a(panel, PanelClass) || !stock_menu_flag(panel, L"bInitialized") ||
            !visible(screen) || !visible(layout) || !visible(panel)) return nullptr;
        const auto selected = number(panel, L"MapId");
        const auto current = number(object_field(player->GetWorld(), L"OwningGameInstance"), L"PlayMapNo");
        return selected && current && *selected == *current ? panel : nullptr;
    }

    /// Reads a validated UE4.25 FVector2D from checked stock widget storage.
    static std::optional<std::array<float, 2>> vector(UObject* schema, void* data, size_t size, const wchar_t* name) {
        const auto member = menu_ui::struct_storage(schema, data, size, name, L"/Script/CoreUObject.Vector2D");
        if (!member.type || member.type->GetStructureSize() != sizeof(std::array<float, 2>)) return {};
        std::array<float, 2> output{};
        std::memcpy(output.data(), member.data, sizeof(output));
        return std::isfinite(output[0]) && std::isfinite(output[1]) ? std::optional{output} : std::nullopt;
    }

    /// The retail Blueprint already projects world positions into its rotated atlas coordinates.
    struct Projection {
        UFunction* call{};
        FProperty* location{};
        FProperty* translation{};

        explicit Projection(UObject* panel) {
            call = panel->GetFunctionByNameInChain(L"GetIconPosition");
            if (!usable(call) || call->GetOuterPrivate() != menu_ui::class_at(PanelClass) ||
                call->HasAnyFunctionFlags(FUNC_Native | FUNC_Static) || call->GetNumParms() != 2 ||
                call->GetParmsSize() > 32) {
                call = nullptr;
                return;
            }
            location = field(L"Location", L"/Script/CoreUObject.Vector", sizeof(std::array<float, 3>));
            translation = field(L"Translation", L"/Script/CoreUObject.Vector2D", sizeof(std::array<float, 2>));
        }

        FProperty* field(const wchar_t* name, const wchar_t* type, size_t bytes) const {
            auto* value = scalar(call, name, L"StructProperty", bytes, call->GetParmsSize());
            return value && static_cast<FStructProperty*>(value)->GetStruct().Get() == find(type) ? value : nullptr;
        }

        std::optional<std::array<float, 2>> project(UObject* panel, const Pose& pose) const {
            if (!location || !translation || !finite(pose)) return {};
            alignas(16) std::array<std::byte, 32> frame{};
            *location->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = {pose.x, pose.y, pose.z};
            panel->ProcessEvent(call, frame.data());
            const auto at = *translation->ContainerPtrToValuePtr<std::array<float, 2>>(frame.data());
            return std::isfinite(at[0]) && std::isfinite(at[1]) ? std::optional{at} : std::nullopt;
        }
    };

public:
    /// Removes only widgets added by the multiplayer mod.
    void clear() {
        for (auto& [peer, marker] : markers_) marker.clear();
        markers_.clear();
        active_panel_ = FWeakObjectPtr{};
    }

    /// Positions remote markers in the stock canvas, using its transform for pan and zoom.
    void update(AActor* local_player, MapId map, std::span<const PlayerMapPin> pins) {
        auto* view = map && usable(local_player) && !pins.empty() ? panel(local_player) : nullptr;
        if (view != active_panel_.Get()) clear();
        if (!view) return;
        const auto size = view->GetClassPrivate()->GetPropertiesSize();
        const auto origin = vector(view->GetClassPrivate(), view, size, L"MapPosition");
        const auto atlas = vector(view->GetClassPrivate(), view, size, L"MapSize");
        auto* canvas = object_field(view, L"IconCanvasPanel");
        auto* tree = object_field(view, L"WidgetTree");
        if (!origin || !atlas || (*atlas)[0] <= 0.0f || (*atlas)[1] <= 0.0f ||
            !menu_ui::is_a(canvas, L"/Script/UMG.CanvasPanel") || !tree || tree->GetOuterPrivate() != view) {
            clear();
            return;
        }
        const auto transform = menu_ui::struct_storage(view->GetClassPrivate(), view, size, L"RenderTransform",
                                                       L"/Script/UMG.WidgetTransform");
        const auto scale = transform.type ? vector(transform.type, transform.data, transform.type->GetStructureSize(), L"Scale") :
                                            std::nullopt;
        // The stock map uses the inverse panel scale to keep the local arrow the same size while zooming.
        const float zoom = std::clamp(scale ? (*scale)[0] : 1.0f, 0.1f, 10.0f);
        const std::array marker_size{PlayerMapStampSize[0] / zoom, PlayerMapStampSize[1] / zoom};
        const Projection projection(view);
        // Only project the local player when a rescue arrow needs a heading.
        const auto local = std::ranges::any_of(pins, &PlayerMapPin::rescue) ?
            projection.project(view, actor_pose(local_player)) : std::nullopt;
        active_panel_ = view;
        std::array<PeerId, MaxPlayers> shown{};
        std::size_t count{};
        for (const auto& pin : pins) {
            if (!pin.peer || count == shown.size()) continue;
            auto at = projection.project(view, pin.pose);
            if (!at) continue;
            const float bearing = local ? pin.bearing(*at, *local) : 0.f;
            if (pin.rescue) {
                for (std::size_t i = 0; i < 2; ++i) {
                    const float inset = std::min(marker_size[i], (*atlas)[i]) * 0.5f;
                    (*at)[i] = std::clamp((*at)[i], (*origin)[i] + inset, (*origin)[i] + (*atlas)[i] - inset);
                }
            } else if ((*at)[0] < (*origin)[0] || (*at)[1] < (*origin)[1] ||
                       (*at)[0] > (*origin)[0] + (*atlas)[0] || (*at)[1] > (*origin)[1] + (*atlas)[1]) continue;
            if (markers_[pin.peer].place(canvas, tree, *at, marker_size, pin, bearing)) shown[count++] = pin.peer;
        }
        for (auto it = markers_.begin(); it != markers_.end();) {
            if (std::find(shown.begin(), shown.begin() + count, it->first) != shown.begin() + count) {
                ++it;
            } else {
                it->second.clear();
                it = markers_.erase(it);
            }
        }
    }
};
