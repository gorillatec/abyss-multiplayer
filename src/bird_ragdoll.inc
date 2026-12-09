/// A cosmetic copy of a dead party member, simulated by the stock skeletal PhysicsAsset.
class BirdRagdoll {
    FWeakObjectPtr model_, mesh_, joint_, last_carrier_;
    std::array<FWeakObjectPtr, static_cast<std::size_t>(MeshSlot::count)> parts_{};
    std::optional<Pose> last_anchor_; ///< Avoids waking a settled body for an unchanged talon position.
    ULONGLONG renew_at_{}, retry_at_{};

    /// Destroys only an actor spawned and weakly recorded by this renderer.
    static void retire(FWeakObjectPtr& owned) {
        auto* actor = static_cast<AActor*>(owned.Get());
        owned = FWeakObjectPtr{};
        if (usable(actor)) actor->K2_DestroyActor();
    }

    /// Enables rigid contacts with static terrain, with query and overlap collision disabled.
    static bool simulate(AActor* actor, UObject* mesh) {
        using Collision = RemotePlayerCollision;
        constexpr std::uint8_t PhysicsBody = 5, PhysicsOnly = 2, Ignore = 0, Block = 2;
        if (!Collision::set_enum(mesh, L"/Script/Engine.PrimitiveComponent:SetCollisionResponseToAllChannels", L"NewResponse", Ignore) ||
            !Collision::set_enum(mesh, L"/Script/Engine.PrimitiveComponent:SetCollisionObjectType", L"Channel", PhysicsBody) ||
            !Collision::set_enum(mesh, L"/Script/Engine.PrimitiveComponent:SetCollisionEnabled", L"NewType", PhysicsOnly)) return false;
        auto* response = function(L"/Script/Engine.PrimitiveComponent:SetCollisionResponseToChannel", 2, 8);
        if (!response || !mesh->IsA(static_cast<UClass*>(response->GetOuterPrivate()))) return false;
        auto* channel = Collision::enum_field(response, L"Channel", response->GetParmsSize());
        auto* value = Collision::enum_field(response, L"NewResponse", response->GetParmsSize());
        if (!channel || !value) return false;
        alignas(8) std::array<std::byte, 8> frame{}; // ECC_WorldStatic is channel zero.
        *value->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = Block;
        mesh->ProcessEvent(response, frame.data());
        actor->SetActorEnableCollision(true);
        if (!menu_ui::set(mesh, L"/Script/Engine.PrimitiveComponent:SetEnableGravity", L"bGravityEnabled", L"BoolProperty", true) ||
            !menu_ui::set(mesh, L"/Script/Engine.PrimitiveComponent:SetSimulatePhysics", L"bSimulate", L"BoolProperty", true) ||
            !menu_ui::set(mesh, L"/Script/Engine.SkeletalMeshComponent:SetAllBodiesSimulatePhysics", L"bNewSimulate", L"BoolProperty", true)) return false;
        auto* query = function(L"/Script/Engine.SceneComponent:IsSimulatingPhysics", 2, 32);
        auto* result = query ? scalar(query, L"ReturnValue", L"BoolProperty", 1, query->GetParmsSize()) : nullptr;
        if (!result || !scalar(query, L"BoneName", L"NameProperty", sizeof(FName), query->GetParmsSize())) return false;
        alignas(16) std::array<std::byte, 32> check{}; // NAME_None selects the skeletal root rigid body.
        mesh->ProcessEvent(query, check.data());
        return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(check.data());
    }

    /// Creates the same stock modular outfit as a remote character and simulates only its primary mesh.
    bool spawn(UWorld* world, const BirdBody& record, const Pose& start) {
        if (!record.assets || !finite(start)) return false;
        auto look = peer_appearance({}, *record.assets);
        auto* type = static_cast<UClass*>(find(MeshActorClass));
        if (!usable(type) || !look.asset || !object_field(look.asset, L"PhysicsAsset")) return false;
        auto* model = spawn_actor(world, type, start, true);
        if (!usable(model)) return false;
        model_ = model;
        model->SetActorTickEnabled(false);
        auto* mesh = object_field(model, L"SkeletalMeshComponent");
        if (model_.Get() != model || !mesh || mesh != object_field(model, L"RootComponent") ||
            !bind_mesh(mesh, look.asset) || !renew(model)) return false;
        mesh_ = mesh;
        if (mesh_.Get() != mesh) return false;
        constexpr std::string_view RegHelmet = "/Game/MadeInAbyss/Characters/0020Reg/Meshes/SK_0020_Helmet.SK_0020_Helmet";
        const auto hat = static_cast<std::size_t>(MeshSlot::hat);
        if (record.assets->meshes[hat] == RegHelmet) {
            const FName head(L"base-Head", FNAME_Find);
            if (auto* helmet = load_stock_mesh(RegHelmet); helmet && has_item_socket(mesh, head)) look.parts[hat] = {helmet, head, false};
        }
        for (std::size_t slot = 1; slot < parts_.size(); ++slot) {
            if (look.parts[slot].asset) parts_[slot] = spawn_part(world, type, mesh, start, look.parts[slot]);
        }
        return simulate(model, mesh);
    }

    /// Binds the stock root rigid body to the world at its current center. The UE joint permits free rotation.
    bool grip(UWorld* world, AActor* carrier, Pose at) {
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.PhysicsConstraintActor"));
        auto* joint = usable(type) ? spawn_actor(world, type, at, true) : nullptr;
        if (!usable(joint)) return false;
        joint_ = joint;
        auto* component = object_field(joint, L"ConstraintComp");
        auto* bind = function(L"/Script/Engine.PhysicsConstraintComponent:SetConstrainedComponents", 4, 64);
        if (!component || !bind || !component->IsA(static_cast<UClass*>(bind->GetOuterPrivate())) || !renew(joint)) return false;
        const auto size = bind->GetParmsSize();
        auto* first = scalar(bind, L"Component1", L"ObjectProperty", sizeof(UObject*), size);
        if (!first || !scalar(bind, L"Component2", L"ObjectProperty", sizeof(UObject*), size) ||
            !scalar(bind, L"BoneName1", L"NameProperty", sizeof(FName), size) ||
            !scalar(bind, L"BoneName2", L"NameProperty", sizeof(FName), size)) return false;
        alignas(16) std::array<std::byte, 64> frame{}; // A null second component constrains against the world.
        *first->ContainerPtrToValuePtr<UObject*>(frame.data()) = mesh_.Get();
        component->ProcessEvent(bind, frame.data());
        last_carrier_ = carrier;
        return last_carrier_.Get() == carrier;
    }

    /// Moves only the joint's world anchor; gravity, momentum and articulated joints continue normally.
    bool move_grip(const Pose& anchor) const {
        auto* component = object_field(joint_.Get(), L"ConstraintComp");
        auto* call = function(L"/Script/Engine.PhysicsConstraintComponent:SetConstraintReferencePosition", 2, 32);
        if (!component || !call || !component->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        const auto size = call->GetParmsSize();
        auto* which = RemotePlayerCollision::enum_field(call, L"Frame", size);
        auto* point = scalar(call, L"RefPosition", L"StructProperty", 3 * sizeof(float), size);
        if (!which || !point) return false;
        alignas(16) std::array<std::byte, 32> frame{};
        *which->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 1; // EConstraintFrame::Frame2, in world space.
        const std::array<float, 3> position{anchor.x, anchor.y, anchor.z};
        std::memcpy(point->ContainerPtrToValuePtr<void>(frame.data()), position.data(), sizeof(position));
        component->ProcessEvent(call, frame.data());
        return true;
    }

    /// Removes the joint while the same already-simulating corpse continues into its fall.
    void drop() {
        retire(joint_); // Unregistering the PhysicsConstraintComponent releases its native constraint.
        last_carrier_ = FWeakObjectPtr{};
        last_anchor_.reset();
    }

public:
    bool held() const { return usable(joint_.Get()); } ///< The native talon constraint has been created.
    BirdRagdoll() = default;
    BirdRagdoll(const BirdRagdoll&) = delete;
    BirdRagdoll& operator=(const BirdRagdoll&) = delete;

    /// The owned visual is a sight target for the bird and has no gameplay pawn or controller.
    AActor* actor() const {
        auto* result = static_cast<AActor*>(model_.Get());
        return usable(result) ? result : nullptr;
    }

    /// Reads the simulated root body's actual center, including settling onto a slope after death.
    std::optional<Pose> center() const {
        auto* mesh = mesh_.Get();
        auto* query = function(L"/Script/Engine.PrimitiveComponent:GetCenterOfMass", 2, 32);
        if (!usable(mesh) || !query || !mesh->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return {};
        auto* result = scalar(query, L"ReturnValue", L"StructProperty", 3 * sizeof(float), query->GetParmsSize());
        if (!result || !scalar(query, L"BoneName", L"NameProperty", sizeof(FName), query->GetParmsSize())) return {};
        alignas(16) std::array<std::byte, 32> frame{};
        mesh->ProcessEvent(query, frame.data());
        const auto point = result->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data());
        const Pose at{(*point)[0], (*point)[1], (*point)[2]};
        return finite(at) ? std::optional(at) : std::nullopt;
    }

    /// Caller supplies only current, authenticated snapshots for this map and retires them on expiry.
    bool update(UWorld* world, const BirdBody& record, AActor* carrier, ULONGLONG now) {
        if (!usable(world) || !record.owner || !record.death_serial || !record.map || !record.assets || !finite(record.pose)) {
            clear();
            return false;
        }
        if (actor() && actor()->GetWorld() != world) clear();
        std::array<Pose, 2> feet{};
        const bool held = !record.spent && usable(carrier) && carrier->GetWorld() == world && CorpseWeeperCarry::talons(carrier, feet);
        const Pose anchor{(feet[0].x + feet[1].x) * 0.5f, (feet[0].y + feet[1].y) * 0.5f,
                          (feet[0].z + feet[1].z) * 0.5f, record.pose.yaw};
        if (!actor()) {
            if (now < retry_at_) return false;
            clear();
            if (!spawn(world, record, held ? anchor : record.pose)) {
                clear();
                retry_at_ = now + 1500;
                return false;
            }
            renew_at_ = now + 3000;
        }
        if (now >= renew_at_) {
            renew(actor());
            if (auto* joint = static_cast<AActor*>(joint_.Get()); usable(joint)) renew(joint);
            for (const auto& part : parts_) if (auto* child = static_cast<AActor*>(part.Get()); usable(child)) renew(child);
            renew_at_ = now + 3000;
        }
        if (!held) {
            if (joint_.Get()) drop();
            return true;
        }
        if (last_carrier_.Get() != carrier || !joint_.Get()) {
            if (now < retry_at_) return false;
            drop();
            auto body = center();
            if (body && loot_distance_squared(*body, anchor) > 350.0f * 350.0f) {
                // A late grip may follow a cold replica. Move this private body before creating the joint.
                const auto at = actor_pose(actor());
                FHitResult hit{};
                actor()->K2_SetActorLocation({at.x + anchor.x - body->x, at.y + anchor.y - body->y,
                                               at.z + anchor.z - body->z}, false, hit, true);
                body = center();
            }
            if (!body || !grip(world, carrier, *body)) { drop(); retry_at_ = now + 1000; return false; }
        }
        if (last_anchor_ && loot_distance_squared(*last_anchor_, anchor) < 0.25f) return true;
        if (!move_grip(anchor)) { drop(); retry_at_ = now + 1000; return false; }
        auto* mesh = mesh_.Get();
        auto* wake = function(L"/Script/Engine.PrimitiveComponent:WakeAllRigidBodies", 0, 1);
        if (usable(mesh) && wake && mesh->IsA(static_cast<UClass*>(wake->GetOuterPrivate()))) mesh->ProcessEvent(wake, nullptr);
        last_anchor_ = anchor;
        return true;
    }

    /// Releases the joint before destroying the owned modular meshes on the game thread.
    void clear() {
        drop();
        for (auto& part : parts_) retire(part);
        retire(model_);
        mesh_ = FWeakObjectPtr{};
        renew_at_ = retry_at_ = 0;
    }
};
