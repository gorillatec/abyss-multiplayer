    /// The stock enemy and the display-only skeletal actor expose their mesh under different names.
    static UObject* stock_carcass_collision(AActor* enemy) {
        auto* body = object_field(enemy, L"Mesh");
        if (!body) body = object_field(enemy, L"SkeletalMeshComponent");
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.SkeletalMeshComponent"));
        return usable(type) && body && body->IsA(type) && body->GetOuterPrivate() == enemy ? body : nullptr;
    }

    /// Queries the installed UE4.25 primitive byte enum without opening an interaction.
    static std::optional<std::uint8_t> loot_collision_enum(UObject* component, const wchar_t* path) {
        auto* call = function(path, 1, 8);
        if (!usable(component) || !call || !component->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return std::nullopt;
        const auto size = call->GetParmsSize();
        auto* value = scalar(call, L"ReturnValue", L"EnumProperty", 1, size);
        if (!value) value = scalar(call, L"ReturnValue", L"ByteProperty", 1, size);
        if (!value) return std::nullopt;
        alignas(8) std::array<std::byte, 8> frame{};
        component->ProcessEvent(call, frame.data());
        return *value->ContainerPtrToValuePtr<std::uint8_t>(frame.data());
    }

    /// A PhysicsOnly or disabled primitive cannot produce the native pickup overlap.
    static bool stock_pickup_query_enabled(UObject* component) {
        const auto collision = loot_collision_enum(component, L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled");
        return collision == 1 || collision == 3; // QueryOnly and QueryAndPhysics in UE4.25.
    }

    /// The carcass graph changes the enemy body to WorldStatic after action help is ready.
    static bool stock_carcass_query_enabled(UObject* body) {
        return stock_pickup_query_enabled(body) &&
               loot_collision_enum(body, L"/Script/Engine.PrimitiveComponent:GetCollisionObjectType") == 0;
    }

    /// The enclosing sphere only skips distant bodies. Both peers test the actual skeletal collision.
    static std::optional<LootReach> carcass_preview(UObject* body, const Pose& anchor) {
        auto* query = function(L"/Script/Engine.KismetSystemLibrary:GetComponentBounds", 4, 48, true);
        auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
        if (!query || !usable(library) || query->GetOuterPrivate() != library->GetClassPrivate()) return std::nullopt;
        const auto size = query->GetParmsSize();
        using Vector = std::array<float, 3>; // UE4.25 reflects a 12-byte world vector.
        auto* component = scalar(query, L"Component", L"ObjectProperty", sizeof(UObject*), size);
        auto* center = scalar(query, L"Origin", L"StructProperty", sizeof(Vector), size);
        auto* radius = scalar(query, L"SphereRadius", L"FloatProperty", sizeof(float), size);
        if (!component || !center || !radius) return std::nullopt;
        alignas(16) std::array<std::byte, 48> frame{};
        *component->ContainerPtrToValuePtr<UObject*>(frame.data()) = body;
        library->ProcessEvent(query, frame.data());
        const auto bounds_center = *center->ContainerPtrToValuePtr<Vector>(frame.data());
        const float size_cm = *radius->ContainerPtrToValuePtr<float>(frame.data());
        const LootReach reach{{bounds_center[0] - anchor.x, bounds_center[1] - anchor.y, bounds_center[2] - anchor.z},
                              size_cm, size_cm};
        return valid_loot_reach(reach) ? std::optional(reach) : std::nullopt;
    }

    /// Samples the authored physical pickup volume independently of the visual pose.
    static std::optional<LootReach> stock_loot_reach(AActor* source, SourceKind kind, AActor* corpse, const Pose& anchor) {
        if (!usable(source) || !finite(anchor)) return std::nullopt;
        if (kind == SourceKind::corpse) {
            auto* body = usable(corpse) && object_field(source, L"DeadEnemy") == corpse ? stock_carcass_collision(corpse) : nullptr;
            return body && stock_carcass_query_enabled(body) ? carcass_preview(body, anchor) : std::nullopt;
        }
        const auto* field = kind == SourceKind::gather || kind == SourceKind::fish ? L"InteractionCollision" : L"InteractionCollisionLogic";
        auto* sphere = object_field(source, field);
        auto* sphere_type = static_cast<UClass*>(find(L"/Script/Engine.SphereComponent"));
        if (!sphere || !usable(sphere_type) || !sphere->IsA(sphere_type) || sphere->GetOuterPrivate() != source ||
            !stock_pickup_query_enabled(sphere)) return std::nullopt;
        std::array<float, 3> center{};
        const auto radius = native_float(sphere, L"/Script/Engine.SphereComponent:GetScaledSphereRadius");
        if (!radius || !components(sphere, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", center)) return std::nullopt;
        const LootReach reach{{center[0] - anchor.x, center[1] - anchor.y, center[2] - anchor.z}, *radius, *radius};
        return valid_loot_reach(reach) ? std::optional(reach) : std::nullopt;
    }

    /// Verifies each element layout before passing arrays to the native physics query.
    static FProperty* loot_overlap_array(UFunction* query, const wchar_t* name, const wchar_t* inner_type, std::size_t width) {
        auto* field = scalar(query, name, L"ArrayProperty", sizeof(FScriptArray), query->GetParmsSize());
        auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        return inner && inner->GetClass().GetFName().ToString() == inner_type &&
               static_cast<std::size_t>(inner->GetElementSize()) == width ? field : nullptr;
    }

public:
    /// Match the exact mesh. An unrelated skeletal actor in the same box does not qualify.
    static bool stock_corpse_reachable(AActor* corpse, std::span<UObject* const> contacts) {
        if (contacts.empty() || !usable(corpse)) return false;
        auto* body = stock_carcass_collision(corpse);
        return body && std::ranges::find(contacts, body) != contacts.end() && stock_carcass_query_enabled(body);
    }

    /// One read-only query covers all bodies in the player's stock demolition box.
    static std::vector<UObject*> carcass_contacts(AActor* player, const Pose& pose, bool local_box = false) {
        auto* player_type = static_cast<UClass*>(find(
            L"/Game/MadeInAbyss/Core/Characters/Player/BP_PlayerCoreLogic.BP_PlayerCoreLogic_C"));
        if (!usable(player) || !usable(player_type) || !player->IsA(player_type) ||
            !finite(pose) || !player->GetWorld()) return {};
        auto* box = object_field(player, L"DemolitionCollision");
        auto* box_type = static_cast<UClass*>(find(L"/Script/Engine.BoxComponent"));
        if (!box || !usable(box_type) || box->GetClassPrivate() != box_type || box->GetOuterPrivate() != player) return {};
        std::array<float, 3> extents{};
        if (!components(box, L"/Script/Engine.BoxComponent:GetScaledBoxExtent", extents) ||
            extents != std::array{30.0f, 40.0f, 50.0f}) return {};

        auto* query = function(L"/Script/Engine.KismetSystemLibrary:ComponentOverlapComponents", 7, 128, true);
        auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
        auto* transform_type = find(L"/Script/CoreUObject.Transform");
        auto* skeletal_type = static_cast<UClass*>(find(L"/Script/Engine.SkeletalMeshComponent"));
        if (!query || !usable(library) || query->GetOuterPrivate() != library->GetClassPrivate() ||
            !usable(transform_type) || !usable(skeletal_type)) return {};
        const auto size = query->GetParmsSize();
        auto* component = scalar(query, L"Component", L"ObjectProperty", sizeof(UObject*), size);
        auto* transform = scalar(query, L"ComponentTransform", L"StructProperty", sizeof(ItemTransform), size);
        auto* types = loot_overlap_array(query, L"ObjectTypes", L"ByteProperty", sizeof(std::uint8_t));
        auto* filter = scalar(query, L"ComponentClassFilter", L"ClassProperty", sizeof(UClass*), size);
        auto* ignored = loot_overlap_array(query, L"ActorsToIgnore", L"ObjectProperty", sizeof(UObject*));
        auto* out = loot_overlap_array(query, L"OutComponents", L"ObjectProperty", sizeof(UObject*));
        auto* result = scalar(query, L"ReturnValue", L"BoolProperty", 1, size);
        if (!component || !transform || static_cast<FStructProperty*>(transform)->GetStruct().Get() != transform_type ||
            !types || !filter || !ignored || !out || !result ||
            !GMalloc || !*GMalloc || !UnrealInitializer::StaticStorage::bVersionedContainerIsInitialized ||
            !FMalloc::VTableLayoutMap.contains(L"Realloc") || !FMalloc::VTableLayoutMap.contains(L"QuantizeSize")) return {};

        const auto center = aligned(pose, {60.0f, 0.0f, -35.0f, 0.0f});
        const auto half_yaw = std::remainder(center.yaw, 360.0f) * DegreesToRadians * 0.5f;
        ItemTransform placement{{0, 0, std::sin(half_yaw), std::cos(half_yaw)},
                                {center.x, center.y, center.z}, {1, 1, 1}};
        // Guest preview uses the actual DemolitionCollision component. The server
        // and proposed turns reconstruct it at the corresponding player pose.
        if (local_box && !item_world_transform(box, FName{}, placement)) return {};
        alignas(16) std::array<std::byte, 128> frame{};
        *component->ContainerPtrToValuePtr<UObject*>(frame.data()) = box;
        std::memcpy(transform->ContainerPtrToValuePtr<void>(frame.data()), &placement, sizeof(placement));
        *filter->ContainerPtrToValuePtr<UClass*>(frame.data()) = skeletal_type;
        auto* object_types = types->ContainerPtrToValuePtr<FScriptArray>(frame.data());
        object_types->AddZeroed(1, sizeof(std::uint8_t), alignof(std::uint8_t)); // ObjectTypeQuery1 maps to WorldStatic.
        library->ProcessEvent(query, frame.data());
        object_types->Empty(0, sizeof(std::uint8_t), alignof(std::uint8_t));
        auto* overlaps = out->ContainerPtrToValuePtr<FScriptArray>(frame.data());
        const auto* entries = static_cast<UObject* const*>(overlaps->GetData());
        const auto count = overlaps->Num();
        std::vector<UObject*> contacts;
        if (entries && count > 0 && count <= 256 && overlaps->Max() >= count)
            contacts.assign(entries, entries + count);
        overlaps->Empty(0, sizeof(UObject*), alignof(UObject*));
        return contacts;
    }
private:
