/// Captures one local snapshot of each distinct replicated head while a map needs it.
class PlayerMapPortraits {
    static constexpr std::int32_t PortraitWidth = 104, PortraitHeight = 96; ///< Twice the stock stamp dimensions.
    static constexpr auto CaptureClass = L"/Script/Engine.SceneCapture2D";
    static constexpr auto CaptureComponent = L"/Script/Engine.SceneCaptureComponent2D";
    static constexpr auto RenderTarget = L"/Script/Engine.TextureRenderTarget2D";
    static constexpr auto DynamicMaterial = L"/Script/Engine.MaterialInstanceDynamic";
    static constexpr std::array HeadSlots{MeshSlot::body, MeshSlot::face, MeshSlot::hair, MeshSlot::hat,
                                          MeshSlot::glasses, MeshSlot::headlamp};

    struct Portrait {
        std::shared_ptr<const CharacterAppearance> appearance;
        FWeakObjectPtr material;
        ULONGLONG ready_at{};
    };

    std::vector<Portrait> portraits_;
    FWeakObjectPtr camera_;
    ULONGLONG next_capture_{};

    /// Clothing below the head does not invalidate its portrait.
    static bool same_head(const CharacterAppearance& a, const CharacterAppearance& b) {
        if (!(a.colors == b.colors)) return false;
        return std::ranges::all_of(HeadSlots, [&](MeshSlot slot) {
            const auto index = static_cast<std::size_t>(slot);
            return a.meshes[index] == b.meshes[index];
        });
    }

    /// Assigns only an audited field on a private capture object.
    template<class T>
    static bool assign(UObject* object, const wchar_t* name, std::wstring_view kind, T value) {
        auto* field = scalar(object, name, kind, sizeof(T), object->GetClassPrivate()->GetPropertiesSize());
        if (!field && kind == L"EnumProperty")
            field = scalar(object, name, L"ByteProperty", sizeof(T), object->GetClassPrivate()->GetPropertiesSize());
        if (!field) return false;
        *field->ContainerPtrToValuePtr<T>(object) = value;
        return true;
    }

    static bool disable(UObject* component, const wchar_t* name) {
        auto* flag = scalar(component, name, L"BoolProperty", 1, component->GetClassPrivate()->GetPropertiesSize());
        if (!flag) return false;
        static_cast<FBoolProperty*>(flag)->SetPropertyValueInContainer(component, false);
        return true;
    }

    /// The stock portrait material decodes the scene capture's inverse-opacity channel.
    static UObject* make_material(AActor* player, UObject* target) {
        constexpr auto Stock = "/Game/MadeInAbyss/UI/UICharacterImage/M_UICharacterImage.M_UICharacterImage";
        auto* parent = load_typed_asset(Stock, L"/Script/Engine.Material", L"Material");
        auto* library = find(L"/Script/Engine.Default__KismetMaterialLibrary");
        auto* make = function(L"/Script/Engine.KismetMaterialLibrary:CreateDynamicMaterialInstance", 4, 48, true);
        if (!parent || !make || !usable(library) || make->GetOuterPrivate() != library->GetClassPrivate()) return nullptr;
        const auto size = make->GetParmsSize();
        auto* context = scalar(make, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
        auto* source = scalar(make, L"Parent", L"ObjectProperty", sizeof(UObject*), size);
        auto* result = scalar(make, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        if (!context || !source || !result) return nullptr;
        alignas(16) std::array<std::byte, 48> frame{};
        *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = player;
        *source->ContainerPtrToValuePtr<UObject*>(frame.data()) = parent;
        library->ProcessEvent(make, frame.data());
        auto* material = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        auto* type = static_cast<UClass*>(find(DynamicMaterial));
        auto* bind = function(L"/Script/Engine.MaterialInstanceDynamic:SetTextureParameterValue", 2, 32);
        if (!usable(material) || !usable(type) || !material->IsA(type) || !bind ||
            bind->GetOuterPrivate() != type) return nullptr;
        auto* name = scalar(bind, L"ParameterName", L"NameProperty", sizeof(FName), bind->GetParmsSize());
        auto* value = scalar(bind, L"Value", L"ObjectProperty", sizeof(UObject*), bind->GetParmsSize());
        if (!name || !value) return nullptr;
        frame = {};
        *name->ContainerPtrToValuePtr<FName>(frame.data()) = FName(L"RenderTexture", FNAME_Add);
        *value->ContainerPtrToValuePtr<UObject*>(frame.data()) = target;
        material->ProcessEvent(bind, frame.data());
        return material;
    }

    static UObject* make_target(AActor* player) {
        auto* library = find(L"/Script/Engine.Default__KismetRenderingLibrary");
        auto* make = function(L"/Script/Engine.KismetRenderingLibrary:CreateRenderTarget2D", 7, 64, true);
        if (!make || !usable(library) || make->GetOuterPrivate() != library->GetClassPrivate()) return nullptr;
        const auto size = make->GetParmsSize();
        auto* context = scalar(make, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
        auto* width = scalar(make, L"Width", L"IntProperty", sizeof(std::int32_t), size);
        auto* height = scalar(make, L"Height", L"IntProperty", sizeof(std::int32_t), size);
        auto* format = scalar(make, L"Format", L"EnumProperty", 1, size);
        if (!format) format = scalar(make, L"Format", L"ByteProperty", 1, size);
        auto* clear = scalar(make, L"ClearColor", L"StructProperty", sizeof(std::array<float, 4>), size);
        auto* result = scalar(make, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        if (!context || !width || !height || !format || !clear || !result) return nullptr;
        alignas(16) std::array<std::byte, 64> frame{};
        *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = player;
        *width->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = PortraitWidth;
        *height->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = PortraitHeight;
        *format->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 6; // UE4.25 RTF_RGBA16f.
        *clear->ContainerPtrToValuePtr<std::array<float, 4>>(frame.data()) = {0, 0, 0, 1};
        library->ProcessEvent(make, frame.data());
        auto* target = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        auto* type = static_cast<UClass*>(find(RenderTarget));
        return usable(type) && usable(target) && target->IsA(type) ? target : nullptr;
    }

    /// Build the allowed primitive set from already visible replica components in this world.
    static auto head_meshes(UWorld* world, const Proxy& proxy) {
        // Glasses and lamps have sparse equipment indices beyond the six portrait parts.
        std::array<UObject*, static_cast<std::size_t>(MeshSlot::count)> meshes{};
        auto* body_actor = static_cast<AActor*>(proxy.actor.Get());
        if (!usable(body_actor) || body_actor->GetWorld() != world) return meshes;
        for (const auto slot : HeadSlots) {
            const auto index = static_cast<std::size_t>(slot);
            auto* actor = slot == MeshSlot::body ? body_actor : static_cast<AActor*>(proxy.parts[index].Get());
            if (!usable(actor) || actor->GetWorld() != world) continue;
            auto* mesh = object_field(actor, L"SkeletalMeshComponent");
            if (mesh && mesh->GetOuterPrivate() == actor && visible_part(mesh)) meshes[index] = mesh;
        }
        return meshes;
    }

    UObject* snapshot(AActor* player, const RemotePlayer& peer, const Proxy& proxy) {
        auto* world = player->GetWorld();
        auto meshes = head_meshes(world, proxy);
        auto* face = meshes[static_cast<std::size_t>(MeshSlot::face)];
        if (!face) return nullptr;
        for (const auto slot : HeadSlots) {
            if (slot == MeshSlot::body) continue;
            const auto i = static_cast<std::size_t>(slot);
            if (mesh_path(object_field(meshes[i], L"SkeletalMesh")) != peer.appearance_assets->meshes[i])
                return nullptr;
        }
        const auto head = FName(L"base-Head", FNAME_Find);
        ItemTransform sample{};
        if (!has_item_socket(face, head) || !item_world_transform(face, head, sample)) return nullptr;
        const float yaw = proxy.pose.yaw * DegreesToRadians;
        const auto& head_location = sample.Translation;
        Pose viewpoint{head_location.X + std::cos(yaw) * 130.0f, head_location.Y + std::sin(yaw) * 130.0f,
                      head_location.Z + 10.0f, proxy.pose.yaw + 180.0f};
        if (!finite(viewpoint)) return nullptr;

        auto* actor = static_cast<AActor*>(camera_.Get());
        if (!usable(actor)) {
            auto* type = static_cast<UClass*>(find(CaptureClass));
            if (!usable(type) || !type->IsA<UClass>()) return nullptr;
            actor = spawn_actor(world, type, viewpoint, true);
            if (!usable(actor)) return nullptr;
            camera_ = actor;
            if (camera_.Get() != actor) { actor->K2_DestroyActor(); return nullptr; }
        }
        auto* capture = object_field(actor, L"CaptureComponent2D");
        auto* type = static_cast<UClass*>(find(CaptureComponent));
        if (actor->GetWorld() != world || !capture || capture->GetOuterPrivate() != actor ||
            !usable(type) || !capture->IsA(type) ||
            !disable(capture, L"bCaptureEveryFrame") || !disable(capture, L"bCaptureOnMovement") ||
            !assign(capture, L"PrimitiveRenderMode", L"EnumProperty", std::uint8_t{2}) ||
            !assign(capture, L"ProjectionType", L"EnumProperty", std::uint8_t{1}) ||
            !assign(capture, L"CaptureSource", L"EnumProperty", std::uint8_t{0}) ||
            !assign(capture, L"OrthoWidth", L"FloatProperty", 54.0f)) return nullptr; // Crop the unused transparent border.
        auto* render = function(L"/Script/Engine.SceneCaptureComponent2D:CaptureScene", 0, 0);
        auto* clear = function(L"/Script/Engine.SceneCaptureComponent:ClearShowOnlyComponents", 0, 0);
        auto* show = function(L"/Script/Engine.SceneCaptureComponent:ShowOnlyComponent", 1, 8);
        auto* input = show ? scalar(show, L"InComponent", L"ObjectProperty", sizeof(UObject*), show->GetParmsSize()) : nullptr;
        if (!render || render->GetOuterPrivate() != type || !clear || !input ||
            clear->GetOuterPrivate() != show->GetOuterPrivate() ||
            !capture->IsA(static_cast<UClass*>(clear->GetOuterPrivate())) || !set_pose(actor, viewpoint, -3.0f)) return nullptr;
        capture->ProcessEvent(clear, nullptr);
        // The face parts contain their own geometry. Leave the full body out of the portrait.
        for (std::size_t i = 1; i < meshes.size(); ++i) {
            if (!meshes[i]) continue;
            alignas(8) std::array<std::byte, 8> frame{};
            *input->ContainerPtrToValuePtr<UObject*>(frame.data()) = meshes[i];
            capture->ProcessEvent(show, frame.data());
        }
        auto* target = make_target(player);
        auto* material = target ? make_material(player, target) : nullptr;
        if (!material || !assign(capture, L"TextureTarget", L"ObjectProperty", target)) return nullptr;
        capture->ProcessEvent(render, nullptr);
        return material;
    }

    static void unpin(const Portrait& portrait) {
        if (auto* material = portrait.material.Get(); usable(material)) material->ClearRootSet();
    }

public:
    /// Supplies the stock material brush resource only after its one-shot capture has settled.
    UObject* texture(AActor* player, const RemotePlayer& peer, const Proxy& proxy, ULONGLONG now) {
        if (!usable(player) || !usable(player->GetWorld()) || !peer.appearance_assets ||
            !proxy.assets || !same_head(*peer.appearance_assets, *proxy.assets)) return nullptr;
        for (const auto& portrait : portraits_) {
            if (same_head(*portrait.appearance, *peer.appearance_assets))
                return now >= portrait.ready_at ? portrait.material.Get() : nullptr;
        }
        if (portraits_.size() >= MaxGuests || now < next_capture_) return nullptr;
        next_capture_ = now + 300; // Spread render work even when a full party enters at once.
        auto* material = snapshot(player, peer, proxy);
        if (!material || material->IsRootSet()) return nullptr;
        const FWeakObjectPtr identity(material);
        if (identity.Get() != material) return nullptr;
        material->SetRootSet(); // Holds its render target until the last matching peer leaves the map.
        portraits_.push_back({peer.appearance_assets, identity, now + 100});
        return nullptr;
    }

    /// Drop portraits for departed peers and changed head designs.
    void prune(std::span<const RemotePlayer> peers) {
        const bool held_portraits = !portraits_.empty();
        std::erase_if(portraits_, [&](const Portrait& portrait) {
            if (std::ranges::any_of(peers, [&](const RemotePlayer& peer) {
                return peer.combat_alive && peer.appearance_assets && same_head(*peer.appearance_assets, *portrait.appearance);
            })) return false;
            unpin(portrait);
            return true;
        });
        if (peers.empty() || (held_portraits && portraits_.empty())) clear();
    }

    /// Release map-owned camera and texture lifetimes on the game thread.
    void clear() {
        if (auto* actor = static_cast<AActor*>(camera_.Get()); usable(actor)) actor->K2_DestroyActor();
        camera_ = FWeakObjectPtr{};
        for (const auto& portrait : portraits_) unpin(portrait);
        portraits_.clear();
        next_capture_ = 0;
    }
};
