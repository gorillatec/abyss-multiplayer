/// Resolve approved cosmetic data from the local clip. Never run an enemy notify or its hit logic.
class EnemyNotifyTrack {
    struct Mark {
        float at, inner, outer, falloff;
        std::wstring preset; // Stock assets can be loaded without a weak serial.
        bool consumed{};
    };
    std::vector<Mark> marks_;
    struct Child {
        float at{};
        bool attached{}, decal{}, consumed{};
        FName socket{};
        std::array<float, 3> offset{};
        std::wstring asset;
        FWeakObjectPtr active;
    };
    std::vector<Child> children_;

    /// A Blueprint with a single stock emitter can lend that template to the inert replica.
    /// Collision actors, damage events and gameplay tick functions are never instantiated.
    static UObject* single_emitter(UClass* type) {
        // SimpleConstructionScript belongs to the metaclass, not the enemy's actor fields.
        auto* meta = type->GetClassPrivate();
        if (!usable(meta) || meta != find(L"/Script/Engine.BlueprintGeneratedClass")) return nullptr;
        auto* field = scalar(meta, L"SimpleConstructionScript", L"ObjectProperty", sizeof(UObject*), meta->GetPropertiesSize());
        auto* script = field ? *field->ContainerPtrToValuePtr<UObject*>(type) : nullptr;
        if (!usable(script) || script->GetOuterPrivate() != type) return nullptr;
        const auto* nodes = stock_array_view(script, L"AllNodes", L"ObjectProperty", sizeof(UObject*));
        if (!nodes || !nodes->Num()) return nullptr;
        auto* particle_type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystemComponent"));
        if (!usable(particle_type)) return nullptr;
        UObject* asset{};
        for (int i = 0; i < nodes->Num(); ++i) {
            auto* node = static_cast<UObject* const*>(nodes->GetData())[i];
            auto* part = object_field(node, L"ComponentTemplate");
            if (!part || !part->IsA(particle_type)) continue;
            if (asset || part->GetOuterPrivate() != type || enemy_flag(part, L"bVisible") != true ||
                enemy_flag(part, L"bAutoActivate") != true) return nullptr;
            asset = object_field(part, L"Template");
            if (!asset || !stock_enemy_cosmetic_path(item_name(asset->GetPathName()), "/Game/MadeInAbyss/Effects/Enemy/")) return nullptr;
        }
        return asset;
    }

    void read_child(AnimRow data, const ActionAnimation& action, float at) {
        if (children_.size() >= 4) return;
        auto* type = animation_field<UClass*>(data, L"SpawnClass", L"ClassProperty").value_or(nullptr);
        if (!usable(type)) return;
        const auto path = type->GetPathName();
        const bool decal = path == L"/Game/MadeInAbyss/Effects/Enemy/1680/BP/BP_Decal_Effect.BP_Decal_Effect_C";
        const auto end = action.asset.find("/Animations/");
        if (!decal && (end == std::string::npos || !item_name(path).starts_with(action.asset.substr(0, end) + "/"))) return;
        // The roar has no particle component. Its actual activation arrives through the map owner.
        auto* asset = decal ? static_cast<UObject*>(type) : single_emitter(type);
        const auto offset = animation_field<std::array<float,3>>(data, L"LocationOffset", L"StructProperty");
        if (!asset || !offset || !(std::hypot((*offset)[0], (*offset)[1], (*offset)[2]) <= 2500.f)) return;
        const auto socket = animation_field<FName>(data, L"SocketName", L"NameProperty").value_or(FName{});
        children_.push_back({at, enemy_flag(static_cast<UObject*>(data.data), L"bAttached").value_or(false),
                             decal, false, socket, *offset, asset->GetPathName(), {}});
    }

    static void stop(Child& child) {
        auto* object = child.active.Get();
        child.active = FWeakObjectPtr{};
        if (!usable(object)) return;
        if (child.decal) static_cast<AActor*>(object)->K2_DestroyActor();
        else menu_ui::no_args(object, L"/Script/Engine.ActorComponent:Deactivate");
    }

    static void start(AActor* actor, Child& child) {
        auto* mesh = object_field(actor, L"SkeletalMeshComponent");
        auto* asset = find(child.asset.c_str());
        if (!mesh || !usable(asset)) return;
        const auto socket = has_item_socket(mesh, child.socket) ? child.socket : FName{};
        if (child.decal) {
            ItemTransform at{};
            if (!item_world_transform(mesh, socket, at)) return;
            const auto center = effect_position(at, child.offset);
            auto* decal = spawn_actor(actor->GetWorld(), static_cast<UClass*>(asset),
                {center[0],center[1],center[2],actor_pose(actor).yaw}, true);
            if (!decal) return;
            if (child.attached) attach_part(object_field(decal,L"RootComponent"), mesh, socket, true);
            child.active = enemy_identity(decal);
            if (child.active.Get() != decal) decal->K2_DestroyActor();
        } else {
            CharacterEffect effect{};
            effect.asset = item_name(asset->GetPathName());
            effect.instance = 1;
            if (socket != FName{}) effect.socket = item_name(socket.ToString());
            effect.location = child.offset;
            RemoteEffectSlot slot{};
            if (valid_remote_effect(effect, true) && spawn_remote_effect(slot, actor, effect, !child.attached))
                child.active = slot.component;
        }
    }

    /// Match AN_CameraShake's mesh origin, radii and falloff. Unreal handles distance to the local camera.
    static void play(AActor* actor, const Mark& mark) {
        auto* library = find(L"/Script/Engine.Default__GameplayStatics");
        auto* call = function(L"/Script/Engine.GameplayStatics:PlayWorldCameraShake", 7, 48, true);
        auto* shake = find(mark.preset.c_str());
        std::array<float, 3> origin{};
        if (!call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate() ||
            !usable(shake) || !shake->IsA<UClass>() ||
            !components(object_field(actor, L"SkeletalMeshComponent"),
                        L"/Script/Engine.SceneComponent:K2_GetComponentLocation", origin)) return;
        alignas(16) std::array<std::byte, 48> frame{};
        const auto put = [&](const wchar_t* name, const wchar_t* kind, const auto& value) {
            auto* field = scalar(call, name, kind, sizeof(value), call->GetParmsSize());
            if (!field) return false;
            std::memcpy(field->ContainerPtrToValuePtr<void>(frame.data()), &value, sizeof(value));
            return true;
        };
        if (put(L"WorldContextObject", L"ObjectProperty", actor) && put(L"Shake", L"ClassProperty", shake) &&
            put(L"Epicenter", L"StructProperty", origin) && put(L"InnerRadius", L"FloatProperty", mark.inner) &&
            put(L"OuterRadius", L"FloatProperty", mark.outer) && put(L"Falloff", L"FloatProperty", mark.falloff) &&
            scalar(call, L"bOrientShakeTowardsEpicenter", L"BoolProperty", 1, call->GetParmsSize()))
            library->ProcessEvent(call, frame.data()); // The retail orientation flag is false.
    }

public:
    void clear() {
        for (auto& child : children_) stop(child);
        children_.clear();
        marks_.clear();
    }

    /// Read the stock cosmetic notify on an already validated combat clip. Never call its event graph.
    void read(UObject* clip, const ActionAnimation& action, float length) {
        clear();
        if (action.asset.find("_Event_") != std::string::npos || action.asset.find("QTE") != std::string::npos) return;
        const auto end = action_clip_end(action, length);
        const auto rows = animation_rows({clip->GetClassPrivate(), clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 128);
        for (int i = 0; i < rows.count && marks_.size() < 8; ++i) {
            const auto row = rows.row(i);
            auto* notify = animation_field<UObject*>(row, L"Notify", L"ObjectProperty").value_or(nullptr);
            if (!usable(notify) || notify->GetOuterPrivate() != clip) continue;
            const AnimRow data{notify->GetClassPrivate(), notify};
            const auto name = data.type->GetPathName();
            const auto time = action_notify_time(row, action.clip_start, end);
            if (!time) continue;
            if (name == L"/Game/MadeInAbyss/Core/Notifies/Common/AN_SpawnBP.AN_SpawnBP_C") {
                read_child(data, action, *time);
                continue;
            }
            if (name != L"/Game/MadeInAbyss/Core/Notifies/Common/AN_CameraShake.AN_CameraShake_C") continue;
            auto* type = animation_field<UClass*>(data, L"CameraShake", L"ClassProperty").value_or(nullptr);
            if (!usable(type)) continue;
            const auto path = type->GetPathName();
            const auto inner = animation_field<float>(data, L"InnerRadius", L"FloatProperty");
            const auto outer = animation_field<float>(data, L"OuterRadius", L"FloatProperty");
            const auto falloff = animation_field<float>(data, L"Falloff", L"FloatProperty");
            auto* base = static_cast<UClass*>(find(L"/Script/Engine.CameraShake"));
            if (!path.starts_with(L"/Game/MadeInAbyss/Core/Camera/Shake/BP_CameraShake") ||
                !usable(base) || !type->IsChildOf(base) || !inner || !outer || !falloff ||
                !(*inner >= 0 && *inner < *outer && *outer <= 10000 && *falloff >= 0 && *falloff <= 10)) continue;
            marks_.push_back({*time, *inner, *outer, *falloff, path});
        }
    }

    /// Consume each marker once even on a backward phase correction. Skip stale cues on late joins.
    void show(AActor* actor, float phase, bool wrapped) {
        for (auto& child : children_) {
            if (wrapped) { stop(child); child.consumed = false; }
            if (child.consumed || phase < child.at) continue;
            child.consumed = true;
            if (phase - child.at <= .18f) start(actor, child);
        }
        for (auto& mark : marks_) {
            if (wrapped) mark.consumed = false;
            if (mark.consumed || phase < mark.at) continue;
            mark.consumed = true;
            if (phase - mark.at <= 0.18f) play(actor, mark);
        }
    }
};
