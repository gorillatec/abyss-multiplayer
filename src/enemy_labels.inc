namespace enemy_labels {

struct Gauge {
    std::uint16_t id{};
    std::int16_t z{};
};

/// Advertise eligibility only. The owner's camera and local show/hide state belong to that player.
Gauge capture(AActor* actor, const Pose& mesh) {
    auto* plate = object_field(actor, L"BP_EnemyHPGaugeComponent");
    if (!plate || plate->GetOuterPrivate() != actor || enemy_flag(actor, L"bEnableGauge") != true ||
        enemy_flag(actor, L"bInitializedHPGauge") != true) return {};
    const AnimRow row{actor->GetClassPrivate(), actor};
    const auto id = animation_field<std::int32_t>(row, L"EnemyId", L"IntProperty").value_or(0);
    const auto offset = animation_field<float>(row, L"PlateOffsetZ", L"FloatProperty");
    if (id < 1000 || id > 1999 || !offset) return {};
    const auto height = actor_pose(actor).z + *offset - mesh.z;
    if (!std::isfinite(height) || std::abs(height) > 4096.f) return {};
    return {static_cast<std::uint16_t>(id), static_cast<std::int16_t>(std::lround(height))};
}

/// Find the viewer's own copy of a placement. Rescan only for missing or newly streamed actors.
class Territories {
    std::unordered_map<std::uint64_t, FWeakObjectPtr> sites_;
    ULONGLONG next_scan_{};
public:
    bool contains(AActor* player, std::uint64_t key, const Pose& pose, ULONGLONG now) {
        if (!key || !usable(player)) return false;
        auto* world = player->GetWorld();
        const auto resolve = [&]() -> AActor* {
            const auto found = sites_.find(key);
            auto* actor = found == sites_.end() ? nullptr : found->second.Get();
            return usable(actor) && actor->GetWorld() == world ? static_cast<AActor*>(actor) : nullptr;
        };
        auto* site = resolve();
        if (!site && now >= next_scan_) {
            next_scan_ = now + 1000;
            sites_.clear();
            const auto remember = [&](UObject* spawner) {
                if (!usable(spawner) || spawner->GetWorld() != world) return;
                const auto path = spawner->GetPathName();
                if (path.starts_with(MapDirectory)) sites_.try_emplace(guest_spawn_native::placement_key(path), enemy_identity(static_cast<AActor*>(spawner)));
            };
            // Hidden stock residents still know their original placement on the viewer.
            for_each_enemy(player, world, [&](AActor* enemy) {
                remember(authoritative_spawn_source(enemy, world));
            });
            if (!sites_.contains(key)) for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIASpawnBase", remember,
                [](AActor* site) { return static_cast<UObject*>(site)->GetWorld(); });
            site = resolve();
        }
        return site && StockSpawnTerritory{}.contains(site, pose);
    }
};

/// One stock screen-space gauge per visible enemy. The Blueprint supplies its font, name and animated HP bar.
class Plate {
    static constexpr auto Type = L"/Game/MadeInAbyss/UI/HUD/WBP_EnemyHPGauge.WBP_EnemyHPGauge_C";
    FWeakObjectPtr widget_{};
    PlayerHealth health_{};
    std::uint16_t id_{};
    ULONGLONG next_check_{};
    ULONGLONG show_until_{}, next_territory_{};
    bool visible_{};
    std::uint8_t visibility_{255};

    /// Both events are Blueprint-defined. Validate their owning class and parameter layout before dispatch.
    static bool set_health(UObject* widget, std::uint16_t id, PlayerHealth hp, bool initialize) {
        auto* event = widget->GetFunctionByNameInChain(initialize ? L"InitializeParameters" : L"SetHealth");
        if (!usable(event) || event->GetOuterPrivate() != widget->GetClassPrivate() ||
            !event->HasAnyFunctionFlags(FUNC_BlueprintEvent) || event->HasAnyFunctionFlags(FUNC_Static) ||
            event->GetNumParms() != (initialize ? 3 : 2) || event->GetParmsSize() > 16) return false;
        const auto size = event->GetParmsSize();
        auto* value = scalar(event, L"Health", L"FloatProperty", sizeof(float), size);
        if (!value) return false;
        alignas(16) std::array<std::byte, 16> frame{};
        *value->ContainerPtrToValuePtr<float>(frame.data()) = hp.current;
        if (initialize) {
            auto* enemy = scalar(event, L"EnemyId", L"IntProperty", sizeof(std::int32_t), size);
            auto* maximum = scalar(event, L"MaxHealth", L"FloatProperty", sizeof(float), size);
            if (!enemy || !maximum) return false;
            *enemy->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = id;
            *maximum->ContainerPtrToValuePtr<float>(frame.data()) = hp.maximum;
        } else {
            auto* animate = scalar(event, L"IsAnimation", L"BoolProperty", 1, size);
            if (!animate) return false;
            static_cast<FBoolProperty*>(animate)->SetPropertyValueInContainer(frame.data(), true);
        }
        widget->ProcessEvent(event, frame.data());
        return true;
    }

    /// Project with the viewer's camera and apply viewport DPI exactly once.
    static bool position(UObject* widget, UObject* controller, const std::array<float, 3>& point) {
        auto* library = find(L"/Script/UMG.Default__WidgetLayoutLibrary");
        auto* project = function(L"/Script/UMG.WidgetLayoutLibrary:ProjectWorldLocationToWidgetPosition", 5, 32, true);
        auto* place = function(L"/Script/UMG.UserWidget:SetPositionInViewport", 2, 16);
        if (!usable(library) || !project || !place || project->GetOuterPrivate() != library->GetClassPrivate()) return false;
        const auto size = project->GetParmsSize();
        auto* player = scalar(project, L"PlayerController", L"ObjectProperty", sizeof(UObject*), size);
        auto* location = scalar(project, L"WorldLocation", L"StructProperty", sizeof(point), size);
        auto* screen = scalar(project, L"ScreenPosition", L"StructProperty", sizeof(float) * 2, size);
        auto* result = scalar(project, L"ReturnValue", L"BoolProperty", 1, size);
        auto* pos = scalar(place, L"Position", L"StructProperty", sizeof(float) * 2, place->GetParmsSize());
        if (!player || !location || !screen || !result || !pos ||
            !scalar(place, L"bRemoveDPIScale", L"BoolProperty", 1, place->GetParmsSize())) return false;
        alignas(16) std::array<std::byte, 32> frame{};
        *player->ContainerPtrToValuePtr<UObject*>(frame.data()) = controller;
        *location->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = point;
        library->ProcessEvent(project, frame.data());
        if (!static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data())) return false;
        const auto xy = *screen->ContainerPtrToValuePtr<std::array<float, 2>>(frame.data());
        if (!std::isfinite(xy[0]) || !std::isfinite(xy[1])) return false;
        frame.fill(std::byte{});
        *pos->ContainerPtrToValuePtr<std::array<float, 2>>(frame.data()) = xy;
        widget->ProcessEvent(place, frame.data());
        return true;
    }

public:
    /// Stock show is immediate. Leaving the territory or finishing a hit starts a two-second hold.
    void reveal(ULONGLONG now) { show_until_ = now + 2000; }

    /// Detach only this replica's viewport child before retiring or changing worlds.
    void clear() {
        if (auto* widget = widget_.Get()) menu_ui::no_args(widget, L"/Script/UMG.Widget:RemoveFromParent");
        *this = {};
    }

    /// Update only the screen position every frame. Keep visibility tests and failed loads bounded.
    void update(UObject* controller, AActor* replica, const EnemyPresentation* data, PlayerHealth hp, ULONGLONG now,
                Territories& sites, AActor* player, const Pose& local) {
        if (!data || !data->gauge_id || hp.current <= 0 || !usable(controller) || !usable(replica)) {
            if (id_ || show_until_) clear();
            return;
        }
        if (now >= next_territory_) {
            next_territory_ = now + 100;
            if (sites.contains(player, data->gauge_site, local, now)) reveal(now);
        }
        if (now >= show_until_) {
            if (id_) clear();
            return;
        }
        auto* widget = widget_.Get();
        if (!widget) {
            if (now < next_check_ || !menu_ui::is_a(controller, L"/Script/Engine.PlayerController")) return;
            widget = menu_ui::create_shell(controller, Type);
            if (!widget || !set_health(widget, data->gauge_id, hp, true) ||
                !menu_ui::set(widget, L"/Script/MadeInAbyss.MIAHUDWidget:ShowPlate", L"bDisplay", L"BoolProperty", true) ||
                !menu_ui::set(widget, L"/Script/UMG.UserWidget:AddToViewport", L"ZOrder", L"IntProperty", std::int32_t{0})) {
                next_check_ = now + 1000;
                return;
            }
            widget_ = widget;
            if (widget_.Get() != widget) {
                menu_ui::no_args(widget, L"/Script/UMG.Widget:RemoveFromParent");
                next_check_ = now + 1000;
                return;
            }
            health_ = hp;
            id_ = data->gauge_id;
            visibility_ = 255;
        } else if (id_ != data->gauge_id || !(health_ == hp)) {
            if (!set_health(widget, data->gauge_id, hp, id_ != data->gauge_id || health_.maximum != hp.maximum)) return clear();
            id_ = data->gauge_id;
            health_ = hp;
        }
        const auto pose = actor_pose(replica);
        const std::array<float, 3> point{pose.x, pose.y, pose.z + data->gauge_z};
        if (now >= next_check_) {
            next_check_ = now + 100;
            std::array<float, 3> camera{};
            auto* manager = object_field(controller, L"PlayerCameraManager");
            visible_ = manager && menu_ui::is_a(controller, L"/Script/Engine.PlayerController") &&
                components(manager, L"/Script/Engine.PlayerCameraManager:GetCameraLocation", camera) &&
                stock_visibility(static_cast<AActor*>(controller), camera, point, {}, {}, true);
        }
        const std::uint8_t desired = visible_ && position(widget, controller, point) ? 3 : 2;
        if (visibility_ != desired && menu_ui::set(widget, L"/Script/UMG.Widget:SetVisibility",
            L"InVisibility", L"EnumProperty", desired)) visibility_ = desired; // HitTestInvisible / Hidden
    }
};

} // namespace enemy_labels
