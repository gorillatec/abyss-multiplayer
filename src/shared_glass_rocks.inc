/// Mirrors the three ordinary stock glass barriers without running their save or story graphs.
class SharedGlassRocks {
public:
    static constexpr std::uint16_t IdMask = 0x8000; // Separates stock glass barriers from mineral nodes on the wire.

private:
    static constexpr auto Logic = L"/Game/MadeInAbyss/Maps/Gimmicks/034/Blueprints/BP_GlassRock_Logic.BP_GlassRock_Logic_C";
    static constexpr auto ActorRoot = L"/Game/MadeInAbyss/Maps/26/M26_Gimmick.M26_Gimmick:PersistentLevel.";
    static constexpr auto ClassRoot = L"/Game/MadeInAbyss/Maps/Gimmicks/034/Blueprints/";

    /// Records one exact retail placement. Index 91 starts the Deep Event and is deliberately excluded.
    struct Placement {
        std::int32_t index;
        std::wstring_view actor;
        std::wstring_view type;
    };
    static constexpr Placement Placements[] = {
        {92, L"BP_GM_M26_GrassBlock01_2", L"BP_GM_M26_GrassBlock01.BP_GM_M26_GrassBlock01_C"},
        {93, L"BP_GM_M26_GrassBlock02_2", L"BP_GM_M26_GrassBlock02.BP_GM_M26_GrassBlock02_C"},
        {94, L"BP_GM_M26_GrassBlock03_2", L"BP_GM_M26_GrassBlock03.BP_GM_M26_GrassBlock03_C"},
    };

    /// Saves exactly the local controls changed while displaying one host-destroyed barrier.
    struct Lease {
        FWeakObjectPtr actor;
        UObject* mesh{};
        bool visible{};
        bool collision{};
        bool interactable{};
        bool saw_intact{}; // Only live intact-to-destroyed updates replay the stock effect.
    };
    std::array<Lease, std::size(Placements)> leases_{};

    /// Reads a reflected native index or map number without assuming an engine offset.
    static std::optional<std::int32_t> integer(UObject* object, const wchar_t* name) {
        if (!usable(object)) return std::nullopt;
        auto* field = scalar(object, name, L"IntProperty", sizeof(std::int32_t), object->GetClassPrivate()->GetPropertiesSize());
        return field ? std::optional{*field->ContainerPtrToValuePtr<std::int32_t>(object)} : std::nullopt;
    }

    /// Resolves the glass layer's native state object, which survives streamed actors and late joins.
    static UObject* glass_state(UWorld* world) {
        if (!usable(world) || world->GetPathName() != L"/Game/MadeInAbyss/Maps/26/Map26.Map26") return nullptr;
        auto* game = object_field(world, L"OwningGameInstance");
        return integer(game, L"PlayMapNo") == 26 ? object_field(game, L"GimmickState") : nullptr;
    }

    /// Reads one stock persisted destruction bit. Guest code never calls its setter.
    static std::optional<bool> destroyed(UObject* state, std::int32_t index) {
        auto* call = function(L"/Script/MadeInAbyss.MIAGimmickState:GetGlassRockState", 2, 8);
        if (!state || !call || !state->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return std::nullopt;
        auto* key = scalar(call, L"Index", L"IntProperty", sizeof(index), call->GetParmsSize());
        auto* value = static_cast<FBoolProperty*>(scalar(call, L"bDestroyed", L"BoolProperty", 1, call->GetParmsSize()));
        if (!key || !value) return std::nullopt;
        alignas(8) std::array<std::byte, 8> frame{};
        *key->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = index;
        state->ProcessEvent(call, frame.data());
        return value->GetPropertyValueInContainer(frame.data());
    }

    /// Uses the exact stock mesh component, independently of the actor's collision and action availability.
    static UObject* rock_mesh(AActor* rock) {
        auto* mesh = object_field(rock, L"GlassRockMeshLogic");
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.StaticMeshComponent"));
        return mesh && usable(type) && mesh->GetOuterPrivate() == rock && mesh->IsA(type) ? mesh : nullptr;
    }

    /// Sets the native mesh visibility without propagating to unrelated components.
    static bool set_visible(UObject* mesh, bool visible) {
        auto* call = function(L"/Script/Engine.SceneComponent:SetVisibility", 2, 8);
        if (!mesh || !call || !mesh->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        auto* value = static_cast<FBoolProperty*>(scalar(call, L"bNewVisibility", L"BoolProperty", 1, call->GetParmsSize()));
        if (!value) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        value->SetPropertyValueInContainer(frame.data(), visible);
        mesh->ProcessEvent(call, frame.data());
        return enemy_flag(mesh, L"bVisible") == visible;
    }

    /// Replays only the cooked cosmetic event, which hides the mesh and emits stock sound and particles.
    static void effect(AActor* player, AActor* rock) {
        if (!usable(player) || !object_field(rock, L"EffectLocation") || !object_field(rock, L"GlassDestruction")) return;
        const auto local = actor_pose(player);
        const auto point = actor_pose(rock);
        if (!finite(local) || !finite(point) || loot_distance_squared(local, point) > 2000.0f * 2000.0f) return;
        auto* call = rock->GetFunctionByNameInChain(L"DestructRockEffect");
        auto* expected = find(L"/Game/MadeInAbyss/Maps/Gimmicks/034/Blueprints/"
                              L"BP_GlassRock_Logic.BP_GlassRock_Logic_C:DestructRockEffect");
        if (!usable(call) || call != expected || call->GetOuterPrivate() != find(Logic) ||
            call->GetNumParms() != 0 || call->GetParmsSize() != 0) return;
        alignas(8) std::array<std::byte, 8> frame{};
        rock->ProcessEvent(call, frame.data());
    }

    /// Returns the exact prior guest visuals and interaction on map change, rollback or disconnect.
    static void release(Lease& lease) {
        auto* rock = static_cast<AActor*>(lease.actor.Get());
        if (usable(rock) && rock_mesh(rock) == lease.mesh) {
            auto* interactable = static_cast<FBoolProperty*>(scalar(rock, L"bInteractable", L"BoolProperty", 1,
                rock->GetClassPrivate()->GetPropertiesSize()));
            if (interactable) interactable->SetPropertyValueInContainer(rock, lease.interactable);
            rock->SetActorEnableCollision(lease.collision);
            set_visible(lease.mesh, lease.visible);
        }
        lease = Lease{};
    }

    /// Creates one reversible local obstruction lease from host state.
    static void suppress(AActor* player, AActor* rock, Lease& lease) {
        auto* mesh = rock_mesh(rock);
        const auto visible = mesh ? enemy_flag(mesh, L"bVisible") : std::nullopt;
        auto* interactable = static_cast<FBoolProperty*>(scalar(rock, L"bInteractable", L"BoolProperty", 1,
            rock->GetClassPrivate()->GetPropertiesSize()));
        if (!visible || !interactable || object_field(rock, L"InteractingCharacter")) return;
        const auto identity = enemy_identity(rock);
        if (identity.Get() != rock) return;
        const bool replay = lease.saw_intact && *visible;
        lease = {identity, mesh, *visible, rock->GetActorEnableCollision(),
                 interactable->GetPropertyValueInContainer(rock), false};
        if (replay) effect(player, rock);
        if (!set_visible(mesh, false)) { release(lease); return; }
        interactable->SetPropertyValueInContainer(rock, false);
        rock->SetActorEnableCollision(false);
    }

public:
    /// Includes the host's three stock barriers even if their actors have already been destroyed.
    void capture(UWorld* world, std::set<std::uint16_t>& depleted) const {
        auto* state = glass_state(world);
        if (!state) return;
        for (const auto& location : Placements) {
            const auto result = destroyed(state, location.index);
            const auto key = static_cast<std::uint16_t>(IdMask | location.index);
            if (result == false) depleted.erase(key);
            else if (result == true && depleted.size() < MaxDepletedMines) depleted.insert(key);
        }
    }

    /// Recognizes and mirrors only the exact cooked ordinary barriers from the same gameplay world.
    bool mirror(AActor* player, AActor* rock, UWorld* world, const std::vector<std::uint16_t>& depleted) {
        if (!usable(rock) || !rock->HasAnyFlags(RF_WasLoaded)) return false;
        const auto class_name = rock->GetClassPrivate()->GetPathName();
        if (!class_name.starts_with(ClassRoot)) return false;
        const auto class_leaf = std::wstring_view(class_name).substr(std::wstring_view(ClassRoot).size());
        const auto found = std::find_if(std::begin(Placements), std::end(Placements), [&](const Placement& location) {
            return location.type == class_leaf;
        });
        if (found == std::end(Placements) || rock->GetClassPrivate()->GetSuperClass() != find(Logic) ||
            pickup_world(rock) != world || !glass_state(world) || integer(rock, L"GimmickIndex") != found->index) return false;
        const auto path = rock->GetPathName();
        if (!path.starts_with(ActorRoot) || std::wstring_view(path).substr(std::wstring_view(ActorRoot).size()) != found->actor) return false;
        auto& lease = leases_[found - std::begin(Placements)];
        const auto key = static_cast<std::uint16_t>(IdMask | found->index);
        if (lease.mesh && lease.actor.Get() != rock) release(lease);
        if (!std::binary_search(depleted.begin(), depleted.end(), key)) {
            if (lease.mesh) release(lease);
            lease.saw_intact = true;
        } else if (!lease.mesh) {
            suppress(player, rock, lease);
        }
        return true;
    }

    /// Releases guest-only local presentation when the shared view is gone.
    void clear() {
        for (auto& lease : leases_) release(lease);
    }
};
