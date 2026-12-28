    /// The stock map owner samples native state. No peer can name an asset, actor or world position.
    using RouteVector = std::array<float, 3>;
    struct RouteData {
        int value{};
        RouteVector location{}, mesh{}, rotation{};
        bool found{};
    };
    struct RouteSite {
        FWeakObjectPtr actor;
        RouteKind kind{};
    };
    struct RouteScan {
        UObject* state{};
        std::unordered_map<UClass*, RouteKind> classes;
        std::map<std::uint16_t, RouteSite> sites;
    };
    struct RouteWitness {
        FWeakObjectPtr actor;
        RouteState local{};
        ULONGLONG pending{};
    };
    std::map<std::uint16_t, RouteSite> host_routes_;
    std::map<std::uint16_t, RouteWitness> guest_routes_;
    std::vector<RouteRequest> route_changes_;

#include "shared_ropes.inc"
#include "rope_grips.inc"

    static UObject* route_state(UWorld* world) {
        if (!native_server_save.active() || native_server_save.loading() || !usable(world)) return nullptr;
        auto* game = object_field(world, L"OwningGameInstance");
        if (!game || game != native_server_save.instance() || object_field(game, L"CurrentSaveGame")) return nullptr;
        const auto path = world->GetPathName();
        const auto package = std::wstring_view(path).substr(0, path.find(L'.'));
        if (!package.starts_with(MapDirectory)) return nullptr;
        const auto level = travel_level(package);
        if (!level || stock_number(game, L"PlayMapNo") != static_cast<int>(level)) return nullptr;
        return object_field(game, L"GimmickState");
    }

    /// Only stock Blueprint loaders with audited map-state reads are eligible.
    static RouteKind route_kind(AActor* actor) {
        const auto type = actor->GetClassPrivate()->GetPathName();
        if (type == L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Kaginematsu.BP_GM_Kaginematsu_C" ||
            type == L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Kaginematsu1.BP_GM_Kaginematsu1_C" ||
            type == L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_HakenFoundation.BP_GM_HakenFoundation_C")
            return RouteKind::rope;
        if (!type.starts_with(L"/Game/MadeInAbyss/Maps/Gimmicks/") &&
            !type.starts_with(L"/Game/MadeInAbyss/Placeables/Gimmicks/")) return {};
        auto* load = actor->GetFunctionByNameInChain(L"InitializeOnLoaded");
        if (!usable(load)) return {};
        const auto path = load->GetOuterPrivate()->GetPathName();
        if (!path.starts_with(L"/Game/MadeInAbyss/Maps/Gimmicks/")) return {};
        if (path.ends_with(L".BP_GM_SecretDoorRock_Logic_C")) return RouteKind::door;
        if (path.ends_with(L".BP_GM_DominoStones_Logic_C") || path.ends_with(L".BP_GM_DominoStonesTwoSides_Logic_C"))
            return RouteKind::domino;
        if (path.ends_with(L".BP_MovableRockLogic_C") || path.ends_with(L".BP_GM_MovableRock_M22_2_C") ||
            path.ends_with(L".BP_GM_MovableRock_M26_2_C")) return RouteKind::block;
        if (path.ends_with(L".BP_SeesawRock_Logic_C")) return RouteKind::seesaw;
        if (path.ends_with(L".BP_LaserAndMirrorMovableStoneLogic_C")) return RouteKind::mirror;
        return {};
    }

    /// Reuse the pickup census. An ambiguous index cannot produce either a snapshot or a write.
    static bool route_actor(RouteScan& scan, AActor* actor) {
        if (!scan.state || !actor->HasAnyFlags(RF_WasLoaded)) return false;
        auto [entry, added] = scan.classes.try_emplace(actor->GetClassPrivate());
        if (added) entry->second = route_kind(actor);
        if (entry->second == RouteKind{}) return false;
        const auto index = stock_number(actor, L"GimmickIndex").value_or(0);
        if (index > 0 && index <= 1024 && scan.sites.size() <= MaxRouteStates) {
            const auto [site, unique] = scan.sites.try_emplace(static_cast<std::uint16_t>(index),
                                                               RouteSite{enemy_identity(actor), entry->second});
            if (!unique) site->second = {};
        }
        return true;
    }

    static RouteVector* route_vector(UFunction* call, const wchar_t* name, void* args, bool rotation = false) {
        auto* field = scalar(call, name, L"StructProperty", sizeof(RouteVector), call->GetParmsSize());
        auto* type = field ? static_cast<FStructProperty*>(field)->GetStruct().Get() : nullptr;
        return type && type == find(rotation ? L"/Script/CoreUObject.Rotator" : L"/Script/CoreUObject.Vector")
            ? field->ContainerPtrToValuePtr<RouteVector>(args) : nullptr;
    }

    /// Invoke matching MIAGimmickState getters/setters. Validate every parameter before any write.
    static bool route_data(UObject* state, const RouteState& row, RouteData& data, bool write) {
        const bool block = row.kind == RouteKind::block;
        const bool position = block || row.kind == RouteKind::mirror;
        const bool physics = block || row.kind == RouteKind::seesaw;
        const bool found = !write && (position || physics);
        const auto value = block ? L"RockState" : row.kind == RouteKind::door ? L"PickelCount" :
                           row.kind == RouteKind::domino ? L"Direction" : nullptr;
        std::wstring path = L"/Script/MadeInAbyss.MIAGimmickState:";
        path += write ? L"Set" : L"Get";
        path += block ? L"MovableRockState" : position ? L"LaserAndMirrorState" : physics ? L"SeesawRockState" :
                row.kind == RouteKind::door ? L"SecretDoorRockState" : L"DominoStonesState";
        alignas(16) std::array<std::byte, 64> args{};
        auto* call = function(path.c_str(), 1 + found + (value != nullptr) + position + 2 * physics, args.size());
        if (!usable(state) || !call || !state->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        const auto bytes = call->GetParmsSize();
        auto* index = scalar(call, L"Index", L"IntProperty", 4, bytes);
        auto* number = value ? scalar(call, value, L"IntProperty", 4, bytes) : nullptr;
        auto* present = found ? scalar(call, L"bFound", L"BoolProperty", 1, bytes) : nullptr;
        auto* at = position ? route_vector(call, L"Location", args.data()) : nullptr;
        auto* mesh = physics ? route_vector(call, L"MeshLocation", args.data()) : nullptr;
        auto* rot = physics ? route_vector(call, L"MeshRotation", args.data(), true) : nullptr;
        if (!index || (value && !number) || (found && !present) || (position && !at) ||
            (physics && (!mesh || !rot))) return false;
        *index->ContainerPtrToValuePtr<int>(args.data()) = row.index;
        if (write) {
            if (number) *number->ContainerPtrToValuePtr<int>(args.data()) = data.value;
            if (at) *at = data.location;
            if (mesh) { *mesh = data.mesh; *rot = data.rotation; }
        }
        state->ProcessEvent(call, args.data());
        if (!write) {
            data.found = !present || static_cast<FBoolProperty*>(present)->GetPropertyValueInContainer(args.data());
            if (number) data.value = *number->ContainerPtrToValuePtr<int>(args.data());
            if (at) data.location = *at;
            if (mesh) { data.mesh = *mesh; data.rotation = *rot; }
        }
        return true;
    }

    /// The cooked movable area supplies all legal cells, including rotated platforms and 2D grids.
    static std::vector<RouteVector> route_cells(AActor* actor) {
        auto* area = object_field(actor, L"MovableArea");
        if (!area || area->GetWorld() != placement_world(actor) || !area->HasAnyFlags(RF_WasLoaded)) return {};
        auto* list = stock_array_view(area, L"MovableLocations", L"StructProperty", sizeof(RouteVector));
        if (!list || list->Num() < 2) return {};
        auto* field = static_cast<FArrayProperty*>(area->GetPropertyByNameInChain(L"MovableLocations"));
        if (static_cast<FStructProperty*>(field->GetInner())->GetStruct().Get() != find(L"/Script/CoreUObject.Vector")) return {};
        const auto* cells = static_cast<const RouteVector*>(list->GetData());
        return {cells, cells + list->Num()};
    }

    static bool same_cell(const RouteVector& a, const RouteVector& b) {
        return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]) <= 10.f;
    }

    static std::optional<RouteState> read_route(UObject* state, AActor* actor, RouteKind kind, std::uint16_t index) {
        RouteState row{index, kind};
        RouteData data;
        if (!route_data(state, row, data, false) || data.value < 0 || data.value > 4) return {};
        const auto pose = actor_pose(actor);
        RouteVector origin{pose.x, pose.y, pose.z};
        if (kind == RouteKind::door) {
            if (stock_number(actor, L"RockLife") != 4) return {};
            row.value = static_cast<std::uint8_t>(data.value);
        } else if (kind == RouteKind::domino) {
            row.value = static_cast<std::uint8_t>(data.value);
        } else if (kind == RouteKind::block || kind == RouteKind::mirror) {
            const auto cells = route_cells(actor);
            // Skip in-flight pushes and stale slots until the live root and saved cell agree.
            if (data.found && !same_cell(origin, data.location)) return {};
            const auto cell = std::find_if(cells.begin(), cells.end(), [&](const auto& at) { return same_cell(at, origin); });
            if (cell == cells.end()) return {};
            row.value = static_cast<std::uint8_t>(1 + (cell - cells.begin()));
            if (kind == RouteKind::block) row.phase = static_cast<std::uint8_t>(data.value);
        }
        if (kind == RouteKind::seesaw || row.phase) {
            if (!data.found) return {};
            for (unsigned i = 0; i < 3; ++i) {
                const float offset = data.mesh[i] - origin[i];
                if (!std::isfinite(offset) || std::abs(offset) > 2048 || !std::isfinite(data.rotation[i])) return {};
                row.mesh[i] = static_cast<std::int16_t>(std::lround(offset));
                row.mesh[i + 3] = static_cast<std::int16_t>(std::lround(std::remainder(data.rotation[i], 360.f) * 10));
            }
        }
        return valid_route(row) ? std::optional{row} : std::nullopt;
    }

    /// Match the Blueprint's grid test before accepting one push. The sender supplies cell numbers only.
    static bool route_step(AActor* actor, const RouteVector& start, const RouteVector& end) {
        auto* area = object_field(actor, L"MovableArea");
        auto* check = area ? area->GetFunctionByNameInChain(L"IsMovable") : nullptr;
        alignas(16) std::array<std::byte, 64> args{};
        if (!usable(check) || check->GetNumParms() != 5 || check->GetParmsSize() > args.size() ||
            check->GetOuterPrivate()->GetPathName() != L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickMovableArea.BP_GimmickMovableArea_C") return false;
        auto* at = route_vector(check, L"CurrentLocation", args.data());
        auto* direction = route_vector(check, L"Direction", args.data());
        auto* target = route_vector(check, L"MovableLocation", args.data());
        auto* tolerance = scalar(check, L"DistanceThreshold", L"FloatProperty", 4, check->GetParmsSize());
        auto* moved = scalar(check, L"bMovable", L"BoolProperty", 1, check->GetParmsSize());
        if (!at || !direction || !target || !tolerance || !moved) return false;
        *at = start;
        for (unsigned i = 0; i < 3; ++i) (*direction)[i] = end[i] - start[i];
        *tolerance->ContainerPtrToValuePtr<float>(args.data()) = 10.f;
        area->ProcessEvent(check, args.data());
        return static_cast<FBoolProperty*>(moved)->GetPropertyValueInContainer(args.data()) && same_cell(*target, end);
    }

    static bool route_reach(AActor* actor, const RouteState& row, const Pose& claimant) {
        if (!finite(claimant) || !interactable(actor) || enemy_flag(actor, L"bHidden") != false) return false;
        if (row.kind != RouteKind::domino) return close_to_mining(claimant, actor_pose(actor));
        const auto distance = [&](const wchar_t* name) {
            auto* arrow = object_field(actor, name);
            RouteVector at{};
            return arrow && arrow->GetOuterPrivate() == actor &&
                components(arrow, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", at)
                ? loot_distance_squared(claimant, {at[0], at[1], at[2]}) : 1.e12f;
        };
        if (!object_field(actor, L"PlayerPosition_Red")) return row.value == 1 && distance(L"PlayerPosition") <= 62500.f;
        const auto red = distance(L"PlayerPosition_Red"), blue = distance(L"PlayerPosition_Blue");
        return std::min(red, blue) <= 62500.f && row.value == (red <= blue ? 1 : 2);
    }

    // BP_GM_SecretDoorRock indexes both arrays by the just-completed hit.
    // InitializeOnLoaded treats a positive count as an open door, so it is
    // unsafe for a partial break. Don't fire the tool's damage callback here.
    static bool show_rock_stage(AActor* actor, std::uint8_t count, bool live) {
        auto* current = stock_integer(actor,L"PickelCount");
        if (!current || !count || count>4 || stock_number(actor,L"RockLife")!=4) return false;
        const auto asset = [&](const wchar_t* name) -> UObject* {
            auto* entries = stock_array_view(actor,name,L"ObjectProperty",sizeof(UObject*),8);
            return entries && entries->Num()>=count ? static_cast<UObject**>(entries->GetData())[count-1] : nullptr;
        };
        auto* mesh = object_field(actor,L"RockStaticMeshLogic");
        auto* stage = asset(L"RockStaticMeshes");
        if (count<4) {
            auto* change = function(L"/Script/Engine.StaticMeshComponent:SetStaticMesh",2,24);
            auto* arg = change ? scalar(change,L"NewMesh",L"ObjectProperty",sizeof(UObject*),change->GetParmsSize()) : nullptr;
            if (!arg || !menu_ui::is_a(stage,L"/Script/Engine.StaticMesh") || !mesh ||
                mesh->GetOuterPrivate()!=actor || !mesh->IsA(static_cast<UClass*>(change->GetOuterPrivate()))) return false;
            alignas(16) std::array<std::byte,24> data{};
            *arg->ContainerPtrToValuePtr<UObject*>(data.data())=stage;
            mesh->ProcessEvent(change,data.data());
            if (!usable(actor) || object_field(mesh,L"StaticMesh")!=stage) return false;
        }
        *current=count;
        if (!live) return true;
        auto* body = object_field(actor,L"RockMeshLogic");
        auto* clip = asset(L"RockAnimations");
        auto* play = function(L"/Script/Engine.SkeletalMeshComponent:PlayAnimation",2,16);
        auto* arg = play ? scalar(play,L"NewAnimToPlay",L"ObjectProperty",sizeof(UObject*),play->GetParmsSize()) : nullptr;
        if (arg && body && body->GetOuterPrivate()==actor && body->IsA(static_cast<UClass*>(play->GetOuterPrivate())) &&
            menu_ui::is_a(clip,L"/Script/Engine.AnimSequence") &&
            object_field(clip,L"Skeleton")==object_field(object_field(body,L"SkeletalMesh"),L"Skeleton") &&
            menu_ui::set(body,L"/Script/Engine.ActorComponent:SetComponentTickEnabled",L"bEnabled",L"BoolProperty",true)) {
            alignas(16) std::array<std::byte,16> data{};
            *arg->ContainerPtrToValuePtr<UObject*>(data.data())=clip;
            body->ProcessEvent(play,data.data()); // Non-looping.
        }
        return true;
    }

    // The loaded pose and the live transition are separate Blueprint paths.
    // Only an observed state change may run a mechanism's motion. Never replay
    // BeginInteraction, a helper pawn's montage or the associated item cost.
    static bool play_route(AActor* actor, const RouteState& row, const RouteVector& from, const RouteVector& to) {
        if (!usable(actor) || object_field(actor, L"InteractingCharacter")) return false;
        if (row.kind == RouteKind::domino) {
            const bool both = object_field(actor,L"PlayerPosition_Blue") != nullptr;
            auto* body = object_field(actor,L"DominoStonesMeshLogic");
            auto* animation = object_field(actor, !both ? L"DonimoStonesAnimation" :
                row.value == 1 ? L"DominoStonesAnimation_Red" : L"DominoStonesAnimation_Blue");
            auto* play = actor->GetFunctionByNameInChain(L"PlayDominoStonesAnimation");
            auto* wall = actor->GetFunctionByNameInChain(L"DestroyInvisibleWall");
            auto* disable = function(L"/Script/MadeInAbyss.MIAGimmickBase:DisableInteraction",0,0);
            if (!body || body->GetOuterPrivate()!=actor || !menu_ui::is_a(animation,L"/Script/Engine.AnimSequence") ||
                !usable(play) || play->GetNumParms() || play->GetParmsSize() || !usable(wall) ||
                wall->GetNumParms()!=static_cast<unsigned>(both) || wall->GetParmsSize()>8 ||
                !disable || !actor->IsA(static_cast<UClass*>(disable->GetOuterPrivate()))) return false;
            alignas(8) std::array<std::byte,8> args{};
            if (both) {
                auto* side = scalar(actor,L"bRedSide",L"BoolProperty",1,actor->GetClassPrivate()->GetPropertiesSize());
                auto* red = scalar(wall,L"bRedSide",L"BoolProperty",1,wall->GetParmsSize());
                if (!side || !red) return false;
                static_cast<FBoolProperty*>(side)->SetPropertyValueInContainer(actor,row.value==1);
                // The live two-sided graph calls DestroyInvisibleWall(false).
            }
            actor->ProcessEvent(disable,nullptr);
            actor->ProcessEvent(wall,args.data());
            if (usable(actor)) actor->ProcessEvent(play,nullptr);
            return true;
        }
        if ((row.kind != RouteKind::block && row.kind != RouteKind::mirror) || row.phase || same_cell(from,to)) return false;
        auto* timeline = object_field(actor,L"Timeline_MoveStone");
        auto* move = actor->GetFunctionByNameInChain(L"MoveStone");
        alignas(16) std::array<std::byte,32> args{};
        if (!timeline || timeline->GetOuterPrivate()!=actor || !usable(move) ||
            move->GetNumParms()!=2 || move->GetParmsSize()>args.size()) return false;
        auto* start = route_vector(move,L"StartLocation",args.data());
        auto* end = route_vector(move,L"EndLocation",args.data());
        if (!start || !end) return false;
        *start=from;
        *end=to;
        // Both native timelines test IsValid(InteractingCharacter) before
        // moving a pawn. Here only the rock, attached effects and sound run.
        actor->ProcessEvent(move,args.data());
        return true;
    }

    static bool apply_route(UObject* state, AActor* actor, const RouteState& row, const RouteState* prior = nullptr,
                            bool observed = false) {
        if (!valid_route(row) || object_field(actor, L"InteractingCharacter") || !stock_idle(actor)) return false;
        auto* load = actor->GetFunctionByNameInChain(L"InitializeOnLoaded");
        if (!usable(load) || load->GetNumParms() != 1 || load->GetParmsSize() > 8) return false;
        auto* flag = scalar(load, L"bLoaded", L"BoolProperty", 1, load->GetParmsSize());
        if (!flag) return false;
        RouteData data;
        const auto pose = actor_pose(actor);
        if (!finite(pose)) return false;
        data.location = {pose.x, pose.y, pose.z};
        if (row.kind == RouteKind::block || row.kind == RouteKind::mirror) {
            const auto cells = route_cells(actor);
            if (!row.value || row.value > cells.size()) return false;
            const auto& end = cells[row.value - 1];
            if (prior && !route_step(actor, data.location, end)) return false;
            data.location = end;
            data.value = row.phase;
        } else if (row.kind != RouteKind::seesaw) {
            if (!row.value || (row.kind == RouteKind::domino && row.value == 2 &&
                !object_field(actor, L"PlayerPosition_Blue"))) return false;
            data.value = row.value;
        }
        if (row.kind == RouteKind::seesaw || row.kind == RouteKind::block) {
            for (unsigned i = 0; i < 3; ++i) {
                data.mesh[i] = data.location[i] + row.mesh[i];
                data.rotation[i] = row.mesh[i + 3] * .1f;
            }
            if (row.kind == RouteKind::block) {
                auto* mesh = object_field(actor, L"RockMeshLogic");
                if (row.phase && !mesh) return false;
                if (!row.phase && mesh && !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", data.rotation)) return false;
                // BP_MovableRockLogic raises the restored mesh by 100 cm before simulating it.
                data.mesh[2] -= 100.f;
            }
        }
        if (row.kind==RouteKind::door && row.value<4) {
            if (!show_rock_stage(actor,row.value,observed || prior)) return false;
            return route_data(state,row,data,true);
        }
        if (!route_data(state, row, data, true)) return false;
        if ((observed || prior) && play_route(actor,row,{pose.x,pose.y,pose.z},data.location)) return true;
        alignas(8) std::array<std::byte, 8> args{};
        static_cast<FBoolProperty*>(flag)->SetPropertyValueInContainer(args.data(), true);
        actor->ProcessEvent(load, args.data());
        if (row.kind==RouteKind::door && (observed || prior) && usable(actor))
            show_rock_stage(actor,row.value,true);
        if (prior && row.kind == RouteKind::block) {
            // The two falling variants release their stock physics constraint at a particular cell.
            auto* end = actor->GetFunctionByNameInChain(L"OnMoveEnd");
            if (usable(end) && !end->GetNumParms() && !end->GetParmsSize()) actor->ProcessEvent(end, nullptr);
        }
        return true;
    }

    // Seesaw contacts expire with a fresh pose. Only the owner's local physics defines the board angle.
    std::map<PeerId, GuestRouteRequest> riders_;

    static bool supported_board(AActor* player, AActor* actor) {
        auto* base = object_field(actor, L"BaseComponent");
        auto* movement = object_field(player, L"CharacterMovement");
        return base && movement && base->GetOuterPrivate() == actor &&
               animation_object(movement, L"/Script/Engine.CharacterMovementComponent:GetMovementBase") == base &&
               !native_bool(movement, L"/Script/Engine.NavMovementComponent:IsFalling");
    }

    // A saved rigid body pose otherwise keeps simulating the unloaded board between snapshots.
    static void rest_board(AActor* actor) {
        auto* mesh = object_field(actor, L"BaseComponent");
        auto* sleep = function(L"/Script/Engine.PrimitiveComponent:PutRigidBodyToSleep", 1, 16);
        if (!mesh || mesh->GetOuterPrivate() != actor || !sleep || !mesh->IsA(static_cast<UClass*>(sleep->GetOuterPrivate())) ||
            !scalar(sleep, L"BoneName", L"NameProperty", sizeof(FName), sleep->GetParmsSize())) return;
        alignas(8) std::array<std::byte, 16> args{};
        mesh->ProcessEvent(sleep, args.data());
    }

    // Use the same downward force as UCharacterMovementComponent::ApplyDownwardForce.
    // The player position is already authenticated. A local floor hit must name this exact board.
    static bool stand_on_board(AActor* player, AActor* actor, const Pose& rider) {
        auto* body = object_field(actor, L"BaseComponent");
        auto* movement = object_field(player, L"CharacterMovement");
        if (!body || !movement || body->GetOuterPrivate() != actor || !finite(rider) ||
            loot_distance_squared(actor_pose(actor), rider) > 1400.f * 1400.f) return false;
        auto* sim = function(L"/Script/Engine.SceneComponent:IsSimulatingPhysics", 2, 16);
        auto* simResult = sim ? scalar(sim, L"ReturnValue", L"BoolProperty", 1, sim->GetParmsSize()) : nullptr;
        if (!simResult || !body->IsA(static_cast<UClass*>(sim->GetOuterPrivate()))) return false;
        alignas(8) std::array<std::byte,16> simArgs{};
        body->ProcessEvent(sim, simArgs.data());
        if (!static_cast<FBoolProperty*>(simResult)->GetPropertyValueInContainer(simArgs.data())) return false;
        const auto gravity = native_float(movement, L"/Script/Engine.MovementComponent:GetGravityZ");
        auto* mass = scalar(movement, L"Mass", L"FloatProperty", 4, movement->GetClassPrivate()->GetPropertiesSize());
        auto* scale = scalar(movement, L"StandingDownwardForceScale", L"FloatProperty", 4, movement->GetClassPrivate()->GetPropertiesSize());
        if (!gravity || !mass || !scale) return false;
        const auto down = *gravity * *mass->ContainerPtrToValuePtr<float>(movement) * *scale->ContainerPtrToValuePtr<float>(movement);
        if (!(down < 0 && down >= -500000.f)) return false;

        auto* lib = find(L"/Script/Engine.Default__KismetSystemLibrary");
        auto* result = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
        auto* trace = function(L"/Script/Engine.KismetSystemLibrary:LineTraceSingleByProfile", 13, 512, true);
        if (!usable(lib) || !usable(result) || !trace || trace->GetOuterPrivate() != lib->GetClassPrivate()) return false;
        const auto bytes = trace->GetParmsSize();
        auto* context = scalar(trace, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), bytes);
        auto* profile = scalar(trace, L"ProfileName", L"NameProperty", sizeof(FName), bytes);
        auto* output = enemy_hit_result(trace, L"OutHit", result);
        auto* blocked = scalar(trace, L"ReturnValue", L"BoolProperty", 1, bytes);
        const auto size = result->GetStructureSize();
        auto* point = scalar(result, L"ImpactPoint", L"StructProperty", sizeof(RouteVector), size);
        auto* normal = scalar(result, L"ImpactNormal", L"StructProperty", sizeof(RouteVector), size);
        auto* component = scalar(result, L"Component", L"WeakObjectProperty", sizeof(FWeakObjectPtr), size);
        auto* bone = scalar(result, L"BoneName", L"NameProperty", sizeof(FName), size);
        static const FName pawn(L"Pawn", FNAME_Find);
        alignas(16) std::array<std::byte, 512> args{};
        auto* start = route_vector(trace, L"Start", args.data());
        auto* end = route_vector(trace, L"End", args.data());
        if (!start || !end || !context || !profile || !output || !blocked || !point || !normal || !component || !bone || pawn == FName{}) return false;
        *context->ContainerPtrToValuePtr<UObject*>(args.data()) = player;
        *profile->ContainerPtrToValuePtr<FName>(args.data()) = pawn;
        *start = {rider.x, rider.y, rider.z + 140.f};
        *end = {rider.x, rider.y, rider.z - 100.f}; // A standing capsule is about 60 cm above its floor.
        lib->ProcessEvent(trace, args.data());
        auto* hit = output->ContainerPtrToValuePtr<void>(args.data());
        if (!static_cast<FBoolProperty*>(blocked)->GetPropertyValueInContainer(args.data()) ||
            component->ContainerPtrToValuePtr<FWeakObjectPtr>(hit)->Get() != body ||
            (*normal->ContainerPtrToValuePtr<RouteVector>(hit))[2] < .7f) return false;
        auto* add = function(L"/Script/Engine.PrimitiveComponent:AddForceAtLocation", 3, 48);
        if (!add || !body->IsA(static_cast<UClass*>(add->GetOuterPrivate()))) return false;
        alignas(16) std::array<std::byte, 48> pressure{};
        auto* force = route_vector(add, L"Force", pressure.data());
        auto* location = route_vector(add, L"Location", pressure.data());
        auto* name = scalar(add, L"BoneName", L"NameProperty", sizeof(FName), add->GetParmsSize());
        if (!force || !location || !name) return false;
        *force = {0, 0, down};
        *location = *point->ContainerPtrToValuePtr<RouteVector>(hit);
        *name->ContainerPtrToValuePtr<FName>(pressure.data()) = *bone->ContainerPtrToValuePtr<FName>(hit);
        body->ProcessEvent(add, pressure.data());
        return true;
    }

public:
    void clear_board_contacts() { riders_.clear(); }

    void update_board_weights(AActor* player, UWorld* world, MapId map, const std::vector<RemotePlayer>& remotes, ULONGLONG now) {
        if (riders_.empty()) return;
        if (!tracking(world, map) || !route_state(world)) { riders_.clear(); return; }
        std::erase_if(riders_, [&](const auto& binding) {
            const auto& event = binding.second;
            if (event.request.map != map || event.expires < now) return true;
            const auto site = host_routes_.find(event.request.index);
            if (site == host_routes_.end() || site->second.kind != RouteKind::seesaw) return true;
            auto* board = static_cast<AActor*>(site->second.actor.Get());
            if (!usable(board) || pickup_world(board) != world) return true;
            const auto peer = std::find_if(remotes.begin(), remotes.end(), [&](const auto& viewer) {
                return viewer.peer == event.peer && viewer.appearance == event.appearance && viewer.map == map && viewer.combat_alive;
            });
            // A teleport can retain the same map and appearance. A fresh contact must follow it.
            return peer == remotes.end() ||
                   std::hypot(peer->pose.x - event.claimant.x, peer->pose.y - event.claimant.y) > 120.f ||
                   std::abs(peer->pose.z - event.claimant.z) > 220.f ||
                   !stand_on_board(player, board, peer->pose);
        });
    }

private:

    void capture_routes(AActor* player, RouteScan& scan, LootView& view, bool ropes_only=false) {
        if (!ropes_only) host_routes_.clear();
        if (!scan.state || scan.sites.size() > MaxRouteStates) return;
        reconcile_ropes(scan,true);
        if (!ropes_only) host_routes_ = std::move(scan.sites);
        const auto& sites = ropes_only ? scan.sites : host_routes_;
        for (const auto& [index, site] : sites) {
            if (ropes_only && site.kind != RouteKind::rope) continue;
            auto* actor = static_cast<AActor*>(site.actor.Get());
            if (!usable(actor)) continue;
            if (site.kind == RouteKind::rope) {
                if (auto placed = installed_rope(player, actor)) {
                    auto loan = borrowed_at(index,*placed);
                    const auto prior = pending_ropes_.find(index);
                    if (loan != borrowed_ropes_.end() && loan->second.pending_removal) {
                        *placed = false;
                        if (!using_rope(player,index)) {
                            withdraw_rope(loan->second,true);
                            borrowed_ropes_.erase(loan);
                        }
                    } else if (!*placed && (loan != borrowed_ropes_.end() || prior != pending_ropes_.end())) {
                        const auto owner = loan != borrowed_ropes_.end() ? loan->second.owner : prior->second;
                        // A busy hook or unloaded helper is not evidence that someone removed the rope.
                        if (!borrow_rope(player, actor, index, owner)) continue;
                        loan = borrowed_ropes_.find(index);
                        *placed = true;
                    }
                    pending_ropes_.erase(index);
                    view.routes.push_back({index, site.kind, static_cast<std::uint8_t>(*placed)});
                    if (*placed) {
                        saw_ropes_=true;
                        if (!ropes_only) view.routes.back().rope_span = rope_span(actor);
                        if (loan != borrowed_ropes_.end()) view.routes.back().rope_installer = loan->second.owner;
                    }
                }
                continue;
            }
            if (const auto row = read_route(scan.state, actor, site.kind, index)) view.routes.push_back(*row);
        }
    }

    /// Only changing a previously matched local endpoint can produce a guest request. Loading a
    /// different save or streaming a new actor into the scene must never count as an interaction.
    void mirror_routes(AActor* player, const RouteScan& scan, const LootView& view, ULONGLONG now) {
        if (!scan.state || scan.sites.size() > MaxRouteStates) return;
        reconcile_ropes(scan);
        for (const auto& remote : view.routes) {
            const auto it = scan.sites.find(remote.index);
            if (it == scan.sites.end() || remote.kind != it->second.kind) continue;
            auto* actor = static_cast<AActor*>(it->second.actor.Get());
            if (!usable(actor)) continue;
            if (remote.kind == RouteKind::rope) {
                mirror_rope(player, actor, remote, view.map, now);
                continue;
            }
            if (remote.kind == RouteKind::seesaw && supported_board(player, actor)) {
                if (route_changes_.size() < MaxRouteStates) route_changes_.push_back({view.map, remote.index, 0, 1});
                continue; // Never reposition a body supporting the local pawn.
            }
            const auto local = read_route(scan.state, actor, remote.kind, remote.index);
            if (!local || object_field(actor, L"InteractingCharacter") || !stock_idle(actor)) continue;
            auto& seen = guest_routes_[remote.index];
            if (seen.actor.Get() != actor) seen = RouteWitness{it->second.actor};
            if (*local == remote) {
                seen.local = remote;
                seen.pending = 0;
                continue;
            }
            if (seen.local == remote && local->value != remote.value && !seen.pending &&
                remote.kind != RouteKind::seesaw && !remote.phase && route_changes_.size() < MaxRouteStates) {
                route_changes_.push_back({view.map, remote.index, remote.value, local->value});
                seen.pending = now + 1500;
            }
            if (seen.pending && now < seen.pending && seen.local == remote) continue;
            seen.pending = 0;
            // Already toppled bridges have permanently destroyed one of their invisible walls.
            if ((remote.kind == RouteKind::domino && local->value) ||
                (remote.kind == RouteKind::door && local->value >= remote.value)) continue;
            const bool observed = seen.local == *local && seen.local.index == remote.index &&
                                  seen.local.value != remote.value && !seen.local.phase;
            if (apply_route(scan.state, actor, remote, nullptr, observed)) {
                if (remote.kind == RouteKind::seesaw) rest_board(actor);
                seen.local = remote;
            }
        }
    }

public:
    // Jumping Rock's replacement can render before the first network census.
    // Play only its silent, already-fallen pose. The normal route loader owns
    // the saved direction and wall changes once fresh state arrives.
    static void show_retry_bridge(AActor* actor, Campaign campaign) {
        // The placed actor lives in the streamed ProtMap_GM_Domino package.
        auto* world = pickup_world(actor);
        if (!usable(world) || !actor->HasAnyFlags(RF_WasLoaded) || !native_server_save.active() ||
            world->GetPathName() != L"/Game/MadeInAbyss/Maps/08/Map08.Map08" ||
            player_campaign(world) != campaign || object_field(world, L"OwningGameInstance") != native_server_save.instance() ||
            actor->GetPathName() != L"/Game/MadeInAbyss/Maps/08/ProtMap_GM_Domino.ProtMap_GM_Domino:PersistentLevel.BP_GM_DominoStones_2" ||
            stock_number(actor, L"GimmickIndex") != 7 || route_kind(actor) != RouteKind::domino ||
            object_field(actor, L"InteractingCharacter")) return;
        auto* mesh = object_field(actor, L"DominoStonesMeshLogic");
        auto* clip = object_field(actor, L"DonimoStonesAfterAnimation"); // Retail spelling.
        auto* play = actor->GetFunctionByNameInChain(L"PlayAfterAnimation");
        // Without this asset the Blueprint falls back to the full collapse.
        if (!mesh || mesh->GetOuterPrivate() != actor || !clip ||
            clip->GetPathName() != L"/Game/MadeInAbyss/Maps/Gimmicks/004/Animations/A_MapGimmick001_After.A_MapGimmick001_After" ||
            !usable(play) || !play->HasAnyFunctionFlags(FUNC_BlueprintEvent) ||
            play->GetNumParms() || play->GetParmsSize()) return;
        actor->ProcessEvent(play, nullptr);
    }

    std::vector<RouteRequest> take_route_changes() { return std::exchange(route_changes_, {}); }

    bool finish_route(AActor* player, const GuestRouteRequest& event, UWorld* world) {
        const auto& request = event.request;
        if (!tracking(world, request.map) || !event.peer || !event.appearance) return false;
        const auto it = host_routes_.find(request.index);
        if (it == host_routes_.end() || it->second.kind != event.kind) return false;
        auto* actor = static_cast<AActor*>(it->second.actor.Get());
        auto* state = route_state(world);
        if (!state || !usable(actor) || pickup_world(actor) != world || stock_number(actor, L"GimmickIndex") != request.index) return false;
        if (event.kind == RouteKind::rope) {
            if (!accept_rope(player, actor, event)) return false;
            next_host_sample_ = 0;
            return true;
        }
        if (event.kind == RouteKind::seesaw) {
            if (request.from || request.to != 1 || !finite(event.claimant) ||
                loot_distance_squared(actor_pose(actor), event.claimant) > 1400.f * 1400.f ||
                (riders_.size() >= MaxGuests && !riders_.contains(event.peer))) return false;
            riders_[event.peer] = event;
            return true;
        }
        const auto prior = read_route(state, actor, it->second.kind, request.index);
        if (!prior || prior->value != request.from || prior->phase || prior->kind == RouteKind::seesaw) return false;
        auto target = *prior;
        target.value = request.to;
        if (!route_reach(actor, target, event.claimant) || !apply_route(state, actor, target, &*prior)) return false;
        next_host_sample_ = 0;
        return true;
    }

private:
