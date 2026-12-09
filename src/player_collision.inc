std::optional<float> native_float(UObject* object, const wchar_t* path);

/// Keeps one query-only player capsule at the remote pawn's raw network position.
struct RemotePlayerCollision {
    friend class BirdRagdoll; // The cosmetic corpse uses the same checked native collision setters.
private:
    static constexpr std::uint8_t PawnPlayer = 29; // Retail ECC_GameTraceChannel16.
    static constexpr std::uint8_t Ignore = 0, Block = 2, QueryOnly = 1;

    /// Dimensions of the stock capsule in centimetres.
    struct Size {
        float radius{};
        float half_height{};
    };

    FWeakObjectPtr actor_; // Independently owned by the visible replica's lifetime.
    Pose pose_{}; // Raw pawn pose. Cosmetic offsets never move the blocker.
    Size size_{};
    Size local_size_{};
    bool armed_{}; // Waits for initial or post-death separation before enabling.

    /// Resolves only the expected native root capsule of a stock player or trigger.
    static UObject* capsule(AActor* actor, const wchar_t* property) {
        auto* component = object_field(actor, property);
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.CapsuleComponent"));
        return component && usable(type) && component->IsA(type) && component->GetOuterPrivate() == actor &&
               object_field(actor, L"RootComponent") == component ? component : nullptr;
    }

    /// Reads a native scalar enum field across either UE4 reflection representation.
    static FProperty* enum_field(UObject* object, const wchar_t* name, std::size_t extent) {
        auto* field = scalar(object, name, L"EnumProperty", 1, extent);
        return field ? field : scalar(object, name, L"ByteProperty", 1, extent);
    }

    /// Calls a stock single-enum setter on the capsule.
    static bool set_enum(UObject* component, const wchar_t* path, const wchar_t* name, std::uint8_t value) {
        auto* call = function(path, 1, 8);
        auto* field = call && component->IsA(static_cast<UClass*>(call->GetOuterPrivate())) ?
            enum_field(call, name, call->GetParmsSize()) : nullptr;
        if (!field) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        *field->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = value;
        component->ProcessEvent(call, frame.data());
        return true;
    }

    /// Rechecks a stock collision setting through its native getter.
    static std::optional<std::uint8_t> get_enum(UObject* component, const wchar_t* path) {
        auto* call = function(path, 1, 8);
        auto* field = call && component->IsA(static_cast<UClass*>(call->GetOuterPrivate())) ?
            enum_field(call, L"ReturnValue", call->GetParmsSize()) : nullptr;
        if (!field) return std::nullopt;
        alignas(8) std::array<std::byte, 8> frame{};
        component->ProcessEvent(call, frame.data());
        return *field->ContainerPtrToValuePtr<std::uint8_t>(frame.data());
    }

    /// Reads or writes just the retail player movement response, independently of other channels.
    static std::optional<std::uint8_t> player_response(UObject* component, std::optional<std::uint8_t> set = {}) {
        auto* call = function(set ? L"/Script/Engine.PrimitiveComponent:SetCollisionResponseToChannel" :
            L"/Script/Engine.PrimitiveComponent:GetCollisionResponseToChannel", 2, 8);
        if (!call || !component->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return std::nullopt;
        auto* channel = enum_field(call, L"Channel", call->GetParmsSize());
        auto* response = enum_field(call, set ? L"NewResponse" : L"ReturnValue", call->GetParmsSize());
        if (!channel || !response) return std::nullopt;
        alignas(8) std::array<std::byte, 8> frame{};
        *channel->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = PawnPlayer;
        auto* value = response->ContainerPtrToValuePtr<std::uint8_t>(frame.data());
        if (set) *value = *set;
        component->ProcessEvent(call, frame.data());
        return *value;
    }

    /// Reads the local capsule's native dimensions and rejects an unrelated component scale.
    static std::optional<Size> dimensions(UObject* component) {
        if (!component) return std::nullopt;
        const auto radius = native_float(component, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleRadius");
        const auto height = native_float(component, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
        if (!radius || !height || *radius < 5.0f || *radius > 100.0f || *height < *radius || *height > 200.0f) return std::nullopt;
        return Size{*radius, *height};
    }

    /// Configures a unit-scale native capsule while the surrounding actor is still collision-disabled.
    static bool configure(UObject* component, Size size) {
        auto* resize = function(L"/Script/Engine.CapsuleComponent:SetCapsuleSize", 3, 16);
        auto* overlap = function(L"/Script/Engine.PrimitiveComponent:SetGenerateOverlapEvents", 1, 8);
        if (!resize || !overlap || !component->IsA(static_cast<UClass*>(resize->GetOuterPrivate())) ||
            !component->IsA(static_cast<UClass*>(overlap->GetOuterPrivate()))) return false;
        auto* radius = scalar(resize, L"InRadius", L"FloatProperty", sizeof(float), resize->GetParmsSize());
        auto* height = scalar(resize, L"InHalfHeight", L"FloatProperty", sizeof(float), resize->GetParmsSize());
        auto* overlaps = static_cast<FBoolProperty*>(scalar(resize, L"bUpdateOverlaps", L"BoolProperty", 1, resize->GetParmsSize()));
        auto* generate = static_cast<FBoolProperty*>(scalar(overlap, L"bInGenerateOverlapEvents", L"BoolProperty", 1, overlap->GetParmsSize()));
        auto* step = enum_field(component, L"CanCharacterStepUpOn", component->GetClassPrivate()->GetPropertiesSize());
        if (!radius || !height || !overlaps || !generate || !step) return false;
        alignas(16) std::array<std::byte, 16> frame{};
        *radius->ContainerPtrToValuePtr<float>(frame.data()) = size.radius;
        *height->ContainerPtrToValuePtr<float>(frame.data()) = size.half_height;
        overlaps->SetPropertyValueInContainer(frame.data(), false);
        component->ProcessEvent(resize, frame.data());
        frame.fill(std::byte{});
        generate->SetPropertyValueInContainer(frame.data(), false);
        component->ProcessEvent(overlap, frame.data());
        *step->ContainerPtrToValuePtr<std::uint8_t>(component) = 0; // ECB_No. A peer is not a step or climbing ledge.
        if (!set_enum(component, L"/Script/Engine.PrimitiveComponent:SetCollisionResponseToAllChannels", L"NewResponse", Ignore) ||
            !set_enum(component, L"/Script/Engine.PrimitiveComponent:SetCollisionObjectType", L"Channel", PawnPlayer) ||
            player_response(component, Block) != Block || player_response(component) != Block ||
            get_enum(component, L"/Script/Engine.PrimitiveComponent:GetCollisionObjectType") != PawnPlayer) return false;
        const auto actual = dimensions(component);
        return actual && std::abs(actual->radius - size.radius) < 0.1f &&
            std::abs(actual->half_height - size.half_height) < 0.1f &&
            get_enum(component, L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled").has_value() &&
            set_enum(component, L"/Script/Engine.PrimitiveComponent:SetCollisionEnabled", L"NewType", QueryOnly);
    }

    /// Tests overlap between the two upright capsule shapes with a small initial clearance.
    bool separated(Pose local) const {
        constexpr float Clearance = 4.0f;
        const auto dx = pose_.x - local.x;
        const auto dy = pose_.y - local.y;
        const auto segments = (size_.half_height - size_.radius) + (local_size_.half_height - local_size_.radius);
        const auto dz = std::max(0.0f, std::abs(pose_.z - local.z) - segments);
        const auto radii = size_.radius + local_size_.radius + Clearance;
        return dx * dx + dy * dy + dz * dz > radii * radii;
    }

public:
    /// Exposes the owned movement blocker for target-specific flight clearance queries.
    AActor* actor() const { return static_cast<AActor*>(actor_.Get()); }

    /// Measures the stock companion's actual capsule relative to its replicated mesh origin.
    static std::optional<CompanionCapsule> measure(AActor* actor, Pose mesh) {
        auto* shape = usable(actor) ? capsule(actor, L"CapsuleComponent") : nullptr;
        const auto size = dimensions(shape);
        if (!size || !finite(mesh)) return std::nullopt;
        const auto center = actor_pose(actor);
        const auto dx = center.x - mesh.x, dy = center.y - mesh.y;
        const auto angle = mesh.yaw * DegreesToRadians;
        const CompanionCapsule observed{size->radius, size->half_height,
            {dx * std::cos(angle) + dy * std::sin(angle), dy * std::cos(angle) - dx * std::sin(angle), center.z - mesh.z}};
        return valid_companion_capsule(observed) ? std::optional{observed} : std::nullopt;
    }

    /// Spawns an inert blocker with the local retail player's dimensions and movement channel.
    bool start(UWorld* world, AActor* local, Pose remote, const CompanionCapsule* source = nullptr) {
        clear();
        if (!usable(world) || !usable(local) || local->GetWorld() != world || !finite(remote) ||
            (source && !valid_companion_capsule(*source))) return false;
        auto* movement_shape = capsule(local, L"CapsuleComponent");
        if (!movement_shape || get_enum(movement_shape, L"/Script/Engine.PrimitiveComponent:GetCollisionObjectType") != PawnPlayer ||
            player_response(movement_shape) != Block) return false;
        const auto current = dimensions(movement_shape);
        auto* defaults = static_cast<AActor*>(local->GetClassPrivate()->GetClassDefaultObject().Get());
        const auto standing = usable(defaults) ? dimensions(capsule(defaults, L"CapsuleComponent")) : std::nullopt;
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.TriggerCapsule"));
        if (!current || !usable(type)) return false;
        auto* blocker = spawn_actor(world, type, remote, true);
        if (!usable(blocker)) return false;
        blocker->SetActorTickEnabled(false);
        blocker->SetActorHiddenInGame(true);
        auto* shape = capsule(blocker, L"CollisionComponent");
        size_ = source ? Size{source->radius, source->half_height} : standing.value_or(*current);
        local_size_ = *current;
        pose_ = remote;
        if (shape && make_movable(shape) && configure(shape, size_) && renew(blocker)) {
            actor_ = blocker;
            if (actor_.Get() == blocker) return true;
        }
        blocker->SetActorEnableCollision(false);
        blocker->K2_DestroyActor();
        return false;
    }

    /// Checks whether the exact owned blocker is still alive.
    bool ready() const { return usable(actor_.Get()); }

    /// Follows the buffered pose unswept and never repositions the authoritative local pawn.
    void update(Pose remote, Pose local, bool alive) {
        auto* blocker = static_cast<AActor*>(actor_.Get());
        if (!usable(blocker)) return;
        if (!alive && armed_) {
            blocker->SetActorEnableCollision(false);
            armed_ = false;
        }
        if (!finite(remote) || !finite(local)) return;
        if (remote.x != pose_.x || remote.y != pose_.y || remote.z != pose_.z) {
            if (!set_pose(blocker, remote)) {
                blocker->SetActorEnableCollision(false);
                armed_ = false;
                return;
            }
            pose_ = remote;
        }
        if (!alive || armed_ || !separated(local)) return;
        auto* shape = capsule(blocker, L"CollisionComponent");
        if (!shape) return;
        blocker->SetActorEnableCollision(true);
        armed_ = get_enum(shape, L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled") == QueryOnly;
        if (!armed_) clear();
    }

    /// Keeps this blocker alive on the same cadence as its visible peer.
    void refresh() {
        if (auto* blocker = static_cast<AActor*>(actor_.Get()); usable(blocker)) renew(blocker);
    }

    /// Retires an owned blocker immediately on departure, map travel, or appearance replacement.
    void clear() {
        if (auto* blocker = static_cast<AActor*>(actor_.Get()); usable(blocker)) {
            blocker->SetActorEnableCollision(false);
            blocker->K2_DestroyActor();
        }
        *this = RemotePlayerCollision{};
    }
};
