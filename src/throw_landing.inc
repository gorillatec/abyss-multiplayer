/// One-shot, game-thread handoff from an authenticated remote landing to the map owner's stock drops.
/// The session consumes the launch ID before dispatch. Only the original thrower uses inventory.
namespace throw_landing {
constexpr auto Apple = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Apple.BP_GM_Apple_C";
constexpr auto AppleParent = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Apple_Logic.BP_GM_Apple_Logic_C";
constexpr auto LureParent = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_LureItemBase.BP_GM_LureItemBase_C";

/// BP_MIAGameInstance.InitializeMapGimmicks pairs these two local arrays by index.
std::wstring lure_class(UObject* game, std::int32_t item) {
    const int stride = FSoftObjectPtr::StaticSize();
    auto* ids = stock_array_view(game, L"LureItemIds", L"IntProperty", sizeof(item));
    auto* classes = stock_array_view(game, L"LureItemClasses", L"SoftClassProperty", stride);
    if (!ids || !classes || ids->Num() != classes->Num()) return {};
    for (int i = 0; i < ids->Num(); ++i) {
        if (static_cast<const std::int32_t*>(ids->GetData())[i] != item) continue;
        const auto* value = static_cast<const std::byte*>(classes->GetData()) + i * stride;
        const auto& path = reinterpret_cast<const FSoftObjectPtr*>(value)->ToSoftObjectPath();
        if (!path.IsAsset()) return {};
        auto name = path.GetAssetPathName().ToString();
        if (name.starts_with(L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_") && name.ends_with(L"_C"))
            return name;
        break;
    }
    return {};
}

bool matches(UObject* object, std::int32_t item, bool timed) {
    const AnimRow row{object->GetClassPrivate(), object};
    const auto id = animation_field<std::int32_t>(row, L"ItemId", L"IntProperty");
    const auto lure = animation_field<std::int32_t>(row, L"LureItemID", L"IntProperty");
    // Spheres specify only LureItemID. Smoke signals specify only ItemId.
    return timed ? ((id == item && (lure == 0 || lure == item)) || (id == 0 && lure == item))
                 : (id == item && lure == item);
}

/// BP_Projectile_3901Apple adds the stock sequence tag after AddGimmick.
bool tag_apple(AActor* actor) {
    auto* tags = stock_array_view(actor, L"Tags", L"NameProperty", sizeof(FName));
    if (!tags) return false;
    static const FName hide(L"HideInSequence", FNAME_Add);
    const auto* names = static_cast<const FName*>(tags->GetData());
    if (!tags->Num() || std::find(names, names + tags->Num(), hide) == names + tags->Num()) {
        const int index = tags->Add(1, sizeof(FName), alignof(FName));
        static_cast<FName*>(tags->GetData())[index] = hide;
    }
    return true;
}

/// UE 4.25 FRotator::Quaternion, using the child actor's final rotation and stock unit scale.
ItemTransform transform_for(const PlayerThrowEvent& event) {
    const auto half = DegreesToRadians * 0.5f;
    const auto sp = std::sin(event.pitch * half), cp = std::cos(event.pitch * half);
    const auto sy = std::sin(event.pose.yaw * half), cy = std::cos(event.pose.yaw * half);
    const auto sr = std::sin(event.roll * half), cr = std::cos(event.roll * half);
    return {{cr*sp*sy - sr*cp*cy, -cr*sp*cy - sr*cp*sy, cr*cp*sy - sr*sp*cy, cr*cp*cy + sr*sp*sy},
            {event.pose.x, event.pose.y, event.pose.z}, {1, 1, 1}};
}

// IsActivated requires a particle. The stock clock still counts down without it.
// A reset component holds a full timer and a transferred donor retains stale seconds.
struct DeviceClock {
    float duration{}, remaining{};
    bool running() const { return remaining > 0 && remaining < duration && duration <= 750; }
};

std::optional<DeviceClock> device_clock(AActor* actor) {
    auto* device = object_field(actor, L"MIATimedDevice");
    if (!device || device->GetOuterPrivate() != actor ||
        !menu_ui::is_a(device, L"/Script/MadeInAbyss.MIATimedDeviceComponent") ||
        enemy_flag(device, L"bTransferred") != false) return {};
    const AnimRow row{device->GetClassPrivate(), device};
    const auto duration = animation_field<float>(row, L"DurationTime", L"FloatProperty");
    const auto remaining = animation_field<float>(row, L"RemainTime", L"FloatProperty");
    if (!duration || !remaining || !(*duration > 0 && *duration <= 750) || !std::isfinite(*remaining) ||
        *remaining > *duration) return {};
    return DeviceClock{*duration, *remaining};
}

/// Remote devices are local to this map assignment. Only their own native component measures time.
class Devices {
    struct Child {
        FWeakObjectPtr actor;
        ULONGLONG verify_by;
        float limit;
    };
    std::vector<Child> children_;
public:
    void update(UWorld* world, bool owns_world) {
        if (children_.empty()) return;
        const auto now = game_time_ms();
        std::erase_if(children_, [=](Child& entry) {
            auto* child = static_cast<AActor*>(entry.actor.Get());
            if (!usable(child)) return true;
            if (owns_world && child->GetWorld() == world) {
                if (!entry.verify_by) return false;
                const auto clock = device_clock(child);
                const float seconds = clock && clock->running() ? clock->remaining : 0.f;
                if (seconds > 0 && seconds <= entry.limit && enemy_flag(child, L"bInteractable") == false &&
                    enemy_flag(child, L"bGimmickSerializable") == false && enemy_flag(child, L"bInAdvance") == true) {
                    entry.verify_by = 0;
                    return false;
                }
                if (now < entry.verify_by && !seconds) return false;
            }
            child->K2_DestroyActor();
            return true;
        });
    }

    void clear() { update(nullptr, false); }
    bool full() const { return children_.size() >= MaxGuests * MaxPlayerThrows; }
    bool track(AActor* actor, float limit) {
        auto id = enemy_identity(actor);
        if (id.Get() != actor) return false;
        children_.push_back({id, game_time_ms() + 500, limit});
        return true;
    }
};

bool device_type(UClass* parent) {
    const auto path = parent->GetPathName();
    if (path != L"/Game/MadeInAbyss/Placeables/Gimmicks/LightBall/BP_GM_LightBallBase.BP_GM_LightBallBase_C" &&
        path != L"/Game/MadeInAbyss/Placeables/Gimmicks/SmokeCandleTorch/BP_GM_SmokeCandleBase.BP_GM_SmokeCandleBase_C" &&
        path != L"/Game/MadeInAbyss/Placeables/Gimmicks/SmokeCandleTorch/BP_GM_TorchBase.BP_GM_TorchBase_C") return false;
    auto* shared = parent->GetSuperClass();
    return usable(shared) && shared->GetPathName() ==
        L"/Game/MadeInAbyss/Placeables/Gimmicks/SmokeCandleTorch/BP_GM_SmokeCandleTorchBase.BP_GM_SmokeCandleTorchBase_C";
}

/// Keep the replica out of the local setup-item save list and deny local item recovery.
bool unlist_device(UObject* game, AActor* actor) {
    auto* manager = object_field(game, L"SetupItemManager");
    auto* remove = function(L"/Script/MadeInAbyss.MIASetupItemManager:RemoveGimmickItem", 1, 16);
    if (!manager || !remove || !manager->IsA(static_cast<UClass*>(remove->GetOuterPrivate()))) return false;
    auto* child = scalar(remove, L"Gimmick", L"ObjectProperty", sizeof(AActor*), remove->GetParmsSize());
    if (!child) return false;
    // BP_GimmickItemOnMapPickable.SetGimmickState returns immediately for bInAdvance.
    // Set this on the new, non-interactive mirror before Delay(0) resumes. Never remove
    // a global drop slot or alter the sender's original device.
    for (const auto* name : {L"bInteractable", L"bGimmickSerializable", L"bUseActivate", L"bInAdvance"}) {
        auto* flag = scalar(actor, name, L"BoolProperty", 1, actor->GetClassPrivate()->GetPropertiesSize());
        if (!flag) return false;
        static_cast<FBoolProperty*>(flag)->SetPropertyValueInContainer(actor, std::wstring_view(name) == L"bInAdvance");
    }
    alignas(16) std::array<std::byte, 16> frame{};
    *child->ContainerPtrToValuePtr<AActor*>(frame.data()) = actor;
    manager->ProcessEvent(remove, frame.data());
    return usable(actor);
}

/// Start only the time actually left on the sender, with no second local projectile or pickup.
bool start_device(AActor* actor, const PlayerThrowEvent& event, float table_limit) {
    auto* device = object_field(actor, L"MIATimedDevice");
    auto* start = function(L"/Script/MadeInAbyss.MIATimedDeviceComponent:Start", 5, 48);
    if (!device || device->GetOuterPrivate() != actor || !start || device->GetClassPrivate() != start->GetOuterPrivate() ||
        !event.active_device() || enemy_flag(device, L"bTransferred") != false ||
        checked_native_bool(device, L"/Script/MadeInAbyss.MIATimedDeviceComponent:IsActivated") != false ||
        native_bool(device, L"/Script/Engine.ActorComponent:IsComponentTickEnabled")) return false;
    const auto size = start->GetParmsSize();
    auto* on = scalar(start, L"bSwitchOn", L"BoolProperty", 1, size);
    auto* inherit = scalar(start, L"bTakeOverHideFlag", L"BoolProperty", 1, size);
    auto* duration = scalar(device, L"DurationTime", L"FloatProperty", sizeof(float),
                            device->GetClassPrivate()->GetPropertiesSize());
    auto* left = scalar(device, L"RemainTime", L"FloatProperty", sizeof(float),
                        device->GetClassPrivate()->GetPropertiesSize());
    if (!on || !inherit || !duration || !left || !scalar(start, L"takeOverTimedDevice", L"ObjectProperty", sizeof(UObject*), size) ||
        !scalar(start, L"AttachToComponent", L"ObjectProperty", sizeof(UObject*), size)) return false;
    auto* seconds = duration->ContainerPtrToValuePtr<float>(device);
    // Item table times and cooked component defaults can differ. Never let the
    // network extend the duration beyond both local definitions.
    if (!(*seconds > 0 && *seconds <= 750) || (event.duration > table_limit && event.duration != *seconds)) return false;
    *seconds = event.duration;
    alignas(16) std::array<std::byte, 48> frame{};
    static_cast<FBoolProperty*>(on)->SetPropertyValueInContainer(frame.data(), true);
    static_cast<FBoolProperty*>(inherit)->SetPropertyValueInContainer(frame.data(), true);
    device->ProcessEvent(start, frame.data());
    // A fresh Start seeds the full clock minus 0.001 s. Do not charge the donor
    // again, restart an expired child, or overwrite a transfer during a callback.
    if (!usable(device) || !usable(actor) || object_field(actor, L"MIATimedDevice") != device) return false;
    const auto applied = device_clock(actor);
    if (!applied || applied->duration != event.duration || applied->remaining <= 0.f ||
        !native_bool(device, L"/Script/Engine.ActorComponent:IsComponentTickEnabled")) return false;
    *left->ContainerPtrToValuePtr<float>(device) = std::min(applied->remaining, event.remaining);
    return true;
}

bool apply(AActor* player, const PlayerThrowEvent& event, GameBridge::Log log, Devices& devices) {
    if (!event.landed || !event.id || !event.peer || !event.appearance || !event.map || !event.item ||
        event.item > 65535 || event.bounce || !stock_item_mesh(event.mesh) || !finite(event.pose) ||
        !std::isfinite(event.pitch) || !std::isfinite(event.roll) || !usable(player)) return false;
    auto* world = player->GetWorld();
    auto* game = object_field(world, L"OwningGameInstance");
    if (!game || game->GetClassPrivate()->GetPathName() !=
        L"/Game/MadeInAbyss/Core/GameModes/BP_MIAGameInstance.BP_MIAGameInstance_C" ||
        !object_field(game, L"GimmickState")) return false;

    const auto item = static_cast<std::int32_t>(event.item);
    const bool apple = item == 3901;
    if (event.skeletal != apple) return false;
    const bool timed = event.remaining != 0;
    float table_limit{};
    if (timed) {
        if (apple || devices.full() || !event.active_device()) return false;
        const auto limit = read_stock_row(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetMIAThrowingEffect",
            L"/Script/MadeInAbyss.MIAThrowingEffect", item, [](AnimRow row) {
                return animation_field<std::int32_t>(row, L"Time", L"IntProperty");
            });
        if (!limit || *limit <= 0 || *limit > 750) return false;
        table_limit = static_cast<float>(*limit);
    }
    const auto path = timed ? std::wstring(registered_device_class(item)) :
                      apple ? std::wstring(Apple) : lure_class(game, item);
    auto* type = path.empty() ? nullptr : load_stock_class(path.c_str());
    auto* parent = usable(type) ? type->GetSuperClass() : nullptr;
    auto* defaults = usable(parent) ? type->GetClassDefaultObject().Get() : nullptr;
    auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAGimmickBase"));
    if (!usable(defaults) || !usable(base) || !type->IsChildOf(base) || (type->GetClassFlags() & CLASS_Abstract) ||
        (timed ? !device_type(parent) : parent->GetPathName() != (apple ? AppleParent : LureParent)) ||
        !matches(defaults, item, timed)) return false;

    auto* add = function(L"/Script/MadeInAbyss.MIAGimmickFunctionLibrary:AddGimmick", 3, 32, true);
    auto* library = find(L"/Script/MadeInAbyss.Default__MIAGimmickFunctionLibrary");
    auto* disable = function(L"/Script/MadeInAbyss.MIAGimmickBase:DisableInteraction", 0, 0);
    if (!add || !usable(library) || add->GetOuterPrivate() != library->GetClassPrivate() ||
        !disable || disable->GetOuterPrivate() != base)
        return false;
    auto* context = scalar(add, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), add->GetParmsSize());
    auto* child = scalar(add, L"Gimmick", L"ObjectProperty", sizeof(AActor*), add->GetParmsSize());
    auto* immediate = scalar(add, L"bImmediate", L"BoolProperty", 1, add->GetParmsSize());
    if (!context || !child || !immediate || !usable(player) || player->GetWorld() != world) return false;
    const auto transform = transform_for(event);
    auto* actor = spawn_actor(world, type, event.pose, false, &transform);
    if (!actor) return false;
    // Both retail BeginPlay graphs use Delay(0) before GetDroppedItemIndex. Let the normal
    // shared-loot census verify the delayed positive index and matching dropped-item state.
    const auto index = animation_field<std::int32_t>({type, actor}, L"GimmickIndex", L"IntProperty");
    auto* component = object_field(actor, apple ? L"AppleMesh" : timed ? L"StaticMesh" : L"Mesh");
    auto* mesh = object_field(component, apple ? L"SkeletalMesh" : L"StaticMesh");
    if (!index || *index < 0 || !matches(actor, item, timed) || !mesh || component->GetOuterPrivate() != actor ||
        !same_stock_name(item_name(mesh->GetPathName()), event.mesh)) {
        actor->K2_DestroyActor();
        return false;
    }
    alignas(16) std::array<std::byte, 32> frame{};
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = player;
    *child->ContainerPtrToValuePtr<AActor*>(frame.data()) = actor;
    static_cast<FBoolProperty*>(immediate)->SetPropertyValueInContainer(frame.data(), true);
    library->ProcessEvent(add, frame.data());
    if (!usable(actor)) return false;
    if (apple && !tag_apple(actor)) {
        actor->K2_DestroyActor();
        return false;
    }
    // Apple [38] and the shared projectile's jump to bytecode offset 154 both do this.
    actor->ProcessEvent(disable, nullptr);
    if (timed && (!usable(actor) || !unlist_device(game, actor) || !start_device(actor, event, table_limit) ||
                  !devices.track(actor, event.remaining))) {
        if (usable(actor)) actor->K2_DestroyActor();
        if (log) log("Could not verify the stock device transfer. Discarded the remote device.");
        return false;
    }
    if (log) log(timed ? "Map owner verified the remaining time on a remote device." :
                         "Map owner passed the remote landing to stock AddGimmick.");
    return true;
}
} // namespace throw_landing
