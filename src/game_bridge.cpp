#include "game_bridge.hpp"
#include "festive_hat.hpp"
#include "emote_assets.hpp"
#include "session.hpp"
#include "enemy_materials.hpp"
#include "enemy_retry.hpp"
#include "bird_animal_contact.hpp"
#include "bird_flight_progress.hpp"
#include "bird_retry.hpp"
#include "player_checkpoint_codec.hpp"
#include "position_store.hpp"
#include "action_timing.hpp"
#include "pose_buffer.hpp"
#include "replica_budget.hpp"
#include "pvp_threats.hpp"

#include <deque>
#include <tuple>
#include <Windows.h>
#include <bcrypt.h>
#include <Unreal/AActor.hpp>
#include <Unreal/AGameModeBase.hpp>
#include <Unreal/FMemory.hpp>
#include <Unreal/FFrame.hpp>
#include <Unreal/FProperty.hpp>
#include <Unreal/FString.hpp>
#include <Unreal/FText.hpp>
#include <Unreal/FWeakObjectPtr.hpp>
#include <Unreal/Engine/UDataTable.hpp>
#include <Unreal/Hooks.hpp>
#include <Unreal/Property/FArrayProperty.hpp>
#include <Unreal/Property/FBoolProperty.hpp>
#include <Unreal/Property/FStructProperty.hpp>
#include <Unreal/Script.hpp>
#include <Unreal/UAssetRegistry.hpp>
#include <Unreal/UAssetRegistryHelpers.hpp>
#include <Unreal/UScriptStruct.hpp>
#include <Unreal/UClass.hpp>
#include <Unreal/UEngine.hpp>
#include <Unreal/UFunction.hpp>
#include <Unreal/UObjectArray.hpp>
#include <Unreal/UObjectGlobals.hpp>
#include <Unreal/UObjectHashTables.hpp>
#include <Unreal/UnrealInitializer.hpp>
#include <Unreal/World.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <functional>
#include <mutex>
#include <random>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace abyss {
namespace {

using namespace RC::Unreal;

/// Reflected symbols from the MIA SDK and base Unreal classes on UE4.25.
constexpr auto PlayerClass = L"/Script/MadeInAbyss.MIAPlayerBase";
constexpr auto MeshActorClass = L"/Script/Engine.SkeletalMeshActor";
constexpr auto MeshComponentClass = L"/Script/Engine.SkeletalMeshComponent";
constexpr auto MapFunction = L"/Script/MadeInAbyss.LibLevel:GetMapIdByName";
constexpr auto MapLibrary = L"/Script/MadeInAbyss.Default__LibLevel";
constexpr auto LevelResolver = L"/Script/MadeInAbyss.LibLevel:GetAngelScriptLevel";
constexpr auto TravelActorClass = L"/Script/MadeInAbyss.MIAAngelScriptLevel";
constexpr auto GameInstanceClass = L"/Script/MadeInAbyss.MIAGameInstance";

/// Non-gameplay worlds, collision, and stale world pointers stay outside the bridge.
constexpr std::wstring_view MapDirectory = L"/Game/MadeInAbyss/Maps/";
constexpr ULONGLONG PawnTickGap = 450; // Recheck possession on the game thread after a long stall.
constexpr ULONGLONG PawnRecheckInterval = 250; // Avoid reflection on every unrelated actor tick.
constexpr ULONGLONG RestoreTimeout = 30000; // Bound the wait for a playable pawn and map travel.
constexpr ULONGLONG RestorePawnReady = 250; // Give the newly possessed pawn time to finish setup.
constexpr std::size_t MaxPendingEnemyHits = 8; // A few accepted contacts can wait for the next game tick.
constexpr std::size_t MaxPendingPartyHits = MaxGuests * 2; // Bound the host's shared combat queues independently of guest queues.
constexpr std::size_t MaxPendingSpawnRequests = 16; // Bound spawn handoffs independently of the enemy roster.
constexpr ULONGLONG EnemyPoseRate = 60; // Matches the session's network motion tick.
constexpr ULONGLONG GuestStrikeLifetime = 750; // Allow one proxy admission pass before a strike expires.
constexpr float DegreesToRadians = 0.01745329251994329577f;
constexpr float ProxyLife = 15.0f;

/// Uses the same clock for frame timestamps, restore timeouts and sample freshness.
ULONGLONG game_time_ms() {
    return static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

/// Normal UObject lifetime check for observations on the game thread.
bool usable(UObject* object) {
    constexpr auto flags = static_cast<EObjectFlags>(RF_BeginDestroyed | RF_FinishDestroyed |
                                                      RF_NeedLoad | RF_NeedPostLoad);
    /// A mesh lookup during travel can still return an object without a live array slot.
    auto* item = object ? object->GetObjectItem() : nullptr;
    return item && item->GetUObject() == object && item->IsValid(false) &&
           !object->HasAnyFlags(flags);
}

/// Shipped assets use full paths. An unloaded optional asset is a normal miss, so avoid
/// UE4SS's fallback scan of every UObject. A fresh lookup still sees later streamed levels.
UObject* find(const wchar_t* path, UClass* exact_type = nullptr) {
    if (!path || !*path) return nullptr;
    if (std::wstring_view{path}.starts_with(L"/Game/") && UnrealInitializer::ShouldUseHashTables()) {
        return FUObjectHashTables::StaticFindObjectByPath(exact_type, path, exact_type != nullptr);
    }
    return UObjectGlobals::StaticFindObject(exact_type, nullptr, path, exact_type != nullptr);
}

/// Validates the reflected scalar used by a small POD invocation.
FProperty* scalar(UObject* object, const wchar_t* name, std::wstring_view kind,
                  std::size_t width, std::size_t extent) {
    auto* field = object->GetPropertyByNameInChain(name);
    if (!field || field->GetClass().GetFName().ToString() != kind ||
        field->GetArrayDim() != 1 || static_cast<std::size_t>(field->GetElementSize()) != width) {
        return nullptr;
    }
    const auto start = field->GetOffset_Internal();
    return start >= 0 && static_cast<std::size_t>(start) <= extent &&
           width <= extent - static_cast<std::size_t>(start) ? field : nullptr;
}

/// Uses the game's UE4.25 FText field width instead of UE4SS's multi-version storage size.
FProperty* text_parameter(UFunction* call, const wchar_t* name) {
    constexpr int StockTextSize = 24;
    if (!call || FText::StaticSize() != StockTextSize) return nullptr;
    return scalar(call, name, L"TextProperty", StockTextSize, call->GetParmsSize());
}

/// Reads an object property on a live UObject by its reflected name.
UObject* object_field(UObject* object, const wchar_t* name) {
    if (!usable(object)) {
        return nullptr;
    }
    auto* field = scalar(object, name, L"ObjectProperty", sizeof(UObject*),
                         object->GetClassPrivate()->GetPropertiesSize());
    if (!field) {
        return nullptr;
    }
    auto* value = *field->ContainerPtrToValuePtr<UObject*>(object);
    return usable(value) ? value : nullptr;
}

/// Borrow a checked array only until the next reflected call.
FScriptArray* stock_array_view(UObject* owner, const wchar_t* name, const wchar_t* kind, int stride, int limit = 64) {
    if (!usable(owner)) return nullptr;
    auto* field = scalar(owner, name, L"ArrayProperty", sizeof(FScriptArray),
                         owner->GetClassPrivate()->GetPropertiesSize());
    auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
    if (stride <= 0 || !inner || inner->GetElementSize() != stride ||
        inner->GetClass().GetFName().ToString() != kind) return nullptr;
    auto* rows = field->ContainerPtrToValuePtr<FScriptArray>(owner);
    return rows->Num() >= 0 && rows->Num() <= limit && rows->Num() <= rows->Max() &&
           (!rows->Num() || rows->GetData()) ? rows : nullptr;
}

/// Validates the exact reflected function before interpreting its parameter frame.
UFunction* function(const wchar_t* path, unsigned count, std::size_t capacity, bool is_static = false) {
    auto* object = find(path);
    if (!usable(object) || !object->IsA<UFunction>()) {
        return nullptr;
    }
    auto* result = static_cast<UFunction*>(object);
    return result->HasAnyFunctionFlags(FUNC_Native) &&
           result->HasAnyFunctionFlags(FUNC_Static) == is_static &&
           result->GetNumParms() == count && result->GetParmsSize() <= capacity ? result : nullptr;
}

/// Resolves the local controller even before character setup creates a playable pawn.
UObject* local_player_controller(UObject* context) {
    auto* method = function(L"/Script/Engine.GameplayStatics:GetPlayerController", 3, 24, true);
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    if (!usable(context) || !method || !usable(library) || method->GetOuterPrivate() != library->GetClassPrivate()) {
        return nullptr;
    }
    const auto size = method->GetParmsSize();
    auto* input = scalar(method, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
    auto* output = scalar(method, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
    auto* index = scalar(method, L"PlayerIndex", L"IntProperty", sizeof(std::int32_t), size);
    if (!input || !index || !output) return nullptr;
    alignas(16) std::array<std::byte, 24> frame{};
    // This helper owns local UI and save input only. Combat resolves an actual party pawn.
    *index->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = 0;
    *input->ContainerPtrToValuePtr<UObject*>(frame.data()) = context;
    library->ProcessEvent(method, frame.data());
    auto* owner = *output->ContainerPtrToValuePtr<UObject*>(frame.data());
    return usable(owner) ? owner : nullptr;
}

/// Reads a parameterless native boolean query on a compatible live object.
std::optional<bool> checked_native_bool(UObject* object, const wchar_t* path) {
    if (!usable(object)) return {};
    auto* query = function(path, 1, 8);
    auto* result = query ? scalar(query, L"ReturnValue", L"BoolProperty", 1, query->GetParmsSize()) : nullptr;
    if (!result || !object->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return {};
    alignas(16) std::array<std::byte, 8> frame{};
    object->ProcessEvent(query, frame.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
}

bool native_bool(UObject* object, const wchar_t* path) {
    return checked_native_bool(object,path).value_or(false);
}

/// Returns whether the game owns this controller's input locally.
bool locally_controlled(UObject* controller) {
    return native_bool(controller, L"/Script/Engine.Controller:IsLocalPlayerController");
}

/// Reads the stock controller flags without replacing its menu or input mode.
bool stock_menu_flag(UObject* controller, const wchar_t* name) {
    if (!usable(controller)) return false;
    auto* field = scalar(controller, name, L"BoolProperty", 1, controller->GetClassPrivate()->GetPropertiesSize());
    return field && static_cast<FBoolProperty*>(field)->GetPropertyValueInContainer(controller);
}

/// Queries or sets the local world's pause through Unreal's supported gameplay entry points.
std::optional<bool> stock_pause(UObject* local, std::optional<bool> desired = std::nullopt) {
    auto* call = desired ? function(L"/Script/Engine.GameplayStatics:SetGamePaused", 3, 16, true) :
                           function(L"/Script/Engine.GameplayStatics:IsGamePaused", 2, 16, true);
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    if (!call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate()) {
        return std::nullopt;
    }
    const auto bytes = call->GetParmsSize();
    auto* context = scalar(call, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), bytes);
    auto* result = scalar(call, L"ReturnValue", L"BoolProperty", 1, bytes);
    auto* pause = desired ? scalar(call, L"bPaused", L"BoolProperty", 1, bytes) : nullptr;
    if (!context || !result || (desired && !pause)) {
        return std::nullopt;
    }
    alignas(16) std::array<std::byte, 16> frame{};
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = local;
    if (pause) {
        static_cast<FBoolProperty*>(pause)->SetPropertyValueInContainer(frame.data(), *desired);
    }
    library->ProcessEvent(call, frame.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
}

/// Follow the stock system menu's absolute title travel, even when the pause screen owns input.
bool open_stock_title(UWorld* world) {
    auto* open = function(L"/Script/Engine.GameplayStatics:OpenLevel", 4, 48, true);
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    if (!open || !usable(library) || open->GetOuterPrivate() != library->GetClassPrivate()) return false;
    const auto bytes = open->GetParmsSize();
    auto* context = scalar(open, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), bytes);
    auto* name = scalar(open, L"LevelName", L"NameProperty", sizeof(FName), bytes);
    auto* absolute = scalar(open, L"bAbsolute", L"BoolProperty", 1, bytes);
    auto* options = scalar(open, L"Options", L"StrProperty", sizeof(FString), bytes);
    if (!context || !name || !absolute || !options) return false;
    alignas(16) std::array<std::byte, 48> frame{};
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = world;
    *name->ContainerPtrToValuePtr<FName>(frame.data()) = FName(L"/Game/MadeInAbyss/Maps/Title/Title", FNAME_Add);
    static_cast<FBoolProperty*>(absolute)->SetPropertyValueInContainer(frame.data(), true);
    options->InitializeValue_InContainer(frame.data());
    if (stock_pause(world).value_or(false)) stock_pause(world, false);
    auto* screen = function(L"/Script/LoadingScreen.LibLoadingScreen:PlayLoadingScreen", 2, 8, true);
    auto* loading = find(L"/Script/LoadingScreen.Default__LibLoadingScreen");
    if (screen && usable(loading) && screen->GetOuterPrivate() == loading->GetClassPrivate()) {
        alignas(8) std::array<std::byte, 8> args{}; // bPlayUntilStopped=false, PlayTime=0.
        loading->ProcessEvent(screen, args.data());
    }
    library->ProcessEvent(open, frame.data());
    options->DestroyValue_InContainer(frame.data());
    return true;
}

/// The resolver returns -1 in Orth, whose canonical package is travel level 60.
std::uint32_t travel_level(std::wstring_view package) {
    const auto relative = package.substr(MapDirectory.size());
    if (relative == L"Orth/Orth") {
        return 60;
    }
    if (relative.size() != 8 || relative.substr(2, 4) != L"/Map" ||
        relative.substr(0, 2) != relative.substr(6) ||
        relative[0] < L'0' || relative[0] > L'9' || relative[1] < L'0' || relative[1] > L'9') {
        return 0;
    }
    const auto level = static_cast<std::uint32_t>((relative[0] - L'0') * 10 + relative[1] - L'0');
    return (level != 60 && supported_level(level)) ? level : 0;
}

/// Hello and Deep saves can share a map package but have different gameplay state.
Campaign player_campaign(UWorld* world) {
    auto* instance = object_field(world, L"OwningGameInstance");
    auto* type = static_cast<UClass*>(find(GameInstanceClass));
    if (!instance || !usable(type) || !instance->IsA(type)) {
        return Campaign::unknown;
    }
    auto* mode = scalar(instance, L"bIsHelloMode", L"BoolProperty", 1,
                        instance->GetClassPrivate()->GetPropertiesSize());
    if (!mode) {
        return Campaign::unknown;
    }
    return static_cast<FBoolProperty*>(mode)->GetPropertyValueInContainer(instance) ?
           Campaign::hello : Campaign::deep;
}

/// Includes the checked SDK map number and canonical map package in the session key.
MapId map_identity(UWorld* world, AActor* player, std::uint32_t& level, std::int32_t& sdk_map, GameBridge::Log log) {
    sdk_map = -1;
    level = 0;
    auto package = world->GetPathName();
    if (auto dot = package.find(L'.'); dot != std::wstring::npos) {
        package.resize(dot);
    }
    if (package.compare(0, MapDirectory.size(), MapDirectory) != 0 ||
        package.starts_with(L"/Game/MadeInAbyss/Maps/Title/") ||
        package.starts_with(L"/Game/MadeInAbyss/Maps/Template/")) {
        return 0;
    }

    /// The resolver returns an int32, including zero for the title in SDK scripts.
    std::int32_t number = -1;
    auto* query = function(MapFunction, 2, 32, true);
    auto* library = find(MapLibrary);
    if (query && usable(library) && library->HasAnyFlags(RF_ClassDefaultObject) &&
        query->GetOuterPrivate() == library->GetClassPrivate()) {
        alignas(16) std::array<std::byte, 32> frame{};
        auto* context = scalar(query, L"WorldContext", L"ObjectProperty",
                               sizeof(UObject*), query->GetParmsSize());
        auto* result = scalar(query, L"ReturnValue", L"IntProperty",
                              sizeof(number), query->GetParmsSize());
        if (context && result) {
            *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = player;
            library->ProcessEvent(query, frame.data());
            number = *result->ContainerPtrToValuePtr<std::int32_t>(frame.data());
        }
    }

    /// A loaded package disambiguates separate coordinate spaces sharing a map number.
    MapId hash = 14695981039346656037ull;
    for (wchar_t character : package) {
        if (character > 127) {
            return 0;
        }
        const auto lower = character >= L'A' && character <= L'Z' ? character + 32 : character;
        hash = (hash ^ static_cast<unsigned>(lower)) * 1099511628211ull;
    }
    hash = (hash ^ static_cast<std::uint32_t>(number)) * 1099511628211ull;
    level = travel_level(package);
    sdk_map = number;
    if (log) {
        char text[100]{};
        std::snprintf(text, sizeof(text), "Gameplay map ready: SDK id=%d, key=%016llx", number,
                      static_cast<unsigned long long>(hash));
        log(text);
    }
    return hash ? hash : 1;
}

/// Resolve only the script actor that belongs to the local pawn's current world.
AActor* resolve_script_level(UWorld* world) {
    auto* resolver = function(LevelResolver, 2, 64, true);
    auto* library = find(MapLibrary);
    auto* actor_type = static_cast<UClass*>(find(TravelActorClass));
    if (!resolver || !usable(library) || !library->HasAnyFlags(RF_ClassDefaultObject) ||
        resolver->GetOuterPrivate() != library->GetClassPrivate() || !usable(actor_type)) {
        return nullptr;
    }
    auto* status = scalar(resolver, L"OutPin", L"EnumProperty", 1, resolver->GetParmsSize());
    auto* level_out = scalar(resolver, L"Level", L"ObjectProperty", sizeof(UObject*), resolver->GetParmsSize());
    if (!status || !level_out) {
        return nullptr;
    }
    alignas(16) std::array<std::byte, 64> frame{};
    *status->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 1; // Failed until the resolver succeeds.
    library->ProcessEvent(resolver, frame.data());
    auto* level = *level_out->ContainerPtrToValuePtr<UObject*>(frame.data());
    if (*status->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) != 0 ||
        !usable(level) || !level->IsA(actor_type) || static_cast<AActor*>(level)->GetWorld() != world) {
        return nullptr;
    }
    return static_cast<AActor*>(level);
}

/// Ask the current level's Blueprint to schedule normal travel.
bool change_level(UWorld* world, std::uint32_t destination) {
    auto* level = resolve_script_level(world);
    if (!level) return false;
    alignas(16) std::array<std::byte, 64> frame{}; // Point zero selects the normal arrival.
    auto* travel = level->GetFunctionByNameInChain(L"ChangeMap");
    if (!usable(travel) || !travel->HasAnyFunctionFlags(FUNC_BlueprintEvent) ||
        travel->HasAnyFunctionFlags(FUNC_Static) || travel->GetNumParms() != 2 || travel->GetParmsSize() > frame.size()) {
        return false;
    }
    auto* map_no = scalar(travel, L"MapNo", L"IntProperty", sizeof(std::int32_t), travel->GetParmsSize());
    auto* map_point = scalar(travel, L"MapPoint", L"IntProperty", sizeof(std::int32_t), travel->GetParmsSize());
    if (!map_no || !map_point) {
        return false;
    }
    *map_no->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = static_cast<std::int32_t>(destination);
    level->ProcessEvent(travel, frame.data());
    return true;
}

/// Captures the currently possessed player's location and facing.
Pose actor_pose(AActor* actor) {
    auto location = actor->K2_GetActorLocation();
    const auto orientation = actor->K2_GetActorRotation();
    return {static_cast<float>(location.GetX()), static_cast<float>(location.GetY()),
            static_cast<float>(location.GetZ()), static_cast<float>(orientation.GetYaw())};
}

/// Rejects unavailable or unrepresentable transforms at the game boundary.
bool finite(Pose pose) {
    return std::isfinite(pose.x) && std::isfinite(pose.y) && std::isfinite(pose.z) &&
           std::isfinite(pose.yaw) && std::isfinite(pose.velocity.x) &&
           std::isfinite(pose.velocity.y) && std::isfinite(pose.velocity.z);
}

/// Moves an inert proxy without querying physics or performing a sweep.
bool set_pose(AActor* proxy, Pose pose, float pitch = 0, float roll = 0) {
    FHitResult hit{};
    return proxy->K2_SetActorLocationAndRotation(
        {pose.x, pose.y, pose.z}, {pitch, pose.yaw, roll}, false, hit, true);
}

/// Apply the stock size to an owned visual, including its query shapes.
bool set_visual_scale(UObject* component, float scale) {
    const std::array<float, 3> value{scale, scale, scale};
    auto* call = function(L"/Script/Engine.SceneComponent:SetWorldScale3D", 1, 16);
    auto* field = call ? scalar(call, L"NewScale", L"StructProperty", sizeof(value), call->GetParmsSize()) : nullptr;
    if (!usable(component) || !field || !component->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
    alignas(16) std::array<std::byte, 16> frame{};
    std::memcpy(field->ContainerPtrToValuePtr<void>(frame.data()), value.data(), sizeof(value));
    component->ProcessEvent(call, frame.data());
    return true;
}

/// Controls the bounded lifespan of an owned visual actor through the engine timer.
bool renew(AActor* proxy) {
    auto* setter = function(L"/Script/Engine.Actor:SetLifeSpan", 1, 8);
    auto* argument = setter ? scalar(setter, L"InLifespan", L"FloatProperty",
                                    sizeof(float), setter->GetParmsSize()) : nullptr;
    if (!argument) {
        return false;
    }
    alignas(16) std::array<std::byte, 8> frame{};
    *argument->ContainerPtrToValuePtr<float>(frame.data()) = ProxyLife;
    proxy->ProcessEvent(setter, frame.data());
    return true;
}

/// Makes an inert visual component movable before it is attached to a replica.
bool make_movable(UObject* component) {
    auto* set_mobility = function(L"/Script/Engine.SceneComponent:SetMobility", 1, 8);
    auto* mobility = set_mobility ? scalar(set_mobility, L"NewMobility", L"ByteProperty", 1,
                                          set_mobility->GetParmsSize()) : nullptr;
    if (!mobility) {
        return false;
    }
    alignas(16) std::array<std::byte, 8> frame{};
    *mobility->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 2; // Movable.
    component->ProcessEvent(set_mobility, frame.data());
    return true;
}

/// Configures stock skeletal-mesh components as movable visual-only objects.
bool bind_mesh(UObject* component, UObject* mesh) {
    auto* set_mesh = function(L"/Script/Engine.SkinnedMeshComponent:SetSkeletalMesh", 2, 32);
    if (!set_mesh) {
        return false;
    }
    auto* asset = scalar(set_mesh, L"NewMesh", L"ObjectProperty", sizeof(UObject*), set_mesh->GetParmsSize());
    auto* reinit = scalar(set_mesh, L"bReinitPose", L"BoolProperty", 1, set_mesh->GetParmsSize());
    if (!asset || !reinit || !make_movable(component)) {
        return false;
    }
    alignas(16) std::array<std::byte, 32> mesh_frame{};
    *asset->ContainerPtrToValuePtr<UObject*>(mesh_frame.data()) = mesh;
    static_cast<FBoolProperty*>(reinit)->SetPropertyValueInContainer(mesh_frame.data(), true);
    component->ProcessEvent(set_mesh, mesh_frame.data());
    return object_field(component, L"SkeletalMesh") == mesh;
}

/// A cosmetic part follows either the animated body pose or its authored socket.
struct CosmeticPart {
    UObject* asset{};
    FName socket{};
    bool follow_pose{};
};

/// Holds locally loaded meshes and their alignment relative to the player's input pose.
struct Appearance {
    UObject* asset{};
    UObject* source{}; ///< Live mesh used to locate this outfit, borrowed only during capture.
    Pose offset{};
    std::array<CosmeticPart, static_cast<std::size_t>(MeshSlot::count)> parts{};
};

/// Reads a reflected UE4.25 vector or rotator without assuming an engine object offset.
bool components(UObject* source, const wchar_t* path, std::array<float, 3>& values) {
    if (!usable(source)) return false; // A stock notify can retire its effect within the same tick.
    auto* query = function(path, 1, 16);
    auto* result = query ? scalar(query, L"ReturnValue", L"StructProperty",
                                 sizeof(values), query->GetParmsSize()) : nullptr;
    if (!result) {
        return false;
    }
    alignas(16) std::array<std::byte, 16> frame{};
    source->ProcessEvent(query, frame.data());
    std::memcpy(values.data(), result->ContainerPtrToValuePtr<void>(frame.data()), sizeof(values));
    return std::all_of(values.begin(), values.end(), [](float v) { return std::isfinite(v); });
}

/// Checks native component visibility before reusing a modular mesh.
bool visible_part(UObject* component) {
    auto* query = function(L"/Script/Engine.SceneComponent:IsVisible", 1, 8);
    auto* result = query ? scalar(query, L"ReturnValue", L"BoolProperty", 1, query->GetParmsSize()) : nullptr;
    if (!result) {
        return false;
    }
    alignas(16) std::array<std::byte, 8> frame{};
    component->ProcessEvent(query, frame.data());
    /// Parts can remain registered after equipping changes hide their meshes.
    auto* hidden = scalar(component, L"bHiddenInGame", L"BoolProperty", 1,
                          component->GetClassPrivate()->GetPropertiesSize());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data()) &&
           (!hidden || !static_cast<FBoolProperty*>(hidden)->GetPropertyValueInContainer(component));
}

/// Restricts remote lookups to stock skeletal mesh object paths.
bool stock_mesh_path(std::string_view path) {
    const bool character = path.starts_with("/Game/MadeInAbyss/Characters/") &&
                           path.find("/Meshes/") != std::string_view::npos;
    const bool backpack = path.starts_with("/Game/MadeInAbyss/Items/3801BackPack_S/") ||
                          path.starts_with("/Game/MadeInAbyss/Items/3802BackPack_M/") ||
                          path.starts_with("/Game/MadeInAbyss/Items/3803BackPack_L/");
    if ((!character && !backpack) || path.size() > 192 || path.find("//") != std::string_view::npos ||
        path.find("..") != std::string_view::npos ||
        path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.") != std::string_view::npos) {
        return false;
    }
    const auto slash = path.rfind('/');
    const auto dot = path.find('.');
    return slash != std::string_view::npos && dot != std::string_view::npos && dot > slash &&
           path.substr(slash + 1, dot - slash - 1).starts_with("SK_") &&
           path.substr(slash + 1, dot - slash - 1) == path.substr(dot + 1);
}

/// Gets a bounded wire path from a local mesh rather than sending the asset itself.
std::string mesh_path(UObject* mesh) {
    if (!usable(mesh)) {
        return {};
    }
    const auto path = mesh->GetPathName();
    if (std::any_of(path.begin(), path.end(), [](wchar_t value) { return value > 127; })) {
        return {};
    }
    std::string encoded; // The bounds above allow a direct ASCII copy.
    encoded.reserve(path.size());
    for (const auto character : path) {
        encoded.push_back(static_cast<char>(character));
    }
    return stock_mesh_path(encoded) ? encoded : std::string{};
}

/// Identifies stock modular outfit folders and named characters' head meshes.
MeshSlot mesh_slot(UObject* mesh) {
    constexpr std::wstring_view folders[] = {
        L"/Meshes/Body/", L"/Meshes/Face/", L"/Meshes/Hair/", L"/Meshes/Hat/",
        L"/Meshes/Tops/", L"/Meshes/Bottoms/", L"/Meshes/Glove/", L"/Meshes/Boot/", L"/Meshes/Backpack/"
    };
    const auto path = mesh->GetPathName();
    // The lamp lives under the Hat folder but is a separate, independently visible mesh.
    if (path.find(L"Headlamp_") != std::wstring::npos) return MeshSlot::headlamp;
    if (path.find(L"/Meshes/Whistle/") != std::wstring::npos) return MeshSlot::whistle;
    for (std::size_t slot = 0; slot < std::size(folders); ++slot) {
        if (path.find(folders[slot]) != std::wstring::npos) {
            return static_cast<MeshSlot>(slot);
        }
    }
    const auto name = mesh->GetName();
    if (name.starts_with(L"SK_Body") || name.ends_with(L"_Body")) { return MeshSlot::body; }
    if (name.starts_with(L"SK_Face") || name.ends_with(L"_Face")) { return MeshSlot::face; }
    if (name.starts_with(L"SK_Hair") || name.ends_with(L"_Hair") || name.ends_with(L"_HairBkpk")) return MeshSlot::hair;
    if (name.starts_with(L"SK_Hat") || name.ends_with(L"_Hat") || name.ends_with(L"_Helmet")) return MeshSlot::hat;
    if (name.ends_with(L"_Glasses")) return MeshSlot::glasses;
    if (name.find(L"BackPack_") != std::wstring::npos) { return MeshSlot::backpack; }
    return MeshSlot::count;
}

/// Both stock modular mesh tables mount independently rigged headwear on the human head.
const wchar_t* part_socket(MeshSlot slot) {
    if (slot == MeshSlot::hat || slot == MeshSlot::glasses || slot == MeshSlot::headlamp) return L"base-Head";
    if (slot == MeshSlot::whistle) return L"WhistleSocket";
    return nullptr;
}

/// The holding manager keeps lamps and whistles on separate actors with invisible arrow roots.
/// Capture the visible child mesh here. The beam follows separate live head samples.
void capture_worn_item(Appearance& look, UObject* manager, const wchar_t* field, MeshSlot kind) {
    auto& part = look.parts[static_cast<std::size_t>(kind)];
    auto* item = object_field(manager, field);
    if (part.asset || !item || stock_menu_flag(item, L"bHidden")) return;
    auto* root = object_field(item, L"RootComponent");
    if (!root || object_field(root, L"AttachParent") != look.source) return;
    auto* socket = scalar(root, L"AttachSocketName", L"NameProperty", sizeof(FName),
                          root->GetClassPrivate()->GetPropertiesSize());
    const FName expected(part_socket(kind), FNAME_Find);
    if (!socket || expected == FName{} || *socket->ContainerPtrToValuePtr<FName>(root) != expected) return;
    for (const auto* key : {L"SkeletalMeshComponent", L"Mesh_LightOff"}) {
        auto* component = object_field(item, key);
        auto* asset = object_field(component, L"SkeletalMesh");
        if (asset && component->GetOuterPrivate() == item && mesh_slot(asset) == kind && visible_part(component)) {
            part = {asset, expected, false};
            return;
        }
    }
}

/// Captures the owner's visible stock parts without assuming a specific character identity.
Appearance appearance(AActor* player, Pose pose) {
    auto* component = object_field(player, L"Mesh");
    auto* mesh = object_field(component, L"SkeletalMesh");
    /// The modular Deep player can place the body on a secondary mesh component.
    auto* component_class = static_cast<UClass*>(find(MeshComponentClass));
    Appearance look{};
    if (usable(component_class)) {
        const auto parts = player->K2_GetComponentsByClass(component_class);
        for (auto* part : parts) {
            auto* candidate = object_field(part, L"SkeletalMesh");
            if (!candidate) {
                continue;
            }
            if (mesh_slot(candidate) == MeshSlot::body && visible_part(part)) {
                component = part;
                mesh = candidate;
                break;
            }
        }
        auto* body_skeleton = object_field(mesh, L"Skeleton");
        if (body_skeleton) {
            for (auto* part : parts) {
                auto* candidate = object_field(part, L"SkeletalMesh");
                if (!candidate || part == component) {
                    continue;
                }
                const auto kind = mesh_slot(candidate);
                const auto slot = static_cast<std::size_t>(kind);
                if (kind == MeshSlot::body || kind == MeshSlot::count ||
                    look.parts[slot].asset || !visible_part(part)) {
                    continue;
                }
                /// Clothing and worn Seeker backpacks share the same human skeleton.
                if (object_field(candidate, L"Skeleton") == body_skeleton) {
                    look.parts[slot] = {candidate, {}, true};
                } else if (part_socket(kind) || kind == MeshSlot::backpack) {
                    auto* source_parent = object_field(part, L"AttachParent");
                    auto* socket = scalar(part, L"AttachSocketName", L"NameProperty", sizeof(FName),
                                          part->GetClassPrivate()->GetPropertiesSize());
                    if (socket && object_field(object_field(source_parent, L"SkeletalMesh"), L"Skeleton") == body_skeleton) {
                        const auto name = *socket->ContainerPtrToValuePtr<FName>(part);
                        if (name != FName{}) {
                            look.parts[slot] = {candidate, name, false};
                        }
                    }
                }
            }
        }
    }
    if (!mesh) {
        return {};
    }
    Pose offset{};
    std::array<float, 3> position{};
    std::array<float, 3> rotation{};
    if (components(component, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", position)) {
        const float angle = pose.yaw * DegreesToRadians;
        const float x = position[0] - pose.x;
        const float y = position[1] - pose.y;
        offset.x = x * std::cos(angle) + y * std::sin(angle);
        offset.y = y * std::cos(angle) - x * std::sin(angle);
        offset.z = position[2] - pose.z;
    }
    if (components(component, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", rotation)) {
        offset.yaw = std::remainder(rotation[1] - pose.yaw, 360.0f);
    }
    look.asset = mesh;
    look.source = component;
    look.offset = offset;
    if (auto* manager = object_field(player, L"HoldingItemManagerComponent"); manager && manager->GetOuterPrivate() == player) {
        capture_worn_item(look, manager, L"CurrentWhistleItem", MeshSlot::whistle);
        capture_worn_item(look, manager, L"CurrentHeadLightItem", MeshSlot::headlamp);
    }
    return look;
}

/// Resolves a validated stock path and checks its registry class before loading.
UObject* load_typed_asset(std::string_view path, const wchar_t* class_path, std::wstring_view class_name) {
    const std::wstring name(path.begin(), path.end());
    auto* type = static_cast<UClass*>(find(class_path));
    if (!usable(type)) {
        return nullptr;
    }
    /// An exact class lookup bypasses UE4SS's untyped object cache after travel.
    auto* asset = find(name.c_str(), type);
    if (usable(asset) && asset->IsA(type)) {
        return asset;
    }
    auto* registry = static_cast<UAssetRegistry*>(UAssetRegistryHelpers::GetAssetRegistry().ObjectPointer);
    if (!usable(registry)) {
        return nullptr;
    }
    auto data = registry->GetAssetByObjectPath(FName(name, FNAME_Add));
    if (!data.ObjectPath().GetComparisonIndex() || data.AssetClass().ToString() != class_name) {
        return nullptr;
    }
    asset = UAssetRegistryHelpers::GetAsset(data);
    return usable(asset) && asset->IsA(type) ? asset : nullptr;
}

/// Only the shipped outfit meshes are accepted by outfit replication.
UObject* load_stock_mesh(std::string_view path) {
    return stock_mesh_path(path) ? load_typed_asset(path, L"/Script/Engine.SkeletalMesh", L"SkeletalMesh") : nullptr;
}

/// Uses the peer's stock parts, keeping compatible local fallbacks for unavailable assets.
Appearance peer_appearance(Appearance look, const CharacterAppearance& assets) {
    const auto* previous_skeleton = object_field(look.asset, L"Skeleton");
    if (auto* mesh = load_stock_mesh(assets.meshes[0])) {
        look.asset = mesh;
    }
    auto* skeleton = object_field(look.asset, L"Skeleton");
    for (std::size_t slot = 1; slot < look.parts.size(); ++slot) {
        auto& part = look.parts[slot];
        const auto& path = assets.meshes[slot];
        if (path.empty()) {
            part = {};
            continue;
        }
        auto* mesh = load_stock_mesh(path);
        if (auto* mesh_skeleton = object_field(mesh, L"Skeleton"); mesh_skeleton && mesh_skeleton == skeleton) {
            part = {mesh, {}, true};
        } else if (const auto* socket = part_socket(static_cast<MeshSlot>(slot));
                   mesh_skeleton && skeleton && socket && static_cast<std::size_t>(mesh_slot(mesh)) == slot) {
            part = {mesh, FName(socket, FNAME_Find), false};
            if (part.socket == FName{}) part = {};
        } else if (mesh && !part.follow_pose && part.socket != FName{} && skeleton == previous_skeleton) {
            part.asset = mesh;
        } else if (skeleton != previous_skeleton) {
            part = {};
        }
    }
    return look;
}

bool has_item_socket(UObject* body, FName socket);

/// Cosmetics snap to their mount. A captive keeps its world transform while the talons close.
bool attach_part(UObject* child, UObject* body, FName socket, bool keep_world = false) {
    if (socket != FName{} && !has_item_socket(body, socket)) return false;
    auto* attach = function(L"/Script/Engine.SceneComponent:K2_AttachToComponent", 7, 32);
    if (!attach) {
        return false;
    }
    const auto size = attach->GetParmsSize();
    auto* parent = scalar(attach, L"Parent", L"ObjectProperty", sizeof(UObject*), size);
    auto* socket_name = scalar(attach, L"SocketName", L"NameProperty", sizeof(FName), size);
    auto* location = scalar(attach, L"LocationRule", L"EnumProperty", 1, size);
    auto* rotation = scalar(attach, L"RotationRule", L"EnumProperty", 1, size);
    auto* scale = scalar(attach, L"ScaleRule", L"EnumProperty", 1, size);
    auto* result = scalar(attach, L"ReturnValue", L"BoolProperty", 1, size);
    if (!parent || !socket_name || !location || !rotation || !scale || !result) {
        return false;
    }
    alignas(16) std::array<std::byte, 32> frame{};
    *parent->ContainerPtrToValuePtr<UObject*>(frame.data()) = body;
    *socket_name->ContainerPtrToValuePtr<FName>(frame.data()) = socket;
    for (auto* rule : {location, rotation, scale}) {
        *rule->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = keep_world ? 1 : 2; // KeepWorld or SnapToTarget.
    }
    child->ProcessEvent(attach, frame.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
}

/// Drives matching modular meshes with the replica body's evaluated bones.
bool use_body_pose(UObject* child, UObject* body) {
    auto* setter = function(L"/Script/Engine.SkinnedMeshComponent:SetMasterPoseComponent", 2, 16);
    if (!setter) {
        return false;
    }
    auto* source = scalar(setter, L"NewMasterBoneComponent", L"ObjectProperty", sizeof(UObject*),
                          setter->GetParmsSize());
    auto* force = scalar(setter, L"bForceUpdate", L"BoolProperty", 1, setter->GetParmsSize());
    if (!source || !force) {
        return false;
    }
    alignas(16) std::array<std::byte, 16> frame{};
    *source->ContainerPtrToValuePtr<UObject*>(frame.data()) = body;
    static_cast<FBoolProperty*>(force)->SetPropertyValueInContainer(frame.data(), true);
    child->ProcessEvent(setter, frame.data());
    return true;
}

/// Simple visual states for the shipped Seeker locomotion sequences.
enum class Gait : std::uint8_t { idle, walk, jog };

/// Loads the SDK's SKEL_Human loops if a peer's stock selection is unavailable.
UObject* locomotion_clip(Gait gait, bool masculine, UObject* skeleton) {
    constexpr auto idle = "/Game/MadeInAbyss/Characters/Seeker/Animations/Default/A_Seeker_C_Idle.A_Seeker_C_Idle";
    constexpr auto walks = std::array{
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Default/A_Seeker_F_Walk.A_Seeker_F_Walk",
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Default/A_Seeker_M_Walk.A_Seeker_M_Walk",
    };
    constexpr auto jogs = std::array{
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Default/A_Seeker_F_Jog.A_Seeker_F_Jog",
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Default/A_Seeker_M_Jog.A_Seeker_M_Jog",
    };
    auto compatible = [skeleton](const char* path) -> UObject* {
        auto* clip = load_typed_asset(path, L"/Script/Engine.AnimSequence", L"AnimSequence");
        return skeleton && object_field(clip, L"Skeleton") == skeleton ? clip : nullptr;
    };
    if (gait == Gait::jog) {
        if (auto* clip = compatible(jogs[masculine])) { return clip; }
        if (auto* clip = compatible(jogs[!masculine])) { return clip; }
    }
    if (gait != Gait::idle) {
        if (auto* clip = compatible(walks[masculine])) { return clip; }
        return compatible(walks[!masculine]);
    }
    return compatible(idle);
}

/// Starts a local looping sequence on the stock skeletal mesh component.
bool play(UObject* mesh, UObject* clip) {
    auto* action = function(L"/Script/Engine.SkeletalMeshComponent:PlayAnimation", 2, 16);
    if (!action) {
        return false;
    }
    auto* animation = scalar(action, L"NewAnimToPlay", L"ObjectProperty", sizeof(UObject*), action->GetParmsSize());
    auto* loop = scalar(action, L"bLooping", L"BoolProperty", 1, action->GetParmsSize());
    if (!animation || !loop) {
        return false;
    }
    alignas(16) std::array<std::byte, 16> frame{};
    *animation->ContainerPtrToValuePtr<UObject*>(frame.data()) = clip;
    static_cast<FBoolProperty*>(loop)->SetPropertyValueInContainer(frame.data(), true);
    mesh->ProcessEvent(action, frame.data());
    return true;
}

/// Allows exact stock animation object paths only, without loading scripts or classes.
bool stock_action_path(std::string_view path) {
    const auto slash = path.rfind('/');
    const auto dot = path.find('.');
    return path.starts_with("/Game/MadeInAbyss/Characters/") &&
           path.find("/Animations/") != std::string_view::npos && path.size() <= 192 &&
           path.find("..") == std::string_view::npos && path.find("//") == std::string_view::npos &&
           path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.") ==
               std::string_view::npos &&
           dot != std::string_view::npos && dot > slash + 1 &&
           path.substr(slash + 1, dot - slash - 1) == path.substr(dot + 1);
}

/// Copies and validates the stock object path only when the active segment changes.
std::string action_path(UObject* sequence) {
    const auto wide = sequence->GetPathName();
    if (wide.size() > 192) {
        return {};
    }
    std::string path; // Network identifier, never asset contents.
    path.reserve(wide.size());
    for (const auto ch : wide) {
        if (ch < 0 || ch > 127) {
            return {};
        }
        path.push_back(static_cast<char>(ch));
    }
    return stock_action_path(path) || is_emote(path) ? path : std::string{};
}

/// A checked reflected struct view borrowed for the current game-thread callback.
struct AnimRow {
    UStruct* type{};
    void* data{};
};

/// Reads a single reflected value from a montage track, segment, or sequence.
template <class T>
std::optional<T> animation_field(AnimRow row, const wchar_t* name, std::wstring_view kind) {
    auto* field = scalar(row.type, name, kind, sizeof(T), row.type->GetStructureSize());
    return field ? std::optional<T>(*field->ContainerPtrToValuePtr<T>(row.data)) : std::nullopt;
}

/// Steps through a bounded reflected array without assuming game-specific structure offsets.
struct AnimRows {
    UScriptStruct* type{};
    std::byte* data{};
    std::int32_t count{};

    AnimRow row(std::int32_t index) const {
        return {type, data + index * type->GetStructureSize()};
    }
};

AnimRows animation_rows(AnimRow owner, const wchar_t* name, std::wstring_view row_type, std::int32_t limit) {
    auto* field = scalar(owner.type, name, L"ArrayProperty", sizeof(FScriptArray), owner.type->GetStructureSize());
    auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
    if (!inner || inner->GetClass().GetFName().ToString() != L"StructProperty") {
        return {};
    }
    auto* type = static_cast<FStructProperty*>(inner)->GetStruct().Get();
    auto* array = field->ContainerPtrToValuePtr<FScriptArray>(owner.data);
    if (!usable(type) || type->GetPathName() != row_type || type->GetStructureSize() <= 0 ||
        type->GetStructureSize() != inner->GetElementSize() || type->GetStructureSize() > 512 ||
        array->Num() <= 0 || array->Num() > limit || !array->GetData()) {
        return {};
    }
    return {type, static_cast<std::byte*>(array->GetData()), array->Num()};
}

constexpr std::string_view SeekerBlendRoot = "/Game/MadeInAbyss/Characters/Seeker/BlendSpaces/"; // Cooked stance assets.
constexpr std::string_view IdleWalkSuffix = "_IdleWalk"; // Native split stance name shared with its run sibling.

/// Extracts the compact key from a canonical stock object path.
std::string held_stance_key(UObject* stance) {
    if (!usable(stance)) {
        return {};
    }
    const auto path = stance->GetPathName(); // The object path repeats the package's final name after the dot.
    const std::wstring root(SeekerBlendRoot.begin(), SeekerBlendRoot.end());
    if (!path.starts_with(root) || path.size() > root.size() + 2 * MaxHeldStanceLength + 1) {
        return {};
    }
    const auto dot = path.find(L'.', root.size());
    const auto slash = path.rfind(L'/');
    if (dot == std::wstring::npos || dot <= slash || path.substr(slash + 1, dot - slash - 1) != path.substr(dot + 1)) {
        return {};
    }
    const auto key_view = std::wstring_view(path).substr(root.size(), dot - root.size());
    if (std::any_of(key_view.begin(), key_view.end(), [](wchar_t ch) { return ch > 127; })) {
        return {};
    }
    return {key_view.begin(), key_view.end()};
}

/// Derives the run sibling of a validated split idle/walk key.
std::string held_run_key(std::string_view walk) {
    std::string run(walk.substr(0, walk.size() - IdleWalkSuffix.size())); // Keep the stock folder and family.
    return run.append("_IdleRun");
}

/// Reads the stock stance selected for the current held item and outfit.
std::string capture_held_stance(AActor* player) {
    auto* query = function(L"/Script/MadeInAbyss.MIASeekerBase:GetCurrentLoadedLayeredBlend_Implementation", 1, 64);
    auto* seeker = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIASeekerBase"));
    if (!query || !usable(seeker) || query->GetOuterPrivate() != seeker || !player->IsA(seeker)) {
        return {};
    }
    auto* result = query->GetPropertyByNameInChain(L"ReturnValue"); // The getter returns a reflected struct by value.
    if (!result || result->GetClass().GetFName().ToString() != L"StructProperty") {
        return {};
    }
    auto* type = static_cast<FStructProperty*>(result)->GetStruct().Get();
    if (!usable(type) || type->GetPathName() != L"/Script/MadeInAbyss.MIASeekerLoadedLayeredBlend" ||
        type->GetStructureSize() <= 0 || !scalar(query, L"ReturnValue", L"StructProperty",
                                                type->GetStructureSize(), query->GetParmsSize())) {
        return {};
    }
    alignas(16) std::array<std::byte, 64> frame{}; // All fields are object references or the blend-type enum.
    player->ProcessEvent(query, frame.data());
    const AnimRow loaded{type, result->ContainerPtrToValuePtr<void>(frame.data())};
    const auto key_for = [loaded](const wchar_t* name) {
        return held_stance_key(animation_field<UObject*>(loaded, name, L"ObjectProperty").value_or(nullptr));
    };
    auto walk = key_for(L"IdleWalkBS"); // The normal stock graph uses this authored stance.
    if (walk.ends_with(IdleWalkSuffix) && valid_held_stance(walk) && key_for(L"IdleRunBS") == held_run_key(walk)) {
        return walk;
    }
    auto combined = key_for(L"IdleBS"); // Older or differently named combined blend spaces still work.
    return valid_held_stance(combined) ? std::move(combined) : std::string{};
}

/// Pairs authored one-dimensional speed coordinates with local stock clips.
using HeldStanceSamples = std::array<std::pair<float, UObject*>, 3>;

/// Reads authored samples from a stock BlendSpace loaded by either client.
std::optional<HeldStanceSamples> stance_samples(UObject* blend, UObject* skeleton, std::int32_t count = 0) {
    if (!blend || object_field(blend, L"Skeleton") != skeleton) {
        return std::nullopt;
    }
    const auto rows = animation_rows({blend->GetClassPrivate(), blend}, L"SampleData", L"/Script/Engine.BlendSample", 3);
    if (!rows.count || (count && rows.count != count)) {
        return std::nullopt;
    }
    HeldStanceSamples samples{};
    for (std::int32_t index = 0; index < rows.count; ++index) {
        const auto row = rows.row(index);
        const auto speed = animation_field<std::array<float, 3>>(row, L"SampleValue", L"StructProperty");
        auto* clip = animation_field<UObject*>(row, L"Animation", L"ObjectProperty").value_or(nullptr);
        if (!speed || !std::isfinite((*speed)[0]) || object_field(clip, L"Skeleton") != skeleton) {
            return std::nullopt;
        }
        samples[index] = {(*speed)[0], clip};
    }
    const auto end = samples.begin() + rows.count; // A split blend space fills only the first two entries.
    std::sort(samples.begin(), end, [](const auto& a, const auto& b) { return a.first < b.first; });
    if (std::adjacent_find(samples.begin(), end, [](const auto& a, const auto& b) { return a.first == b.first; }) != end) {
        return std::nullopt;
    }
    return samples;
}

/// A field scope can leave the upper-body blend at Wait while the pawn is moving.
/// Recover the legs from the buffered planar speed without touching a climb or a use montage.
Stride scope_stride(const HeldItemAppearance* held, std::string_view key, const Pose& pose, bool* run = nullptr) {
    auto stride = pose.stride;
    if (!held || !held->is_monocular() ||
        !(key.starts_with("Hold_S_Size/") || key.starts_with("Hold_M_Size/"))) return stride;
    const auto speed = std::hypot(pose.velocity.x, pose.velocity.y);
    const bool split = key.ends_with("_IdleWalk");
    if (run) *run = split && speed > 265.f;
    if (speed < 12.f) stride.speed = 0.f;
    else if (stride.speed <= 0.01f)
        stride.speed = std::min(speed / (split && speed <= 265.f ? 250.f : 400.f), 1.f);
    if (stride.rate <= 0.01f) stride.rate = 1.f;
    return stride;
}

/// Resolve a validated relative key beneath the stock Seeker BlendSpaces folder.
UObject* seeker_blend(std::string_view stance) {
    std::string path(SeekerBlendRoot);
    path.append(stance).append(".").append(stance.substr(stance.find('/') + 1));
    return load_typed_asset(path, L"/Script/Engine.BlendSpace1D", L"BlendSpace1D");
}

/// Selects idle, walk or jog from the stock combined blend space or validated split pair.
UObject* held_locomotion_clip(std::string_view stance, Gait gait, UObject* skeleton) {
    if (stance.empty() || !valid_held_stance(stance) || !skeleton) {
        return nullptr;
    }
    const bool split = stance.ends_with(IdleWalkSuffix);
    const auto samples = stance_samples(seeker_blend(stance), skeleton, split ? 2 : 3);
    if (!samples) {
        return nullptr;
    }
    if (split && gait == Gait::jog) {
        const auto run = stance_samples(seeker_blend(held_run_key(stance)), skeleton, 2);
        return run && (*run)[0].second == (*samples)[0].second ? (*run)[1].second : nullptr;
    }
    return (*samples)[static_cast<std::size_t>(gait)].second;
}

/// Reads a native animation query without invoking an ability or animation event.
UObject* animation_object(UObject* object, const wchar_t* path) {
    auto* query = function(path, 1, 16);
    auto* result = query ? scalar(query, L"ReturnValue", L"ObjectProperty", sizeof(UObject*),
                                  query->GetParmsSize()) : nullptr;
    if (!usable(object) || !result) {
        return nullptr;
    }
    alignas(16) std::array<std::byte, 16> frame{};
    object->ProcessEvent(query, frame.data());
    auto* value = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
    return usable(value) ? value : nullptr;
}

/// Update a stock single-node blend in place so changing speed never resets the step phase.
bool set_blend_input(UObject* mesh, float speed, std::optional<float> rate = {}) {
    auto* animation = animation_object(mesh, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
    auto* call = function(L"/Script/Engine.AnimSingleNodeInstance:SetBlendSpaceInput", 1, 16);
    using Vector = std::array<float, 3>;
    auto* input = call ? scalar(call, L"InBlendInput", L"StructProperty", sizeof(Vector), call->GetParmsSize()) : nullptr;
    if (!animation || !input || animation->GetClassPrivate() != call->GetOuterPrivate() ||
        static_cast<FStructProperty*>(input)->GetStruct().Get() != find(L"/Script/CoreUObject.Vector")) return false;
    alignas(16) std::array<std::byte, 16> frame{};
    *input->ContainerPtrToValuePtr<Vector>(frame.data()) = {speed, 0.0f, 0.0f};
    animation->ProcessEvent(call, frame.data());
    if (rate) {
        auto* setter = function(L"/Script/Engine.AnimSingleNodeInstance:SetPlayRate", 1, 8);
        auto* value = setter ? scalar(setter, L"InPlayRate", L"FloatProperty", sizeof(float), setter->GetParmsSize()) : nullptr;
        if (!value || setter->GetOuterPrivate() != animation->GetClassPrivate()) return false;
        *value->ContainerPtrToValuePtr<float>(frame.data()) = *rate;
        animation->ProcessEvent(setter, frame.data());
    }
    return true;
}

/// Observes the active montage's playhead or rate.
std::optional<float> montage_value(UObject* anim, UObject* montage, const wchar_t* path) {
    auto* query = function(path, 2, 24);
    auto* input = query ? scalar(query, L"Montage", L"ObjectProperty", sizeof(UObject*), query->GetParmsSize()) : nullptr;
    auto* result = query ? scalar(query, L"ReturnValue", L"FloatProperty", sizeof(float), query->GetParmsSize()) : nullptr;
    if (!input || !result) {
        return std::nullopt;
    }
    alignas(16) std::array<std::byte, 24> frame{};
    *input->ContainerPtrToValuePtr<UObject*>(frame.data()) = montage;
    anim->ProcessEvent(query, frame.data());
    const auto value = *result->ContainerPtrToValuePtr<float>(frame.data());
    return std::isfinite(value) ? std::optional<float>(value) : std::nullopt;
}

/// Reads the authored duration that stock playback uses for the outgoing fade.
float montage_blend_out(UObject* montage) {
    constexpr float maximum = 0.5f; // Bounds the wire value before replication.
    auto* query = function(L"/Script/Engine.AnimMontage:GetDefaultBlendOutTime", 1, 8);
    auto* result = query ? scalar(query, L"ReturnValue", L"FloatProperty", sizeof(float),
                                  query->GetParmsSize()) : nullptr;
    if (!result) {
        return 0.0f;
    }
    alignas(16) std::array<std::byte, 8> frame{};
    montage->ProcessEvent(query, frame.data());
    const auto value = *result->ContainerPtrToValuePtr<float>(frame.data());
    return std::isfinite(value) && value > 0.0f ? std::min(value, maximum) : 0.0f;
}

/// Only plain sequences can be sampled on a stand-alone skeletal visual.
std::optional<float> action_length(UObject* clip) {
    auto* type = static_cast<UClass*>(find(L"/Script/Engine.AnimSequence"));
    if (!usable(clip) || !usable(type) || clip->GetClassPrivate() != type) {
        return std::nullopt;
    }
    const AnimRow row{type, clip};
    const auto additive = animation_field<std::uint8_t>(row, L"AdditiveAnimType", L"ByteProperty");
    const auto length = animation_field<float>(row, L"SequenceLength", L"FloatProperty");
    return additive && *additive == 0 && length && std::isfinite(*length) &&
                   *length > 0.0f && *length <= 600.0f ? length : std::nullopt;
}

/// Identifies which stock locomotion branch is active.
enum class SeekerMotion { ground, dash, middle_waist, crawl, wall, rope, reg_rope };

/// Resolve the stock tag container on an animation instance or notify.
AnimRows animation_tags(AnimRow state) {
    auto* field = state.type->GetPropertyByNameInChain(L"GameplayTags");
    if (!field || field->GetClass().GetFName().ToString() != L"StructProperty") {
        return {};
    }
    auto* type = static_cast<FStructProperty*>(field)->GetStruct().Get();
    if (!usable(type) || type->GetPathName() != L"/Script/GameplayTags.GameplayTagContainer" ||
        type->GetStructureSize() <= 0 || !scalar(state.type, L"GameplayTags", L"StructProperty",
                                                type->GetStructureSize(), state.type->GetStructureSize())) {
        return {};
    }
    const AnimRow container{type, field->ContainerPtrToValuePtr<void>(state.data)};
    return animation_rows(container, L"GameplayTags", L"/Script/GameplayTags.GameplayTag", 128);
}

/// Reads the same gameplay flags that drive the stock animation transitions.
SeekerMotion seeker_motion(AnimRow state) {
    const auto tags = animation_tags(state);
    static const FName dash(std::wstring(L"Flag.Player.Dashing"), FNAME_Add);
    static const FName climb(std::wstring(L"Flag.Player.Climbing"), FNAME_Add);
    static const FName crouch(std::wstring(L"State.Crouching"), FNAME_Add);
    static const FName low(std::wstring(L"Flag.Player.Anim.MiddleWaist"), FNAME_Add);
    static const FName walking_low(std::wstring(L"Flag.Player.MiddleWaist.InMotion"), FNAME_Add);
    static const FName roping(std::wstring(L"Flag.Player.Roping"), FNAME_Add);
    static const FName reg_rope(std::wstring(L"Flag.Player.RegRope"), FNAME_Add);
    auto motion = SeekerMotion::ground;
    for (std::int32_t index = 0; index < tags.count; ++index) {
        const auto name = animation_field<FName>(tags.row(index), L"TagName", L"NameProperty");
        if (!name) continue;
        // Overlapping transition tags must produce the same choice in any iteration order.
        if (*name == reg_rope) return SeekerMotion::reg_rope;
        if (*name == roping) motion = SeekerMotion::rope;
        else if (*name == climb) motion = std::max(motion, SeekerMotion::wall);
        else if (*name == crouch) motion = std::max(motion, SeekerMotion::crawl);
        else if (*name == low || *name == walking_low) motion = std::max(motion, SeekerMotion::middle_waist);
        else if (*name == dash) motion = std::max(motion, SeekerMotion::dash);
    }
    return motion;
}

/// Only the selected stock sample changes the reliable loop. The tunnel has a full 3 by 3 grid.
UObject* directional_clip(UObject* blend, UObject* skeleton, std::array<float, 2> direction, UObject* previous) {
    if (!blend || object_field(blend, L"Skeleton") != skeleton) return nullptr;
    if (!std::isfinite(direction[0]) || !std::isfinite(direction[1])) direction = {};
    const auto samples = animation_rows({blend->GetClassPrivate(), blend}, L"SampleData", L"/Script/Engine.BlendSample", 9);
    float best_distance = std::numeric_limits<float>::max();
    UObject* clip{};
    for (std::int32_t index = 0; index < samples.count; ++index) {
        const auto row = samples.row(index);
        const auto value = animation_field<std::array<float, 3>>(row, L"SampleValue", L"StructProperty");
        if (!value) {
            continue;
        }
        const float x = (*value)[0] - direction[0];
        const float y = (*value)[1] - direction[1];
        auto* candidate = animation_field<UObject*>(row, L"Animation", L"ObjectProperty").value_or(nullptr);
        // Hysteresis avoids re-sending two different loops on alternating noisy input frames.
        const float distance = x * x + y * y - (candidate == previous ? 0.0125f : 0.0f);
        if (distance < best_distance) {
            if (object_field(candidate, L"Skeleton") == skeleton && action_length(candidate)) {
                clip = candidate;
                best_distance = distance;
            }
        }
    }
    return clip;
}

/// Read the actual graph input instead of snapping low movement to an entire walk or sprint.
UObject* capture_locomotion_clip(AActor* player, Stride& stride, UObject* previous = nullptr) {
    auto* mesh = object_field(player, L"Mesh");
    auto* anim = animation_object(mesh, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
    auto* seeker = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAAnimSeekerBase"));
    auto* skeleton = object_field(object_field(mesh, L"SkeletalMesh"), L"Skeleton");
    if (!anim || !usable(seeker) || !anim->IsA(seeker) || !skeleton) return nullptr;

    const AnimRow state{anim->GetClassPrivate(), anim};
    const auto motion = seeker_motion(state);
    if (motion == SeekerMotion::wall || motion == SeekerMotion::rope || motion == SeekerMotion::reg_rope) {
        const auto input = animation_field<std::array<float, 2>>(state, L"InputMoveAxis", L"StructProperty");
        if (!input) return nullptr;
        const auto vertical = (*input)[1];
        if (motion == SeekerMotion::reg_rope)
            return directional_clip(object_field(anim, L"RegRope_IdleMove"), skeleton, {vertical, 0.0f}, previous);
        const auto curse = animation_field<float>(state, L"AbyssCursing_IdleWalkRunWeight", L"FloatProperty").value_or(0.0f);
        if (motion == SeekerMotion::rope) {
            // Contact and curse use 2D samples. Free-hanging uses a single vertical axis.
            if (curse >= 0.5f) {
                const auto scale = animation_field<float>(state, L"MoveVectorScale_RopingLR", L"FloatProperty").value_or(1.0f);
                return directional_clip(object_field(anim, L"AbyssCursing_IdleWalkRun"), skeleton,
                                        {(*input)[0], vertical * scale}, previous);
            }
            const auto air = animation_field<float>(state, L"RopeAirRatio", L"FloatProperty").value_or(0.0f);
            if (air >= 0.5f)
                return directional_clip(object_field(anim, L"Climb_Roping_AirBS"), skeleton, {vertical, 0.0f}, previous);
            return directional_clip(object_field(anim, L"Climb_Roping_MoveBS"), skeleton, *input, previous);
        }
        const auto scale = animation_field<float>(state, L"MoveVectorScale_Other", L"FloatProperty").value_or(1.0f);
        auto* blend = object_field(anim, curse >= 0.5f ? L"AbyssCursing_IdleWalkRun" : L"Climb_Wall_MoveBS");
        return directional_clip(blend, skeleton, wall_climb_direction((*input)[0] * scale, (*input)[1] * scale), previous);
    }
    if (motion == SeekerMotion::crawl) {
        // ABP_SeekerAnimGraph binds this constant BlendSpace with Y as turn and X as advance.
        const auto axis = animation_field<std::array<float, 3>>(state, L"CrouchMoveAxis", L"StructProperty");
        auto* blend = find(L"/Game/MadeInAbyss/Characters/Seeker/BlendSpaces/Misc/BS_Seeker_C_Crouch.BS_Seeker_C_Crouch");
        if (!usable(blend)) return nullptr;
        const auto input = axis.value_or(std::array<float, 3>{});
        return directional_clip(blend, skeleton, {input[1], input[0]}, previous);
    }

    const auto speed = animation_field<float>(state, L"Speed", L"FloatProperty");
    if (!speed || !std::isfinite(*speed)) return nullptr;
    if (motion == SeekerMotion::middle_waist) {
        const auto weight = animation_field<float>(state, L"WeightRate", L"FloatProperty").value_or(0.0f);
        return directional_clip(object_field(anim, L"MiddleWaist_IdleWalk"), skeleton, {*speed, weight}, previous);
    }
    const auto weight = animation_field<float>(state, L"Normal_IdleWalkRunWeight", L"FloatProperty");
    const auto normal = weight && *weight >= 0.5f ? L"Normal_IdleWalk_B" : L"Normal_IdleWalk_A";
    auto* blend = object_field(anim, motion == SeekerMotion::dash ? L"Dash_IdleRun" : normal);
    if (!blend || object_field(blend, L"Skeleton") != skeleton) return nullptr;
    stride.speed = *speed;
    stride.rate = animation_field<float>(state, L"AnimPlayRate", L"FloatProperty").value_or(1.0f);
    return blend;
}

/// One stock sequence currently evaluated by the local montage.
struct ActionSample {
    UObject* montage{}; // Borrowed for the current callback.
    UObject* sequence{}; // Typed stock sequence selected from the montage.
    float segment_start{}; // Identifies separate uses of one clip within a montage.
    float segment_elapsed{}; // Unwrapped time distinguishes a restart from a normal clip loop.
    float position{}; // Sequence-local pose time.
    float rate{}; // Combined montage and segment playback speed.
    float clip_start{}; // Authored start in the referenced sequence.
    float clip_end{}; // Authored end in the referenced sequence.
    bool looping{}; // The segment has another iteration after this one.
    bool sole_segment{}; // A single pass covering the only track, eligible for enemy section looping.
};

/// Extracts the stock sequence evaluated at a montage phase.
std::optional<ActionSample> sample_montage(UObject* montage, float phase, float rate) {
    if (!usable(montage)) return std::nullopt;
    const auto montage_scale = animation_field<float>({montage->GetClassPrivate(), montage}, L"RateScale", L"FloatProperty");
    if (!std::isfinite(phase) || phase < 0.0f || phase > 600.0f || !std::isfinite(rate) ||
        rate < 0.0f || !montage_scale || !std::isfinite(*montage_scale) || *montage_scale < 0.0f) {
        return std::nullopt;
    }
    const auto tracks = animation_rows({montage->GetClassPrivate(), montage}, L"SlotAnimTracks",
                                       L"/Script/Engine.SlotAnimationTrack", 8);
    for (std::int32_t slot = 0; slot < tracks.count; ++slot) {
        const auto track = tracks.row(slot);
        auto* field = track.type->GetPropertyByNameInChain(L"AnimTrack");
        if (!field || field->GetClass().GetFName().ToString() != L"StructProperty" || field->GetElementSize() <= 0 ||
            !scalar(track.type, L"AnimTrack", L"StructProperty", field->GetElementSize(), track.type->GetStructureSize())) {
            continue;
        }
        auto* track_type = static_cast<FStructProperty*>(field)->GetStruct().Get();
        if (!usable(track_type) || track_type->GetPathName() != L"/Script/Engine.AnimTrack" ||
            track_type->GetStructureSize() != field->GetElementSize()) {
            continue;
        }
        const auto segments = animation_rows({track_type, field->ContainerPtrToValuePtr<void>(track.data)},
                                             L"AnimSegments", L"/Script/Engine.AnimSegment", 64);
        for (std::int32_t index = 0; index < segments.count; ++index) {
            const auto row = segments.row(index);
            const auto start = animation_field<float>(row, L"StartPos", L"FloatProperty");
            if (!start || !std::isfinite(*start) || phase < *start) {
                continue;
            }
            const auto clip = animation_field<UObject*>(row, L"AnimReference", L"ObjectProperty");
            const auto length = clip ? action_length(*clip) : std::nullopt;
            if (!length) {
                continue;
            }
            const auto begin = animation_field<float>(row, L"AnimStartTime", L"FloatProperty");
            const auto end = animation_field<float>(row, L"AnimEndTime", L"FloatProperty");
            const auto speed = animation_field<float>(row, L"AnimPlayRate", L"FloatProperty");
            const auto loops = animation_field<std::int32_t>(row, L"LoopingCount", L"IntProperty");
            const auto scale = animation_field<float>({(*clip)->GetClassPrivate(), *clip}, L"RateScale", L"FloatProperty");
            if (!begin || !end || !speed || !loops || !scale || !std::isfinite(*begin) || !std::isfinite(*end) ||
                *begin < 0.0f || *end <= *begin || *end > *length + 0.01f || *loops <= 0 || *loops > 256) {
                continue;
            }
            const float segment_rate = *speed * *scale;
            if (!std::isfinite(segment_rate) || segment_rate < 0.0f) {
                continue;
            }
            const float effective_rate = segment_rate < 0.0001f ? 1.0f : segment_rate;
            const float segment_time = (phase - *start) * effective_rate;
            const float range = *end - *begin;
            const float playback = rate * *montage_scale * effective_rate;
            if (segment_time >= range * static_cast<float>(*loops) || !std::isfinite(playback) || playback > 16.0f) {
                continue;
            }
            const bool repeats = segment_time < range * static_cast<float>(*loops - 1);
            return ActionSample{montage, *clip, *start, segment_time, *begin + std::fmod(segment_time, range),
                                playback, *begin, *end, repeats,
                                tracks.count == 1 && segments.count == 1 && *start == 0.0f && *loops == 1};
        }
    }
    return std::nullopt;
}

/// Extracts the active stock segment generically, regardless of the montage's asset name.
std::optional<ActionSample> capture_action(AActor* player) {
    auto* mesh = object_field(player, L"Mesh");
    auto* anim = animation_object(mesh, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
    auto* montage = animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
    if (!montage) return std::nullopt;
    const auto phase = montage_value(anim, montage, L"/Script/Engine.AnimInstance:Montage_GetPosition");
    const auto rate = montage_value(anim, montage, L"/Script/Engine.AnimInstance:Montage_GetPlayRate");
    return phase && rate ? sample_montage(montage, *phase, *rate) : std::nullopt;
}

/// Owns the seek binding for the one active track in a private Unreal montage slot.
struct MontagePlayback {
    FWeakObjectPtr anim; // Kept alive by the proxy's skeletal component.
    UFunction* seek{}; // Native AnimInstance::Montage_SetPosition.
    FProperty* position{}; // Reflected montage track time parameter.
    float length{}; // Underlying sequence length, in seconds.
    float scale{1.0f}; // Stock sequence RateScale maps track time to clip time.
    float presented{-1.0f}; // Last submitted clip phase.
    ULONGLONG blend_until{}; // Allows the prior blend to complete before retargeting.
    bool disabled{}; // The replica falls back to plain sequence playback.
};

/// Scrubs the sole active track. Outgoing tracks retain their poses during the blend.
bool seek_montage(MontagePlayback& playback, float phase) {
    auto* anim = playback.anim.Get();
    if (!playback.seek || !usable(anim)) {
        return false;
    }
    if (phase != playback.presented) {
        alignas(16) std::array<std::byte, 16> frame{}; // A null Montage selects the active track.
        *playback.position->ContainerPtrToValuePtr<float>(frame.data()) = phase / playback.scale;
        anim->ProcessEvent(playback.seek, frame.data());
        playback.presented = phase;
    }
    return true;
}

/// Keeps the single-node montage slot installed and uses Unreal's native pose weights.
bool play_montage(UObject* body, MontagePlayback& playback, UObject* clip, float length, float phase, ULONGLONG now,
                  ULONGLONG blend_ms = DefaultActionBlendMs, UObject* existing_graph = nullptr) {
    if (playback.disabled || !usable(body) || !usable(clip)) {
        return false;
    }
    const auto scale = animation_field<float>({clip->GetClassPrivate(), clip}, L"RateScale", L"FloatProperty");
    if (!scale || !std::isfinite(*scale) || *scale < 0.0f) {
        return false;
    }
    constexpr float SmallRate = 1.0e-8f; // Unreal's FAnimSegment near-zero threshold.
    const float rate = *scale <= SmallRate ? 1.0f : *scale;
    auto* current = usable(existing_graph) ? existing_graph : playback.anim.Get();
    const bool first = !usable(current); // Only bootstrap the slot on the first playback.
    auto* start = function(L"/Script/Engine.AnimInstance:PlaySlotAnimationAsDynamicMontage", 9, 48);
    auto* pause = function(L"/Script/Engine.AnimInstance:Montage_Pause", 1, 8);
    auto* seek = function(L"/Script/Engine.AnimInstance:Montage_SetPosition", 2, 16);
    auto* bind = first ? function(L"/Script/Engine.SkeletalMeshComponent:SetAnimation", 1, 16) : nullptr;
    auto* mode = first ? function(L"/Script/Engine.SkeletalMeshComponent:SetAnimationMode", 1, 8) : nullptr;
    auto parameter = [](UFunction* call, const wchar_t* name, const wchar_t* kind, std::size_t width) {
        return call ? scalar(call, name, kind, width, call->GetParmsSize()) : nullptr;
    };
    auto* asset = parameter(start, L"Asset", L"ObjectProperty", sizeof(UObject*));
    auto* slot = parameter(start, L"SlotNodeName", L"NameProperty", sizeof(FName));
    auto* fade_in = parameter(start, L"BlendInTime", L"FloatProperty", sizeof(float));
    auto* fade_out = parameter(start, L"BlendOutTime", L"FloatProperty", sizeof(float));
    auto* play_rate = parameter(start, L"InPlayRate", L"FloatProperty", sizeof(float));
    auto* loops = parameter(start, L"LoopCount", L"IntProperty", sizeof(std::int32_t));
    auto* trigger = parameter(start, L"BlendOutTriggerTime", L"FloatProperty", sizeof(float));
    auto* offset = parameter(start, L"InTimeToStartMontageAt", L"FloatProperty", sizeof(float));
    auto* result = parameter(start, L"ReturnValue", L"ObjectProperty", sizeof(UObject*));
    auto* pause_track = parameter(pause, L"Montage", L"ObjectProperty", sizeof(UObject*));
    auto* seek_track = parameter(seek, L"Montage", L"ObjectProperty", sizeof(UObject*));
    auto* position = parameter(seek, L"NewPosition", L"FloatProperty", sizeof(float));
    auto* bind_asset = parameter(bind, L"NewAnimToPlay", L"ObjectProperty", sizeof(UObject*));
    auto* mode_value = parameter(mode, L"InAnimationMode", L"ByteProperty", 1);
    if (!asset || !slot || !fade_in || !fade_out || !play_rate || !loops || !trigger || !offset || !result ||
        !pause_track || !seek_track || !position || (first && (!bind_asset || !mode_value))) {
        playback.disabled = true;
        return false;
    }
    alignas(16) std::array<std::byte, 48> frame{};
    if (first) {
        *mode_value->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 1; // AnimationSingleNode.
        body->ProcessEvent(mode, frame.data());
        current = animation_object(body, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        auto* single_node = static_cast<UClass*>(find(L"/Script/Engine.AnimSingleNodeInstance"));
        auto* skeleton = object_field(clip, L"Skeleton");
        if (!usable(current) || !usable(single_node) || !current->IsA(single_node) || !skeleton ||
            object_field(current, L"CurrentSkeleton") != skeleton) {
            playback.disabled = true;
            return false;
        }
        frame = {};
    }
    const auto duration = first ? ULONGLONG{0} : blend_ms; // The first slot anchor needs full weight immediately.
    const float blend = static_cast<float>(duration) * 0.001f; // Unreal uses BlendIn to stop the outgoing same-slot montage.
    *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = clip;
    *slot->ContainerPtrToValuePtr<FName>(frame.data()) = FName(std::wstring(L"DefaultSlot"), FNAME_Add);
    *fade_in->ContainerPtrToValuePtr<float>(frame.data()) = blend;
    *fade_out->ContainerPtrToValuePtr<float>(frame.data()) = blend;
    *play_rate->ContainerPtrToValuePtr<float>(frame.data()) = 0.0f;
    *loops->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = 1;
    *trigger->ContainerPtrToValuePtr<float>(frame.data()) = -1.0f;
    *offset->ContainerPtrToValuePtr<float>(frame.data()) = phase / rate;
    current->ProcessEvent(start, frame.data()); // Zero play rate; seek the paused instance explicitly.
    auto* track = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
    if (!usable(track)) {
        playback.disabled = first;
        return false;
    }
    if (first) {
        frame = {};
        *bind_asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = track;
        body->ProcessEvent(bind, frame.data()); // Installs DefaultSlot and retains its anchor.
    }
    frame = {};
    *pause_track->ContainerPtrToValuePtr<UObject*>(frame.data()) = track;
    current->ProcessEvent(pause, frame.data());
    if (first && animation_object(current, L"/Script/Engine.AnimSingleNodeInstance:GetAnimationAsset") != track) {
        playback.disabled = true;
        return false;
    }
    playback.anim = current; // Creating a native montage establishes this weak serial.
    playback.seek = seek;
    playback.position = position;
    playback.length = length;
    playback.scale = rate;
    playback.presented = -1.0f; // The anchor bind may have reset the playhead.
    playback.blend_until = now + duration;
    playback.disabled = !seek_montage(playback, phase);
    return !playback.disabled;
}

/// A one-shot audio cue held by path because UE4SS may see assets without a weak serial.
struct ActionSound {
    std::string asset; // Stock wave or cue, resolved at playback.
    float at{}; // Cue time in sequence seconds.
    float volume{1.0f}; // Authored gain.
    float pitch{1.0f}; // Authored playback rate.
    bool wave{}; // Use the package's exact Unreal sound class.
    std::int32_t kind{-1}; // Stock action sound selector, or -1 for a direct SoundBase.
    std::int32_t id{}; // Authored selector within the kind.
    std::int32_t weapon{}; // WeaponType in the cooked action cue.
};

/// A stock one-shot particle copied from the original animation notify.
struct ActionParticle {
    CharacterEffect effect; // Authored stock particle and relative transform.
    float at{}; // Time in the stock sequence.
    bool detached{}; // A world-space effect keeps its initial transform.
    bool played{}; // Each action instance may spawn this cue once.
    bool spawned{}; // Keeps the observed effect available if local spawning fails.
};

/// Cached vanilla sequence seek for engines that cannot establish the private slot.
struct ActionPlayback {
    FWeakObjectPtr body{}; // The remote component being sampled.
    UFunction* seek{}; // Native stock SkeletalMeshComponent::SetPosition.
    FProperty* phase{}; // Reflected float parameter in seek.
    FBoolProperty* notifies{}; // Always false for remote cosmetic animation.
    float length{}; // Length of the receiver's local stock sequence.
    float presented{-1.0f}; // Last pose submitted through the plain sequence sampler.
    ULONGLONG started_at{}; // When we began presenting this descriptor.
    float start_position{}; // Predicted local phase when the descriptor or rate changed.
    std::array<ActionSound, 4> sounds{}; // Pending cues for this playback instance.
    std::array<ActionParticle, 4> particles{}; // Bounded visual cues for this action's stock clip.
};

/// Binds the plain sequence to the remote component without starting native animation events.
ActionPlayback prepare_action(UObject* body, UObject* sequence, float length, ULONGLONG now) {
    auto* mode = function(L"/Script/Engine.SkeletalMeshComponent:SetAnimationMode", 1, 8);
    auto* bind = function(L"/Script/Engine.SkeletalMeshComponent:SetAnimation", 1, 16);
    auto* stop = function(L"/Script/Engine.SkeletalMeshComponent:Stop", 0, 8);
    auto* seek = function(L"/Script/Engine.SkeletalMeshComponent:SetPosition", 2, 16);
    auto* mode_value = mode ? scalar(mode, L"InAnimationMode", L"ByteProperty", 1, mode->GetParmsSize()) : nullptr;
    auto* asset = bind ? scalar(bind, L"NewAnimToPlay", L"ObjectProperty", sizeof(UObject*), bind->GetParmsSize()) : nullptr;
    auto* phase = seek ? scalar(seek, L"InPos", L"FloatProperty", sizeof(float), seek->GetParmsSize()) : nullptr;
    auto* notifies = seek ? scalar(seek, L"bFireNotifies", L"BoolProperty", 1, seek->GetParmsSize()) : nullptr;
    if (!mode_value || !asset || !stop || !phase || !notifies) {
        return {};
    }
    alignas(16) std::array<std::byte, 16> frame{};
    *mode_value->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 1; // AnimationSingleNode.
    body->ProcessEvent(mode, frame.data());
    frame = {};
    *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = sequence;
    body->ProcessEvent(bind, frame.data());
    body->ProcessEvent(stop, nullptr);
    ActionPlayback playback{};
    playback.body = body;
    playback.seek = seek;
    playback.phase = phase;
    playback.notifies = static_cast<FBoolProperty*>(notifies);
    playback.length = length;
    playback.started_at = now;
    return playback;
}

/// Samples the sequence locally between reliable transitions, with notifies suppressed.
bool seek_sequence(ActionPlayback& playback, float position) {
    auto* body = playback.body.Get();
    if (!playback.seek || !usable(body)) {
        return false;
    }
    if (position == playback.presented) {
        return true;
    }
    alignas(16) std::array<std::byte, 16> frame{};
    *playback.phase->ContainerPtrToValuePtr<float>(frame.data()) = position;
    playback.notifies->SetPropertyValueInContainer(frame.data(), false);
    body->ProcessEvent(playback.seek, frame.data());
    playback.presented = position;
    return true;
}

/// Keeps same-instance timing changes anchored to what the remote viewer was seeing.
ActionAnimation presentation_timing(const ActionPlayback& playback, const ActionAnimation& action) {
    return {.position = playback.start_position, .play_rate = action.play_rate, .clip_start = action.clip_start,
            .clip_end = action.clip_end, .looping = action.looping};
}

/// Advances the loop from the phase where the current clip was bound.
void advance_gait(MontagePlayback& playback, ULONGLONG elapsed, float initial_phase = 0.0f) {
    if (!playback.disabled && playback.length > 0.0f) {
        const auto seconds = initial_phase + static_cast<double>(elapsed) * 0.001 * playback.scale;
        seek_montage(playback, static_cast<float>(std::fmod(seconds, playback.length)));
    }
}

/// Only stock moving ground loops share a foot cycle across clip changes.
bool grounded_step_cycle(std::string_view path) {
    const auto name = path.substr(path.rfind('.') + 1); // The stock object name follows its package path.
    if (!name.starts_with("A_Seeker_") || name.find("WallClimb") != std::string_view::npos ||
        name.find("RopeAccess") != std::string_view::npos) return false;
    constexpr std::string_view steps[]{"_Walk", "_Jog", "_Run", "_Dash"};
    for (const auto step : steps) {
        const auto start = name.find(step);
        if (start == std::string_view::npos) continue;
        const auto end = start + step.size();
        if (end == name.size() || name[end] == '_') return true;
    }
    return false;
}

/// A held pose must retain its low stance even after its movement has settled.
void settle_locomotion(LocalPlayer& player) {
    player.pose.velocity = {};
    player.pose.stride = {};
    if (!player.locomotion_animation) return;
    const std::string_view path = *player.locomotion_animation;
    if (path.ends_with("_Idle")) return;
    for (const std::string_view stance : {"_Crouch_", "_MidWaist_"}) {
        const auto pos = path.find(stance);
        if (pos == std::string_view::npos) continue;
        std::string idle(path.substr(0, pos + stance.size()));
        idle += "Idle";
        player.locomotion_animation = std::make_shared<const std::string>(idle + "." + idle.substr(idle.rfind('/') + 1));
        return;
    }
    if (grounded_step_cycle(path)) player.locomotion_animation.reset();
}

/// Entering a tunnel from a low walk can retain that capsule even when the crawl clip is active.
bool retained_crawl_height(AActor* player, const std::shared_ptr<const std::string>& loop) {
    if (!loop || !stock_crawl_loop(*loop)) return false;
    auto* capsule = object_field(player, L"CapsuleComponent");
    auto* params = object_field(player, L"MovementParamSet");
    if (!capsule || !params) return false;
    const auto height = animation_field<float>({capsule->GetClassPrivate(), capsule}, L"CapsuleHalfHeight", L"FloatProperty");
    const auto low = animation_field<float>({params->GetClassPrivate(), params}, L"HalfHeight_MiddleWaist", L"FloatProperty");
    return height && low && *low >= 10.0f && *low < 180.0f && std::abs(*height - *low) < 0.5f;
}

/// Mesh offsets are visual only. Network poses and movement collision stay at the pawn centre.
struct PlayerMeshHeights {
    std::optional<float> standing, middle_waist, crawl;

    float offset(const RemotePlayer& peer, float fallback) const {
        if (!peer.locomotion_animation) return fallback;
        const std::string_view path = *peer.locomotion_animation;
        if (peer.crawl_at_middle_waist && middle_waist && stock_crawl_loop(path)) return *middle_waist;
        if (path.find("_Crouch_") != std::string_view::npos) return crawl.value_or(fallback);
        if (path.find("_MidWaist_") != std::string_view::npos) return middle_waist.value_or(fallback);
        return fallback;
    }

    /// A stance arrives before the buffered capsule finishes moving. Keep the mesh root level
    /// through that height change without compensating for independent jumps or terrain motion.
    float buffered_offset(const RemotePlayer& peer, const Pose& pose, float fallback, float previous) const {
        const float target = offset(peer, fallback);
        if (target == previous || std::abs(peer.pose.velocity.z) > 10.0f || std::abs(pose.velocity.z) > 10.0f)
            return target;
        return std::clamp(target + (peer.pose.z - pose.z), std::min(previous, target), std::max(previous, target));
    }
};

/// Reads the authored capsule-to-mesh height instead of the observer's current stance.
PlayerMeshHeights stock_mesh_heights(AActor* player) {
    auto* stock = static_cast<UClass*>(find(L"/Game/MadeInAbyss/Core/Characters/Player/BP_Player.BP_Player_C"));
    if (!usable(stock) || !player->IsA(stock)) return {};
    auto* defaults = player->GetClassPrivate()->GetClassDefaultObject().Get();
    auto* mesh = object_field(defaults, L"Mesh");
    if (!usable(defaults) || !defaults->HasAnyFlags(RF_ClassDefaultObject) || !mesh || mesh->GetOuterPrivate() != defaults) {
        return {};
    }
    using Vector = std::array<float, 3>; // A stock UE4.25 FVector uses three floats.
    auto* relative = scalar(mesh, L"RelativeLocation", L"StructProperty", sizeof(Vector), mesh->GetClassPrivate()->GetPropertiesSize());
    auto* vector_type = relative ? static_cast<FStructProperty*>(relative)->GetStruct().Get() : nullptr;
    if (!usable(vector_type) || vector_type->GetPathName() != L"/Script/CoreUObject.Vector") return {};
    const auto z = (*relative->ContainerPtrToValuePtr<Vector>(mesh))[2];
    if (!(z >= -180.0f && z <= -20.0f)) return {};
    PlayerMeshHeights result{};
    result.standing = z;
    auto* capsule = object_field(defaults, L"CapsuleComponent");
    auto* params = object_field(player, L"MovementParamSet");
    if (!capsule || !params) return result;
    const auto height = animation_field<float>({capsule->GetClassPrivate(), capsule}, L"CapsuleHalfHeight", L"FloatProperty");
    if (!height || !(*height >= 20.0f && *height <= 180.0f)) return result;
    const auto low = [&](const wchar_t* field) -> std::optional<float> {
        const auto half = animation_field<float>({params->GetClassPrivate(), params}, field, L"FloatProperty");
        if (!half || !(*half >= 10.0f && *half < *height)) return std::nullopt;
        return z + (*height - *half); // The pawn centre drops as the capsule contracts.
    };
    result.middle_waist = low(L"HalfHeight_MiddleWaist");
    result.crawl = low(L"HalfHeight_Crouch");
    return result;
}

/// Applies local mesh alignment to the network pawn transform.
Pose aligned(Pose pose, Pose offset) {
    const float angle = pose.yaw * DegreesToRadians;
    return {pose.x + offset.x * std::cos(angle) - offset.y * std::sin(angle),
            pose.y + offset.x * std::sin(angle) + offset.y * std::cos(angle),
            pose.z + offset.z, pose.yaw + offset.yaw};
}

/// Resolve only classes selected from local game data. Never accept a class path from a packet.
UClass* load_stock_class(const wchar_t* path) {
    auto* type = find(path);
    if (!usable(type)) {
        auto* call = function(L"/Script/Engine.KismetSystemLibrary:LoadClassAsset_Blocking", 2, 96, true);
        auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
        if (!call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate()) return nullptr;
        auto* input = call->GetPropertyByNameInChain(L"AssetClass");
        auto* output = scalar(call, L"ReturnValue", L"ClassProperty", sizeof(UClass*), call->GetParmsSize());
        if (!input || input->GetElementSize() <= 0 || !output ||
            scalar(call, L"AssetClass", L"SoftClassProperty", input->GetElementSize(), call->GetParmsSize()) != input ||
            !FProperty::VTableLayoutMap.contains(L"InitializeValueInternal") ||
            !FProperty::VTableLayoutMap.contains(L"ImportText_Internal") ||
            !FProperty::VTableLayoutMap.contains(L"DestroyValueInternal")) return nullptr;
        const auto literal = std::wstring(L"Class'") + path + L"'"; // No session-supplied asset path.
        alignas(16) std::array<std::byte, 96> frame{};
        auto* data = input->ContainerPtrToValuePtr<void>(frame.data());
        input->InitializeValue(data);
        const auto* remainder = input->ImportText(literal.c_str(), data, 0, library, nullptr);
        if (remainder == literal.c_str() + literal.size()) {
            library->ProcessEvent(call, frame.data());
            type = *output->ContainerPtrToValuePtr<UObject*>(frame.data());
        }
        input->DestroyValue(data);
    }
    return usable(type) && type->IsA<UClass>() && type->GetPathName() == path ?
        static_cast<UClass*>(type) : nullptr;
}

/// Uses UE4.25's reflected transform envelope for deferred stock-actor spawning.
AActor* spawn_actor(UWorld* world, UClass* type, Pose pose, bool start_noncolliding = false,
                    const FTransform::FTransform_AsPre500* native = nullptr,
                    const std::function<bool(AActor*)>& configure = {}) {
    using Transform = FTransform::FTransform_AsPre500;
    const float half_yaw = pose.yaw * DegreesToRadians * 0.5f;
    const Transform transform = native ? *native : Transform{{0, 0, std::sin(half_yaw), std::cos(half_yaw)},
                              {pose.x, pose.y, pose.z}, {1, 1, 1}};
    auto* begin = function(L"/Script/Engine.GameplayStatics:BeginDeferredActorSpawnFromClass", 6, 96, true);
    auto* finish = function(L"/Script/Engine.GameplayStatics:FinishSpawningActor", 3, 80, true);
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    if (!begin || !finish || !usable(library) ||
        begin->GetOuterPrivate() != library->GetClassPrivate() ||
        finish->GetOuterPrivate() != library->GetClassPrivate()) {
        return nullptr;
    }
    /// Field identities and sizes match the installed UE4.25 reflection data.
    auto* context = scalar(begin, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), begin->GetParmsSize());
    auto* actor_class = scalar(begin, L"ActorClass", L"ClassProperty", sizeof(UClass*), begin->GetParmsSize());
    auto* initial = scalar(begin, L"SpawnTransform", L"StructProperty", sizeof(transform), begin->GetParmsSize());
    auto* collision = scalar(begin, L"CollisionHandlingOverride", L"EnumProperty", 1, begin->GetParmsSize());
    auto* output = scalar(begin, L"ReturnValue", L"ObjectProperty", sizeof(AActor*), begin->GetParmsSize());
    auto* input = scalar(finish, L"Actor", L"ObjectProperty", sizeof(AActor*), finish->GetParmsSize());
    auto* final = scalar(finish, L"SpawnTransform", L"StructProperty", sizeof(transform), finish->GetParmsSize());
    auto* completed = scalar(finish, L"ReturnValue", L"ObjectProperty", sizeof(AActor*), finish->GetParmsSize());
    if (!context || !actor_class || !initial || !collision || !output || !input || !final || !completed) {
        return nullptr;
    }
    alignas(16) std::array<std::byte, 96> opening{};
    *context->ContainerPtrToValuePtr<UObject*>(opening.data()) = world;
    *actor_class->ContainerPtrToValuePtr<UClass*>(opening.data()) = type;
    std::memcpy(initial->ContainerPtrToValuePtr<void>(opening.data()), &transform, sizeof(transform));
    *collision->ContainerPtrToValuePtr<std::uint8_t>(opening.data()) =
        native ? 0 : static_cast<std::uint8_t>(ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
    library->ProcessEvent(begin, opening.data());
    auto* actor = *output->ContainerPtrToValuePtr<AActor*>(opening.data());
    if (!usable(actor)) {
        return nullptr;
    }
    if (!native) actor->SetFlags(RF_Transient);
    if (configure && !configure(actor)) {
        actor->K2_DestroyActor();
        return nullptr;
    }
    if (start_noncolliding) actor->SetActorEnableCollision(false); // Configure new movement shapes before overlap registration.
    alignas(16) std::array<std::byte, 80> closing{};
    *input->ContainerPtrToValuePtr<AActor*>(closing.data()) = actor;
    std::memcpy(final->ContainerPtrToValuePtr<void>(closing.data()), &transform, sizeof(transform));
    library->ProcessEvent(finish, closing.data());
    if (*completed->ContainerPtrToValuePtr<AActor*>(closing.data()) != actor || !usable(actor) ||
        actor->GetWorld() != world) {
        if (usable(actor)) {
            actor->K2_DestroyActor();
        }
        return nullptr;
    }
    return actor;
}

/// Restricts item references to shipped meshes in the game's item packages.
bool stock_item_mesh(std::string_view path) {
    const auto slash = path.rfind('/');
    const auto dot = path.find('.');
    return path.starts_with("/Game/MadeInAbyss/Items/") && path.size() <= 192 &&
           path.find("//") == std::string_view::npos && path.find("..") == std::string_view::npos &&
           path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.") == std::string_view::npos &&
           dot != std::string_view::npos && dot > slash + 1 &&
           same_stock_name(path.substr(slash + 1, dot - slash - 1), path.substr(dot + 1));
}

/// The replica uses only ordinary bone and socket names, with bounded offsets.
bool valid_held_item(const HeldItemAppearance& item) {
    const auto bounded = [](const auto& values, float minimum, float maximum) {
        return std::all_of(values.begin(), values.end(), [=](float value) {
            return std::isfinite(value) && value >= minimum && value <= maximum;
        });
    };
    return stock_item_mesh(item.mesh) && !item.socket.empty() && item.socket.size() <= 64 &&
           item.socket.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos &&
           bounded(item.location, -250.0f, 250.0f) && bounded(item.rotation, -360.0f, 360.0f) &&
           bounded(item.scale, 0.01f, 10.0f);
}

/// Encodes only the visible ASCII names used by stock item assets and sockets.
std::string item_name(std::wstring_view name) {
    std::string result;
    result.reserve(name.size());
    for (const auto character : name) {
        if (character > 127) {
            return {};
        }
        result.push_back(static_cast<char>(character));
    }
    return result;
}

/// Converts a stock sequence notify to the time used by the local pose sampler.
std::optional<float> action_notify_time(AnimRow event, float start, float end) {
    const auto time = animation_field<float>(event, L"LinkValue", L"FloatProperty");
    const auto link = animation_field<std::uint8_t>(event, L"CachedLinkMethod", L"ByteProperty");
    if (link != 0 || !time || !std::isfinite(*time) || *time < start || *time > end) {
        return std::nullopt;
    }
    const auto offset = animation_field<float>(event, L"TriggerTimeOffset", L"FloatProperty").value_or(0.0f);
    return std::isfinite(offset) ? std::clamp(*time + offset, start, end) : *time;
}

/// Finds the first authored right-foot contact without firing its stock notify.
std::optional<float> right_foot_phase(UObject* clip, float length) {
    auto* footstep = find(L"/Script/MadeInAbyss.MIAAN_PlayFootStepSe");
    if (!usable(footstep)) return std::nullopt;
    const auto rows = animation_rows({clip->GetClassPrivate(), clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 64);
    std::optional<float> first;
    for (std::int32_t index = 0; index < rows.count; ++index) {
        const auto event = rows.row(index);
        auto* notify = animation_field<UObject*>(event, L"Notify", L"ObjectProperty").value_or(nullptr);
        if (!usable(notify) || notify->GetClassPrivate() != footstep) continue;
        auto* left = static_cast<FBoolProperty*>(scalar(notify, L"bIsLeftFoot", L"BoolProperty", 1,
                                                       notify->GetClassPrivate()->GetPropertiesSize()));
        if (!left || left->GetPropertyValueInContainer(notify)) continue;
        /// Ground loops carry sequence-local links, never montage section offsets.
        if (animation_field<UObject*>(event, L"LinkedSequence", L"ObjectProperty").value_or(nullptr) != clip ||
            animation_field<UObject*>(event, L"LinkedMontage", L"ObjectProperty").value_or(nullptr) ||
            animation_field<float>(event, L"SegmentBeginTime", L"FloatProperty") != 0.0f) continue;
        const auto link = animation_field<std::uint8_t>(event, L"CachedLinkMethod", L"ByteProperty");
        const auto value = animation_field<float>(event, L"LinkValue", L"FloatProperty");
        if (!link || *link > 2 || !value) continue;
        const auto seconds = *link == 2 ? *value * length : *value; // Proportional links store a normalized time.
        if (std::isfinite(seconds) && seconds >= 0.0f && seconds < length && (!first || seconds < *first)) {
            first = seconds;
        }
    }
    return first ? std::optional<float>(*first / length) : std::nullopt;
}

/// The cooked sound cue orders weapon branches independently of the gameplay enum.
std::optional<std::int32_t> action_sound_weapon(std::string_view path) {
    constexpr std::string_view root = "/Game/MadeInAbyss/Characters/Seeker/Animations/";
    constexpr std::array<std::string_view, 5> families{"Pickel", "Gun", "Bow", "Machete", "Reg"};
    if (!path.starts_with(root)) {
        return std::nullopt;
    }
    const auto relative = path.substr(root.size());
    const auto family = relative.substr(0, relative.find('/'));
    const auto found = std::find(families.begin(), families.end(), family);
    return found == families.end() ? std::nullopt :
        std::optional<std::int32_t>(static_cast<std::int32_t>(found - families.begin()));
}

/// Uses the stock male or female Seeker effort voice in the listener's audio language.
std::string action_voice_path(std::int32_t index, AActor* listener, bool masculine) {
    /// Cooked voice cue slots for short hurt, jump, and weapon effort sounds.
    if ((index < 7 || index > 9) && index != 12 && index != 19 && index != 26) {
        return {};
    }
    if (!usable(listener)) return {}; // Companion playback has no Seeker voice bank.
    auto* local_cue = object_field(object_field(listener, L"ActionVoiceComponent"), L"VoiceSoundAsset");
    const auto path = local_cue ? local_cue->GetPathName() : std::wstring{};
    bool japanese = path.find(L"/CueVoice/ja/") != std::wstring::npos;
    if (!japanese && path.find(L"/CueVoice/en/") == std::wstring::npos) {
        // Match MIAActionVoiceComponent::Load while the local sound bank is streaming.
        auto* game = object_field(listener->GetWorld(), L"OwningGameInstance");
        auto* settings = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.MIAOption"));
        if (!game || !usable(settings) || settings->GetStructureSize() <= 0) return {};
        auto* option = scalar(game, L"Option", L"StructProperty", settings->GetStructureSize(),
                              game->GetClassPrivate()->GetPropertiesSize());
        if (!option || static_cast<FStructProperty*>(option)->GetStruct().Get() != settings) return {};
        const auto language = animation_field<std::uint8_t>(
            {settings, option->ContainerPtrToValuePtr<void>(game)}, L"VoiceLanguage", L"ByteProperty");
        if (!language || *language > 1) return {};
        japanese = *language == 1;
    }
    const std::string bank = masculine ? "1000_PCM/" : "1001_PCF/";
    std::string wave = masculine ? "PCM_" : "PCF_";
    wave += (index < 10 ? "00" : "0") + std::to_string(index);
    return "/Game/MadeInAbyss/Sounds/CueVoice/" + std::string(japanese ? "ja/" : "en/") + bank + wave + "." + wave;
}

/// The ground, wall and rope sequences carry the same impact with different timing and offsets.
bool mining_action(std::string_view path) {
    if (path.ends_with("_Bkpk")) path.remove_suffix(5); // Backpack variant of the same strike.
    return path.starts_with("/Game/MadeInAbyss/Characters/Seeker/Animations/") &&
           (path.ends_with("_Pickel_Dig") || path.ends_with("_Pickel_Dig2"));
}

/// Wall Dig2 stores its two markers one float apart. Match the playback clock's millisecond precision.
float mining_impact_time(float seconds) {
    return std::round(seconds * 1000.0f) / 1000.0f;
}

/// Reads audio cues without executing animation notifies on the remote actor.
void read_action_sounds(ActionPlayback& playback, UObject* clip, const ActionAnimation& action,
                        AActor* listener, bool masculine) {
    constexpr auto movement_sound = 0; // SDK EActionSeKind.
    constexpr auto damage_sound = 3;
    constexpr auto weapon_sound = 4;
    constexpr auto gimmick_sound = 5; // EActionSeKind::ACTION_GIMMICK.
    const auto rows = animation_rows({clip->GetClassPrivate(), clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 128);
    const auto end = action_clip_end(action, playback.length);
    std::size_t count = 0;
    for (std::int32_t index = 0; index < rows.count && count < playback.sounds.size(); ++index) {
        const auto event = rows.row(index);
        auto* notify = animation_field<UObject*>(event, L"Notify", L"ObjectProperty").value_or(nullptr);
        const auto time = action_notify_time(event, action.clip_start, end);
        if (!usable(notify) || !time) {
            continue;
        }
        const AnimRow data{notify->GetClassPrivate(), notify};
        const auto type = data.type->GetPathName();
        ActionSound cue{};
        if (type == L"/Script/Engine.AnimNotify_PlaySound") {
            auto* sound = object_field(notify, L"Sound");
            const auto sound_type = sound ? sound->GetClassPrivate()->GetPathName() : std::wstring{};
            if (sound_type != L"/Script/Engine.SoundWave" && sound_type != L"/Script/Engine.SoundCue") {
                continue;
            }
            cue.asset = item_name(sound->GetPathName());
            if (!cue.asset.starts_with("/Game/MadeInAbyss/Sounds/")) {
                continue;
            }
            cue.wave = sound_type == L"/Script/Engine.SoundWave";
            cue.volume = animation_field<float>(data, L"VolumeMultiplier", L"FloatProperty").value_or(1.0f);
            cue.pitch = animation_field<float>(data, L"PitchMultiplier", L"FloatProperty").value_or(1.0f);
        } else if (type == L"/Script/MadeInAbyss.MIAAN_SeekerActionSe") {
            const auto kind = animation_field<std::uint8_t>(data, L"Kind", L"EnumProperty")
                .value_or(animation_field<std::uint8_t>(data, L"Kind", L"ByteProperty").value_or(255));
            const auto id = animation_field<std::int32_t>(data, L"ID", L"IntProperty");
            if (!id || *id < 0 || *id > 31) {
                continue;
            }
            if (kind == weapon_sound) {
                const auto weapon = action_sound_weapon(action.asset);
                if (!weapon) {
                    continue;
                }
                cue.weapon = *weapon;
            } else if (kind == gimmick_sound) {
                if (*id != 2 || !mining_action(action.asset)) continue;
            } else if ((kind != damage_sound || *id > 5) &&
                       (kind != movement_sound || (*id != 0 && *id != 4))) {
                continue;
            }
            cue.kind = kind;
            cue.id = *id;
        } else if (type == L"/Script/MadeInAbyss.MIAAN_ActionVoice") {
            const auto index = animation_field<std::int32_t>(data, L"Index", L"IntProperty").value_or(-1);
            cue.asset = action_voice_path(index, listener, masculine);
            cue.wave = true;
        }
        if ((cue.kind >= 0 || !cue.asset.empty()) && std::isfinite(cue.volume) && cue.volume > 0.0f && cue.volume <= 4.0f &&
            std::isfinite(cue.pitch) && cue.pitch > 0.0f && cue.pitch <= 4.0f) {
            cue.at = cue.kind == gimmick_sound ? mining_impact_time(*time) : *time;
            playback.sounds[count++] = std::move(cue);
        }
    }
}

/// Delegates audited SFX to the game's own spatial action cue and switch parameters.
bool play_seeker_sound(AActor* actor, const ActionSound& cue) {
    auto* get = function(L"/Script/MadeInAbyss.MIASingletonObject:GetInstance", 1, 16, true);
    auto* play = function(L"/Script/MadeInAbyss.MIASingletonObject:PlayActionSe", 5, 48);
    auto* defaults = find(L"/Script/MadeInAbyss.Default__MIASingletonObject");
    if (!get || !play || !usable(defaults) || !object_field(actor, L"RootComponent") ||
        get->GetOuterPrivate() != defaults->GetClassPrivate() || play->GetOuterPrivate() != defaults->GetClassPrivate()) {
        return false;
    }
    auto* instance_out = scalar(get, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), get->GetParmsSize());
    const auto size = play->GetParmsSize();
    auto* source = scalar(play, L"Actor", L"ObjectProperty", sizeof(UObject*), size);
    auto* kind = scalar(play, L"Kind", L"IntProperty", sizeof(std::int32_t), size);
    auto* id = scalar(play, L"ID", L"IntProperty", sizeof(std::int32_t), size);
    auto* weapon = scalar(play, L"WeaponType", L"IntProperty", sizeof(std::int32_t), size);
    auto* audio = scalar(play, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
    if (!instance_out || !source || !kind || !id || !weapon || !audio) {
        return false;
    }
    alignas(16) std::array<std::byte, 48> frame{};
    defaults->ProcessEvent(get, frame.data());
    auto* instance = *instance_out->ContainerPtrToValuePtr<UObject*>(frame.data());
    if (!usable(instance) || !instance->IsA(defaults->GetClassPrivate())) {
        return false;
    }
    frame = {};
    *source->ContainerPtrToValuePtr<UObject*>(frame.data()) = actor;
    *kind->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = cue.kind;
    *id->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = cue.id;
    *weapon->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = cue.weapon;
    instance->ProcessEvent(play, frame.data());
    return usable(*audio->ContainerPtrToValuePtr<UObject*>(frame.data()));
}

/// Plays a stock sound from the replica's current position through Unreal's audio system.
bool play_action_sound(AActor* actor, const ActionSound& cue) {
    if (cue.kind >= 0) {
        return play_seeker_sound(actor, cue);
    }
    auto* sound = cue.wave ? load_typed_asset(cue.asset, L"/Script/Engine.SoundWave", L"SoundWave") :
                            load_typed_asset(cue.asset, L"/Script/Engine.SoundCue", L"SoundCue");
    auto* play = function(L"/Script/Engine.GameplayStatics:PlaySoundAtLocation", 10, 96, true);
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    if (!sound || !play || !usable(library) || play->GetOuterPrivate() != library->GetClassPrivate()) {
        return false;
    }
    const auto size = play->GetParmsSize();
    auto* world = scalar(play, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
    auto* asset = scalar(play, L"Sound", L"ObjectProperty", sizeof(UObject*), size);
    auto* location = scalar(play, L"Location", L"StructProperty", 3 * sizeof(float), size);
    auto* volume = scalar(play, L"VolumeMultiplier", L"FloatProperty", sizeof(float), size);
    auto* pitch = scalar(play, L"PitchMultiplier", L"FloatProperty", sizeof(float), size);
    auto* attenuation = scalar(play, L"AttenuationSettings", L"ObjectProperty", sizeof(UObject*), size);
    const auto pose = actor_pose(actor);
    if (!world || !asset || !location || !volume || !pitch || !attenuation || !finite(pose)) {
        return false;
    }
    alignas(16) std::array<std::byte, 96> frame{};
    *world->ContainerPtrToValuePtr<UObject*>(frame.data()) = actor;
    *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = sound;
    *location->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = {pose.x, pose.y, pose.z};
    *volume->ContainerPtrToValuePtr<float>(frame.data()) = cue.volume;
    *pitch->ContainerPtrToValuePtr<float>(frame.data()) = cue.pitch;
    if (!object_field(sound, L"AttenuationSettings")) {
        *attenuation->ContainerPtrToValuePtr<UObject*>(frame.data()) =
            load_typed_asset("/Game/MadeInAbyss/Sounds/Sfx/ATT_PC.ATT_PC", L"/Script/Engine.SoundAttenuation", L"SoundAttenuation");
    }
    library->ProcessEvent(play, frame.data());
    return true;
}

using ItemTransform = FTransform::FTransform_AsPre500; // UE4.25's actual reflected transform size.

/// Read a socket in world space, or in its own mesh space for animation.
bool mesh_transform(UObject* component, FName socket, ItemTransform& value, bool mesh_space) {
    const bool from_socket = socket != FName{};
    auto* query = from_socket ? function(L"/Script/Engine.SceneComponent:GetSocketTransform", 3, 80) :
                                function(L"/Script/Engine.SceneComponent:K2_GetComponentToWorld", 1, 64);
    auto* result = query ? scalar(query, L"ReturnValue", L"StructProperty", sizeof(value), query->GetParmsSize()) : nullptr;
    if (!result) {
        return false;
    }
    alignas(16) std::array<std::byte, 80> frame{}; // Zero transform-space value is world space.
    if (from_socket) {
        auto* name = scalar(query, L"InSocketName", L"NameProperty", sizeof(FName), query->GetParmsSize());
        if (!name) {
            return false;
        }
        *name->ContainerPtrToValuePtr<FName>(frame.data()) = socket;
        if (mesh_space) {
            auto* space = scalar(query, L"TransformSpace", L"ByteProperty", 1, query->GetParmsSize());
            if (!space) space = scalar(query, L"TransformSpace", L"EnumProperty", 1, query->GetParmsSize());
            if (!space) return false;
            *space->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 2; // UE4.25 RTS_Component
        }
    }
    component->ProcessEvent(query, frame.data());
    value = *result->ContainerPtrToValuePtr<ItemTransform>(frame.data());
    return true;
}

bool item_world_transform(UObject* component, FName socket, ItemTransform& value) {
    return mesh_transform(component, socket, value, false);
}

/// Uses Unreal's transform math to account for nested component offsets and socket scale.
template <class Visual>
bool component_offset(UObject* component, UObject* parent, FName socket, Visual& held) {
    ItemTransform child{};
    ItemTransform anchor{};
    auto* library = find(L"/Script/Engine.Default__KismetMathLibrary");
    auto* relative = function(L"/Script/Engine.KismetMathLibrary:MakeRelativeTransform", 3, 144, true);
    auto* split = function(L"/Script/Engine.KismetMathLibrary:BreakTransform", 4, 96, true);
    if (!relative || !split || !usable(library) || relative->GetOuterPrivate() != library->GetClassPrivate() ||
        split->GetOuterPrivate() != library->GetClassPrivate() ||
        !item_world_transform(component, {}, child) || !item_world_transform(parent, socket, anchor)) {
        return false;
    }
    auto* a = scalar(relative, L"A", L"StructProperty", sizeof(child), relative->GetParmsSize());
    auto* to = scalar(relative, L"RelativeTo", L"StructProperty", sizeof(anchor), relative->GetParmsSize());
    auto* result = scalar(relative, L"ReturnValue", L"StructProperty", sizeof(child), relative->GetParmsSize());
    auto* input = scalar(split, L"InTransform", L"StructProperty", sizeof(child), split->GetParmsSize());
    auto* location = scalar(split, L"Location", L"StructProperty", sizeof(held.location), split->GetParmsSize());
    auto* rotation = scalar(split, L"Rotation", L"StructProperty", sizeof(held.rotation), split->GetParmsSize());
    auto* scale = scalar(split, L"Scale", L"StructProperty", sizeof(held.scale), split->GetParmsSize());
    if (!a || !to || !result || !input || !location || !rotation || !scale) {
        return false;
    }
    alignas(16) std::array<std::byte, 144> frame{};
    std::memcpy(a->ContainerPtrToValuePtr<void>(frame.data()), &child, sizeof(child));
    std::memcpy(to->ContainerPtrToValuePtr<void>(frame.data()), &anchor, sizeof(anchor));
    library->ProcessEvent(relative, frame.data());
    alignas(16) std::array<std::byte, 96> split_frame{};
    std::memcpy(input->ContainerPtrToValuePtr<void>(split_frame.data()),
                result->ContainerPtrToValuePtr<void>(frame.data()), sizeof(child));
    library->ProcessEvent(split, split_frame.data());
    std::memcpy(held.location.data(), location->ContainerPtrToValuePtr<void>(split_frame.data()), sizeof(held.location));
    std::memcpy(held.rotation.data(), rotation->ContainerPtrToValuePtr<void>(split_frame.data()), sizeof(held.rotation));
    std::memcpy(held.scale.data(), scale->ContainerPtrToValuePtr<void>(split_frame.data()), sizeof(held.scale));
    return true;
}

/// Some stock pawns expose their single item manager only through the component list.
UObject* holding_manager(AActor* player) {
    auto* manager = object_field(player, L"HoldingItemManagerComponent");
    auto* manager_type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAHoldingItemManagerComponent"));
    if (!usable(manager_type)) return nullptr;
    if (!manager || !manager->IsA(manager_type)) {
        const auto components = player->K2_GetComponentsByClass(manager_type);
        manager = components.Num() == 1 && usable(components[0]) ? components[0] : nullptr;
    }
    return manager;
}

/// Captures the stock visible hand attachment and optionally verifies a companion's exact rendered body.
std::optional<HeldItemAppearance> capture_held_item(AActor* player, UObject** captured_mesh = nullptr,
                                                  UObject* companion_body = nullptr) {
    if (captured_mesh) *captured_mesh = nullptr;
    auto* manager = holding_manager(player);
    auto* item_type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAHoldingItemBase"));
    auto* skeletal_type = static_cast<UClass*>(find(MeshComponentClass));
    if (!usable(item_type) || !usable(skeletal_type) ||
        (companion_body && (!manager || manager->GetOuterPrivate() != player))) return std::nullopt;
    auto* hand_mesh = object_field(manager, L"TargetSkeletalMeshComp");
    if (!hand_mesh) {
        hand_mesh = object_field(player, L"Mesh");
    }
    if (!hand_mesh || !hand_mesh->IsA(skeletal_type) ||
        (companion_body && (hand_mesh != companion_body || hand_mesh->GetOuterPrivate() != player || !visible_part(hand_mesh)))) {
        return std::nullopt;
    }
    const auto read_flag = [](UObject* object, const wchar_t* name) -> std::optional<bool> {
        auto* field = scalar(object, name, L"BoolProperty", 1, object->GetClassPrivate()->GetPropertiesSize());
        return field ? std::optional(static_cast<FBoolProperty*>(field)->GetPropertyValueInContainer(object)) : std::nullopt;
    };
    const auto read_item = [&](UObject* item) -> std::optional<HeldItemAppearance> {
        if (!item || !item->IsA(item_type) || read_flag(item, L"bHide").value_or(companion_body != nullptr) ||
            (companion_body && read_flag(item, L"bHidden").value_or(true))) return std::nullopt;
        if (companion_body) {
            auto* owner = object_field(item, L"Owner");
            if (owner && owner != player) return std::nullopt;
        }
        for (const bool skeletal : {true, false}) {
            auto* mesh = object_field(item, skeletal ? L"SkeletalMeshComponent" : L"StaticMeshComponent");
            auto* asset = object_field(mesh, skeletal ? L"SkeletalMesh" : L"StaticMesh");
            if (!asset || !visible_part(mesh)) continue;
            HeldItemAppearance held{};
            held.mesh = item_name(asset->GetPathName());
            held.skeletal = skeletal;
            if (!stock_item_mesh(held.mesh)) continue;
            auto* child = mesh; // Some stock items attach their mesh through an owned arrow component.
            for (unsigned hops = 0; child && hops < 6; ++hops) {
                if (companion_body && child->GetOuterPrivate() != item) break;
                auto* parent = object_field(child, L"AttachParent");
                if (!parent) break;
                if (parent == hand_mesh) {
                    auto* field = scalar(child, L"AttachSocketName", L"NameProperty", sizeof(FName),
                                         child->GetClassPrivate()->GetPropertiesSize());
                    const auto socket = field ? *field->ContainerPtrToValuePtr<FName>(child) : FName{};
                    if (socket == FName{} || (companion_body && !has_item_socket(hand_mesh, socket))) break;
                    held.socket = item_name(socket.ToString());
                    if (!component_offset(mesh, parent, socket, held) || !valid_held_item(held)) break;
                    if (captured_mesh) *captured_mesh = mesh;
                    if (!companion_body) held.stance = capture_held_stance(player);
                    return held;
                }
                child = parent;
            }
        }
        return std::nullopt;
    };
    auto* current = object_field(manager, L"CurrentHoldingItem");
    if (auto held = read_item(current)) return held;
    if (companion_body && read_flag(player, L"bWeaponEquipped") == true) {
        auto* weapon = object_field(player, L"RefWeapon");
        if (weapon != current) return read_item(weapon);
    }
    return std::nullopt;
}

/// Requires the advertised socket to exist on the resolved remote body.
bool has_item_socket(UObject* body, FName socket) {
    auto* query = function(L"/Script/Engine.SceneComponent:DoesSocketExist", 2, 24);
    if (!query) {
        return false;
    }
    auto* name = scalar(query, L"InSocketName", L"NameProperty", sizeof(FName), query->GetParmsSize());
    auto* result = scalar(query, L"ReturnValue", L"BoolProperty", 1, query->GetParmsSize());
    if (!name || !result || socket == FName{}) {
        return false;
    }
    alignas(16) std::array<std::byte, 24> frame{};
    *name->ContainerPtrToValuePtr<FName>(frame.data()) = socket;
    body->ProcessEvent(query, frame.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
}

/// Apply to an inert child mesh only. No sweep, pawn movement or input changes.
bool set_cosmetic_transform(UObject* component, const ItemTransform& transform) {
    auto* apply = function(L"/Script/Engine.SceneComponent:K2_SetRelativeTransform", 4, 256);
    if (!apply || !usable(component) || !component->IsA(static_cast<UClass*>(apply->GetOuterPrivate()))) return false;
    auto* target = scalar(apply, L"NewTransform", L"StructProperty", sizeof(ItemTransform), apply->GetParmsSize());
    auto* teleport = scalar(apply, L"bTeleport", L"BoolProperty", 1, apply->GetParmsSize());
    if (!target || !teleport) return false;
    alignas(16) std::array<std::byte, 256> frame{};
    *target->ContainerPtrToValuePtr<ItemTransform>(frame.data()) = transform;
    static_cast<FBoolProperty*>(teleport)->SetPropertyValueInContainer(frame.data(), true);
    component->ProcessEvent(apply, frame.data());
    return true;
}

/// Builds the bounded local grip transform through Unreal's own rotation convention.
bool apply_item_offset(UObject* component, const HeldItemAppearance& held) {
    auto* library = find(L"/Script/Engine.Default__KismetMathLibrary");
    auto* make = function(L"/Script/Engine.KismetMathLibrary:MakeTransform", 4, 96, true);
    if (!make || !usable(library) || make->GetOuterPrivate() != library->GetClassPrivate()) {
        return false;
    }
    auto* location = scalar(make, L"Location", L"StructProperty", sizeof(held.location), make->GetParmsSize());
    auto* rotation = scalar(make, L"Rotation", L"StructProperty", sizeof(held.rotation), make->GetParmsSize());
    auto* scale = scalar(make, L"Scale", L"StructProperty", sizeof(held.scale), make->GetParmsSize());
    auto* transform = scalar(make, L"ReturnValue", L"StructProperty", sizeof(ItemTransform), make->GetParmsSize());
    if (!location || !rotation || !scale || !transform) {
        return false;
    }
    alignas(16) std::array<std::byte, 96> transform_frame{};
    std::memcpy(location->ContainerPtrToValuePtr<void>(transform_frame.data()), held.location.data(), sizeof(held.location));
    std::memcpy(rotation->ContainerPtrToValuePtr<void>(transform_frame.data()), held.rotation.data(), sizeof(held.rotation));
    std::memcpy(scale->ContainerPtrToValuePtr<void>(transform_frame.data()), held.scale.data(), sizeof(held.scale));
    library->ProcessEvent(make, transform_frame.data());
    return set_cosmetic_transform(component, *transform->ContainerPtrToValuePtr<ItemTransform>(transform_frame.data()));
}

/// Binds a plain static mesh without instantiating its held-item gameplay Blueprint.
bool bind_item_static_mesh(UObject* component, UObject* mesh) {
    auto* setter = function(L"/Script/Engine.StaticMeshComponent:SetStaticMesh", 2, 24);
    auto* asset = setter ? scalar(setter, L"NewMesh", L"ObjectProperty", sizeof(UObject*), setter->GetParmsSize()) : nullptr;
    if (!asset || !make_movable(component)) {
        return false;
    }
    alignas(16) std::array<std::byte, 24> frame{};
    *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = mesh;
    component->ProcessEvent(setter, frame.data());
    return object_field(component, L"StaticMesh") == mesh;
}

/// Spawns a local mesh actor that shares the replica's hand socket and carries no gameplay state.
FWeakObjectPtr spawn_held_visual(UWorld* world, UObject* body, Pose pose, const HeldItemAppearance& held) {
    if (!body || !valid_held_item(held)) {
        return {};
    }
    const std::wstring name(held.socket.begin(), held.socket.end());
    const auto socket = FName(name, FNAME_Find);
    if (!has_item_socket(body, socket)) {
        return {};
    }
    auto* mesh = load_typed_asset(held.mesh, held.skeletal ? L"/Script/Engine.SkeletalMesh" : L"/Script/Engine.StaticMesh",
                                 held.skeletal ? L"SkeletalMesh" : L"StaticMesh");
    auto* actor_type = static_cast<UClass*>(find(held.skeletal ? MeshActorClass : L"/Script/Engine.StaticMeshActor"));
    if (!mesh || !usable(actor_type)) {
        return {};
    }
    auto* actor = spawn_actor(world, actor_type, pose, true);
    if (!actor) {
        return {};
    }
    actor->SetActorEnableCollision(false);
    actor->SetActorTickEnabled(false);
    auto* component = object_field(actor, held.skeletal ? L"SkeletalMeshComponent" : L"StaticMeshComponent");
    const bool bound = component && (held.skeletal ? bind_mesh(component, mesh) : bind_item_static_mesh(component, mesh));
    if (bound && attach_part(component, body, socket) && apply_item_offset(component, held) && renew(actor)) {
        FWeakObjectPtr identity;
        identity = actor;
        if (identity.Get() == actor) {
            return identity;
        }
    }
    actor->K2_DestroyActor();
    return {};
}

/// One started or pending emitter owned by a remote replica.
struct RemoteEffectSlot {
    FWeakObjectPtr owner; // The inert actor owning the attachment component.
    FWeakObjectPtr component; // Used when the engine has assigned a weak serial.
    std::uintptr_t address{}; // Compared only against live children when there is no serial.
    std::int32_t object_index{-1}; // Confirms a non-serial child's object-array identity.
    std::uint32_t instance{}; // Remote activation ID, retained after auto-destroy.
    EffectAnchor anchor{};
    ULONGLONG retry_at{}; // Throttles unavailable asset and socket retries.
    ULONGLONG retry_until{}; // Bounds creation attempts for an unrenderable activation.
    bool spawned{}; // Precludes respawning a one-shot burst.
    bool trail{};
    bool timed_curse{}; ///< End both the source and its replica at the stock notify boundary.
};

/// A nearby Steam label follows the owned replica and never controls gameplay.
struct PlayerNameTag {
    FWeakObjectPtr actor; // Only this locally spawned text actor may be changed.
    std::shared_ptr<const std::wstring> display_name; // Last name successfully assigned to the actor.
    ULONGLONG next_spawn{}; // Bounds failed spawn or text binding retries.
    FName head{}; ///< Validated once for this replica's mesh when the label enters view.
};

#include "player_collision.inc"
#include "player_camera.inc"

/// Owns the remote player presentation and its local movement capsule.
struct Proxy {
    FWeakObjectPtr actor;
    RemotePlayerCollision collision; // Uses the same buffered pawn position as the visible body.
    CameraFade fade;
    FWeakObjectPtr head_mesh; // Modular face or hair that also carries the headwear.
    HeadRotation head_rotation;
    ULONGLONG head_at{};
    struct Lamp {
        FWeakObjectPtr actor;
        LampLight applied{};
        Pose offset{};
        float pitch{};
        ULONGLONG retry_at{};

        void clear() {
            if (auto* light = static_cast<AActor*>(actor.Get()); usable(light)) light->K2_DestroyActor();
            *this = {};
        }
    };
    std::array<Lamp, 3> lamps{};
    ULONGLONG lamp_at{};
    PlayerNameTag name_tag; // The label has the same map lifetime as this replica.
    FWeakObjectPtr held_actor; // Inert visual for the current hand item.
    std::shared_ptr<const HeldItemAppearance> held_item; // Applied descriptor and asset cache key.
    std::array<RemoteEffectSlot, 4> effects; // Bounded active cosmetic emitters.
    ULONGLONG next_held_attempt{}; // Bounds retry work when the item asset is unavailable.
    std::array<FWeakObjectPtr, static_cast<std::size_t>(MeshSlot::count)> parts; // Cosmetic followers.
    std::shared_ptr<const CharacterAppearance> assets; // The outfit applied to the current visual.
    FWeakObjectPtr clip; // The looping asset currently used by the body.
    std::optional<Stride> applied_stride; // Only present while a ground BlendSpace owns the body.
    std::shared_ptr<const ActionAnimation> action; // Last received action descriptor.
    ActionPlayback playback; // Local visual-only pose sampler.
    MontagePlayback montage; // Private slot used for engine-blended remote poses.
    std::optional<Gait> gait; // The last locomotion state accepted by the component.
    std::string gait_stance; // Stance used for the current gait selection, empty for regular locomotion.
    ULONGLONG gait_epoch{}; // Original loop clock for idle, wall locomotion and other stock poses.
    /// A grounded step clock starts at the corresponding fraction of the incoming clip.
    struct StepCycle {
        ULONGLONG started{};
        float phase{}; // Clip seconds at the start of this binding.
        std::optional<float> right_foot; // Authored normalized marker, read only when this clip binds.
    };
    std::optional<StepCycle> step_cycle;
    bool masculine{}; // Selects the locally observed Seeker clip family.
    ULONGLONG next_clip_attempt{}; // Limits repeated lookups when a clip is unavailable.
    Pose pose{};
    Pose offset{};
    PlayerMeshHeights mesh_heights; // Authored stance offsets cached once per appearance.
    float display_mesh_z{}; // Last offset applied to the visual, independent of its movement capsule.
    PoseBuffer motion; // Buffered authoritative samples for render-frame presentation.
    FWeakObjectPtr map_portrait; ///< Borrowed from the map's head cache until the appearance changes.
    std::uint32_t appearance{};
    ULONGLONG renewed{};
};

/// Removes the owned label on map change, disconnect, or leaving its display range.
void retire_name_tag(PlayerNameTag& tag) {
    if (auto* actor = static_cast<AActor*>(tag.actor.Get()); usable(actor)) {
        actor->SetActorHiddenInGame(true);
        actor->K2_DestroyActor();
    }
    tag = {};
}

/// Copies UTF-16 Steam text through Unreal's own string-to-text converter.
bool set_name_tag_text(UObject* text_component, const std::wstring& name) {
    auto* set_text = function(L"/Script/Engine.TextRenderComponent:K2_SetText", 1, 32);
    auto* convert = function(L"/Script/Engine.KismetTextLibrary:Conv_StringToText", 2, 48, true);
    auto* library = find(L"/Script/Engine.Default__KismetTextLibrary");
    auto* input = convert ? scalar(convert, L"InString", L"StrProperty", sizeof(FString), convert->GetParmsSize()) : nullptr;
    auto* text = text_parameter(convert, L"ReturnValue");
    auto* value = text_parameter(set_text, L"Value");
    if (!usable(text_component) || !input || !text || !value || !usable(library) ||
        convert->GetOuterPrivate() != library->GetClassPrivate()) {
        return false;
    }
    const FString display{name.c_str()};
    alignas(16) std::array<std::byte, 48> conversion{};
    alignas(16) std::array<std::byte, 32> frame{};
    input->InitializeValue_InContainer(conversion.data());
    text->InitializeValue_InContainer(conversion.data());
    input->CopyCompleteValue(input->ContainerPtrToValuePtr<void>(conversion.data()), &display);
    library->ProcessEvent(convert, conversion.data());
    value->InitializeValue_InContainer(frame.data());
    value->CopyCompleteValue(value->ContainerPtrToValuePtr<void>(frame.data()),
                             text->ContainerPtrToValuePtr<void>(conversion.data()));
    text_component->ProcessEvent(set_text, frame.data());
    value->DestroyValue_InContainer(frame.data());
    text->DestroyValue_InContainer(conversion.data());
    input->DestroyValue_InContainer(conversion.data());
    return true;
}

/// Uses the native text actor's centered, bottom-aligned world geometry.
bool configure_name_tag(UObject* component) {
    auto* scale = function(L"/Script/Engine.TextRenderComponent:SetWorldSize", 1, 8);
    auto* align = function(L"/Script/Engine.TextRenderComponent:SetHorizontalAlignment", 1, 8);
    auto* size = scale ? scalar(scale, L"Value", L"FloatProperty", sizeof(float), scale->GetParmsSize()) : nullptr;
    auto* center = align ? scalar(align, L"Value", L"ByteProperty", 1, align->GetParmsSize()) : nullptr;
    if (!usable(component) || !size || !center) {
        return false;
    }
    alignas(8) std::array<std::byte, 8> frame{};
    *size->ContainerPtrToValuePtr<float>(frame.data()) = 18.0f; // Centimeters at the default text scale.
    component->ProcessEvent(scale, frame.data());
    frame = {};
    *center->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 1; // EHTA_Center.
    component->ProcessEvent(align, frame.data());
    return true;
}

/// Stock actor bounds used for melee contact checks.
struct ActorBox {
    std::array<float, 3> center{};
    std::array<float, 3> extent{};
};

/// Measures the actor without including attached cosmetic actors.
std::optional<ActorBox> actor_box(AActor* actor) {
    auto* bounds = function(L"/Script/Engine.Actor:GetActorBounds", 4, 32);
    auto* origin = bounds ? scalar(bounds, L"Origin", L"StructProperty", 3 * sizeof(float), bounds->GetParmsSize()) : nullptr;
    auto* extent = bounds ? scalar(bounds, L"BoxExtent", L"StructProperty", 3 * sizeof(float), bounds->GetParmsSize()) : nullptr;
    if (!origin || !extent) {
        return std::nullopt;
    }
    alignas(16) std::array<std::byte, 32> frame{}; // No collision-only or attached-actor bounds.
    actor->ProcessEvent(bounds, frame.data());
    const ActorBox box{*origin->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()),
                       *extent->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data())};
    for (std::size_t i = 0; i < box.center.size(); ++i) {
        if (!std::isfinite(box.center[i]) || !std::isfinite(box.extent[i]) || box.extent[i] <= 0.0f) {
            return std::nullopt;
        }
    }
    return box;
}

FName player_head_socket() {
    static const FName head(L"base-Head", FNAME_Add);
    return head;
}

HeadRotation head_rotation(const ItemTransform& bone) {
    const auto& q = bone.Rotation;
    return {q.X, q.Y, q.Z, q.W};
}

// Sample the evaluated bone, including stock look-at, rather than the camera or the actor's heading.
HeadSample capture_head(AActor* player) {
    auto* mesh = object_field(player, L"Mesh");
    ItemTransform head{};
    if (!mesh || mesh->GetOuterPrivate() != player || !has_item_socket(mesh, player_head_socket()) ||
        !mesh_transform(mesh, player_head_socket(), head, true)) return {};
    return head_rotation(head).pack();
}

void present_head(Proxy& proxy, AActor* actor, HeadSample sample, ULONGLONG now) {
    auto* face = proxy.head_mesh.Get();
    if (!usable(face) || (!proxy.head_at && sample == HeadSample{})) return;
    auto* body = object_field(actor, L"SkeletalMeshComponent");
    if (!body || object_field(face, L"AttachParent") != body) return;
    ItemTransform bone{};
    ItemTransform local{};
    local.Rotation = {0.f,0.f,0.f,1.f};
    local.Scale3D = {1.f,1.f,1.f};
    const auto& p = bone.Translation;
    if (sample != HeadSample{} && mesh_transform(body, player_head_socket(), bone, true) &&
        std::hypot(p.X,p.Y,p.Z) < 400.f && head_rotation(bone).pack() != HeadSample{}) {
        const auto current = head_rotation(bone).unit();
        const auto target = HeadRotation::unpack(sample);
        // Ignore implausible offsets during a skeleton change or a very different full-body pose.
        if (std::abs(current.dot(target)) > .5f) {
            const float mix = proxy.head_at ? 1.f-std::exp(-float(now-proxy.head_at)/40.f) : 1.f;
            proxy.head_rotation = proxy.head_rotation.toward(target, mix);
            const auto delta = (proxy.head_rotation * current.inverse()).unit();
            const auto offset = delta.offset(p.X, p.Y, p.Z);
            local.Rotation = {delta.x,delta.y,delta.z,delta.w};
            local.Translation = {offset[0],offset[1],offset[2]};
            if (set_cosmetic_transform(face, local)) proxy.head_at = now;
            return;
        }
    }
    if (proxy.head_at && set_cosmetic_transform(face, local)) proxy.head_at = 0;
}

/// Follow the visible head, independent of particle bounds, carried poses and capsule offsets.
Pose name_tag_position(AActor* body, PlayerNameTag& tag) {
    auto* mesh = object_field(body, L"SkeletalMeshComponent");
    if (!usable(tag.actor.Get()) && mesh) {
        static const FName head(L"base-Head", FNAME_Add);
        tag.head = has_item_socket(mesh, head) ? head : FName{};
    }
    ItemTransform socket{};
    if (mesh && tag.head != FName{} && item_world_transform(mesh, tag.head, socket)) {
        const auto& p = socket.Translation;
        // Match the stock Seeker's normal standing gap from the head pivot, including hat clearance.
        const Pose above{p.X, p.Y, p.Z + 40.0f};
        if (finite(above)) return above;
    }
    auto fallback = actor_pose(body);
    fallback.z += 132.0f; // Standing label measured from the visible mesh root.
    return fallback;
}

/// Places one local label above the body and turns its positive X axis toward the camera.
void sync_name_tag(Proxy& proxy, AActor* body, UWorld* world, Pose local, const std::array<float, 3>& camera,
                   const std::shared_ptr<const std::wstring>& display_name, ULONGLONG now) {
    auto& tag = proxy.name_tag;
    auto* actor = static_cast<AActor*>(tag.actor.Get());
    const auto range = usable(actor) ? 600.0f : 500.0f; // Hysteresis prevents flicker around five meters.
    const auto dx = proxy.pose.x - local.x;
    const auto dy = proxy.pose.y - local.y;
    const auto dz = proxy.pose.z - local.z;
    if (!display_name || display_name->empty() || dx * dx + dy * dy + dz * dz > range * range) {
        retire_name_tag(tag);
        return;
    }
    if (!usable(actor) && now < tag.next_spawn) return;
    const auto at = name_tag_position(body, tag);
    const auto label_z = at.z;
    if (!usable(actor)) {
        tag.next_spawn = now + 1000;
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.TextRenderActor"));
        actor = usable(type) ? spawn_actor(world, type, {at.x, at.y, label_z, 0.0f}) : nullptr;
        if (!usable(actor)) {
            return;
        }
        actor->SetActorEnableCollision(false);
        actor->SetActorTickEnabled(false);
        if (!configure_name_tag(object_field(actor, L"TextRender")) || !renew(actor)) {
            actor->K2_DestroyActor();
            return;
        }
        tag.actor = actor;
        tag.display_name.reset();
        if (tag.actor.Get() != actor) {
            actor->K2_DestroyActor();
            return;
        }
    }
    if (tag.display_name != display_name) {
        if (!set_name_tag_text(object_field(actor, L"TextRender"), *display_name)) {
            retire_name_tag(tag);
            tag.next_spawn = now + 1000;
            return;
        }
        tag.display_name = display_name;
    }
    const auto view_x = camera[0] - at.x;
    const auto view_y = camera[1] - at.y;
    const auto pitch = std::atan2(camera[2] - label_z, std::hypot(view_x, view_y)) / DegreesToRadians;
    const auto yaw = std::atan2(view_y, view_x) / DegreesToRadians;
    FHitResult hit{};
    actor->K2_SetActorLocationAndRotation({at.x, at.y, label_z}, {pitch, yaw, 0.0f}, false, hit, true);
}

/// Destroys only the inert actor owned by this replica.
template <typename Replica>
void retire_held_visual(Replica& proxy) {
    if (auto* actor = static_cast<AActor*>(proxy.held_actor.Get()); usable(actor)) {
        actor->SetActorHiddenInGame(true);
        actor->K2_DestroyActor();
    }
    proxy.held_actor = FWeakObjectPtr{};
}

/// Determines whether the same actor can represent the newly sampled grip.
bool same_held_binding(const HeldItemAppearance& a, const HeldItemAppearance& b) {
    return a.mesh == b.mesh && a.socket == b.socket && a.skeletal == b.skeletal;
}

/// Applies equipment to the hand independently of body and animation updates.
template <typename Replica>
void sync_held_visual(Replica& proxy, UWorld* world, AActor* body_actor, Pose origin,
                      const std::shared_ptr<const HeldItemAppearance>& desired, ULONGLONG now) {
    if (proxy.held_item != desired && (!proxy.held_item || !desired || !(*proxy.held_item == *desired))) {
        /// A changed grip can reuse the same mesh actor and hand attachment.
        if (desired && valid_held_item(*desired) && proxy.held_item && same_held_binding(*desired, *proxy.held_item)) {
            auto* actor = proxy.held_actor.Get();
            auto* component = object_field(actor, desired->skeletal ? L"SkeletalMeshComponent" : L"StaticMeshComponent");
            if (component && apply_item_offset(component, *desired)) {
                proxy.held_item = desired;
                return;
            }
        }
        retire_held_visual(proxy);
        proxy.held_item = desired;
        proxy.next_held_attempt = 0;
    }
    if (!desired || usable(proxy.held_actor.Get()) || now < proxy.next_held_attempt) {
        return;
    }
    proxy.next_held_attempt = now + 1000;
    auto* body = object_field(body_actor, L"SkeletalMeshComponent");
    proxy.held_actor = spawn_held_visual(world, body, origin, *desired);
}

/// Returns the owned replica component selected by a cosmetic effect.
UObject* effect_component(UObject* owner, EffectAnchor anchor) {
    if (auto* component = object_field(owner, L"SkeletalMeshComponent")) return component;
    if (anchor == EffectAnchor::held_item ||
        (usable(owner) && owner->GetClassPrivate() == find(L"/Script/Engine.StaticMeshActor"))) {
        return object_field(owner, L"StaticMeshComponent");
    }
    return nullptr;
}

/// Restricts local Silkfang cue playback to the two stock bursts in its normal shot.
bool stock_silkfang_burst(std::string_view path) {
    return path == "/Game/MadeInAbyss/Effects/Enemy/1070/PS_Ene1070_Yarnshot.PS_Ene1070_Yarnshot" ||
           path == "/Game/MadeInAbyss/Effects/Enemy/1070/PS_Ene1070_YarnCage.PS_Ene1070_YarnCage";
}

/// Rejects paths and parameters outside the stock particle visual contract.
bool valid_remote_effect(const CharacterEffect& effect, bool local_enemy_notify = false) {
    constexpr auto valid_chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.";
    const auto slash = effect.asset.rfind('/');
    const auto dot = effect.asset.find('.');
    if (!effect.instance || !effect.asset.starts_with("/Game/MadeInAbyss/Effects/") ||
        effect.asset.size() > 192 || effect.asset.find("..") != std::string::npos ||
        effect.asset.find("//") != std::string::npos || effect.asset.find_first_not_of(valid_chars) != std::string::npos ||
        dot == std::string::npos || dot <= slash + 1 ||
        effect.asset.substr(slash + 1, dot - slash - 1) != effect.asset.substr(dot + 1) ||
        (effect.anchor != EffectAnchor::body && effect.anchor != EffectAnchor::held_item) ||
        effect.trail_start.empty() != effect.trail_end.empty() || effect.trail_width_mode > 2 ||
        !std::isfinite(effect.trail_width) || effect.trail_width < 0.0f || effect.trail_width > 10.0f) {
        return false;
    }
    const bool notify_root = effect.anchor == EffectAnchor::body && effect.socket == "@00" &&
        effect.trail_start.empty() && effect.trail_end.empty() &&
        (stock_silkfang_burst(effect.asset) || effect.asset == StockMiningDebris);
    constexpr std::string_view RegEffects = "/Game/MadeInAbyss/Effects/Character/Reg/";
    std::string_view reg_asset = effect.asset;
    const bool reg_socket = effect.anchor == EffectAnchor::body && effect.trail_start.empty() &&
        effect.trail_end.empty() && reg_asset.starts_with(RegEffects) && [&] {
            reg_asset.remove_prefix(RegEffects.size());
            return (effect.socket == "base-R-Foot" && reg_asset == "PS_Reg_Atk4_01.PS_Reg_Atk4_01") ||
                (effect.socket == "base-L-Forearm" && (reg_asset == "PS_Reg_Atk5_01.PS_Reg_Atk5_01" ||
                    reg_asset == "PS_Reg_Chaarge_Atk1_01.PS_Reg_Chaarge_Atk1_01")) ||
                (effect.socket == "base-R-Forearm" && reg_asset == "PS_Reg_Atk5_01.PS_Reg_Atk5_01");
        }();
    for (const auto* name : {&effect.socket, &effect.trail_start, &effect.trail_end}) {
        if (local_enemy_notify && stock_enemy_notify_socket(*name) &&
            (name == &effect.socket || *name != "@00")) continue;
        if (name == &effect.socket && (notify_root || reg_socket || uses_stock_root_socket(effect) ||
                                       uses_stock_curse_socket(effect) || uses_stock_poison_socket(effect))) {
            continue;
        }
        if (name->size() > 64 ||
            name->find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) {
            return false;
        }
    }
    for (std::size_t i = 0; i < 3; ++i) {
        if (!std::isfinite(effect.location[i]) || std::abs(effect.location[i]) > 2500.0f ||
            !std::isfinite(effect.rotation[i]) || std::abs(effect.rotation[i]) > 36000.0f ||
            !std::isfinite(effect.scale[i]) || effect.scale[i] < 0.0f || effect.scale[i] > 10.0f) {
            return false;
        }
    }
    return true;
}

/// Finds this emitter among fresh children of its owned attachment component.
UObject* owned_effect_component(const RemoteEffectSlot& slot) {
    if (auto* component = slot.component.Get(); usable(component)) {
        return component;
    }
    auto* owner = slot.owner.Get();
    auto* parent = effect_component(owner, slot.anchor);
    // Live supporters attach to Character.Mesh instead of a display actor's SkeletalMeshComponent.
    if (!parent && slot.anchor == EffectAnchor::body) parent = object_field(owner, L"Mesh");
    if (!parent || !slot.address) {
        return nullptr;
    }
    auto* list = scalar(parent, L"AttachChildren", L"ArrayProperty", sizeof(FScriptArray),
                        parent->GetClassPrivate()->GetPropertiesSize());
    auto* inner = list ? static_cast<FArrayProperty*>(list)->GetInner() : nullptr;
    if (!inner || inner->GetClass().GetFName().ToString() != L"ObjectProperty" ||
        inner->GetElementSize() != sizeof(UObject*)) {
        return nullptr;
    }
    auto* children = list->ContainerPtrToValuePtr<FScriptArray>(parent);
    if (children->Num() <= 0 || children->Num() > 128 || !children->GetData()) {
        return nullptr;
    }
    auto* particle_class = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystemComponent"));
    if (!usable(particle_class)) {
        return nullptr;
    }
    auto* entries = static_cast<UObject**>(children->GetData());
    for (std::int32_t i = 0; i < children->Num(); ++i) {
        auto* child = entries[i];
        if (reinterpret_cast<std::uintptr_t>(child) == slot.address && usable(child) &&
            child->GetInternalIndex() == slot.object_index && child->IsA(particle_class) &&
            object_field(child, L"AttachParent") == parent) {
            return child;
        }
    }
    return nullptr;
}

/// Remove just the component allocated by our visual playback, leaving the actor intact.
bool destroy_visual_emitter(UObject* component, UObject* owner) {
    auto* destroy = function(L"/Script/Engine.ActorComponent:K2_DestroyComponent", 1, 16);
    auto* caller = destroy ? scalar(destroy, L"Object", L"ObjectProperty", sizeof(UObject*), destroy->GetParmsSize()) : nullptr;
    if (!caller || !usable(owner) || !component->IsA(static_cast<UClass*>(destroy->GetOuterPrivate()))) return false;
    alignas(16) std::array<std::byte, 16> frame{};
    *caller->ContainerPtrToValuePtr<UObject*>(frame.data()) = owner;
    component->ProcessEvent(destroy, frame.data());
    return true;
}

/// Timed curse emitters stay active during their particle tails if only deactivated.
void stop_remote_effect(RemoteEffectSlot& slot) {
    if (auto* component = owned_effect_component(slot)) {
        if (slot.timed_curse && destroy_visual_emitter(component, slot.owner.Get())) {
            slot = {};
            return;
        }
        if (slot.trail) {
            if (auto* end = function(L"/Script/Engine.ParticleSystemComponent:EndTrails", 0, 8)) {
                component->ProcessEvent(end, nullptr);
            }
        }
        if (auto* deactivate = function(L"/Script/Engine.ActorComponent:Deactivate", 0, 8);
            usable(component) && deactivate) {
            component->ProcessEvent(deactivate, nullptr);
        }
    }
    slot = {};
}

/// Starts a trail on the already-validated pair of sockets.
bool begin_remote_trail(UObject* component, FName first, FName second, const CharacterEffect& effect) {
    auto* begin = function(L"/Script/Engine.ParticleSystemComponent:BeginTrails", 4, 32);
    if (!begin) {
        return false;
    }
    auto* start = scalar(begin, L"InFirstSocketName", L"NameProperty", sizeof(FName), begin->GetParmsSize());
    auto* finish = scalar(begin, L"InSecondSocketName", L"NameProperty", sizeof(FName), begin->GetParmsSize());
    auto* mode = scalar(begin, L"InWidthMode", L"ByteProperty", 1, begin->GetParmsSize());
    if (!mode) {
        mode = scalar(begin, L"InWidthMode", L"EnumProperty", 1, begin->GetParmsSize());
    }
    auto* width = scalar(begin, L"InWidth", L"FloatProperty", sizeof(float), begin->GetParmsSize());
    if (!start || !finish || !mode || !width) {
        return false;
    }
    alignas(16) std::array<std::byte, 32> frame{};
    *start->ContainerPtrToValuePtr<FName>(frame.data()) = first;
    *finish->ContainerPtrToValuePtr<FName>(frame.data()) = second;
    *mode->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = effect.trail_width_mode;
    *width->ContainerPtrToValuePtr<float>(frame.data()) = effect.trail_width;
    component->ProcessEvent(begin, frame.data());
    return true;
}

/// Freezes a burst at its spawn transform when its stock notify uses world space.
void detach_particle(UObject* component) {
    auto* detach = function(L"/Script/Engine.SceneComponent:K2_DetachFromComponent", 4, 8);
    if (!detach) {
        return;
    }
    alignas(8) std::array<std::byte, 8> frame{};
    for (const auto* name : {L"LocationRule", L"RotationRule", L"ScaleRule"}) {
        auto* rule = scalar(detach, name, L"EnumProperty", 1, detach->GetParmsSize());
        if (!rule) {
            return;
        }
        *rule->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 1; // EDetachmentRule::KeepWorld.
    }
    component->ProcessEvent(detach, frame.data());
}

/// Instantiates only a typed stock Cascade system through the native visual API.
bool spawn_remote_effect(RemoteEffectSlot& slot, UObject* owner, const CharacterEffect& effect,
                         bool detached = false, bool activate = true, UObject* attachment = nullptr,
                         bool* dispatched = nullptr) {
    auto* parent = attachment ? attachment : effect_component(owner, effect.anchor);
    if (!parent) {
        return false;
    }
    const auto socket_name = [](const std::string& name) {
        return name.empty() ? FName{} : FName(std::wstring(name.begin(), name.end()), FNAME_Find);
    };
    const auto socket = socket_name(effect.socket);
    const auto first = socket_name(effect.trail_start);
    const auto second = socket_name(effect.trail_end);
    const bool trail = !effect.trail_start.empty();
    if ((!effect.socket.empty() && !has_item_socket(parent, socket)) ||
        (trail && (!has_item_socket(parent, first) || !has_item_socket(parent, second)))) {
        return false;
    }
    auto* asset = load_typed_asset(effect.asset, L"/Script/Engine.ParticleSystem", L"ParticleSystem");
    auto* component_type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystemComponent"));
    auto* statics = find(L"/Script/Engine.Default__GameplayStatics");
    auto* spawn = function(L"/Script/Engine.GameplayStatics:SpawnEmitterAttached", 11, 96, true);
    if (!asset || !usable(component_type) || !usable(statics) || !spawn ||
        spawn->GetOuterPrivate() != statics->GetClassPrivate()) {
        return false;
    }
    const auto bytes = spawn->GetParmsSize();
    auto* asset_field = scalar(spawn, L"EmitterTemplate", L"ObjectProperty", sizeof(UObject*), bytes);
    auto* parent_field = scalar(spawn, L"AttachToComponent", L"ObjectProperty", sizeof(UObject*), bytes);
    auto* socket_field = scalar(spawn, L"AttachPointName", L"NameProperty", sizeof(FName), bytes);
    auto* location = scalar(spawn, L"Location", L"StructProperty", sizeof(effect.location), bytes);
    auto* rotation = scalar(spawn, L"Rotation", L"StructProperty", sizeof(effect.rotation), bytes);
    auto* scale = scalar(spawn, L"Scale", L"StructProperty", sizeof(effect.scale), bytes);
    auto* type = scalar(spawn, L"LocationType", L"ByteProperty", 1, bytes);
    auto* pool = scalar(spawn, L"PoolingMethod", L"EnumProperty", 1, bytes);
    if (!pool) {
        pool = scalar(spawn, L"PoolingMethod", L"ByteProperty", 1, bytes);
    }
    auto* auto_destroy = scalar(spawn, L"bAutoDestroy", L"BoolProperty", 1, bytes);
    auto* active = scalar(spawn, L"bAutoActivate", L"BoolProperty", 1, bytes);
    auto* result = scalar(spawn, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), bytes);
    if (!asset_field || !parent_field || !socket_field || !location || !rotation || !scale ||
        !type || !pool || !auto_destroy || !active || !result) {
        return false;
    }
    alignas(16) std::array<std::byte, 96> frame{};
    *asset_field->ContainerPtrToValuePtr<UObject*>(frame.data()) = asset;
    *parent_field->ContainerPtrToValuePtr<UObject*>(frame.data()) = parent;
    *socket_field->ContainerPtrToValuePtr<FName>(frame.data()) = socket;
    std::memcpy(location->ContainerPtrToValuePtr<void>(frame.data()), effect.location.data(), sizeof(effect.location));
    std::memcpy(rotation->ContainerPtrToValuePtr<void>(frame.data()), effect.rotation.data(), sizeof(effect.rotation));
    std::memcpy(scale->ContainerPtrToValuePtr<void>(frame.data()), effect.scale.data(), sizeof(effect.scale));
    static_cast<FBoolProperty*>(auto_destroy)->SetPropertyValueInContainer(frame.data(), true);
    static_cast<FBoolProperty*>(active)->SetPropertyValueInContainer(frame.data(), activate && !trail);
    if (dispatched) *dispatched = true;
    statics->ProcessEvent(spawn, frame.data());
    auto* component = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
    if (!usable(component) || !component->IsA(component_type) || object_field(component, L"AttachParent") != parent) {
        return false;
    }
    if (detached && !trail) {
        detach_particle(component);
    }
    slot.owner = owner;
    slot.component = component;
    slot.address = reinterpret_cast<std::uintptr_t>(component);
    slot.object_index = component->GetInternalIndex();
    slot.trail = trail;
    slot.timed_curse = uses_stock_curse_socket(effect);
    slot.spawned = true;
    if (trail && !begin_remote_trail(component, first, second, effect)) {
        destroy_visual_emitter(component, owner);
        return false;
    }
    return true;
}

/// Respect the stock notify's excluded SDK map IDs.
bool enemy_notify_visible(AnimRow row, std::int32_t map) {
    auto* field = scalar(row.type, L"HideByMaps", L"ArrayProperty", sizeof(FScriptArray), row.type->GetStructureSize());
    auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
    if (!inner || inner->GetClass().GetFName().ToString() != L"IntProperty" || inner->GetElementSize() != 4) return false;
    const auto* list = field->ContainerPtrToValuePtr<FScriptArray>(row.data);
    if (!list->Num()) return true;
    const auto* ids = static_cast<const std::int32_t*>(list->GetData());
    return ids && map >= 0 && list->Num() > 0 && list->Num() <= 128 && list->Num() <= list->Max() &&
           std::find(ids, ids + list->Num(), map) == ids + list->Num();
}

/// These two stock families also reference bursts outside the enemy particle directory.
bool enemy_clip_burst(std::string_view clip, std::string_view path) {
    return stock_enemy_cosmetic_path(path, "/Game/MadeInAbyss/Effects/Enemy/") ||
        (clip.starts_with("/Game/MadeInAbyss/Enemies/1160Onituchibashi/Animations/") &&
         path == "/Game/MadeInAbyss/Effects/Character/Reg/PS_Reg_Atk4_02.PS_Reg_Atk4_02") ||
        (clip.starts_with("/Game/MadeInAbyss/Enemies/1680Tiare/Animations/") &&
         path == "/Game/MadeInAbyss/Effects/Common/Blood/PS_Blood_S.PS_Blood_S");
}

/// Copies approved stock bursts directly from the local animation.
void read_action_particles(ActionPlayback& playback, UObject* clip, const ActionAnimation& action,
                           bool silkfang_shot = false, bool (*extra_stock)(std::string_view) = nullptr,
                           std::vector<ActionParticle>* enemy = nullptr, std::int32_t map = -1, UObject* body = nullptr) {
    const auto end = action_clip_end(action, playback.length);
    const auto rows = animation_rows({clip->GetClassPrivate(), clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 128);
    std::size_t count{};
    const auto limit = enemy ? MaxEnemyClipCues : playback.particles.size();
    for (std::int32_t index = 0; index < rows.count && count < limit; ++index) {
        const auto event = rows.row(index);
        auto* notify = animation_field<UObject*>(event, L"Notify", L"ObjectProperty").value_or(nullptr);
        auto* particle = object_field(notify, L"PSTemplate");
        if (!particle) {
            continue;
        }
        const AnimRow data{notify->GetClassPrivate(), notify};
        const auto type = data.type->GetPathName();
        const auto at = action_notify_time(event, action.clip_start, end);
        if (!at || (type != L"/Script/MadeInAbyss.MIAAN_PlayParticleEffect" &&
                    type != L"/Script/Engine.AnimNotify_PlayParticleEffect")) {
            continue;
        }
        CharacterEffect effect{};
        effect.asset = item_name(particle->GetPathName());
        if (enemy && type == L"/Script/MadeInAbyss.MIAAN_PlayParticleEffect" && !enemy_notify_visible(data, map)) continue;
        const bool allowed = silkfang_shot ? stock_silkfang_burst(effect.asset) :
            std::string_view(effect.asset).starts_with(StockItemEffects) || effect.asset == StockAssaultParticle ||
            (effect.asset == StockMiningDebris && mining_action(action.asset)) ||
            (enemy && enemy_clip_burst(action.asset, effect.asset)) || (extra_stock && extra_stock(effect.asset));
        if (!allowed) {
            continue;
        }
        effect.instance = action.instance;
        const auto socket = animation_field<FName>(data, L"SocketName", L"NameProperty").value_or(FName{});
        effect.socket = socket == FName{} ? std::string{} : item_name(socket.ToString());
        effect.location = animation_field<decltype(effect.location)>(data, L"LocationOffset", L"StructProperty").value_or(effect.location);
        effect.rotation = animation_field<decltype(effect.rotation)>(data, L"RotationOffset", L"StructProperty").value_or(effect.rotation);
        effect.scale = animation_field<decltype(effect.scale)>(data, L"Scale", L"StructProperty").value_or(effect.scale);
        if (valid_remote_effect(effect, enemy != nullptr)) {
            const auto extent = data.type->GetStructureSize();
            auto* attached = scalar(data.type, L"Attached", L"BoolProperty", 1, extent);
            if (!attached) {
                attached = scalar(data.type, L"Attached", L"BoolProperty", sizeof(std::uint32_t), extent);
            }
            const bool detached = attached && !static_cast<FBoolProperty*>(attached)->GetPropertyValueInContainer(notify);
            // UE4.25 uses the component transform when a local particle notify names a missing
            // bone. Keep strict socket checks for network-supplied effects and paired trails.
            if (enemy && body && !detached && socket != FName{} &&
                type == L"/Script/Engine.AnimNotify_PlayParticleEffect" && !has_item_socket(body, socket))
                effect.socket.clear();
            const float when = effect.asset == StockMiningDebris ? mining_impact_time(*at) : *at;
            ActionParticle cue{std::move(effect), when, detached};
            if (enemy) enemy->push_back(std::move(cue));
            else playback.particles[count] = std::move(cue);
            ++count;
        }
    }
}

/// Plays a visual cue at most once, allowing for the original clip rate and late samples.
bool play_action_particle(ActionParticle& cue, AActor* actor, float phase, float rate) {
    if (cue.played || cue.effect.asset.empty() || phase < cue.at) return false;
    cue.played = true;
    RemoteEffectSlot particle{}; // Cascade auto-destroys the burst.
    const auto grace = 0.18f * std::max(1.0f, rate);
    cue.spawned = phase - cue.at <= grace && spawn_remote_effect(particle, actor, cue.effect, cue.detached);
    return cue.spawned;
}

/// Lets the bridge report the first successful start without logging every effect.
struct EffectStarts {
    bool particle{};
    bool trail{};
};

/// Reconciles at most four active instances without respawning completed bursts.
template <typename RenderProxy>
EffectStarts sync_remote_effects(RenderProxy& proxy, const std::shared_ptr<const CharacterEffects>& desired, ULONGLONG now,
                                 bool detach_hit_blood = false) {
    EffectStarts started;
    if (!desired || desired->active.size() > proxy.effects.size()) {
        for (auto& slot : proxy.effects) {
            if (slot.instance) {
                stop_remote_effect(slot);
            }
        }
        return started;
    }
    /// Authored swing bursts never use the fallback, even if their action has already ended.
    const auto authored = [&](const CharacterEffect& effect) {
        return effect.trail_start.empty() && (authored_swing_burst(effect.asset) ||
            std::any_of(proxy.playback.particles.begin(), proxy.playback.particles.end(), [&](const auto& cue) {
            return (!cue.played || cue.spawned) && cue.effect.asset == effect.asset;
        }));
    };
    for (auto& slot : proxy.effects) {
        if (slot.instance && std::none_of(desired->active.begin(), desired->active.end(),
                                         [&](const CharacterEffect& effect) { return effect.instance == slot.instance && !authored(effect); })) {
            stop_remote_effect(slot);
        }
    }
    for (const auto& effect : desired->active) {
        if (!effect.instance || authored(effect)) {
            continue;
        }
        auto slot = std::find_if(proxy.effects.begin(), proxy.effects.end(),
                                 [&](const RemoteEffectSlot& current) { return current.instance == effect.instance; });
        if (slot == proxy.effects.end()) {
            slot = std::find_if(proxy.effects.begin(), proxy.effects.end(),
                                [](const RemoteEffectSlot& current) { return current.instance == 0; });
            if (slot == proxy.effects.end()) {
                break;
            }
            slot->instance = effect.instance;
            slot->anchor = effect.anchor;
            slot->retry_until = now + 4000;
        }
        if (slot->spawned && slot->anchor == EffectAnchor::body) {
            continue;
        }
        auto* owner = slot->anchor == EffectAnchor::body ? proxy.actor.Get() : proxy.held_actor.Get();
        if (slot->spawned && slot->anchor == EffectAnchor::held_item && owner && slot->owner.Get() != owner) {
            stop_remote_effect(*slot);
            slot->instance = effect.instance;
            slot->anchor = effect.anchor;
            slot->retry_until = now + 4000;
        }
        if (!slot->spawned && now >= slot->retry_at && now < slot->retry_until &&
            owner && valid_remote_effect(effect)) {
            slot->retry_at = now + 250;
            const bool detached = detach_hit_blood && effect.asset ==
                "/Game/MadeInAbyss/Effects/Common/Blood/PS_Hit_Blood.PS_Hit_Blood";
            if (spawn_remote_effect(*slot, owner, effect, detached)) {
                started.particle |= effect.trail_start.empty();
                started.trail |= !effect.trail_start.empty();
            }
        }
    }
    return started;
}

/// Socket-relative transforms can differ slightly as the same grip animates.
bool same_held_visual(const HeldItemAppearance& a, const HeldItemAppearance& b) {
    if (!same_held_binding(a, b) || a.stance != b.stance) {
        return false;
    }
    for (std::size_t axis = 0; axis < a.location.size(); ++axis) {
        if (std::abs(a.location[axis] - b.location[axis]) > 0.1f ||
            std::abs(std::remainder(a.rotation[axis] - b.rotation[axis], 360.0f)) > 0.25f ||
            std::abs(a.scale[axis] - b.scale[axis]) > 0.005f) {
            return false;
        }
    }
    return true;
}

/// Publish binding changes immediately, but wait for two matching samples before changing a grip.
void update_held_grip(std::shared_ptr<const HeldItemAppearance>& held,
                      std::optional<HeldItemAppearance>& pending, std::optional<HeldItemAppearance> current) {
    if (!current) {
        held.reset();
    } else if (!held || !same_held_binding(*held, *current)) {
        held = std::make_shared<const HeldItemAppearance>(std::move(*current));
    } else if (!same_held_visual(*held, *current)) {
        if (!pending || !same_held_visual(*pending, *current)) {
            pending = std::move(current);
            return;
        }
        held = std::make_shared<const HeldItemAppearance>(std::move(*current));
    }
    pending.reset();
}

/// Matches only a freshly validated object. UE4SS does not assign missing weak serials.
struct EffectIdentity {
    EffectIdentity() = default;
    explicit EffectIdentity(UObject* object) {
        weak = object;
        address = reinterpret_cast<std::uintptr_t>(object);
        index = object->GetInternalIndex();
        serial_backed = weak.Get() == object;
    }

    bool matches(UObject* object) const {
        return serial_backed ? weak.Get() == object :
            address == reinterpret_cast<std::uintptr_t>(object) && index == object->GetInternalIndex();
    }

    FWeakObjectPtr weak;
    std::uintptr_t address{}; // Compared with scanned live nodes, never dereferenced.
    std::int32_t index{};
    bool serial_backed{};
};

/// Each pawn tracks its own montage identity, including replays of the same sequence.
struct ActionCapture {
    EffectIdentity montage{}, sequence{};
    float segment{}, elapsed{};
    std::uint32_t instance{};

    /// A looping section can wrap without starting a new action. Only a restart needs fresh notifies.
    bool update(const ActionSample& sample, std::shared_ptr<const ActionAnimation>& published, bool section_loop = false) {
        const bool looping = sample.looping || section_loop;
        const bool restarted = !published || !montage.matches(sample.montage) || !sequence.matches(sample.sequence) ||
            segment != sample.segment_start || (!section_loop && elapsed - sample.segment_elapsed > 0.04f) ||
            published->clip_start != sample.clip_start || published->clip_end != sample.clip_end;
        segment = sample.segment_start;
        elapsed = sample.segment_elapsed;
        if (!restarted && std::abs(published->play_rate - sample.rate) <= 0.05f && published->looping == looping) return false;

        auto path = action_path(sample.sequence);
        if (path.empty()) {
            published.reset();
            return false;
        }
        if (restarted && ++instance == 0) ++instance;
        montage = EffectIdentity(sample.montage);
        sequence = EffectIdentity(sample.sequence);
        auto action = std::make_shared<ActionAnimation>();
        action->asset = std::move(path);
        action->instance = instance;
        action->position = sample.position;
        action->play_rate = sample.rate;
        action->clip_start = sample.clip_start;
        action->clip_end = sample.clip_end;
        action->blend_out = montage_blend_out(sample.montage);
        action->looping = looping;
        published = std::move(action);
        return restarted;
    }
};

#include "multiplayer_menu_widgets.inc"
#include "settings_tab_input.inc"
#include "multiplayer_menu.inc"
#include "title_multiplayer_menu.inc"
#include "pause_multiplayer_menu.inc"
#include "settings_multiplayer_tab.inc"
#include "player_emotes.inc"
#include "party_chat.inc"
#include "character_creation.inc"
std::optional<PlayerCheckpoint> capture_recovery(AActor*, MapId, std::uint32_t, Campaign);
bool recovery_floor(AActor*, const Pose&, bool last_standing = false);
#include "server_save_game.inc"
#include "player_map_widgets.inc"
#include "player_map_portraits.inc"
#include "player_minimap.inc"
#include "player_detail_map.inc"

/// Retains the initial grip for the lifetime of one attached particle activation.
struct LocalEffect {
    EffectIdentity component;
    EffectIdentity particle;
    std::shared_ptr<const CharacterEffect> details;
    EffectIdentity notify_body; // Only set for a trail driven directly by a native notify.
};

/// Matches the original Blueprint notify and the two dry effects selected by it.
constexpr auto FootstepNotify = L"/Game/MadeInAbyss/Core/Notifies/Seeker/AN_FootEffect.AN_FootEffect_C:Received_Notify";
constexpr std::wstring_view FootstepDust = L"/Game/MadeInAbyss/Effects/Character/0001/PS_Chr0001_Run_01.PS_Chr0001_Run_01";
constexpr std::wstring_view FootstepDustAlternate = L"/Game/MadeInAbyss/Effects/Character/0001/PS_Chr0001_Run_03.PS_Chr0001_Run_03";
constexpr ULONGLONG FootstepHold = 150; // Leaves time for the next reliable cosmetic update.

/// Keeps the short stock burst visible to the network pump even if it ends between samples.
struct RetainedFootstep {
    LocalEffect effect;
    ULONGLONG until{}; // Expiry of the retained copy, measured on the game thread.
};

/// A trail definition read from the locally animated body on this tick.
struct NativeTrail {
    UObject* notify{};
    UObject* particle{};
    FName start{};
    FName end{};
    std::uint8_t mode{};
    float width{1};
};

/// Active stock trails associated with an animation instance.
struct NativeTrails {
    std::array<NativeTrail, 8> entries{}; // An action can contain several simultaneous trails.
    std::size_t count{};
};

float active_trail_width(UObject* anim, FName curve) {
    if (curve == FName{}) {
        return 1;
    }
    auto* query = function(L"/Script/Engine.AnimInstance:GetCurveValue", 2, 24);
    auto* name = query ? scalar(query, L"CurveName", L"NameProperty", sizeof(FName), query->GetParmsSize()) : nullptr;
    auto* result = query ? scalar(query, L"ReturnValue", L"FloatProperty", sizeof(float), query->GetParmsSize()) : nullptr;
    if (!name || !result) {
        return 1;
    }
    alignas(16) std::array<std::byte, 24> frame{};
    *name->ContainerPtrToValuePtr<FName>(frame.data()) = curve;
    anim->ProcessEvent(query, frame.data());
    const auto value = *result->ContainerPtrToValuePtr<float>(frame.data());
    return std::isfinite(value) && value > 0.0f && value <= 10.0f ? value : 1.0f;
}

/// Extracts active trail sockets from the shipped notify state, independent of the weapon.
NativeTrails active_trails(UObject* body) {
    NativeTrails result;
    auto* anim = animation_object(body, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
    auto* trail_type = static_cast<UClass*>(find(L"/Script/Engine.AnimNotifyState_Trail"));
    if (!anim || !usable(trail_type)) {
        return result;
    }
    const auto rows = animation_rows({anim->GetClassPrivate(), anim}, L"ActiveAnimNotifyState", L"/Script/Engine.AnimNotifyEvent", 32);
    for (std::int32_t index = 0; index < rows.count && result.count < result.entries.size(); ++index) {
        const auto state = animation_field<UObject*>(rows.row(index), L"NotifyStateClass", L"ObjectProperty");
        if (!state || !usable(*state) || !(*state)->IsA(trail_type)) {
            continue;
        }
        const AnimRow notify{(*state)->GetClassPrivate(), *state};
        if (notify.type->GetPathName() == L"/Script/MadeInAbyss.MIAANS_Seeker_Trail") {
            continue; // Capture the actual child emitter for this stock blood-gated trail.
        }
        const auto start = animation_field<FName>(notify, L"FirstSocketName", L"NameProperty");
        const auto end = animation_field<FName>(notify, L"SecondSocketName", L"NameProperty");
        const auto mode = animation_field<std::uint8_t>(notify, L"WidthScaleMode", L"ByteProperty");
        auto* particle = object_field(*state, L"PSTemplate");
        if (particle && start && end && *start != FName{} && *end != FName{} && mode && *mode <= 2) {
            const auto curve = animation_field<FName>(notify, L"WidthScaleCurve", L"NameProperty").value_or(FName{});
            result.entries[result.count++] = {*state, particle, *start, *end, *mode, active_trail_width(anim, curve)};
        }
    }
    return result;
}

/// Checks the published names and limits before latching a new effect.
bool valid_local_effect(const CharacterEffect& effect) {
    const auto socket_is_safe = [](const std::string& name) {
        return name.size() <= 64 && name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
    };
    const auto bounded = [](const auto& values, float minimum, float maximum) {
        return std::all_of(values.begin(), values.end(), [=](float value) {
            return std::isfinite(value) && value >= minimum && value <= maximum;
        });
    };
    const std::string_view path = effect.asset;
    const auto slash = path.rfind('/');
    const auto dot = path.find('.');
    return path.starts_with("/Game/MadeInAbyss/Effects/") && path.size() <= 192 &&
           path.find("//") == std::string_view::npos && path.find("..") == std::string_view::npos &&
           path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.") == std::string_view::npos &&
           dot != std::string_view::npos && dot > slash + 1 && path.substr(slash + 1, dot - slash - 1) == path.substr(dot + 1) &&
           (socket_is_safe(effect.socket) || uses_stock_root_socket(effect) || uses_stock_curse_socket(effect) ||
            uses_stock_poison_socket(effect)) &&
           socket_is_safe(effect.trail_start) && socket_is_safe(effect.trail_end) &&
           effect.trail_start.empty() == effect.trail_end.empty() && effect.trail_width_mode <= 2 &&
           std::isfinite(effect.trail_width) && effect.trail_width > 0.0f && effect.trail_width <= 10.0f &&
           bounded(effect.location, -1000.0f, 1000.0f) && bounded(effect.rotation, -36000.0f, 36000.0f) &&
           bounded(effect.scale, 0.0f, 10.0f);
}

/// Verifies the runtime's attachment array before reading its component pointers.
const FScriptArray* effect_children(UObject* component) {
    auto* field = scalar(component, L"AttachChildren", L"ArrayProperty", sizeof(FScriptArray), component->GetClassPrivate()->GetPropertiesSize());
    auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
    if (!inner || inner->GetClass().GetFName().ToString() != L"ObjectProperty" || inner->GetElementSize() != sizeof(UObject*)) {
        return nullptr;
    }
    const auto* array = field->ContainerPtrToValuePtr<FScriptArray>(component);
    return array->Num() > 0 && array->Num() <= 128 && array->GetData() ? array : nullptr;
}

/// Holds the short active list and gives each new activation a stable wire identity.
struct EffectCapture {
    /// Remembers a particle already represented by a notify until the native component finishes.
    struct NotifyParticle {
        EffectIdentity component;
        EffectIdentity particle;
    };

    std::array<LocalEffect, 4> active{};
    std::size_t count{};
    std::array<NotifyParticle, 8> bound{};
    std::size_t bound_count{};
    std::uint32_t serial{};

    /// Keep fresh native bindings even if the published effect identities are unchanged.
    bool replace(EffectCapture&& current) {
        const auto end = current.active.begin() + current.count;
        std::sort(current.active.begin(), end,
                  [](const LocalEffect& a, const LocalEffect& b) { return a.details->instance < b.details->instance; });
        const bool same = current.count == count && std::equal(current.active.begin(), end, active.begin(),
            [](const LocalEffect& a, const LocalEffect& b) { return a.details == b.details; });
        *this = std::move(current);
        return !same;
    }

    std::uint32_t next() {
        if (++serial == 0) {
            ++serial;
        }
        return serial;
    }
};

/// Publishes the real active trail before looking for its particle component.
void collect_trails(UObject* body, UObject* held_mesh, const NativeTrails& trails,
                    const EffectCapture& previous, EffectCapture& captured) {
    auto* asset_type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystem"));
    if (!usable(body) || !usable(asset_type)) {
        return;
    }
    for (std::size_t index = 0; index < trails.count && captured.count < captured.active.size(); ++index) {
        const auto& trail = trails.entries[index];
        if (!trail.particle->IsA(asset_type)) {
            continue;
        }
        auto anchor = EffectAnchor::body;
        if (!has_item_socket(body, trail.start) || !has_item_socket(body, trail.end)) {
            if (!held_mesh || !has_item_socket(held_mesh, trail.start) || !has_item_socket(held_mesh, trail.end)) {
                continue;
            }
            anchor = EffectAnchor::held_item;
        }
        const auto start = item_name(trail.start.ToString());
        const auto end = item_name(trail.end.ToString());
        if (start.empty() || end.empty()) {
            continue;
        }
        const auto same_notify = [&](const LocalEffect& effect) {
            return effect.component.matches(trail.notify) && effect.notify_body.matches(body) &&
                   effect.particle.matches(trail.particle) && effect.details->trail_start == start &&
                   effect.details->trail_end == end && effect.details->trail_width_mode == trail.mode && effect.details->anchor == anchor;
        };
        if (std::any_of(captured.active.begin(), captured.active.begin() + captured.count, same_notify)) {
            continue;
        }
        const auto old = std::find_if(previous.active.begin(), previous.active.begin() + previous.count, same_notify);
        if (old != previous.active.begin() + previous.count) {
            captured.active[captured.count++] = *old;
            continue;
        }
        CharacterEffect effect{};
        effect.asset = item_name(trail.particle->GetPathName());
        effect.anchor = anchor;
        effect.trail_start = start;
        effect.trail_end = end;
        effect.trail_width_mode = trail.mode;
        effect.trail_width = trail.width;
        if (!valid_local_effect(effect)) {
            continue;
        }
        LocalEffect observed;
        observed.component = EffectIdentity(trail.notify);
        observed.particle = EffectIdentity(trail.particle);
        observed.notify_body = EffectIdentity(body);
        effect.instance = captured.next();
        observed.details = std::make_shared<const CharacterEffect>(std::move(effect));
        captured.active[captured.count++] = std::move(observed);
    }
}

/// Skips a live particle also represented by a notify, including its native drain period.
bool notify_particle(UObject* component, UObject* asset, const EffectCapture& previous, EffectCapture& captured) {
    const auto matches = [&](const EffectCapture::NotifyParticle& pair) {
        return pair.component.matches(component) && pair.particle.matches(asset);
    };
    if (std::any_of(captured.bound.begin(), captured.bound.begin() + captured.bound_count, matches)) {
        return true;
    }
    const bool represented = std::any_of(captured.active.begin(), captured.active.begin() + captured.count,
        [&](const LocalEffect& effect) { return effect.notify_body.address != 0 && effect.particle.matches(asset); });
    if (!represented && !std::any_of(previous.bound.begin(), previous.bound.begin() + previous.bound_count, matches)) {
        return false;
    }
    if (captured.bound_count < captured.bound.size()) {
        captured.bound[captured.bound_count++] = {EffectIdentity(component), EffectIdentity(asset)};
    }
    return true;
}

/// Retains the actual stock component, asset and attachment, whether found below the pawn or by its ability.
void collect_particle(UObject* component, UObject* anchor, FName socket, EffectAnchor kind,
                      UClass* component_type, UClass* asset_type,
                      const EffectCapture& previous, EffectCapture& captured) {
    if (!usable(component) || !component->IsA(component_type)) return;
    auto* active = scalar(component, L"bIsActive", L"BoolProperty", 1, component->GetClassPrivate()->GetPropertiesSize());
    auto* asset = object_field(component, L"Template");
    if (!active || !static_cast<FBoolProperty*>(active)->GetPropertyValueInContainer(component) ||
        !asset || !asset->IsA(asset_type) || !visible_part(component)) return;
    const auto matches = [&](const LocalEffect& effect) {
        return effect.component.matches(component) && effect.particle.matches(asset);
    };
    if (std::any_of(captured.active.begin(), captured.active.begin() + captured.count, matches) ||
        notify_particle(component, asset, previous, captured) || captured.count == captured.active.size()) return;
    const auto old = std::find_if(previous.active.begin(), previous.active.begin() + previous.count,
        [&](const LocalEffect& effect) { return effect.details->anchor == kind && matches(effect); });
    if (old != previous.active.begin() + previous.count) {
        captured.active[captured.count++] = *old;
        return;
    }
    CharacterEffect effect{};
    effect.asset = item_name(asset->GetPathName());
    if (authored_swing_burst(effect.asset)) return; // The reliable stock action owns these timings.
    effect.anchor = kind;
    if (socket != FName{}) effect.socket = item_name(socket.ToString());
    const bool blade_forward = effect.asset == "/Game/MadeInAbyss/Effects/Item/Machete/PS_Slash_Trail_1.PS_Slash_Trail_1";
    const bool blade_reverse = effect.asset == "/Game/MadeInAbyss/Effects/Item/Machete/PS_Slash_Trail_2.PS_Slash_Trail_2";
    if (blade_forward || blade_reverse) {
        effect.trail_start = blade_forward ? "EFF_Machete_Trail_0" : "EFF_Machete_Trail_1";
        effect.trail_end = blade_forward ? "EFF_Machete_Trail_1" : "EFF_Machete_Trail_0";
        effect.trail_width_mode = 1;
    }
    if (!component_offset(component, anchor, socket, effect) || !valid_local_effect(effect)) return;
    LocalEffect observed;
    observed.component = EffectIdentity(component);
    observed.particle = EffectIdentity(asset);
    effect.instance = captured.next();
    observed.details = std::make_shared<const CharacterEffect>(std::move(effect));
    captured.active[captured.count++] = std::move(observed);
}

/// Observes real local Cascade components, never the separate remote proxy actors.
void collect_effects(UObject* root, UObject* anchor, UObject* exclude, EffectAnchor kind,
                     const EffectCapture& previous, EffectCapture& captured) {
    auto* component_type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystemComponent"));
    auto* asset_type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystem"));
    if (!usable(root) || !usable(anchor) || !usable(component_type) || !usable(asset_type)) {
        return;
    }
    /// A fixed traversal bound covers stock hand/body attachments without a world scan.
    struct Node { UObject* component{}; FName socket{}; unsigned depth{}; };
    std::array<Node, 64> nodes{};
    nodes[0] = {root, {}, 0};
    std::size_t count = 1;
    for (std::size_t index = 0; index < count; ++index) {
        const auto node = nodes[index];
        if (node.depth < 6) {
            if (const auto* children = effect_children(node.component)) {
                auto* data = static_cast<UObject* const*>(children->GetData());
                for (int entry = 0; entry < children->Num() && count < nodes.size(); ++entry) {
                    auto* child = data[entry];
                    if (child == exclude || !usable(child) || object_field(child, L"AttachParent") != node.component) {
                        continue;
                    }
                    auto socket = node.socket;
                    if (node.component == anchor) {
                        socket = animation_field<FName>({child->GetClassPrivate(), child}, L"AttachSocketName", L"NameProperty").value_or(FName{});
                    }
                    nodes[count++] = {child, socket, node.depth + 1};
                }
            }
        }
        collect_particle(node.component, anchor, node.socket, kind, component_type, asset_type, previous, captured);
    }
}

/// Presents read-only peer health in separate instances of the stock companion gauge.
class PeerHealthHud {
    /// Stores the last value sent to one owned widget and a fallback for unassigned weak serials.
    struct Row {
        PeerId peer{};
        PlayerHealth health{};
        std::shared_ptr<const std::wstring> display_name; // Last Steam label shown in the gauge.
        EffectIdentity identity;
        std::wstring path;
        float top_gap{-1};
    };

    // The game animates NPCHPGaugePanel inside each widget. Collapse only the outer
    // row of a borrowed supporter, leaving health, resurrection and AI untouched.
    struct HiddenSlot {
        FWeakObjectPtr widget;
        std::uint8_t previous{};

        void update(UObject* child, bool hide) {
            auto* old = widget.Get();
            if (old && (!hide || child != old)) {
                if (usable(old) && PauseMultiplayerMenu::visibility_of(old) == 1)
                    PauseMultiplayerMenu::visibility(old, previous);
                widget = FWeakObjectPtr{};
            }
            if (!child || !hide) return;
            const auto mode = PauseMultiplayerMenu::visibility_of(child);
            if (!mode || *mode == 1) return;
            widget = child;
            previous = *mode;
            if (widget.Get() == child) PauseMultiplayerMenu::visibility(child, 1);
        }
    };
    std::array<HiddenSlot, 2 * MaxStockCompanions - 1> hidden_slots_{};
    static bool borrowed_seats(AActor* player, std::array<bool, MaxStockCompanions>& seats);

    std::optional<bool> own_gauges(AActor* player, UObject* panel) {
        std::array<bool, MaxStockCompanions> borrowed{};
        if (!borrowed_seats(player, borrowed)) return {};
        auto* gauge_class = find(GaugeClass);
        bool preceding{};
        for (int i = 0; i < static_cast<int>(borrowed.size()); ++i) {
            auto* gauge = menu_ui::child_at(panel, 2 * i);
            if (!gauge || gauge->GetClassPrivate() != gauge_class) continue;
            hidden_slots_[2*i].update(gauge, borrowed[i]);
            const bool visible = !borrowed[i] && stock_menu_flag(gauge, L"bIsExistence");
            if (i) {
                auto* gap = menu_ui::child_at(panel, 2*i - 1);
                if (menu_ui::is_a(gap, L"/Script/UMG.Spacer"))
                    hidden_slots_[2*i - 1].update(gap, !visible || !preceding);
            }
            preceding |= visible;
        }
        return preceding;
    }

    static constexpr auto GaugeClass =
        L"/Game/MadeInAbyss/UI/HUD/WBP_NPCHPGauge.WBP_NPCHPGauge_C";

    /// Checks the Blueprint function and the object that owns its parameter frame.
    static UFunction* gauge_event(UObject* gauge, const wchar_t* path, unsigned count, std::size_t capacity) {
        auto* object = find(path);
        if (!usable(gauge) || !usable(object) || !object->IsA<UFunction>()) {
            return nullptr;
        }
        auto* event = static_cast<UFunction*>(object);
        return event->GetOuterPrivate() == gauge->GetClassPrivate() && event->HasAnyFunctionFlags(FUNC_BlueprintEvent) &&
               !event->HasAnyFunctionFlags(FUNC_Static) && event->GetNumParms() == count &&
               event->GetParmsSize() <= capacity ? event : nullptr;
    }

    /// Gets the original VerticalBox without touching the stock array of four gauges.
    static UObject* panel_for(UObject* controller) {
        auto* hud = object_field(controller, L"WBP_HUDLayout");
        auto* base_gauge = object_field(hud, L"WBP_NPCHPGauge0");
        if (!base_gauge || base_gauge->GetClassPrivate() != find(GaugeClass)) return nullptr;
        auto* panel_type = static_cast<UClass*>(find(L"/Script/UMG.VerticalBox"));
        if (!usable(panel_type)) return nullptr;
        auto* panel = animation_object(base_gauge, L"/Script/UMG.Widget:GetParent");
        return panel && panel->IsA(panel_type) ? panel : nullptr;
    }

    /// Creates the same widget class the game uses, owned by the local player.
    static UObject* create_gauge(UObject* controller) {
        auto* make = function(L"/Script/UMG.WidgetBlueprintLibrary:Create", 4, 32, true);
        auto* library = find(L"/Script/UMG.Default__WidgetBlueprintLibrary");
        auto* gauge_type = find(GaugeClass);
        if (!make || !usable(library) || !usable(gauge_type) || !gauge_type->IsA<UClass>() ||
            !library->HasAnyFlags(RF_ClassDefaultObject) || make->GetOuterPrivate() != library->GetClassPrivate()) {
            return nullptr;
        }
        const auto size = make->GetParmsSize(); // Blueprint's reflected CreateWidget parameters.
        auto* context = scalar(make, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
        auto* type = scalar(make, L"WidgetType", L"ClassProperty", sizeof(UObject*), size);
        auto* owner = scalar(make, L"OwningPlayer", L"ObjectProperty", sizeof(UObject*), size);
        auto* result = scalar(make, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        if (!context || !type || !owner || !result) {
            return nullptr;
        }
        alignas(16) std::array<std::byte, 32> frame{};
        *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = controller;
        *type->ContainerPtrToValuePtr<UObject*>(frame.data()) = gauge_type;
        *owner->ContainerPtrToValuePtr<UObject*>(frame.data()) = controller;
        library->ProcessEvent(make, frame.data());
        auto* gauge = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        return usable(gauge) && gauge->GetClassPrivate() == gauge_type ? gauge : nullptr;
    }

    /// Appends an owned gauge after the game-managed rows.
    static bool append(UObject* panel, UObject* gauge) {
        auto* add = function(L"/Script/UMG.VerticalBox:AddChildToVerticalBox", 2, 16);
        auto* child = add ? scalar(add, L"Content", L"ObjectProperty", sizeof(UObject*), add->GetParmsSize()) : nullptr;
        auto* result = add ? scalar(add, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), add->GetParmsSize()) : nullptr;
        if (!child || !result) {
            return false;
        }
        alignas(16) std::array<std::byte, 16> frame{};
        *child->ContainerPtrToValuePtr<UObject*>(frame.data()) = gauge;
        panel->ProcessEvent(add, frame.data());
        auto* slot = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        return usable(slot) &&
            menu_ui::set(slot, L"/Script/UMG.VerticalBoxSlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                         L"ByteProperty", std::uint8_t{1}) &&
            menu_ui::set(slot, L"/Script/UMG.VerticalBoxSlot:SetVerticalAlignment", L"InVerticalAlignment",
                         L"ByteProperty", std::uint8_t{1});
    }

    /// Initializes the stock gauge with a stable Steam identity and the current health.
    static bool initialize(UObject* gauge, const PeerHealth& peer) {
        auto* event = gauge_event(gauge,
            L"/Game/MadeInAbyss/UI/HUD/WBP_NPCHPGauge.WBP_NPCHPGauge_C:InitializeParameters", 4, 48);
        auto* convert = function(L"/Script/Engine.KismetTextLibrary:Conv_StringToText", 2, 48, true);
        auto* library = find(L"/Script/Engine.Default__KismetTextLibrary");
        if (!event || !convert || !usable(library) || !library->HasAnyFlags(RF_ClassDefaultObject) ||
            convert->GetOuterPrivate() != library->GetClassPrivate()) {
            return false;
        }
        const auto size = event->GetParmsSize(); // Includes a nontrivial FText input.
        auto* name = text_parameter(event, L"Name");
        auto* max = scalar(event, L"MaxHealth", L"FloatProperty", sizeof(float), size);
        auto* health = scalar(event, L"Health", L"FloatProperty", sizeof(float), size);
        auto* job = scalar(event, L"JobIcon", L"IntProperty", sizeof(std::int32_t), size);
        auto* input = scalar(convert, L"InString", L"StrProperty", sizeof(FString), convert->GetParmsSize());
        auto* text = text_parameter(convert, L"ReturnValue");
        if (!name || !max || !health || !job || !input || !text) {
            return false;
        }
        auto label = peer.display_name ? *peer.display_name : std::wstring(L"Steam player");
        if (peer.health.current <= 0) label += L" (Dead)";
        const FString display{label.c_str()};
        alignas(16) std::array<std::byte, 48> conversion{};
        alignas(16) std::array<std::byte, 48> frame{};
        input->InitializeValue_InContainer(conversion.data());
        text->InitializeValue_InContainer(conversion.data());
        input->CopyCompleteValue(input->ContainerPtrToValuePtr<void>(conversion.data()), &display);
        library->ProcessEvent(convert, conversion.data());
        name->InitializeValue_InContainer(frame.data());
        name->CopyCompleteValue(name->ContainerPtrToValuePtr<void>(frame.data()),
                                text->ContainerPtrToValuePtr<void>(conversion.data()));
        *max->ContainerPtrToValuePtr<float>(frame.data()) = peer.health.maximum;
        *health->ContainerPtrToValuePtr<float>(frame.data()) = peer.health.current;
        *job->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = 0; // No companion job is assigned.
        gauge->ProcessEvent(event, frame.data());
        name->DestroyValue_InContainer(frame.data());
        text->DestroyValue_InContainer(conversion.data());
        input->DestroyValue_InContainer(conversion.data());
        return true;
    }

    /// Updates the gauge's scale on a maximum change and animates normal health changes.
    static bool update(UObject* gauge, PlayerHealth previous, PlayerHealth health) {
        const bool rescale = previous.maximum != health.maximum;
        auto* event = gauge_event(gauge, rescale ?
            L"/Game/MadeInAbyss/UI/HUD/WBP_NPCHPGauge.WBP_NPCHPGauge_C:UpdateHealth" :
            L"/Game/MadeInAbyss/UI/HUD/WBP_NPCHPGauge.WBP_NPCHPGauge_C:SetHealth", 2, 16);
        if (!event) {
            return false;
        }
        const auto size = event->GetParmsSize();
        auto* value = scalar(event, L"Health", L"FloatProperty", sizeof(float), size);
        auto* option = rescale ? scalar(event, L"MaxHealth", L"FloatProperty", sizeof(float), size) :
                                 scalar(event, L"IsAnimation", L"BoolProperty", 1, size);
        if (!value || !option) {
            return false;
        }
        alignas(16) std::array<std::byte, 16> frame{};
        *value->ContainerPtrToValuePtr<float>(frame.data()) = health.current;
        if (rescale) {
            *option->ContainerPtrToValuePtr<float>(frame.data()) = health.maximum;
        } else {
            static_cast<FBoolProperty*>(option)->SetPropertyValueInContainer(frame.data(), true);
        }
        gauge->ProcessEvent(event, frame.data());
        return true;
    }

    /// Resolves only a widget this class created, even after a HUD is replaced.
    static UObject* widget(const Row& row) {
        auto* object = row.identity.serial_backed ? row.identity.weak.Get() : find(row.path.c_str());
        return usable(object) && row.identity.matches(object) ? object : nullptr;
    }

    /// Removes one owned child without changing the stock panel or its spacers.
    static void remove(UObject* gauge) {
        auto* detach = function(L"/Script/UMG.Widget:RemoveFromParent", 0, 8);
        if (usable(gauge) && detach) {
            gauge->ProcessEvent(detach, nullptr);
        }
    }

public:
    /// Reads the native death state independently of whether a pawn is still possessed.
    static std::optional<bool> dead(AActor* player) {
        auto* query = function(L"/Script/MadeInAbyss.MIACharacterBase:GetIsDead", 1, 8);
        auto* result = query ? scalar(query, L"ReturnValue", L"BoolProperty", 1, query->GetParmsSize()) : nullptr;
        if (!result || !usable(player) || !player->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return std::nullopt;
        alignas(8) std::array<std::byte, 8> frame{};
        player->ProcessEvent(query, frame.data());
        return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    static bool living(AActor* player) { return dead(player) == false; }

    /// Reconciles the display with the latest authenticated peer health on the game thread.
    void sync(AActor* player, const std::vector<PeerHealth>& peers, ULONGLONG now, unsigned loans) {
        if (peers.empty() && !loans) {
            if (!rows_.empty() || panel_.address) clear();
            return;
        }
        if (loans == loans_ && now < next_update_) return;
        next_update_ = now + 125;
        if (!living(player)) {
            clear();
            return;
        }
        auto* controller = object_field(player, L"Controller");
        auto* panel = panel_for(controller);
        if (!panel || !panel_.matches(panel)) {
            clear();
            if (!panel) {
                next_update_ = now + 500;
                return;
            }
            panel_ = EffectIdentity(panel);
            next_update_ = now + 125;
        }
        // A rebuilding native Party is not an empty Party. Keep the previous
        // visibility and padding until the new slots can be verified.
        const auto stock = own_gauges(player, panel);
        if (!stock) return;
        loans_ = loans;
        bool preceding = *stock;
        std::erase_if(rows_, [&](const Row& row) {
            auto* gauge = widget(row);
            if (!gauge) {
                return true;
            }
            if (std::ranges::find(peers, row.peer, &PeerHealth::peer) != peers.end()) {
                return false;
            }
            remove(gauge);
            return true;
        });
        for (const auto& peer : peers) {
            auto row = std::ranges::find(rows_, peer.peer, &Row::peer);
            if (row != rows_.end()) {
                /// Steam can supply the name shortly after the health row first appears.
                const bool renamed = peer.display_name &&
                    (!row->display_name || *row->display_name != *peer.display_name);
                if (renamed || (row->health.current <= 0) != (peer.health.current <= 0)) {
                    if (initialize(widget(*row), peer)) {
                        row->display_name = peer.display_name;
                        row->health = peer.health;
                    }
                } else if (!(row->health == peer.health) && update(widget(*row), row->health, peer.health)) {
                    row->health = peer.health;
                }
            } else if (rows_.size() < MaxGuests && now >= next_create_) {
                auto* gauge = create_gauge(controller);
                if (gauge && append(panel, gauge) && initialize(gauge, peer)) {
                    rows_.push_back({peer.peer, peer.health, peer.display_name, EffectIdentity(gauge), gauge->GetPathName()});
                } else {
                    remove(gauge);
                    next_create_ = now + 1000;
                }
            }
        }
        // WBP_HUDLayout.NPC_GaugePanel has a 10-unit spacer between consecutive
        // gauges. Use equivalent slot padding so removal cannot strand a spacer.
        for (auto& row : rows_) {
            const auto gap = preceding ? 10.f : 0.f;
            if (row.top_gap != gap &&
                menu_ui::set(object_field(widget(row), L"Slot"), L"/Script/UMG.VerticalBoxSlot:SetPadding",
                             L"InPadding", L"StructProperty", std::array<float,4>{0, gap, 0, 0}))
                row.top_gap = gap;
            preceding = true;
        }
    }

    /// Detaches our gauges on leave, level travel, or HUD replacement.
    void clear() {
        for (auto& child : hidden_slots_) child.update(nullptr, false);
        for (const auto& row : rows_) {
            remove(widget(row));
        }
        rows_.clear();
        panel_ = EffectIdentity{};
        loans_ = 0;
        next_update_ = 0;
        next_create_ = 0;
    }

private:
    EffectIdentity panel_; // Detects replacement of the owning HUD.
    unsigned loans_{};
    std::vector<Row> rows_; // Preserves order as health changes.
    ULONGLONG next_update_{}; // Bounds retry and lookup work between samples.
    ULONGLONG next_create_{}; // Prevents recreating widgets repeatedly if binding fails.
};

/// Reads one native scalar from the initialized local player or status object.
std::optional<float> native_float(UObject* object, const wchar_t* path) {
    auto* query = function(path, 1, 8);
    auto* result = query ? scalar(query, L"ReturnValue", L"FloatProperty", sizeof(float), query->GetParmsSize()) : nullptr;
    if (!usable(object) || !result || !object->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) {
        return std::nullopt;
    }
    alignas(16) std::array<std::byte, 8> frame{};
    object->ProcessEvent(query, frame.data());
    const float value = *result->ContainerPtrToValuePtr<float>(frame.data());
    return std::isfinite(value) ? std::optional<float>(value) : std::nullopt;
}

/// The stock status manager owns the live gauges rather than the HUD widgets.
UObject* status_manager(AActor* actor) {
    auto* status = object_field(actor, L"StatusManager");
    auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIACharacterStatus"));
    return status && usable(type) && status->IsA(type) ? status : nullptr;
}

/// Stock secondary gauge identifiers accepted by the reflected status API.
enum class SubGauge : std::uint8_t { satiety = 0, stamina = 1 }; ///< SDK ECharaStatusKind.

/// Checks the stock one-byte reflected gauge selector.
FProperty* gauge_kind(UFunction* call) {
    if (!call) return nullptr;
    auto* field = scalar(call, L"InKind", L"EnumProperty", 1, call->GetParmsSize());
    return field ? field : scalar(call, L"InKind", L"ByteProperty", 1, call->GetParmsSize());
}

/// Uses the game's current gauge value, including changes made by native gameplay.
std::optional<float> read_gauge(UObject* status, SubGauge kind) {
    auto* query = function(L"/Script/MadeInAbyss.MIACharacterStatus:GetSubGaugeValue", 2, 16);
    auto* selector = gauge_kind(query);
    auto* result = query ? scalar(query, L"ReturnValue", L"FloatProperty", sizeof(float), query->GetParmsSize()) : nullptr;
    if (!status || !selector || !result) return std::nullopt;
    alignas(16) std::array<std::byte, 16> frame{};
    *selector->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = static_cast<std::uint8_t>(kind);
    status->ProcessEvent(query, frame.data());
    const float value = *result->ContainerPtrToValuePtr<float>(frame.data());
    return std::isfinite(value) ? std::optional<float>(value) : std::nullopt;
}

/// Samples all three checkpoint gauges from the same living pawn.
std::optional<PlayerVitals> read_vitals(UObject* status, float health) {
    const auto satiety = read_gauge(status, SubGauge::satiety);
    const auto stamina = read_gauge(status, SubGauge::stamina);
    if (!satiety || !stamina || !valid_player_vitals({health, *satiety, *stamina})) {
        return std::nullopt;
    }
    return PlayerVitals{health, *satiety, *stamina};
}

/// Refreshes only the local stock health display after the status object changes.
void refresh_player_health_gauge(AActor* actor, float current) {
    auto* hud = object_field(object_field(actor, L"Controller"), L"WBP_HUDLayout");
    auto* event = hud ? hud->GetFunctionByNameInChain(L"SetPlayerGauge") : nullptr;
    if (!event || event->GetNumParms() != 2 || event->GetParmsSize() > 16) return;
    auto* health = scalar(event, L"Health", L"FloatProperty", sizeof(float), event->GetParmsSize());
    auto* animate = scalar(event, L"bAnimation", L"BoolProperty", 1, event->GetParmsSize());
    if (!health || !animate) return;
    alignas(16) std::array<std::byte, 16> frame{};
    *health->ContainerPtrToValuePtr<float>(frame.data()) = current;
    static_cast<FBoolProperty*>(animate)->SetPropertyValueInContainer(frame.data(), false);
    hud->ProcessEvent(event, frame.data());
}

/// Updates just the stock life gauge through the SDK's native status method.
bool recover_life(UObject* status, float delta) {
    auto* call = function(L"/Script/MadeInAbyss.MIACharacterStatus:RecoveryLife", 1, 8);
    auto* amount = call ? scalar(call, L"deltaLife", L"FloatProperty", sizeof(float), call->GetParmsSize()) : nullptr;
    if (!status || !amount) return false;
    alignas(16) std::array<std::byte, 8> frame{};
    *amount->ContainerPtrToValuePtr<float>(frame.data()) = delta;
    status->ProcessEvent(call, frame.data());
    return true;
}

/// Applies signed deltas through the stock status functions on the restored local pawn.
bool restore_vitals(AActor* actor, UObject* status, PlayerVitals current, PlayerVitals saved, float maximum) {
    auto* gauge = function(L"/Script/MadeInAbyss.MIACharacterStatus:RecoverySubGauge", 2, 16);
    auto* selector = gauge_kind(gauge);
    auto* delta = gauge ? scalar(gauge, L"Value", L"FloatProperty", sizeof(float), gauge->GetParmsSize()) : nullptr;
    if (!valid_player_vitals(saved) || !selector || !delta) {
        return false;
    }
    saved.health = std::min(saved.health, maximum);
    saved.satiety = std::min(saved.satiety, 100.0f); // The stock status gauges clamp to 100.
    saved.stamina = std::min(saved.stamina, 100.0f);
    if (!recover_life(status, saved.health - current.health)) return false;
    const auto apply_gauge = [&](SubGauge kind, float change) {
        if (change == 0.0f) return;
        alignas(16) std::array<std::byte, 16> frame{};
        *selector->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = static_cast<std::uint8_t>(kind);
        *delta->ContainerPtrToValuePtr<float>(frame.data()) = change;
        status->ProcessEvent(gauge, frame.data());
    };
    apply_gauge(SubGauge::satiety, saved.satiety - current.satiety);
    apply_gauge(SubGauge::stamina, saved.stamina - current.stamina);
    const auto applied_health = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
    if (applied_health) refresh_player_health_gauge(actor, *applied_health);
    const auto matches = [](std::optional<float> current, float target) {
        return current && std::abs(*current - target) < 0.05f;
    };
    return matches(applied_health, saved.health) && matches(read_gauge(status, SubGauge::satiety), saved.satiety) &&
           matches(read_gauge(status, SubGauge::stamina), saved.stamina);
}

/// Stock AActor::GetWorld uses the level's OwningWorld, including for streamed pickup actors.
UWorld* pickup_world(AActor* actor) {
    return static_cast<UWorld*>(object_field(actor ? actor->GetLevel() : nullptr, L"OwningWorld"));
}

/// Streamed placements live in a sublevel package. Resolve their gameplay world through UObject.
UWorld* placement_world(AActor* site) {
    return static_cast<UObject*>(site)->GetWorld();
}

/// Visits actors of a stock class in the current world and releases the engine's output array.
template<class Visit>
bool for_each_stock_actor(AActor* player, UWorld* world, const wchar_t* class_path, Visit visit,
                          UWorld* (*world_of)(AActor*) = nullptr, const wchar_t* tag = nullptr) {
    auto* type = static_cast<UClass*>(find(class_path));
    auto* query = tag ? function(L"/Script/Engine.GameplayStatics:GetAllActorsOfClassWithTag", 4, 48, true)
                      : function(L"/Script/Engine.GameplayStatics:GetAllActorsOfClass", 3, 48, true);
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    if (!usable(type) || !usable(library) || !query || query->GetOuterPrivate() != library->GetClassPrivate()) {
        return false;
    }
    const auto size = query->GetParmsSize();
    auto* context = scalar(query, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
    auto* actor_class = scalar(query, L"ActorClass", L"ClassProperty", sizeof(UClass*), size);
    auto* out = scalar(query, L"OutActors", L"ArrayProperty", sizeof(FScriptArray), size);
    auto* inner = out ? static_cast<FArrayProperty*>(out)->GetInner() : nullptr;
    if (!context || !actor_class || !inner || inner->GetElementSize() != sizeof(UObject*) ||
        inner->GetClass().GetFName().ToString() != L"ObjectProperty") {
        return false;
    }
    alignas(16) std::array<std::byte, 48> frame{};
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = player;
    *actor_class->ContainerPtrToValuePtr<UClass*>(frame.data()) = type;
    if (tag) {
        auto* field = scalar(query, L"Tag", L"NameProperty", sizeof(FName), size);
        const FName key(tag, FNAME_Find);
        if (!field || key == FName{}) return false;
        *field->ContainerPtrToValuePtr<FName>(frame.data()) = key;
    }
    library->ProcessEvent(query, frame.data());
    auto release = [](FScriptArray* array) { array->Empty(0, sizeof(UObject*), alignof(UObject*)); };
    const std::unique_ptr<FScriptArray, decltype(release)> actors(out->ContainerPtrToValuePtr<FScriptArray>(frame.data()), release);
    auto* entries = static_cast<AActor**>(actors->GetData());
    for (int index = 0; entries && index < actors->Num(); ++index) {
        auto* actor = entries[index];
        if (usable(actor) && (world_of ? world_of(actor) : actor->GetWorld()) == world && actor->IsA(type)) {
            visit(actor);
        }
    }
    return true;
}

/// Visits live native enemies in the current world.
template<class Visit>
bool for_each_enemy(AActor* player, UWorld* world, Visit visit) {
    return for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIAEnemyBase", visit);
}

const StoryFight* combat_story(AActor* actor, UWorld* world);
bool verified_event_resident(AActor* enemy, UObject* spawner);
#include "enemy_damage.inc"
#include "shared_hit_feedback.inc"

/// Reports a vetted local duplicate from the guest's native reconciliation pass.
void notice_existing_guest_spawn(AActor* actor);
std::optional<bool> checkpoint_player_tag(AActor* actor, const wchar_t* name);

#include "guest_enemy_view.inc"
#include "guest_spawn_executor.inc"
#include "enemy_player_target.inc"
#include "enemy_player_death.inc"
#include "enemy_guest_target.inc"
#include "enemy_combat_targets.inc"
#include "guest_spawn_authority.inc"
#include "enemy_projectile_capture.inc"
#include "enemy_projectile_display.inc"
#include "encounter_effects.inc"
#include "bamboo_traps.inc"
/// Reads one stock database row with its exact native reflected lifetime.
template <class Read>
auto read_stock_row(const wchar_t* name, const wchar_t* type_path, std::int32_t id, Read read) -> decltype(read(AnimRow{})) {
    auto* library = find(L"/Script/MadeInAbyss.Default__MIADatabaseFunctionLibrary");
    auto* query = function(name, 2, 512, true);
    if (!usable(library) || !query || query->GetOuterPrivate() != library->GetClassPrivate()) return {};
    const auto size = query->GetParmsSize();
    auto* key = scalar(query, L"ID", L"IntProperty", sizeof(id), size);
    auto* result = query->GetPropertyByNameInChain(L"ReturnValue");
    auto* type = result && result->GetClass().GetFName().ToString() == L"StructProperty" ?
        static_cast<FStructProperty*>(result)->GetStruct().Get() : nullptr;
    if (!key || !usable(type) || type->GetPathName() != type_path || type->GetStructureSize() <= 0 ||
        scalar(query, L"ReturnValue", L"StructProperty", type->GetStructureSize(), size) != result) return {};
    alignas(16) std::array<std::byte, 512> frame{};
    *key->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = id;
    result->InitializeValue_InContainer(frame.data());
    const auto destroy = [result](void* params) { result->DestroyValue_InContainer(params); };
    const std::unique_ptr<void, decltype(destroy)> cleanup{frame.data(), destroy};
    library->ProcessEvent(query, frame.data());
    const AnimRow row{type, result->ContainerPtrToValuePtr<void>(frame.data())};
    return animation_field<std::int32_t>(row, L"ID", L"IntProperty") == id ? read(row) : decltype(read(row)){};
}

/// Resolve timed pickups and throw endpoints from one cached stock item-to-gimmick table.
std::wstring_view registered_device_class(std::int32_t item) {
    static std::unordered_map<std::int32_t, std::wstring> classes; // Copy class paths from the immutable stock table.
    static ULONGLONG next_lookup{};
    if (classes.empty()) {
        const auto now = game_time_ms();
        if (now < next_lookup) return {};
        next_lookup = now + 1000; // Retry a missing asset sparingly while the stock database starts.
        auto* object = find(L"/Game/MadeInAbyss/Core/Database/DT_GimmickItemBPInfo.DT_GimmickItemBPInfo");
        if (!usable(object) || object->GetClassPrivate()->GetPathName() != L"/Script/Engine.DataTable") return {};
        const auto* table = static_cast<UDataTable*>(object);
        auto* row_type = table->GetRowStruct().Get();
        if (!usable(row_type) || row_type->GetPathName() != L"/Script/MadeInAbyss.MIAGimmickItemBPInfo") return {};
        const auto width = row_type->GetStructureSize();
        auto* id = scalar(row_type, L"Id", L"IntProperty", sizeof(item), width);
        auto* blueprint = scalar(row_type, L"BP", L"SoftClassProperty", FSoftObjectPtr::StaticSize(), width);
        const auto& rows = table->GetRowMap();
        if (!id || !blueprint || rows.Num() <= 0 || rows.Num() > 256) return {};
        for (const auto& row : rows) {
            if (!row.Value) continue;
            const auto key = *id->ContainerPtrToValuePtr<std::int32_t>(row.Value);
            const auto& asset = blueprint->ContainerPtrToValuePtr<FSoftObjectPtr>(row.Value)->ToSoftObjectPath();
            if (key > 0 && row.Key.ToString() == L"ItemGimmickBP_" + std::to_wstring(key) && asset.IsAsset()) {
                classes.try_emplace(key, asset.GetAssetPathName().ToString());
            }
        }
    }
    const auto registered = classes.find(item);
    return registered != classes.end() ? std::wstring_view(registered->second) : std::wstring_view{};
}

#include "player_throw.inc"
#include "player_headlamp.inc"
#include "silkfang_trap.inc"

/// Computes a sphere-to-body test from the world's current stock component bounds.
float box_distance_squared(const ActorBox& box, const std::array<float, 3>& point) {
    float distance = 0.0f;
    for (std::size_t i = 0; i < point.size(); ++i) {
        const auto gap = std::max(0.0f, std::abs(point[i] - box.center[i]) - box.extent[i]);
        distance += gap * gap;
    }
    return distance;
}

struct StockMeleeSphere {
    UObject* item{};
    std::array<float, 3> center{};
    float radius{};
};

/// Group is a zero-based index on the component. The montage supplies a bitmask.
bool weapon_attack_shape(UObject* shape, std::uint8_t group) {
    auto* marker = find(L"/Script/MadeInAbyss.MIAAssetUD_AttackCollision");
    const auto* list = stock_array_view(shape, L"AssetUserData", L"ObjectProperty", sizeof(UObject*), 16);
    if (!usable(marker) || !list || list->Num() != 1) return false;
    auto* data = *static_cast<UObject* const*>(list->GetData());
    return usable(data) && data->GetClassPrivate() == marker &&
           animation_field<std::int32_t>({data->GetClassPrivate(), data}, L"Group", L"EnumProperty") == group;
}

UObject* stock_attack_sphere(UObject* item, std::uint8_t group) {
    if (group > 1) return nullptr;
    auto* sphere = object_field(item, group ? L"Sphere3_charge" : L"Sphere2_0");
    if (!group && !sphere) sphere = object_field(item, L"Sphere1");
    return sphere && sphere->GetOuterPrivate() == item && weapon_attack_shape(sphere, group) ? sphere : nullptr;
}

/// Only the local player's weapon runs the notify. The host's hidden weapon
/// lends the admitted component dimensions without playing another attack.
bool active_attack_shape(UObject* shape) {
    auto* fn = function(L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled", 1, 8);
    if (!usable(shape) || !fn || !shape->IsA(static_cast<UClass*>(fn->GetOuterPrivate()))) return false;
    auto* mode = scalar(fn, L"ReturnValue", L"ByteProperty", 1, fn->GetParmsSize());
    if (!mode) mode = scalar(fn, L"ReturnValue", L"EnumProperty", 1, fn->GetParmsSize());
    if (!mode) return false;
    alignas(8) std::array<std::byte, 8> frame{};
    shape->ProcessEvent(fn, frame.data());
    const auto enabled = *mode->ContainerPtrToValuePtr<std::uint8_t>(frame.data());
    return enabled == 1 || enabled == 3;
}

std::optional<float> stock_attack_radius(UObject* sphere) {
    const auto radius = native_float(sphere, L"/Script/Engine.SphereComponent:GetScaledSphereRadius");
    if (!radius || !(*radius > 0.f)) return std::nullopt;
    return std::min(*radius, 110.f); // Same upper bound on the viewer and host.
}

using MeleePoint = std::array<float, 3>;

MeleePoint rotate_melee(HeadRotation rotation, MeleePoint p) {
    const auto v = rotation * HeadRotation{p[0], p[1], p[2], 0} * rotation.inverse();
    return {v.x, v.y, v.z};
}

Pose sampled_mesh_pose(const ItemTransform& transform) {
    const auto& q = transform.Rotation;
    const auto& p = transform.Translation;
    const auto yaw = std::atan2(2 * (q.W * q.Z + q.X * q.Y), 1 - 2 * (q.Y * q.Y + q.Z * q.Z));
    return {p.X, p.Y, p.Z, yaw / DegreesToRadians};
}

/// The capsule sweeps its previous center to its current center at the CURRENT
/// orientation. Moving the old endpoints independently would add a spurious arc.
struct PickAxis { MeleePoint center, half; };
std::optional<PickAxis> pick_attack_axis(const StockMeleeSphere& swing) {
    auto* capsule = object_field(swing.item, L"Capsule2_0");
    if (!capsule || capsule->GetOuterPrivate() != swing.item || !weapon_attack_shape(capsule, 0) ||
        !active_attack_shape(capsule)) return {};
    const auto radius = native_float(capsule, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleRadius");
    const auto half = native_float(capsule, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
    ItemTransform pose{};
    if (!radius || !half || !(std::abs(*radius - swing.radius) < .01f && *half >= *radius) ||
        !item_world_transform(capsule, {}, pose)) return {};
    const auto axis = rotate_melee(head_rotation(pose), {0, 0, *half - *radius});
    const auto& p = pose.Translation;
    return PickAxis{{p.X, p.Y, p.Z}, axis};
}

/// Query actual damage volumes. Inbyo and Tidal-freezer have ordinary
/// mesh-profile primitives on bones without a weak tag or even PhyCols.
struct MeleeSurfaces {
    UClass* primitive{static_cast<UClass*>(find(L"/Script/Engine.PrimitiveComponent"))};
    UFunction* collision{function(L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled", 1, 8)};
    UFunction* object{function(L"/Script/Engine.PrimitiveComponent:GetCollisionObjectType", 1, 8)};
    FProperty *mode{}, *kind{};
    std::array<FName, 4> groups{FName(L"WeakPoint1", FNAME_Find), FName(L"WeakPoint2", FNAME_Find),
                                FName(L"WeakPoint3", FNAME_Find), FName(L"WeakPoint4", FNAME_Find)};

    MeleeSurfaces() {
        const auto byte = [this](UFunction* fn, const wchar_t* name) -> FProperty* {
            if (!fn || fn->GetOuterPrivate() != primitive) return nullptr;
            auto* field = scalar(fn, name, L"EnumProperty", 1, fn->GetParmsSize());
            return field ? field : scalar(fn, name, L"ByteProperty", 1, fn->GetParmsSize());
        };
        mode = byte(collision, L"ReturnValue");
        kind = byte(object, L"ReturnValue");
    }

    bool query_enabled(UObject* part) const {
        if (!mode || !kind) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        part->ProcessEvent(collision, frame.data());
        const auto enabled = *mode->ContainerPtrToValuePtr<std::uint8_t>(frame.data());
        if (enabled != 1 && enabled != 3) return false;
        // The retail weapon sweeps object types. A trace response to a different
        // channel would reject real contacts returned by that very same sweep.
        constexpr std::uint8_t PhysicsBodyEnemy = 20; // ECC_GameTraceChannel7
        part->ProcessEvent(object, frame.data());
        return *kind->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) == PhysicsBodyEnemy;
    }

    static std::optional<ContactPose> pose(UObject* part, ULONGLONG now) {
        ItemTransform transform{};
        if (!item_world_transform(part, {}, transform)) return {};
        const auto& p = transform.Translation;
        const auto& s = transform.Scale3D;
        return ContactPose{{p.X,p.Y,p.Z}, head_rotation(transform), {s.X,s.Y,s.Z}, now};
    }

    /// Only a query-enabled primitive on this exact target can supply a hit.
    /// Revalidate the same component and group after native combo callbacks.
    std::optional<FName> group(AActor* enemy, UObject* part) const {
        if (!usable(primitive) || !usable(part) || !enemy->GetActorEnableCollision() ||
            part->GetOuterPrivate() != enemy || !part->IsA(primitive) || !query_enabled(part)) return {};
        // The actual struck primitive (including static convex bodies) owns the
        // weak tag. The game selects its multiplier from the spawner's status.
        auto* tags = stock_array_view(part, L"ComponentTags", L"NameProperty", sizeof(FName));
        if (!tags) return {};
        FName tag{};
        const auto* names = static_cast<const FName*>(tags->GetData());
        for (int i=0; i<tags->Num(); ++i) {
            if (names[i] == FName{}) continue;
            if (std::ranges::find(groups, names[i]) == groups.end()) continue;
            if (tag != FName{} && tag != names[i]) return {};
            tag = names[i];
        }
        return tag;
    }
};

/// The inert display actor has only its skeletal mesh. Copy the stock socket
/// shapes once, without creating a second gameplay actor or enabling overlaps.
struct MeleeVolume {
    FName socket{};
    HeadRotation rotation{};
    MeleePoint offset{}, extent{}, scale{};
    float radius{};
};

std::vector<MeleeVolume> melee_volumes(UObject* mesh, UObject* asset) {
    const auto path = item_name(asset->GetPathName());
    const auto family = stock_enemy_animation_family(path);
    if (!family.starts_with("/Game/MadeInAbyss/Enemies/")) return {};
    const auto name = "BP_" + std::string(family.substr(family.rfind('/') + 1)) + "Setting";
    // Derive this path from the resolved local asset. No network class is loaded.
    auto* type = load_typed_asset(std::string(family) + "/AI/" + name + "." + name + "_C",
                                  L"/Script/Engine.BlueprintGeneratedClass", L"BlueprintGeneratedClass");
    if (!type) return {};
    auto* meta = type->GetClassPrivate();
    auto* field = scalar(meta, L"SimpleConstructionScript", L"ObjectProperty", sizeof(UObject*), meta->GetPropertiesSize());
    auto* script = field ? *field->ContainerPtrToValuePtr<UObject*>(type) : nullptr;
    if (!usable(script) || script->GetOuterPrivate() != type) return {};
    const auto* nodes = stock_array_view(script, L"AllNodes", L"ObjectProperty", sizeof(UObject*), 128);
    if (!nodes || !nodes->Num()) return {};
    const auto* data = static_cast<UObject* const*>(nodes->GetData());
    const std::vector<UObject*> templates(data, data + nodes->Num());
    std::vector<MeleeVolume> volumes;
    for (auto* node : templates) {
        auto* part = object_field(node, L"ComponentTemplate");
        if (!part || part->GetOuterPrivate() != type) continue;
        const AnimRow entry{node->GetClassPrivate(), node};
        if (animation_field<FName>(entry, L"ParentComponentOrVariableName", L"NameProperty") !=
            FName(L"CharacterMesh0", FNAME_Find)) continue;
        const auto socket = animation_field<FName>(entry, L"AttachToName", L"NameProperty").value_or(FName{});
        if (socket == FName{}) continue;
        const AnimRow row{part->GetClassPrivate(), part};
        auto* body = row.type->GetPropertyByNameInChain(L"BodyInstance");
        if (!body || body->GetClass().GetFName().ToString() != L"StructProperty") continue;
        auto* info = static_cast<FStructProperty*>(body)->GetStruct().Get();
        if (!usable(info) || info->GetPathName() != L"/Script/Engine.BodyInstance" ||
            scalar(row.type, L"BodyInstance", L"StructProperty", info->GetStructureSize(), row.type->GetStructureSize()) != body) continue;
        const auto profile = animation_field<FName>({info, body->ContainerPtrToValuePtr<void>(part)},
                                                    L"CollisionProfileName", L"NameProperty");
        if (!profile || *profile == FName{} || (*profile != FName(L"MIA_EnemyMesh", FNAME_Find) &&
            *profile != FName(L"MIA_EnemyWeak", FNAME_Find) && *profile != FName(L"MIA_EnemyMeshBig", FNAME_Find))) continue;
        const auto offset = animation_field<MeleePoint>(row, L"RelativeLocation", L"StructProperty");
        const auto angles = animation_field<MeleePoint>(row, L"RelativeRotation", L"StructProperty");
        const auto scale = animation_field<MeleePoint>(row, L"RelativeScale3D", L"StructProperty");
        if (!offset || !angles || !scale || !has_item_socket(mesh, socket)) continue;
        const auto [pitch,yaw,roll] = *angles;
        const float p = pitch * DegreesToRadians * .5f, y = yaw * DegreesToRadians * .5f, r = roll * DegreesToRadians * .5f;
        const auto rotation = HeadRotation{0,0,std::sin(y),std::cos(y)} * HeadRotation{0,-std::sin(p),0,std::cos(p)} *
                              HeadRotation{-std::sin(r),0,0,std::cos(r)};
        MeleeVolume volume{socket, rotation, *offset, {}, *scale};
        const auto shape = row.type->GetPathName();
        if (shape == L"/Script/Engine.BoxComponent") {
            const auto bounds = animation_field<MeleePoint>(row, L"BoxExtent", L"StructProperty");
            if (!bounds || !std::ranges::all_of(*bounds, [](float v) { return v > 0.f; })) continue;
            volume.extent = *bounds;
        } else if (shape == L"/Script/Engine.CapsuleComponent") {
            const auto radius = animation_field<float>(row, L"CapsuleRadius", L"FloatProperty");
            const auto half = animation_field<float>(row, L"CapsuleHalfHeight", L"FloatProperty");
            if (!radius || !half || !(*half >= *radius && *radius > 0.f)) continue;
            volume.radius = *radius;
            volume.extent[2] = *half - *radius;
        } else if (shape == L"/Script/Engine.SphereComponent") {
            volume.radius = animation_field<float>(row, L"SphereRadius", L"FloatProperty").value_or(0.f);
            if (!(volume.radius > 0.f)) continue;
        } else continue;
        volumes.push_back(volume);
    }
    return volumes;
}

struct MeleeCast {
    MeleePoint from, to;
    float radius;
    std::uint8_t group;
};

/// Inside each interval between box planes, the squared distance to the
/// nearest face, edge or corner is quadratic. An axis segment is a capsule
/// core and a point is a sphere core. This also handles stationary overlaps.
std::optional<float> melee_entry(MeleePoint start, MeleePoint end, MeleePoint extent, float radius) {
    std::array<float, 8> cuts{0, 1};
    int count = 2;
    MeleePoint delta{};
    for (int i=0; i<3; ++i) {
        delta[i] = end[i]-start[i];
        if (delta[i] == 0.f) continue;
        for (const float plane : {-extent[i], extent[i]}) {
            const auto t = (plane-start[i])/delta[i];
            if (t > 0.f && t < 1.f) cuts[count++] = t;
        }
    }
    std::sort(cuts.begin(), cuts.begin()+count);
    for (int k=1; k<count; ++k) {
        const double lo = cuts[k-1], hi = cuts[k];
        if (lo == hi) continue;
        double a{}, b{}, c = -double(radius)*radius;
        for (int i=0; i<3; ++i) {
            const double mid = start[i]+delta[i]*(lo+hi)*.5;
            if (std::abs(mid) <= extent[i]) continue;
            const double gap = start[i]+delta[i]*lo-std::copysign(extent[i], mid);
            a += double(delta[i])*delta[i];
            b += gap*delta[i];
            c += gap*gap;
        }
        if (c <= 0) return static_cast<float>(lo);
        const double discriminant = b*b-a*c;
        if (b >= 0 || discriminant < 0) continue;
        const double entry = lo+c/(-b+std::sqrt(discriminant));
        if (entry <= hi) return static_cast<float>(entry);
    }
    return {};
}

/// Test independent body and weak shapes even after a mesh hit. They may be
/// earlier along the swing. Only the host's own sweep chooses the struck part.
void project_melee_volumes(UObject* mesh, const std::vector<MeleeVolume>& volumes,
                           std::span<const MeleeCast> casts, const auto& visit) {
    for (const auto& shape : volumes) {
        ItemTransform pose{};
        if (!item_world_transform(mesh, shape.socket, pose)) continue;
        const auto bone = head_rotation(pose);
        const auto rotation = bone * shape.rotation;
        const auto& s = pose.Scale3D;
        const auto& p = pose.Translation;
        const auto offset = rotate_melee(bone, {s.X*shape.offset[0], s.Y*shape.offset[1], s.Z*shape.offset[2]});
        const MeleePoint scale{std::abs(s.X*shape.scale[0]), std::abs(s.Y*shape.scale[1]), std::abs(s.Z*shape.scale[2])};
        const auto uniform = std::ranges::min(scale);
        if (!(uniform > 0.f && std::isfinite(uniform))) continue;
        MeleePoint extent{};
        for (int i=0; i<3; ++i) extent[i] = shape.extent[i] * (shape.radius > 0.f ? uniform : scale[i]);
        const auto local = [&](const MeleePoint& q) {
            return rotate_melee(rotation.inverse(), {q[0]-p.X-offset[0], q[1]-p.Y-offset[1], q[2]-p.Z-offset[2]});
        };
        for (const auto& cast : casts) {
            const auto a = local(cast.from), b = local(cast.to);
            const auto radius = shape.radius * uniform;
            const auto time = melee_entry(a, b, extent, cast.radius+radius);
            if (!time) continue;
            MeleePoint v{}, point{};
            for (int i=0; i<3; ++i) {
                const auto x = std::lerp(a[i], b[i], *time);
                v[i] = x - std::clamp(x, -extent[i], extent[i]);
                point[i] = std::lerp(cast.from[i], cast.to[i], *time);
            }
            const auto length = std::hypot(v[0], v[1], v[2]);
            const auto normal = rotate_melee(rotation, v);
            if (length > radius) for (int i=0; i<3; ++i) point[i] -= normal[i] * ((length-radius)/length);
            visit(cast, *time, point, normal);
        }
    }
}

/// Reads the same active weapon sphere the stock attack notify owns.
std::optional<StockMeleeSphere> stock_melee_sphere(AActor* player, bool enemy_contact = false, std::uint8_t group = 0) {
    auto* manager = holding_manager(player);
    auto* item = object_field(manager, L"CurrentHoldingItem");
    auto* melee = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAHoldingItem_MeleeWeaponBase"));
    if (!usable(item) || !usable(melee) || !item->IsA(melee) || object_field(item, L"Owner") != player ||
        !enemy_flag(item, L"bIsAttacking").value_or(false)) return std::nullopt;
    auto* sphere = enemy_contact ? stock_attack_sphere(item, group) : object_field(item, L"BoundingSphereComponent");
    if (enemy_contact && !active_attack_shape(sphere)) return std::nullopt;
    auto* sphere_class = static_cast<UClass*>(find(L"/Script/Engine.SphereComponent"));
    if (!usable(sphere) || !usable(sphere_class) || !sphere->IsA(sphere_class)) return std::nullopt;
    const auto radius = stock_attack_radius(sphere);
    std::array<float, 3> center{};
    if (!radius || *radius <= 0.0f || !components(sphere, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", center) ||
        !std::all_of(center.begin(), center.end(), [](float value) { return std::isfinite(value); })) return std::nullopt;
    return StockMeleeSphere{item, center, *radius};
}

// Keep the scene query result, including the bone as returned. Body setup
// response overrides are separate from whether UE exposes a shape to object sweeps.
/// The host sweeps PhysicsBodyEnemy. The guest also queries Pawn because its
/// inert display meshes use that object type. Both sides retain the exact hit
/// component, bone and time, including initial overlaps and zero-length sweeps.
void sweep_melee(AActor* observer, UObject* weapon, bool guest, const MeleePoint& a, const MeleePoint& b,
                 float radius, const auto& visit) {
    auto* lib = find(L"/Script/Engine.Default__KismetSystemLibrary");
    auto* query = function(L"/Script/Engine.KismetSystemLibrary:SphereTraceMultiForObjects", 14, 192, true);
    if (!query || !usable(lib) || query->GetOuterPrivate() != lib->GetClassPrivate()) return;
    const auto size = query->GetParmsSize();
    const auto field = [&](const wchar_t* name, const wchar_t* kind, std::size_t n) {
        return scalar(query, name, kind, n, size);
    };
    auto* context = field(L"WorldContextObject", L"ObjectProperty", sizeof(UObject*));
    auto* start = field(L"Start", L"StructProperty", sizeof(MeleePoint));
    auto* end = field(L"End", L"StructProperty", sizeof(MeleePoint));
    auto* extent = field(L"Radius", L"FloatProperty", sizeof(float));
    auto* types = field(L"ObjectTypes", L"ArrayProperty", sizeof(FScriptArray));
    auto* hits = field(L"OutHits", L"ArrayProperty", sizeof(FScriptArray));
    auto* ignored = field(L"ActorsToIgnore", L"ArrayProperty", sizeof(FScriptArray));
    auto* element = types ? static_cast<FArrayProperty*>(types)->GetInner() : nullptr;
    auto* actor = ignored ? static_cast<FArrayProperty*>(ignored)->GetInner() : nullptr;
    if (!context || !start || !end || !extent || !hits || !element || element->GetElementSize() != 1 ||
        element->GetClass().GetFName().ToString() != L"ByteProperty" || !actor || actor->GetElementSize() != sizeof(UObject*) ||
        actor->GetClass().GetFName().ToString() != L"ObjectProperty") return;
    alignas(16) std::array<std::byte,192> frame{};
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = observer;
    *start->ContainerPtrToValuePtr<MeleePoint>(frame.data()) = a;
    *end->ContainerPtrToValuePtr<MeleePoint>(frame.data()) = b;
    *extent->ContainerPtrToValuePtr<float>(frame.data()) = radius;
    const auto release = [](FScriptArray* array) { std::destroy_at(array); };
    const auto array = [&](FProperty* param) {
        return std::unique_ptr<FScriptArray, decltype(release)>{
            ::new (param->ContainerPtrToValuePtr<void*>(frame.data())) FScriptArray{}, release};
    };
    auto channels = array(types);
    auto output = array(hits);
    auto exclusions = array(ignored);
    exclusions->Add(weapon ? 2 : 1, sizeof(UObject*), alignof(UObject*));
    static_cast<UObject**>(exclusions->GetData())[0] = observer;
    if (weapon) static_cast<UObject**>(exclusions->GetData())[1] = weapon;
    // Six engine object channels, PhysicsBodyPlayer and CounterAttackCheck
    // precede PhysicsBodyEnemy. Object query indices differ from raw channels.
    constexpr std::uint8_t EnemyObjectIndex = 8, PawnObjectIndex = 2;
    channels->Add(guest ? 2 : 1, sizeof(std::uint8_t), alignof(std::uint8_t));
    static_cast<std::uint8_t*>(channels->GetData())[0] = EnemyObjectIndex;
    if (guest) static_cast<std::uint8_t*>(channels->GetData())[1] = PawnObjectIndex;
    lib->ProcessEvent(query, frame.data());
    const auto rows = animation_rows({query, frame.data()}, L"OutHits", L"/Script/Engine.HitResult", 256);
    for (int i=0; i<rows.count; ++i) {
        const auto row = rows.row(i);
        const auto owner = animation_field<FWeakObjectPtr>(row, L"Actor", L"WeakObjectProperty");
        const auto part = animation_field<FWeakObjectPtr>(row, L"Component", L"WeakObjectProperty");
        const auto time = animation_field<float>(row, L"Time", L"FloatProperty");
        const auto point = animation_field<MeleePoint>(row, L"ImpactPoint", L"StructProperty");
        const auto normal = animation_field<MeleePoint>(row, L"ImpactNormal", L"StructProperty");
        const auto bone = animation_field<FName>(row, L"BoneName", L"NameProperty");
        if (!owner || !part || !point || !normal || !bone || !time || !(*time >= 0 && *time <= 1)) continue;
        auto* target = static_cast<AActor*>(owner->Get());
        auto* component = part->Get();
        if (!usable(target) || !usable(component) || component->GetOuterPrivate() != target ||
            !std::ranges::all_of(*point, [](float f) { return std::isfinite(f); })) continue;
        auto* overlap = scalar(row.type, L"bStartPenetrating", L"BoolProperty", 1, row.type->GetStructureSize());
        const bool inside = overlap && static_cast<FBoolProperty*>(overlap)->GetPropertyValueInContainer(row.data);
        visit(target, StockHitPoint{*point, *normal, *bone, component}, *time, inside);
    }
}

// Kismet takes a trace query index. In this game IKTrace (ECC_GameTraceChannel1)
// follows the two built-in trace channels in UE's collision profile.
enum class StockTrace : std::uint8_t { visibility = 0, camera = 1, ik = 2 };

std::optional<bool> stock_line_hit(AActor* observer, const std::array<float, 3>& origin,
                                   const std::array<float, 3>& contact, StockTrace mode,
                                   std::span<AActor* const> exclusions, std::span<AActor* const> bystanders = {},
                                   bool* walkable = nullptr) {
    auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
    auto* query = function(L"/Script/Engine.KismetSystemLibrary:LineTraceSingle", 13, 512, true);
    if (!query || !usable(library) || query->GetOuterPrivate() != library->GetClassPrivate()) return {};
    const auto size = query->GetParmsSize();
    auto* context = scalar(query, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
    auto* start = scalar(query, L"Start", L"StructProperty", sizeof(origin), size);
    auto* end = scalar(query, L"End", L"StructProperty", sizeof(origin), size);
    auto* channel = scalar(query, L"TraceChannel", L"EnumProperty", 1, size);
    if (!channel) channel = scalar(query, L"TraceChannel", L"ByteProperty", 1, size);
    auto* complex = scalar(query, L"bTraceComplex", L"BoolProperty", 1, size);
    auto* ignored = scalar(query, L"ActorsToIgnore", L"ArrayProperty", sizeof(FScriptArray), size);
    auto* result = scalar(query, L"ReturnValue", L"BoolProperty", 1, size);
    auto* actor = ignored ? static_cast<FArrayProperty*>(ignored)->GetInner() : nullptr;
    if (!context || !start || !end || !channel || !complex || !result || !actor ||
        actor->GetElementSize() != sizeof(AActor*) || actor->GetClass().GetFName().ToString() != L"ObjectProperty") return {};

    alignas(16) std::array<std::byte, 512> frame{}; // Stock trace with zeroed draw settings.
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = observer;
    *start->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = origin;
    *end->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = contact;
    *channel->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = static_cast<std::uint8_t>(mode);
    static_cast<FBoolProperty*>(complex)->SetPropertyValueInContainer(frame.data(), mode == StockTrace::visibility);
    const auto destroy = [](FScriptArray* value) { std::destroy_at(value); };
    const std::unique_ptr<FScriptArray, decltype(destroy)> list{
        ::new (ignored->ContainerPtrToValuePtr<void*>(frame.data())) FScriptArray{}, destroy};
    const auto ignore = [&](AActor* excluded) {
        if (!usable(excluded) || excluded->GetWorld() != observer->GetWorld()) return;
        const int index = list->Add(1, sizeof(AActor*), alignof(AActor*));
        static_cast<AActor**>(list->GetData())[index] = excluded;
    };
    for (auto* excluded : exclusions) ignore(excluded);
    for (auto* bystander : bystanders) ignore(bystander);
    library->ProcessEvent(query, frame.data());
    const bool blocked = static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    if (walkable && blocked) {
        auto* hit = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
        auto* out = usable(hit) ? scalar(query, L"OutHit", L"StructProperty", hit->GetStructureSize(), size) : nullptr;
        auto* normal = out ? scalar(hit, L"ImpactNormal", L"StructProperty", sizeof(origin), hit->GetStructureSize()) : nullptr;
        if (normal && static_cast<FStructProperty*>(out)->GetStruct().Get() == hit) {
            const auto& n = *normal->ContainerPtrToValuePtr<std::array<float,3>>(out->ContainerPtrToValuePtr<void>(frame.data()));
            *walkable = n[2] >= 0.71f;
        }
    }
    return blocked;
}

/// Tests the retail Visibility channel between two world positions, ignoring only the named participants.
bool stock_visibility(AActor* observer, const std::array<float, 3>& origin, const std::array<float, 3>& contact,
                      std::span<AActor* const> exclusions, std::span<AActor* const> bystanders = {}, bool camera = false,
                      bool* walkable = nullptr) {
    return stock_line_hit(observer,origin,contact,camera ? StockTrace::camera : StockTrace::visibility,
                          exclusions,bystanders,walkable) == false;
}

/// Query the local animated physics bodies. No remote bone, position or distance is trusted.
std::optional<StockHitPoint> nearest_stock_body(UObject* mesh, const std::array<float, 3>& point, float reach) {
    auto* query = function(L"/Script/Engine.SkeletalMeshComponent:K2_GetClosestPointOnPhysicsAsset", 6, 64);
    if (!usable(mesh) || !query || !mesh->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return {};
    const auto size = query->GetParmsSize();
    auto* origin = scalar(query, L"WorldPosition", L"StructProperty", sizeof(point), size);
    auto* position = scalar(query, L"ClosestWorldPosition", L"StructProperty", sizeof(point), size);
    auto* bone = scalar(query, L"BoneName", L"NameProperty", sizeof(FName), size);
    auto* ok = scalar(query, L"ReturnValue", L"BoolProperty", 1, size);
    if (!origin || !position || !bone || !ok) return {};
    alignas(16) std::array<std::byte, 64> frame{};
    std::memcpy(origin->ContainerPtrToValuePtr<void>(frame.data()), point.data(), sizeof(point));
    mesh->ProcessEvent(query, frame.data());
    if (!static_cast<FBoolProperty*>(ok)->GetPropertyValueInContainer(frame.data())) return {};
    StockHitPoint hit;
    hit.bone = *bone->ContainerPtrToValuePtr<FName>(frame.data());
    hit.point = *position->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data());
    if (hit.bone == FName{}) return {};
    for (std::size_t axis = 0; axis < 3; ++axis) hit.normal[axis] = point[axis] - hit.point[axis];
    const auto distance = std::hypot(hit.normal[0], hit.normal[1], hit.normal[2]);
    if (!std::isfinite(distance) || distance > reach) return {};
    return hit;
}

/// Check melee reach before tracing from the authenticated attacker to the enemy.
bool reachable_enemy(AActor* host, AActor* proxy, AActor* enemy, Pose attacker, StockHitPoint& contact) {
    constexpr float Reach = 275.0f;
    const std::array<float, 3> origin{attacker.x, attacker.y, attacker.z};
    auto* mesh = object_field(enemy, L"Mesh");
    auto* asset = object_field(mesh, L"SkeletalMesh");
    if (!asset) return false;
    if (stock_body_melee_limit(item_name(asset->GetPathName()))) {
        // A trailing limb can be nearer to the player than the surface they struck.
        // Probe forward in that case, but measure every hit and sightline from the actual pawn.
        const auto yaw = attacker.yaw * DegreesToRadians;
        const float dx = std::cos(yaw), dy = std::sin(yaw);
        for (const float offset : {0.f, Reach * 0.5f, Reach * 0.75f}) {
            const std::array sample{origin[0] + offset * dx, origin[1] + offset * dy, origin[2]};
            const auto hit = nearest_stock_body(mesh, sample, Reach);
            if (!hit) continue;
            const float x = hit->point[0] - origin[0], y = hit->point[1] - origin[1], z = hit->point[2] - origin[2];
            const float distance = std::hypot(x, y);
            if (distance * distance + z * z > Reach * Reach ||
                (distance >= 20.f && x * dx + y * dy < -0.5f * distance) ||
                !stock_visibility(host, origin, hit->point, std::array{host, enemy, proxy})) continue;
            contact = *hit;
            contact.normal = {-x, -y, -z};
            return true;
        }
        return false;
    }
    const auto box = actor_box(enemy);
    if (!box || box_distance_squared(*box, origin) > Reach * Reach) return false;
    auto end = box->center;
    end[2] = std::clamp(origin[2], end[2] - box->extent[2], end[2] + box->extent[2]);
    return stock_visibility(host, origin, end, std::array{host, enemy, proxy});
}

constexpr std::string_view HammerbeakAnimationFamily = "/Game/MadeInAbyss/Enemies/1160Onituchibashi";

/// Read the final authored segment, including a child Blueprint's alternate death.
std::optional<ActionSample> death_terminal(UObject* mesh, UObject* montage, std::string_view mesh_path) {
    if (!usable(montage)) return std::nullopt;
    const auto length = animation_field<float>({montage->GetClassPrivate(), montage}, L"SequenceLength", L"FloatProperty");
    if (!length || !std::isfinite(*length) || *length <= 0.0f || *length > 600.0f) return std::nullopt;
    const auto sample = sample_montage(montage, std::max(0.0f, *length - 0.015f), 1.0f);
    const auto* skeleton = object_field(mesh, L"Skeleton");
    if (!sample || !skeleton || object_field(sample->sequence, L"Skeleton") != skeleton ||
        !stock_enemy_animation(mesh_path, item_name(sample->sequence->GetPathName()))) return std::nullopt;
    return sample;
}

/// For a late arrival the class comes from the local stock skin catalog, never the network.
UObject* stock_corpse_sequence(UObject* mesh, std::string_view path, std::uint16_t skin) {
    if (const auto* variant = enemy_materials::lookup(path, skin)) {
        auto* type = load_stock_class(variant->actor.data());
        auto* defaults = type ? type->GetClassDefaultObject().Get() : nullptr;
        if (const auto end = death_terminal(mesh, object_field(defaults, L"DeadAsset"), path)) return end->sequence;
    }
    const auto asset = stock_corpse_animation(path);
    if (asset.empty()) return nullptr;
    auto* clip = load_typed_asset(asset, L"/Script/Engine.AnimSequence", L"AnimSequence");
    auto* skeleton = object_field(mesh, L"Skeleton");
    return skeleton && object_field(clip, L"Skeleton") == skeleton ? clip : nullptr;
}

/// Matches the visible stock Silkfang package used by the shared encounter.
bool stock_silkfang_mesh(std::string_view mesh) {
    return mesh.starts_with("/Game/MadeInAbyss/Enemies/1070Gokouge/");
}

// Both a living retirement and a death can use TimeLineDeadFadeOut.
// Only the separate health/loot paths can establish a death.
std::int8_t living_fade(AActor* actor) {
    for (auto name : {L"TimeLineAppearedFadeOut", L"TimeLineDeadFadeOut", L"TimeLineAppearedFadeIn"}) {
        auto* timeline = object_field(actor, name);
        if (!timeline || timeline->GetOuterPrivate() != actor ||
            !native_bool(timeline, L"/Script/Engine.TimelineComponent:IsPlaying")) continue;
        const auto elapsed = native_float(timeline, L"/Script/Engine.TimelineComponent:GetPlaybackPosition");
        if (!elapsed || *elapsed < 0.f || *elapsed > 1.f ||
            native_float(timeline, L"/Script/Engine.TimelineComponent:GetTimelineLength") != 1.f) continue;
        const auto remaining = std::max(1, static_cast<int>(std::ceil((1.f - *elapsed) * 100.f)));
        return static_cast<std::int8_t>(std::wstring_view(name) == L"TimeLineAppearedFadeIn" ? remaining : -remaining);
    }
    return 0;
}

/// The stock disappearance timeline runs while HP and collision can still look alive.
/// Never export a retiring body as a fresh target on the other machines.
bool enemy_leaving_play(AActor* actor) {
    // OnActivityEnd uses the death fade even for a living, requeued resident.
    for (auto name : {L"TimeLineAppearedFadeOut", L"TimeLineDeadFadeOut"}) {
        auto* timeline = object_field(actor, name);
        if (timeline && timeline->GetOuterPrivate() == actor &&
            native_bool(timeline, L"/Script/Engine.TimelineComponent:IsPlaying")) return true;
    }
    return false;
}

/// Reads the native moth class because its skeletal mesh is shared by all three variants.
MothVariant capture_moth_variant(AActor* actor, std::string_view mesh) {
    if (mesh != StockMothMesh) return MothVariant::stock_1200;
    const auto type = actor->GetClassPrivate()->GetPathName();
    if (type == L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BP_1202Chou.BP_1202Chou_C") return MothVariant::strength_sucker;
    if (type == L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BP_1201Chou.BP_1201Chou_C") return MothVariant::stock_1201;
    return MothVariant::stock_1200;
}

/// Logs the shared ID when an audited encounter enters the native or visual roster.
void report_encounter(GameBridge::Log log, const char* action, std::string_view mesh, std::uint32_t id,
                      MothVariant moth = MothVariant::stock_1200) {
    if (!log) return;
    const char* species = moth == MothVariant::strength_sucker ? "Strength-sucker" : stock_silkfang_mesh(mesh) ? "Silkfang" :
        mesh == DeepOzenMesh ? "Deep Ozen" : mesh == StockCorpseWeeperMesh ? "Corpse-Weeper" :
        mesh == StockSplitjawMesh ? "Crimson Splitjaw" :
        mesh.starts_with("/Game/MadeInAbyss/Enemies/1180Fuchiitachi/") ? "Man-toyer" :
        mesh.starts_with("/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/") ? "Vine-stopper" : nullptr;
    if (!species) return;
    char line[96];
    std::snprintf(line, sizeof(line), "%s %s with shared enemy ID %u.", action, species, id);
    log(line);
}

#include "enemy_labels.inc"
#include "splitjaw_music.inc"
#include "enemy_materials.inc"
#include "enemy_vine_aim.inc"
#include "enemy_death_material.inc"

void set_camera_alpha(UObject* mesh, float value) {
    static const auto setter = ReplicaMaterial::parameter(L"/Script/Engine.MeshComponent:SetScalarParameterValueOnMaterials",
                                                         L"FloatProperty", sizeof(float), L"ParameterValue");
    static const FName alpha(L"EffectAlpha", FNAME_Add);
    if (setter.call && usable(mesh) && mesh->IsA(static_cast<UClass*>(setter.call->GetOuterPrivate())))
        ReplicaMaterial::set(mesh, setter, alpha, value);
}

/// Plays the stock body darkening and the host's one-second removal fade on the local clock.
class EnemyDeathAppearance {
    static constexpr ULONGLONG Duration = 1000; // Both stock enemy curves are one second.
    EnemyDeathMaterial material_; // Only this replica's material state.
    ULONGLONG dark_until_{}; // Starts when the host's dismantleable carcass appears.
    ULONGLONG fade_until_{}; // Set only by a verified native fade in the shared loot view.
    std::uint16_t fade_tail_{MaxCorpseFadeMs}; // A fillet retires partway through its stock one-second curve.

public:
    /// Keeps the current body until an already received fade finishes.
    bool fading(ULONGLONG now) const { return now < fade_until_; }
    /// A fading body no longer accepts movement or a living pose.
    bool fade_started() const { return fade_until_ != 0; }

    /// Applies the exact linear authored curves without replaying their gameplay events.
    void update(AActor* actor, ULONGLONG now, std::uint16_t remaining, bool darken, GameBridge::Log log,
                std::uint16_t tail = MaxCorpseFadeMs) {
        if (darken && !dark_until_) dark_until_ = now + Duration;
        if (remaining && !fade_until_) {
            fade_tail_ = tail;
            fade_until_ = now + std::min(remaining, tail);
        }
        const auto fraction = [now](ULONGLONG end) {
            return now < end ? static_cast<float>(end - now) / Duration : 0.0f;
        };
        const auto tint = dark_until_ ? std::lerp(0.3f, 1.0f, fraction(dark_until_)) : 1.0f;
        const auto alpha = fade_until_ ? 1.0f - static_cast<float>(fade_tail_) / Duration + fraction(fade_until_) : 1.0f;
        material_.apply(object_field(actor, L"SkeletalMeshComponent"), tint, alpha, log);
    }
};

#include "bird_attack_pose.inc"
#include "enemy_poison.inc"
#include "enemy_shake.inc"
#include "enemy_timed_effects.inc"

FWeakObjectPtr spawn_part(UWorld* world, UClass* type, UObject* body, Pose pose, const CosmeticPart& part,
                          UObject* mount = nullptr);

/// Change the component through Unreal so the render thread sees the new limit.
void set_draw_distance(UObject* body, float distance) {
    auto* call = function(L"/Script/Engine.PrimitiveComponent:SetCullDistance", 1, 8);
    if (!body || !call || !body->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return;
    auto* value = scalar(call, L"NewCullDistance", L"FloatProperty", sizeof(float), call->GetParmsSize());
    if (!value) return;
    float frame[2]{};
    *value->ContainerPtrToValuePtr<float>(frame) = distance;
    body->ProcessEvent(call, frame);
}

/// The native character also fades its materials at SignificanceDistance,
/// independently of Unreal's per-component distance. Only raise short limits
/// on shared objects. Never rewrite defaults, global scalability or spawn ranges.
class SharedViewDistance {
    struct Change {
        FWeakObjectPtr object;
        float original{}, applied{};
        bool character{};
    };
    float minimum_;
    float view_scale_{};
    std::vector<Change> changes_;

    static float* limit(UObject* object, bool character) {
        if (!usable(object)) return nullptr;
        auto* field = scalar(object, character ? L"SignificanceDistance" : L"LDMaxDrawDistance",
                             L"FloatProperty", sizeof(float), object->GetClassPrivate()->GetPropertiesSize());
        return field ? field->ContainerPtrToValuePtr<float>(object) : nullptr;
    }

    // UE4 multiplies CachedMaxDrawDistance by the player's scalability settings.
    // Native distance fading uses centimetres directly. Read the scale once per map.
    static float console_value(const wchar_t* key) {
        auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
        auto* get = function(L"/Script/Engine.KismetSystemLibrary:GetConsoleVariableFloatValue", 2, 32, true);
        if (!usable(library) || !get || get->GetOuterPrivate() != library->GetClassPrivate()) return 0.f;
        auto* name = scalar(get, L"VariableName", L"StrProperty", sizeof(FString), get->GetParmsSize());
        auto* result = scalar(get, L"ReturnValue", L"FloatProperty", sizeof(float), get->GetParmsSize());
        if (!name || !result) return 0.f;
        alignas(16) std::array<std::byte, 32> data{};
        const FString variable{key};
        name->InitializeValue_InContainer(data.data());
        name->CopyCompleteValue(name->ContainerPtrToValuePtr<void>(data.data()), &variable);
        library->ProcessEvent(get, data.data());
        name->DestroyValue_InContainer(data.data());
        return *result->ContainerPtrToValuePtr<float>(data.data());
    }

    void extend(UObject* object, bool character, float requested) {
        auto* distance = limit(object, character);
        if (!distance || !(*distance > 0.f && *distance < requested)) return; // Zero is unlimited.
        if (!character) {
            // Preserve a designer's separate cull-volume override.
            const auto cached = animation_field<float>({object->GetClassPrivate(), object},
                                                      L"CachedMaxDrawDistance", L"FloatProperty");
            if (!cached || *cached != *distance) return;
        }
        FWeakObjectPtr weak;
        weak = object;
        if (weak.Get() != object) return;
        if (changes_.size() >= changes_.capacity())
            std::erase_if(changes_, [](const Change& change) { return !change.object.Get(); });
        changes_.push_back({weak, *distance, requested, character});
        if (character) *distance = requested;
        else set_draw_distance(object, requested);
    }

public:
    explicit SharedViewDistance(float minimum) : minimum_(minimum) {}

    void enemy(AActor* actor) {
        auto* body = object_field(actor, L"Mesh");
        if (!body) return;
        extend(body, false, minimum_);
        if (!enemy_flag(actor, L"bUseSignificance").value_or(false)) return;
        if (!view_scale_) {
            float scale = console_value(L"r.ViewDistanceScale");
            if (console_value(L"r.ViewDistanceScale.ApplySecondaryScale") > 0.f)
                scale *= console_value(L"r.ViewDistanceScale.SecondaryScale");
            view_scale_ = std::isfinite(scale) ? std::clamp(scale, 1.f, 10.f) : 1.f;
        }
        const float draw = animation_field<float>({body->GetClassPrivate(), body},
                                                 L"CachedMaxDrawDistance", L"FloatProperty").value_or(0.f);
        if (draw > 0.f && draw <= MaxEnemyDrawDistance)
            extend(actor, true, std::min(draw * view_scale_, MaxEnemyDrawDistance));
    }

    void pickup(AActor* actor) {
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.MeshComponent"));
        if (!usable(type) || !usable(actor)) return;
        const auto parts = actor->K2_GetComponentsByClass(type);
        if (parts.Num() < 0 || parts.Num() > 32) return;
        for (auto* mesh : parts)
            if (usable(mesh) && mesh->GetOuterPrivate() == actor && mesh->IsA(type)) extend(mesh, false, minimum_);
    }

    void restore() {
        for (const auto& change : changes_) {
            auto* object = change.object.Get();
            auto* distance = limit(object, change.character);
            if (!distance || *distance != change.applied) continue; // A script may have changed it since.
            if (change.character) *distance = change.original;
            else set_draw_distance(object, change.original);
        }
        changes_.clear();
        view_scale_ = 0.f;
    }
};

#include "swimming_fish.inc"
#include "rope_raids.inc"

/// Reads and presents host-owned enemy state without constructing a gameplay enemy on guests.
class EnemyMirror {
    SwimmingFish swimmers_;
    /// The display mesh is either a live blocker, a projectile target, or a nonblocking pickup.
    enum class Collision { pawn, bird, carcass, shell };
    BirdAttackPoses bird_poses_; ///< Mesh lean is sampled by the existing bird movement stream.
    /// Preserve Unreal's world-space pitch and roll on non-upright creatures.
    static std::array<std::uint8_t, 2> flight_angles(const std::array<float, 3>& rotation) {
        const auto byte = [](float degrees) {
            return static_cast<std::uint8_t>(std::lround(std::remainder(degrees, 360.0f) * (256.0f / 360.0f)));
        };
        return {byte(rotation[0]), byte(rotation[2])};
    }
    /// Asks the stock class resolver once when an enemy gets a new host identity.
    static std::int32_t authored_enemy_id(AActor* actor) {
        auto* call = function(L"/Script/MadeInAbyss.MIAEnemyBase:SubclassToEnemyID", 2, 16, true);
        auto* defaults = find(L"/Script/MadeInAbyss.Default__MIAEnemyBase");
        if (!call || !usable(defaults) || call->GetOuterPrivate() != defaults->GetClassPrivate()) return 0;
        auto* input = scalar(call, L"SubClass", L"ClassProperty", sizeof(UClass*), call->GetParmsSize());
        auto* output = scalar(call, L"ReturnValue", L"IntProperty", sizeof(std::int32_t), call->GetParmsSize());
        if (!input || !output) return 0;
        alignas(16) std::array<std::byte, 16> frame{}; // Only the native class and integer result.
        *input->ContainerPtrToValuePtr<UClass*>(frame.data()) = actor->GetClassPrivate();
        defaults->ProcessEvent(call, frame.data());
        return *output->ContainerPtrToValuePtr<std::int32_t>(frame.data());
    }

    /// Keeps the host clip identity and uses the stock montage playhead only when a transition changes.
    struct AnimationSource {
        EffectIdentity montage; // Null identifies an ordinary locomotion loop.
        EffectIdentity clip; // Checked against the current stock sequence.
        std::shared_ptr<const ActionAnimation> descriptor; // The last reliable visual transition.
        std::uint32_t instance{}; // Distinguishes consecutive uses of one clip.
        float segment{}; // Montage segment offset.
        float elapsed{}; // Previous unwrapped montage phase.
    };
    /// Native enemy state retained while its display replica is active.
    struct Source {
        EffectIdentity actor; // Compared only against live actors returned by this world's query.
        FWeakObjectPtr live; // Safe access between world censuses.
        std::uint32_t id{}; // Host identity survives roster and pose changes.
        AnimationSource animation; // Stock visual state for this native enemy.
        ULONGLONG death_until{}; // Keeps the verified death pose in the roster after native cleanup.
        ULONGLONG clip_until{}, still_since{};
        Pose still_pose{};
        std::array<std::uint8_t, 2> still_angles{};
        std::shared_ptr<const EnemyPresentation> presentation; // Cached stock rendering, cues, and terminal animation.
        ULONGLONG next_presentation{}; // Rechecks authored assets on a slow census interval.
        ULONGLONG next_movement_check{};
        std::optional<EnemyMovement> movement;
        FWeakObjectPtr combat_mesh;
        std::uint8_t saved_tick_mode{};
        ULONGLONG last_contact_view{};
        void refresh_bones(UObject* mesh, ULONGLONG now) {
            if (auto* prior = combat_mesh.Get(); mesh && prior && prior != mesh)
                refresh_bones(nullptr, now);
            if (mesh) last_contact_view = now;
            auto* part = mesh ? mesh : combat_mesh.Get();
            if (!usable(part)) return;
            auto* field = scalar(part,L"VisibilityBasedAnimTickOption",L"EnumProperty",1,
                                 part->GetClassPrivate()->GetPropertiesSize());
            if (!field) return;
            auto& mode = *field->ContainerPtrToValuePtr<std::uint8_t>(part);
            constexpr std::uint8_t refresh = 0; // UE 4.25 AlwaysTickPoseAndRefreshBones
            if (!mesh) {
                if (mode == refresh) mode = saved_tick_mode;
                combat_mesh = FWeakObjectPtr{};
            } else if (mode != refresh && mode <= 3 && combat_mesh.Get() != mesh) {
                combat_mesh = mesh;
                if (combat_mesh.Get() == mesh) {
                    saved_tick_mode = mode;
                    mode = refresh;
                }
            }
        }
        FWeakObjectPtr last_spawner{}; // Guards the placement path cached at a living publication.
        const enemy_labels::RadialSite* transferred_site{}; // Local SDK placement, only after a lottery handoff.
        std::wstring last_placement, last_class;
        Pose last_origin{}; // Pawn origin at that census, separate from the displayed mesh transform.
        ULONGLONG last_living_at{};
        struct MeshSample { Pose pose; ULONGLONG time{}; };
        std::array<MeshSample, 5> melee_poses{}; // Cover the 150 ms contact window at 30 Hz.
        struct MovingPart {
            FWeakObjectPtr component;
            FName tag;
            std::array<ContactPose, 4> poses{};
        };
        std::vector<MovingPart> weak_parts;
        bool indexed_parts{};
        // Only index nearby combatants. Host identity, not a guest bone name,
        // selects the primitive. The largest stock set is seven separate boxes
        // or capsules. A larger custom set still uses the normal live sweep.
        void index_parts(AActor* actor, UObject* mesh) {
            if (indexed_parts || !mesh || !actor->GetActorEnableCollision()) return;
            indexed_parts = true;
            const MeleeSurfaces surfaces;
            if (!usable(surfaces.primitive)) return;
            const auto parts = actor->K2_GetComponentsByClass(surfaces.primitive);
            for (auto* part : parts) {
                if (!usable(part) || object_field(part,L"AttachParent") != mesh) continue;
                const auto group = surfaces.group(actor, part);
                if (!group || *group == FName{}) continue;
                if (weak_parts.size() >= 8) { weak_parts.clear(); return; }
                weak_parts.push_back({FWeakObjectPtr{part}, *group});
            }
        }
        void remember_mesh(Pose pose, ULONGLONG now) {
            // A live body can be eligible for contact without a Retry placement.
            if (leaving || death_until || !finite(pose)) {
                melee_poses = {};
                for (auto& part : weak_parts) part.poses = {};
                return;
            }
            if (now - melee_poses.front().time < 1000 / (EnemyPoseRate / 2)) return;
            std::move_backward(melee_poses.begin(),melee_poses.end()-1,melee_poses.end());
            melee_poses[0] = {pose, now};
            if (weak_parts.empty() || !last_contact_view || now - last_contact_view > 250) return;
            const MeleeSurfaces surfaces;
            for (auto& part : weak_parts) {
                auto* component = part.component.Get();
                const auto point = usable(component) && component->GetOuterPrivate() == live.Get() &&
                    surfaces.query_enabled(component) ? MeleeSurfaces::pose(component, now) : std::nullopt;
                auto& history = part.poses;
                if (!point) { history = {}; continue; }
                std::move_backward(history.begin(),history.end()-1,history.end());
                history[0] = *point;
            }
        }
        std::shared_ptr<const EnemySpawnAnchor> spawn_anchor; // Native origin and mesh basis sent once per stock placement.
        bool leaving{}; // A departing resident is display-only until the stock timeline ends.
        bool native_finisher{}; // Stock patrols with a local QTE sequence.
        float previous_hp{}; // A hit can land just outside the stock territory.
        ULONGLONG battle_until{};

        bool in_finisher(AActor* actor) const {
            return native_finisher && (!enemy_has_no_qte(actor) || enemy_flag(actor, L"bSpawnSequence").value_or(true));
        }
    };
    /// One sound cue already considered for the current enemy sequence.
    struct SoundMark {
        float at{}; // Authored sequence time.
        std::int32_t kind{}, id{}; // Selectors in the creature's stock sound cue.
    };
    /// Local presentation state associated with a single roster enemy.
    struct Replica {
        std::string mesh; // The checked stock mesh bound to this owned actor.
        FWeakObjectPtr actor;
        Pose pose{}; // The current visual pose.
        Pose target{}; // The most recent accepted host pose.
        PlayerHealth health{}; // Last applied authoritative health change.
        MothVariant moth_variant{}; // Material bound to this replica's stock mesh.
        std::uint8_t swim_scale{100};
        FWeakObjectPtr movement_blocker;
        Pose blocker_pose{};
        ULONGLONG next_blocker{};
        std::vector<MeleeVolume> volumes; // Stock hurt shapes missing from the display mesh.
        std::shared_ptr<const ActionAnimation> animation{}; // The authoritative descriptor currently presented.
        std::shared_ptr<const ActionAnimation> idle{}; // A local loop for gaps between owner clips.
        bool idle_checked{};
        MontagePlayback montage{}; // Paused native slot for visual crossfades.
        ActionPlayback playback{}; // Local phase clock and notify-free sequence fallback.
        VineAimDisplay vine_aim; // Authored plant aim layer on the inert mesh only.
        std::shared_ptr<const EnemyPresentation> presentation; // Received once per native asset change.
        EnemyPoisonDisplay poison; // Authored Blue/Red particles on this replica only.
        enemy_labels::Plate label;
        std::array<SoundMark, MaxEnemyClipCues> sound_marks{};
        std::vector<ActionParticle> bursts; // Only allocate storage for effects found on this clip.
        EnemyTimedEffects timed;
        EnemyNotifyTrack notifies;
        float burst_phase{-1.0f};
        std::size_t sound_count{};
        float sound_phase{-1.0f}; // Last phase considered for audio.
        std::shared_ptr<const ActionAnimation> corpse_animation; // Terminal pose if the death used multiple clips.
        bool corpse_checked{}; // Resolve the terminal clip once when ownership passes to loot.
        std::optional<CorpseSurface> corpse_surface;
        ULONGLONG landed_until{}; // Keep the inert body across the separate stock loot census.
        bool suspended_collision{}; ///< A waiting visual must not block movement without a living actor.
        enemy_materials::LivingFade living;
        EnemyDeathAppearance death_appearance; // Local rendering of stock corpse material curves.
        float pitch{}, roll{}; // Interpolated orientation of a flying Corpse-Weeper.
        FWeakObjectPtr story_face{}, story_weapon{}; // Display parts have no controller or combat notifies.
        FWeakObjectPtr shell{}; // Walkable stock Footing-slicer platform, attached to the animated spine.
    };

#include "enemy_retry.inc"

public:
    auto& retry_records() { return survivors_; }

    /// HP can reach zero before a failed QTE. Only the host's stock scenario dispatch seals a win.
    bool finish_challenge(UWorld* world, const StoryFight& fight, ULONGLONG now) {
        const auto row = std::ranges::find(captured_.enemies, fight.mesh, &EnemyVisual::mesh);
        if (row == captured_.enemies.end() || row->health.current <= 0) return false;
        const auto source = std::ranges::find(sources_, row->id, &Source::id);
        if (source == sources_.end() || story_resident(static_cast<AActor*>(source->live.Get()),world)!=&fight) return false;
        source->death_until = now + 2500; // Keep the terminal roster visible through the native sublevel unload.
        row->health.current = 0;
        row->animation.reset();
        return true;
    }

    std::int32_t sdk_map{-1}; // The map ID used by stock particle notifies.
    void update_bird_poses(UWorld* world, ULONGLONG now) { bird_poses_.tick(world, now); }

    /// Prioritizes loaded stock enemies by distance to the party. Unreal handles their render cutoff.
    EnemyView capture(AActor* player, UWorld* world, MapId map, Pose origin,
                      const std::vector<RemotePlayer>& observers, ULONGLONG now, bool delegated, GameBridge::Log log) {
        next_animation_sample_ = now + 50;
        /// Eligible native enemy selected during the current world census.
        struct Candidate {
            AActor* actor;
            float distance;
            UObject* mesh_asset;
            std::string mesh;
            Pose pose;
            PlayerHealth health;
            std::array<std::uint8_t, 2> angles;
            AActor* retry_spawner;
            Pose origin;
            std::int8_t fade;
        };
        EnemyView view{map, {}};
        view.enemies.reserve(MaxSharedEnemies);
        prepare_retry(world, map, now);
        report_pending_retry(now, log);
        if (captured_.map == map) {
            for (auto& previous : captured_.enemies) {
                const auto source = std::find_if(sources_.begin(), sources_.end(),
                    [&](const Source& entry) { return entry.id == previous.id; });
                if (source == sources_.end()) continue;
                if (story_fight(previous.mesh)) {
                    // Hold the last living row through QTE, where stock hides the boss and can restore HP.
                    auto* actor = static_cast<AActor*>(source->live.Get());
                    if (source->death_until > now || (!source->death_until && story_resident(actor, world) &&
                        (!enemy_has_no_qte(actor) || enemy_flag(actor, L"bHidden").value_or(true) ||
                         native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) <= 0)))
                        view.enemies.push_back(previous);
                    continue;
                }
                record_death(*source, previous, world, now);
                if (source->death_until > now) view.enemies.push_back(previous);
            }
        }
        const auto available = MaxSharedEnemies - view.enemies.size();
        std::vector<Candidate> nearest;
        nearest.reserve(available + 1);
        /// Keep tracked deaths through the visual clip, even after the original has been destroyed.
        std::erase_if(sources_, [world, now](Source& source) {
            auto* actor = static_cast<AActor*>(source.live.Get());
            const bool gone = !usable(actor) || actor->GetWorld() != world;
            if (gone) source.refresh_bones(nullptr,now);
            return source.death_until <= now && gone;
        });
        bool flight_blocked{};
        const bool enumerated = for_each_enemy(player, world, [&](AActor* actor) {
            // A local attacker outside the display budget still blocks its replacement.
            if (transferred_flights_ && other_flight(actor, world, flight_blocked)) return;
            if (!available) return;
            const auto pose = actor_pose(actor);
            const auto distance_from = [pose](const Pose& observer) {
                const float x = pose.x - observer.x, y = pose.y - observer.y, z = pose.z - observer.z;
                return x * x + y * y + z * z;
            };
            auto distance = distance_from(origin);
            for (const auto& peer : observers) {
                if (peer.map == map) {
                    distance = std::min(distance, distance_from(peer.pose));
                }
            }
            if (!std::isfinite(distance)) return;
            const auto* battle = delegated ? nullptr : combat_story(actor,world);
            if (battle) distance = -2; // Reserve the challenge slot even on a crowded map.
            if (nearest.size() == available && distance >= nearest.back().distance) {
                if (survivors_.empty()) return;
                const auto type = actor->GetClassPrivate()->GetPathName();
                if (std::ranges::none_of(survivors_, [&](const auto& saved) { return saved.enemy_class == type; })) return;
            }
            auto* retry_spawner = ordinary_enemy_spawner(actor, world);
            if (!retry_spawner && !battle) {
                auto* silkfang = silkfang_enemy_spawner(actor, world);
                if (!silkfang) return;
                if (enemy_has_no_qte(actor)) retry_spawner = silkfang;
            }
            // Only the parent may recreate a phantom. Never save it as a resident of the copied spawner.
            if (retry_spawner && wolf_phantom_id(actor)) retry_spawner = nullptr;
            auto* body = object_field(actor, L"Mesh");
            auto* asset = object_field(body, L"SkeletalMesh");
            auto mesh = asset ? item_name(asset->GetPathName()) : std::string{};
            if ((battle ? mesh != battle->mesh : (story_fight(mesh) || !stock_enemy_mesh(mesh))) ||
                enemy_flag(actor, L"bHidden").value_or(false) || !visible_part(body)) {
                return;
            }
            const auto health = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
            const auto maximum = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth");
            if (!health || !maximum || *health <= 0.0f || *maximum <= 0.0f) return;
            PlayerHealth observed{std::min(*health, *maximum), *maximum};
            const std::int8_t fade = battle ? 0 : living_fade(actor);
            if (fade < 0 && !live_enemy_id(actor)) return; // Don't introduce a retiring stranger.
            bool rebound{};
            if (!battle && fade >= 0 && !rebind_retry(player, actor, retry_spawner, world, pose, mesh, observed, rebound, log)) return;
            if (rebound) {
                distance = -1; // Publish the restored ID before newly discovered stock enemies.
                if (log) {
                    char line[112];
                    std::snprintf(line, sizeof(line), "Map owner recovered animal ID %u at %.1f / %.1f HP after %s.",
                                  live_enemy_id(actor), observed.current, observed.maximum, imported_retry_ ? "handoff" : "respawn");
                    log(line);
                }
            }
            std::array<float, 3> point{}, rotation{};
            if (!components(body, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point) ||
                !components(body, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", rotation)) {
                return;
            }
            const auto position = std::lower_bound(nearest.begin(), nearest.end(), distance,
                [](const Candidate& prior, float value) { return prior.distance < value; });
            const auto angles = flight_angles(rotation);
            nearest.insert(position, {actor, distance, asset, std::move(mesh),
                                      {point[0], point[1], point[2], rotation[1]}, observed, angles,
                                      retry_spawner, rebound ? actor_pose(actor) : pose, fade});
            if (nearest.size() > available) {
                nearest.pop_back();
            }
        });
        // A failed census during streaming is not an empty world.
        if (!enumerated && captured_.map == map) return captured_;
        const auto restored = std::count_if(nearest.begin(), nearest.end(),
            [](const Candidate& row) { return row.distance < 0; }); // Rebound residents and scripted encounters.
        // The native bite lasts 1.2 s. Keep the verified flight visible through the next census.
        constexpr std::array<std::uint32_t, 3> no_flights{};
        retain_pending_enemies(view, pending_retry_, survivors_, restored, now < retry_report_at_,
                               now + 4000 < retry_report_at_, now + 3000 < retry_report_at_ ? flight_claims_ : no_flights);
        if (nearest.size() > MaxSharedEnemies - view.enemies.size()) nearest.resize(MaxSharedEnemies - view.enemies.size());
        if (!enumerated) return captured_ = view;
        if (transferred_flights_ && !flight_blocked && !survivors_.empty() &&
            (awaiting_flight_census_ || (now >= next_retry_spawn_ && now < retry_report_at_))) {
            awaiting_flight_census_ = false;
            resume_flights(world);
        }
        retry_stock_spawn(world, now, origin, observers);
        for (auto& candidate : nearest) {
            const auto moth = capture_moth_variant(candidate.actor, candidate.mesh);
            auto source = std::find_if(sources_.begin(), sources_.end(),
                [&](const Source& source) { return source.actor.matches(candidate.actor); });
            if (source == sources_.end()) {
                const auto identity = enemy_identity(candidate.actor);
                if (identity.Get() != candidate.actor) {
                    continue;
                }
                do {
                    if (++next_id_ == 0) ++next_id_;
                } while (std::ranges::find(sources_, next_id_, &Source::id) != sources_.end() ||
                    std::ranges::any_of(survivors_, [&](const auto& row) { return row.enemy.id == next_id_; }));
                sources_.push_back({EffectIdentity(candidate.actor), identity, next_id_, {}});
                report_encounter(log, delegated ? "Guest map owner published" : "Host published", candidate.mesh, next_id_, moth);
                if (log && object_field(candidate.actor, L"OwnerSpawner")) {
                    const auto enemy_id = authored_enemy_id(candidate.actor);
                    if (enemy_id > 0) {
                        const auto source_name = delegated ? "Guest map owner" : "Host";
                        log((std::string(source_name) + " catalogued native spawner enemy " + std::to_string(enemy_id) + ".").c_str());
                    }
                }
                source = std::prev(sources_.end());
            }
            // Retry and map ownership changes can supply an existing or newly rebound source.
            if (!source->next_presentation) {
                if (!story_fight(candidate.mesh)) range_.enemy(candidate.actor);
                const auto family = stock_enemy_animation_family(candidate.mesh);
                source->native_finisher = family == "/Game/MadeInAbyss/Enemies/1090Ottobus" ||
                    family == "/Game/MadeInAbyss/Enemies/1140Tamaugachi" ||
                    family == "/Game/MadeInAbyss/Enemies/1260Morokutokage";
            }
            if (source->death_until > now) continue;
            source->leaving = candidate.fade < 0;
            source->death_until = source->still_since = source->clip_until = 0;
            if (usable(candidate.retry_spawner)) {
                if (!source->spawn_anchor || source->last_spawner.Get() != candidate.retry_spawner) {
                    source->transferred_site = nullptr;
                    source->last_spawner = candidate.retry_spawner;
                    source->last_placement = rope_raids.placement(candidate.retry_spawner);
                    source->last_class = candidate.actor->GetClassPrivate()->GetPathName();
                    const auto placement = item_name(source->last_placement);
                    const auto enemy_class = item_name(source->last_class);
                    const auto status = resident_status(candidate.actor, candidate.retry_spawner);
                    if (status && !placement.empty() && !enemy_class.empty()) {
                        const auto [rider, slot] = rope_raids.slot(candidate.retry_spawner);
                        source->spawn_anchor = std::make_shared<const EnemySpawnAnchor>(EnemySpawnAnchor{
                            placement, enemy_class, candidate.origin, candidate.pose, rider, slot, *status});
                    } else {
                        source->spawn_anchor.reset();
                    }
                }
                source->last_origin = candidate.origin;
                source->last_living_at = now;
            } else {
                source->last_living_at = 0; // A sequence or scripted action cannot provide a retry anchor.
                source->spawn_anchor.reset();
            }
            source->remember_mesh(candidate.pose, now);
            const auto poison = enemy_poison::capture(candidate.actor);
            if (now >= source->next_movement_check) {
                source->next_movement_check = now + 200;
                source->movement = sample_movement(candidate.actor, candidate.pose);
            }
            const auto gauge = enemy_labels::capture(candidate.actor, candidate.pose);
            // Ice still has to break if the emerging Stingerhead has no nameplate yet.
            const auto site = !gauge.id && candidate.mesh != enemy_materials::Mesh1150 ? 0 : source->spawn_anchor ?
                guest_spawn_native::placement_key(source->last_placement) : enemy_labels::tracked_site(candidate.actor);
            bool battle = false;
            if (candidate.mesh == StockSplitjawMesh && candidate.retry_spawner &&
                candidate.actor->GetClassPrivate()->GetPathName() == SplitjawClass) {
                if (candidate.health.current < source->previous_hp) source->battle_until = now + 2000;
                source->previous_hp = candidate.health.current;
                battle = now < source->battle_until ||
                         splitjaw_encounter(candidate.retry_spawner, origin, map, observers);
            }
            if (now >= source->next_presentation) {
                source->next_presentation = now + 1000;
                sample_presentation(candidate.actor, candidate.mesh_asset, candidate.mesh, poison, gauge, site, battle, *source);
            } else if ((source->presentation ? source->presentation->poison : std::nullopt) != poison ||
                       (source->presentation ? source->presentation->movement : std::nullopt) != source->movement ||
                       (source->presentation && source->presentation->splitjaw_battle) != battle ||
                       (source->presentation ? source->presentation->gauge_id != gauge.id ||
                                               source->presentation->gauge_z != gauge.z ||
                                               source->presentation->gauge_site != site : gauge.id || site)) {
                auto next = source->presentation ? *source->presentation : EnemyPresentation{};
                next.poison = poison;
                next.gauge_id = gauge.id;
                next.gauge_z = gauge.z;
                next.gauge_site = site;
                next.splitjaw_battle = battle;
                save_presentation(*source, std::move(next));
            }
            // The host may never render a guest's opponent. Refresh the actual
            // socket and physics poses only while a peer is within striking range.
            const auto reach = std::max(550.f,stock_body_melee_limit(candidate.mesh));
            if (candidate.fade >= 0 && std::ranges::any_of(observers,[&](const RemotePlayer& peer) {
                return peer.map == map && peer.combat_alive && loot_distance_squared(peer.pose,candidate.pose) <= reach*reach;
            })) {
                auto* mesh = object_field(candidate.actor,L"Mesh");
                source->refresh_bones(mesh, now);
                source->index_parts(candidate.actor, mesh);
            } else source->last_contact_view = 0;
            sample_animation(candidate.actor, candidate.mesh_asset, candidate.mesh, source->animation, now);
            const auto aim = stock_vine_stopper_mesh(candidate.mesh) ?
                capture_vine_aim(object_field(candidate.actor, L"Mesh")) : std::array<std::int8_t, 2>{};
            view.enemies.push_back({source->id, std::move(candidate.mesh), candidate.pose,
                                    candidate.health, source->animation.descriptor, aim, moth, source->presentation});
            view.enemies.back().fade = candidate.fade;
            view.enemies.back().flight_angles = candidate.angles;
            view.enemies.back().spawn_anchor = source->spawn_anchor;
        }
        for (auto& source : sources_)
            if (source.combat_mesh.Get() && source.last_contact_view != now) source.refresh_bones(nullptr,now);
        swimmers_.capture(player, world, observers, view, next_id_, now);
        std::sort(view.enemies.begin(), view.enemies.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        captured_ = view;
        return view;
    }

    /// Samples the meshes already in the roster, including a bird still falling after death.
    std::optional<EnemyView> refresh(UWorld* world, ULONGLONG now) {
        if (captured_.enemies.empty()) return std::nullopt;
        const auto slot = now * EnemyPoseRate / 1000;
        const bool sample_pose = slot != last_pose_slot_;
        const bool sample_action = now >= next_animation_sample_;
        if (!sample_pose && !sample_action) return std::nullopt;
        last_pose_slot_ = slot;
        if (sample_action) next_animation_sample_ = now + 50;
        auto* query = sample_pose ? function(L"/Script/Engine.SceneComponent:K2_GetComponentToWorld", 1, 64) : nullptr;
        auto* result = query ? scalar(query, L"ReturnValue", L"StructProperty", sizeof(ItemTransform),
                                    query->GetParmsSize()) : nullptr;
        bool changed = false; // Reuse the last snapshot while all poses and actions are unchanged.
        for (auto& enemy : captured_.enemies) {
            const bool falling = stock_airborne_enemy_death(enemy); // Static corpses use the loot transform.
            if (enemy.health.current <= 0.0f && !falling) continue;
            const auto source = std::find_if(sources_.begin(), sources_.end(),
                [&](const Source& row) { return row.id == enemy.id; });
            if (source == sources_.end() ||
                (source->death_until && (!falling || source->death_until <= now))) continue;
            auto* actor = static_cast<AActor*>(source->live.Get());
            if (!usable(actor) || actor->GetWorld() != world) continue;
            if (source->in_finisher(actor)) continue;
            if (story_fight(enemy.mesh) && (!enemy_has_no_qte(actor) || enemy_flag(actor, L"bHidden").value_or(true))) continue;
            if (falling && sample_action) {
                const auto prior = enemy.animation;
                const auto pose = enemy.pose;
                const auto angles = enemy.flight_angles;
                record_death(*source, enemy, world, now);
                changed |= enemy.animation != prior || enemy.pose != pose || enemy.flight_angles != angles || enemy.landed;
                continue; // record_death already sampled the current mesh transform.
            }
            auto* body = object_field(actor, L"Mesh");
            if (body && result) {
                alignas(16) std::array<std::byte, 64> frame{}; // One native call reads both position and rotation.
                body->ProcessEvent(query, frame.data());
                const auto& transform = *result->ContainerPtrToValuePtr<ItemTransform>(frame.data());
                const auto pose = sampled_mesh_pose(transform);
                if (!falling) source->remember_mesh(pose, now);
                // Use the same component transform for all three axes. Flat
                // ground poses need neither a second engine query nor trig.
                if (!falling) {
                    const auto& q = transform.Rotation;
                    std::array<std::uint8_t,2> angles{};
                    if (std::abs(q.X) + std::abs(q.Y) > .00001f) {
                        const float sine = 2.f*(q.Z*q.X-q.W*q.Y);
                        const auto pitch = std::asin(std::clamp(sine,-1.f,1.f)) / DegreesToRadians;
                        const auto roll = std::atan2(-2.f*(q.W*q.X+q.Y*q.Z),1.f-2.f*(q.X*q.X+q.Y*q.Y)) / DegreesToRadians;
                        if (std::isfinite(pitch) && std::isfinite(roll)) angles=flight_angles({pitch,pose.yaw,roll});
                    }
                    changed |= enemy.flight_angles != angles;
                    enemy.flight_angles = angles;
                }
                if (finite(pose) && (std::abs(pose.x - enemy.pose.x) >= 0.05f || std::abs(pose.y - enemy.pose.y) >= 0.05f ||
                    std::abs(pose.z - enemy.pose.z) >= 0.05f || std::abs(std::remainder(pose.yaw - enemy.pose.yaw, 360.0f)) >= 0.1f)) {
                    enemy.pose = pose;
                    changed = true;
                }
            }
            if (sample_action && !falling) {
                if (stock_vine_stopper_mesh(enemy.mesh)) {
                    const auto aim = capture_vine_aim(body);
                    if (enemy.vine_aim != aim) {
                        enemy.vine_aim = aim;
                        changed = true;
                    }
                }
                sample_animation(actor, object_field(body, L"SkeletalMesh"), enemy.mesh, source->animation, now);
                if (enemy.animation != source->animation.descriptor) {
                    enemy.animation = source->animation.descriptor;
                    if (enemy.animation && stock_fall_phase(enemy.mesh, enemy.animation->asset) != FallPhase::none)
                        record_death(*source, enemy, world, now);
                    changed = true;
                }
            }
        }
        return changed ? std::optional<EnemyView>(captured_) : std::nullopt;
    }

    /// Revalidates a host roster identity against the current world before any native damage call.
    AActor* live_enemy(UWorld* world, std::uint32_t id) const {
        const auto found = std::find_if(sources_.begin(), sources_.end(),
            [id](const Source& source) { return source.id == id; });
        if (found == sources_.end() || found->death_until || found->leaving) {
            return nullptr;
        }
        auto* target = static_cast<AActor*>(found->live.Get()); // Weak handle rejects reused actor slots.
        return (authoritative_spawn_source(target, world) || combat_story(target, world)) && found->actor.matches(target) ? target : nullptr;
    }

    /// Borrows the bounded roster without running a second native world census.
    const EnemyView& roster() const { return captured_; }

    /// Visits living native actors in the owner's current roster.
    template<class Visit>
    void visit_living(UWorld* world, Visit visit) const {
        for (const auto& row : captured_.enemies) {
            if (row.health.current <= 0.0f) continue;
            if (auto* actor = live_enemy(world, row.id)) visit(actor);
        }
    }

    // Match the display's interpolation delay to an actual host mesh sample.
    // The slower spawner census uses the pawn pivot and can be 200 ms old.
    static constexpr float MeshBlendMs = 65.f;
    std::array<std::optional<Pose>,3> melee_origins(AActor* enemy, std::uint32_t id, const Pose& current) const {
        const auto it = std::ranges::find(sources_, id, &Source::id);
        if (it == sources_.end() || it->live.Get() != enemy || !it->actor.matches(enemy) ||
            it->leaving || it->death_until || !finite(current)) return {};
        const auto now = game_time_ms();
        std::array<std::optional<Pose>,3> prior{};
        std::array<float,3> best{151.f,151.f,151.f};
        for (const auto& sample : it->melee_poses) {
            const auto age = now - sample.time;
            if (!sample.time || age > 150 || std::abs(std::remainder(current.yaw-sample.pose.yaw,360.f)) > 25.f ||
                loot_distance_squared(current,sample.pose) > 35.f*35.f) continue;
            const auto difference = std::abs(static_cast<float>(age) - MeshBlendMs);
            // Start at the nominal blend delay. Under jitter check one real
            // sample on either side, never invented transforms or extra reach.
            for (std::size_t i=0; i<best.size(); ++i) {
                if (difference>=best[i]) continue;
                std::move_backward(best.begin()+i,best.end()-1,best.end());
                std::move_backward(prior.begin()+i,prior.end()-1,prior.end());
                best[i]=difference;
                prior[i]=sample.pose;
                break;
            }
        }
        return prior;
    }

    // A flapping wing can leave the player's displayed swing before it
    // reaches the host. Check one measured pose per component on a miss.
    template<class Visit>
    bool recent_part_hit(AActor* actor, std::uint32_t id, Visit visit) const {
        const auto row = std::ranges::find(sources_, id, &Source::id);
        if (row == sources_.end() || row->live.Get() != actor || row->leaving || row->death_until ||
            !row->last_contact_view || row->weak_parts.empty()) return false;
        const auto now = game_time_ms();
        auto* mesh = object_field(actor,L"Mesh");
        if (!mesh) return false;
        for (const auto& part : row->weak_parts) {
            auto* component = part.component.Get();
            if (!usable(component) || component->GetOuterPrivate() != actor ||
                object_field(component,L"AttachParent") != mesh) continue;
            const auto current = MeleeSurfaces::pose(component, now);
            if (!current) continue;
            const auto& pivot = row->melee_poses.front();
            const float limit = pivot.time && now-pivot.time<=150 ?
                ContactPose::angular_limit(std::hypot(current->center[0]-pivot.pose.x,current->center[1]-pivot.pose.y)) : 35.f;
            const ContactPose* prior{};
            float nearest = 151.f;
            for (const auto& sample : part.poses) {
                if (!sample.matches(*current,limit)) continue;
                const auto delta = std::abs(static_cast<float>(now-sample.time) - MeshBlendMs);
                if (delta < nearest) { nearest = delta; prior = &sample; }
            }
            if (prior && visit(component, part.tag, *prior, *current, limit)) return true;
        }
        return false;
    }

    const enemy_labels::RadialSite* transferred_territory(AActor* pawn, UObject* spawner) const {
        for (const auto& row : sources_)
            if (row.transferred_site && row.live.Get() == pawn && row.last_spawner.Get() == spawner &&
                row.spawn_anchor && !row.death_until) return row.transferred_site;
        return nullptr;
    }

    /// Uses the current host roster identity for damage caused by its native enemy.
    std::uint32_t live_enemy_id(AActor* actor) const {
        const auto found = std::find_if(sources_.begin(), sources_.end(), [actor](const Source& source) {
            return source.live.Get() == actor;
        });
        return found != sources_.end() ? found->id : 0;
    }

    // One short query at combo entry. Large enemies can have a reachable
    // limb many metres from the actor origin. A closest point here is only
    // a direction candidate, never contact evidence.
    std::optional<float> swing_yaw(AActor* player, Pose pawn) const {
        const std::array origin{pawn.x, pawn.y, pawn.z};
        float best = 150.f * 150.f;
        std::optional<float> turn;
        for (const auto& [id, replica] : replicas_) {
            if (!(replica.health.current > 0) || replica.suspended_collision || stock_fish_mesh(replica.mesh)) continue;
            const auto radius = std::max(375.f, stock_body_melee_limit(replica.mesh));
            if (loot_distance_squared(pawn, replica.pose) > radius * radius) continue;
            auto* body = static_cast<AActor*>(replica.actor.Get());
            auto* mesh = object_field(body, L"SkeletalMeshComponent");
            if (!mesh || mesh->GetOuterPrivate() != body || body->GetWorld() != player->GetWorld() ||
                enemy_flag(body, L"bHidden") != false || enemy_flag(mesh, L"bHiddenInGame") != false ||
                enemy_flag(mesh, L"bVisible") != true) continue;
            const auto point = nearest_stock_body(mesh, origin, 150.f);
            if (!point) continue;
            const auto yaw = guest_swing_yaw(pawn, point->point);
            if (!yaw) continue;
            const auto& v = point->normal;
            const float d = v[0]*v[0] + v[1]*v[1] + v[2]*v[2];
            if (d > best || !stock_visibility(player, origin, point->point, std::array{player, body})) continue;
            best = d;
            turn = yaw;
        }
        return turn;
    }

    /// Returns the optional visual cause for a hit routed to the local guest.
    AActor* visual_enemy(std::uint32_t id, UWorld* world) const {
        const auto found = replicas_.find(id);
        auto* actor = found == replicas_.end() ? nullptr : static_cast<AActor*>(found->second.actor.Get());
        return usable(actor) && actor->GetWorld() == world ? actor : nullptr;
    }

    // Leave one short reason for a swing that produced no request. The
    // owner's logs cannot distinguish these cases. No per-frame logging.
    void finish_melee_sample(GameBridge::Log log) {
        if (log && melee_sample_.frames && !melee_sample_.contact && melee_sample_.nearby)
            log(melee_sample_.rejected ? "Guest melee stopped at the weapon path checks." :
                melee_sample_.swept ? "Guest melee swept past nearby enemy surfaces." :
                                      "Guest melee had no moving segment near an enemy.");
        melee_sample_ = {};
        prior_melee_center_ = {};
    }

    /// One sweep per active weapon path, independent of the number of enemies.
    /// Return at most one request per enemy for this swing.
    std::vector<GuestMeleeContact> melee_contact(AActor* player, std::uint32_t attack, ULONGLONG now,
            bool traversal, std::uint8_t group_mask, std::span<const std::uint32_t> already) {
        if (replicas_.empty() || already.size() >= MaxSwingEnemies) return {};
        std::array<MeleeCast, 7> paths{}; // Two possible sphere groups and five pick sections.
        std::size_t count{};
        std::array<std::optional<MeleePoint>, 3> centers{};
        UObject* item{};
        const auto previous = [&](unsigned index, const MeleePoint& at) {
            centers[index] = at;
            const auto& old = prior_melee_center_[index];
            // A slow frame should not erase the path of a still-active notify.
            // Missing shapes reset their centers on the next sample.
            if (old && attack == prior_melee_attack_ && prior_melee_item_ == item && now-prior_melee_at_ <= 175 &&
                std::hypot(at[0]-(*old)[0], at[1]-(*old)[1], at[2]-(*old)[2]) <= 236.f) return *old;
            return at;
        };
        for (std::uint8_t group=0; group<2; ++group) {
            if (!(group_mask & (1u << group))) continue;
            const auto sphere = stock_melee_sphere(player, true, group);
            if (!sphere) continue;
            if (item && sphere->item != item) return {};
            item = sphere->item;
            paths[count++] = {previous(group, sphere->center), sphere->center, sphere->radius, group};
            if (group) continue;
            const auto axis = pick_attack_axis(*sphere);
            if (!axis) continue;
            const auto start = previous(2, axis->center);
            // Reflected capsule traces are vertical. Sweep inscribed spheres
            // along the rotated capsule instead. At stock 40/60 dimensions,
            // 10 cm spacing undershoots the curved surface by at most 0.32 cm.
            for (float fraction : {-1.f, -.5f, 0.f, .5f, 1.f}) {
                MeleePoint a = start, b = axis->center;
                for (int i=0; i<3; ++i) {
                    a[i] += fraction*axis->half[i];
                    b[i] += fraction*axis->half[i];
                }
                paths[count++] = {a, b, sphere->radius, group};
            }
        }
        prior_melee_center_ = centers;
        prior_melee_item_ = item;
        prior_melee_attack_ = attack;
        prior_melee_at_ = now;
        if (!count) return {};
        ++melee_sample_.frames;
        melee_sample_.swept |= std::ranges::any_of(std::span(paths).first(count),
            [](const MeleeCast& path){ return path.from!=path.to; });

        const auto source = actor_pose(player);
        if (!finite(source)) return {};
        struct Target {
            std::uint32_t id{};
            const Replica* replica{};
            AActor *actor{}, *shell{};
            UObject* mesh{};
            float first{2.f};
            GuestMeleeContact contact{};
        };
        std::array<Target, MaxSharedEnemies> eligible{};
        std::size_t n{};
        for (const auto& [id, replica] : replicas_) {
            if (replica.health.current <= 0.f || replica.suspended_collision || stock_fish_mesh(replica.mesh) ||
                std::ranges::find(already, id) != already.end()) continue;
            const auto limit = stock_body_melee_limit(replica.mesh);
            const auto range = limit ? limit : 375.f;
            if (loot_distance_squared(source, replica.pose) > range * range) continue;
            auto* body = static_cast<AActor*>(replica.actor.Get());
            auto* mesh = object_field(body, L"SkeletalMeshComponent");
            if (!mesh || mesh->GetOuterPrivate() != body || body->GetWorld() != player->GetWorld()) continue;
            eligible[n++] = {id, &replica, body, static_cast<AActor*>(replica.shell.Get()), mesh};
            if (n == eligible.size()) break;
        }
        if (!n) return {};
        melee_sample_.nearby = true;
        auto targets = std::span(eligible).first(n);
        const auto consider = [&](Target& victim, const MeleeCast& cast, float time, MeleePoint point, MeleePoint normal) {
            EnemyHit hit{victim.id, attack};
            hit.weapon_group = cast.group;
            if (!sample_enemy_sweep(hit,source,cast.from,cast.to,time,traversal,point,cast.radius)) {
                melee_sample_.rejected=true;
                return;
            }
            melee_sample_.contact = true;
            if (time >= victim.first) {
                victim.contact.hit.include_section(hit);
                return;
            }
            hit.include_section(victim.contact.hit);
            if (normal == MeleePoint{}) normal = {source.x-point[0], source.y-point[1], source.z-point[2]};
            victim.first = time;
            victim.contact = {hit, point, stock_blood_rotation(normal), now+1000};
        };
        const auto casts = std::span(paths).first(count);
        for (const auto& cast : casts) {
            sweep_melee(player, item, true, cast.from, cast.to, cast.radius,
                [&](AActor* actor, const StockHitPoint& hit, float time, bool) {
                    for (auto& target : targets) {
                        if (actor == target.actor) {
                            if (hit.shape != target.mesh || !active_attack_shape(hit.shape)) return;
                        } else if (actor == target.shell) {
                            // The Footing-slicer display already has the actual cooked convex surface.
                            if (object_field(actor, L"StaticMeshComponent") != hit.shape || !active_attack_shape(hit.shape) ||
                                object_field(hit.shape, L"AttachParent") != target.mesh) return;
                        } else continue;
                        consider(target, cast, time, hit.point, hit.normal);
                        return;
                    }
                });
        }
        for (auto& target : targets) {
            // Deep Ozen's inert display deliberately has no world collision.
            // A local projection may ask for a sweep, but only the live host
            // body can confirm damage against this special encounter.
            if (target.replica->mesh == DeepOzenMesh) {
                for (const auto& cast : casts) {
                    for (float t : {0.f, .5f, 1.f}) {
                        MeleePoint sample{};
                        for (int i=0; i<3; ++i) sample[i] = std::lerp(cast.from[i], cast.to[i], t);
                        if (const auto point = nearest_stock_body(target.mesh, sample, cast.radius)) {
                            consider(target, cast, t, point->point, point->normal);
                            break;
                        }
                    }
                }
            }
            // These child classes override the family's only independent
            // shape to NoCollision. Real mesh hits above remain eligible.
            const auto& visual = *target.replica;
            const auto skin = visual.presentation ? visual.presentation->material_id : 0;
            if (visual.mesh == enemy_materials::Mesh1270 && (skin == 1272 || skin == 1273)) continue;
            project_melee_volumes(target.mesh, target.replica->volumes, casts,
                [&](const MeleeCast& cast, float time, MeleePoint point, MeleePoint normal) {
                    consider(target, cast, time, point, normal);
                });
        }
        std::ranges::sort(targets, [](const Target& a, const Target& b) {
            return a.first == b.first ? a.id < b.id : a.first < b.first;
        });
        std::vector<GuestMeleeContact> contacts;
        for (const auto& victim : targets) {
            if (victim.first > 1.f || contacts.size()+already.size() == MaxSwingEnemies) break;
            contacts.push_back(victim.contact);
        }
        return contacts;
    }

    /// Draws inert stock meshes for the enemy view supplied by the remote owner.
    void show(UWorld* world, MapId map, const EnemyView& view, const LootView* loot,
              ULONGLONG now, bool delegated, GameBridge::Log log, ReplicaBudget& budget, std::uint32_t bound_challenge = 0,
              bool pending = false, const GuestEnemyView* handoff = nullptr) {
        const auto& desired = view.enemies;
        const auto visible = [map, &view, bound_challenge, handoff](const EnemyVisual& enemy) {
            return map == view.map && finite(enemy.pose) && (!handoff || !handoff->awaiting_suspension(enemy)) &&
                (!story_fight(enemy.mesh) ||
                (bound_challenge == enemy.id && enemy.health.current > 0));
        };
        const auto elapsed = shown_at_ ? now - shown_at_ : 0;
        shown_at_ = now;
        const auto blend = std::min(1.0f, static_cast<float>(elapsed) / MeshBlendMs);
        for (auto it = replicas_.begin(); it != replicas_.end();) {
            auto& replica = it->second;
            auto* actor = static_cast<AActor*>(replica.actor.Get());
            const auto found = std::find_if(desired.begin(), desired.end(),
                [&](const auto& enemy) {
                    return enemy.id == it->first && enemy.mesh == replica.mesh &&
                           enemy.moth_variant == replica.moth_variant && visible(enemy) &&
                           (!replica.presentation || !replica.presentation->material_id ||
                            (enemy.presentation && enemy.presentation->material_id == replica.presentation->material_id));
                });
            const LootVisual* corpse{}; // Only the host's matching corpse can keep a dead replica alive.
            // A roster entry still owns its motion and section changes, even if the
            // independent loot update has already announced the body's fade.
            if (found == desired.end() && loot && map && loot->map == map) {
                const auto item = std::find_if(loot->items.begin(), loot->items.end(), [&](const auto& row) {
                    return row.kind == LootKind::corpse && row.enemy == it->first && row.mesh == replica.mesh &&
                           (row.fade_ms || replica.health.current <= 0.0f);
                });
                if (item != loot->items.end()) corpse = &*item;
            }
            const bool finishing = loot && loot->map == map && replica.death_appearance.fading(now);
            // A last unreliable phase may be followed immediately by reliable removal.
            // Finish only the known fade, never an unseen death or a map/variant change.
            if (found == desired.end() && !corpse && !pending && map && view.map == map &&
                replica.living.leaving(now) && usable(actor) && actor->GetWorld() == world &&
                std::ranges::find(desired, it->first, &EnemyVisual::id) == desired.end()) {
                set_camera_alpha(object_field(actor, L"SkeletalMeshComponent"),
                                 replica.living.alpha(replica.living.sample, now));
                ++it;
                continue;
            }
            // A landed mesh may leave the enemy roster just before its pickup arrives.
            // It stays nonblocking and unclaimable until an actual matching loot row exists.
            const bool waiting = found == desired.end() && now < replica.landed_until && !pending &&
                map && view.map == map && loot && loot->map == map && !replica.corpse_checked &&
                !replica.death_appearance.fade_started() && std::ranges::find(desired, it->first, &EnemyVisual::id) == desired.end();
            if (!usable(actor) || actor->GetWorld() != world ||
                (found == desired.end() && !corpse && !finishing && !waiting)) {
                if (log && stock_silkfang_mesh(replica.mesh)) {
                    log(found == desired.end() ? "The host Silkfang left the guest enemy view." :
                                                "The guest had to recreate its host Silkfang visual.");
                }
                retire(replica);
                it = replicas_.erase(it);
            } else {
                if (corpse) {
                    replica.poison.clear();
                    replica.timed.clear();
                    replica.notifies.clear();
                    if (replica.health.current > 0.0f) {
                        replica.health.current = 0.0f;
                        actor->SetActorEnableCollision(false);
                        retire_shell(replica);
                    }
                    present_corpse(actor, replica, *corpse, blend, now, log);
                } else if (replica.death_appearance.fade_started()) {
                    replica.death_appearance.update(actor, now, 0, false, log);
                }
                ++it;
            }
        }
        std::erase_if(spawn_retries_, [&](const auto& retry) {
            return std::none_of(desired.begin(), desired.end(), [&](const auto& enemy) { return enemy.id == retry.first; });
        });
        for (const auto& enemy : desired) {
            if (!visible(enemy)) {
                continue;
            }
            auto found = replicas_.find(enemy.id);
            if (found == replicas_.end()) {
                const auto retry = spawn_retries_.find(enemy.id);
                if ((retry == spawn_retries_.end() || now >= retry->second) && budget.take(ReplicaBudget::enemy)) {
                    if (spawn(world, enemy, log, handoff)) {
                        found = replicas_.find(enemy.id);
                        if (pending) set_pending_collision(found->second, true);
                        spawn_retries_.erase(enemy.id);
                        report_encounter(log, delegated ? "Viewer displayed guest map owner" : "Guest displayed host",
                                         enemy.mesh, enemy.id, enemy.moth_variant);
                        if (log && !reported_) {
                            reported_ = true;
                            log(delegated ? "Guest map owner's enemy visual created on the current map." :
                                            "Host enemy visual created on the current map.");
                        }
                    } else {
                        spawn_retries_[enemy.id] = now + 2000; // Let other roster entries spawn before retrying.
                    }
                }
                // A newly inserted mesh also needs its first supplied pose before the next render.
                if (found == replicas_.end()) continue;
            }
            auto& replica = found->second;
            replica.target = enemy.pose;
            if (stock_fish_mesh(replica.mesh)) {
                auto* fish = static_cast<AActor*>(replica.actor.Get());
                if (usable(fish)) {
                    if (replica.swim_scale != enemy.swim_scale &&
                        set_visual_scale(object_field(fish, L"SkeletalMeshComponent"), enemy.swim_scale * .01f))
                        replica.swim_scale = enemy.swim_scale;
                    move_replica(fish, replica, enemy, blend);
                }
                continue;
            }
            const bool suspended = pending || enemy.fade < 0;
            if (enemy.health.current > 0 && suspended != replica.suspended_collision)
                set_pending_collision(replica, suspended);
            replica.landed_until = enemy.landed && !pending ? now + 1250 : 0;
            if (enemy.presentation != replica.presentation) {
                if (enemy.mesh == enemy_materials::Mesh1150 && enemy.health.current > 0 && enemy.presentation &&
                    (!replica.presentation || replica.presentation->gauge_site != enemy.presentation->gauge_site))
                    show_open_ice(world, enemy.presentation->gauge_site, log);
                const auto before = replica.presentation ? replica.presentation->movement : std::nullopt;
                const auto after = enemy.presentation ? enemy.presentation->movement : std::nullopt;
                if (before != after) {
                    if (!before || !after || before->radius != after->radius || before->half != after->half) {
                        retire_blocker(replica);
                        replica.next_blocker = 0;
                    }
                    if ((!before || !after || before->mesh_blocks!=after->mesh_blocks) &&
                        replica.health.current > 0 && enemy.mesh != StockCorpseWeeperMesh && enemy.mesh != DeepOzenMesh) {
                        if (auto* body = object_field(replica.actor.Get(), L"SkeletalMeshComponent"))
                            Blocker::player_response(body, after && !after->mesh_blocks ? Blocker::Ignore : Blocker::Block);
                    }
                }
                const float prior_distance = replica.presentation ? replica.presentation->max_draw_distance : 0.0f;
                const float next_distance = enemy.presentation ? enemy.presentation->max_draw_distance : 0.0f;
                const auto prior_scale = replica.presentation ? replica.presentation->scale_percent : 100;
                const auto next_scale = enemy.presentation ? enemy.presentation->scale_percent : 100;
                if (prior_scale != next_scale) set_visual_scale(object_field(replica.actor.Get(), L"SkeletalMeshComponent"), next_scale * 0.01f);
                if (enemy.presentation && enemy.presentation->material_id &&
                    (!replica.presentation || !replica.presentation->material_id)) {
                    apply_enemy_materials(object_field(replica.actor.Get(), L"SkeletalMeshComponent"), enemy.mesh,
                                          enemy.presentation->material_id);
                }
                replica.presentation = enemy.presentation;
                if (next_distance != prior_distance) {
                    set_draw_distance(object_field(replica.actor.Get(), L"SkeletalMeshComponent"), next_distance);
                }
                if (replica.corpse_checked && replica.presentation && !replica.presentation->death.empty()) {
                    replica.corpse_checked = false; // A late detail can replace the stock fallback pose.
                    replica.corpse_animation.reset();
                }
            }
            auto* actor = static_cast<AActor*>(replica.actor.Get());
            if (!usable(actor) || actor->GetWorld() != world) continue;
            if (!replica.death_appearance.fade_started() && (enemy.fade || replica.living.sample)) {
                if (log && !replica.living.sample && !reported_fade_) {
                    reported_fade_ = true;
                    log("Applied a living enemy's stock visibility timeline.");
                }
                set_camera_alpha(object_field(actor, L"SkeletalMeshComponent"),
                                 replica.living.alpha(enemy.health.current > 0 ? enemy.fade : 0, now));
            }
            const auto* poison = enemy.health.current > 0.0f && !replica.death_appearance.fade_started() &&
                enemy.presentation && enemy.presentation->poison ? &*enemy.presentation->poison : nullptr;
            replica.poison.update(actor, poison, now);
            if (pending || enemy.health.current <= 0.0f || replica.death_appearance.fade_started()) {
                replica.timed.clear();
                replica.notifies.clear();
            }
            if (replica.death_appearance.fade_started()) continue;
            const bool defeated = enemy.health.current <= 0.0f && replica.health.current > 0.0f;
            if (!(replica.health == enemy.health)) {
                replica.health = enemy.health;
                if (log) {
                    char line[96];
                    std::snprintf(line, sizeof(line), "Host enemy %u health %.1f / %.1f",
                                  enemy.id, enemy.health.current, enemy.health.maximum);
                    log(line);
                }
            }
            if (defeated) {
                actor->SetActorEnableCollision(false);
                retire_shell(replica);
            }
            replica.vine_aim.update(actor, enemy.health.current > 0.0f ? enemy.vine_aim : std::array<std::int8_t, 2>{}, blend);
            if (replica.health.current <= 0.0f && !stock_airborne_enemy_death(enemy) && loot && loot->map == map) {
                const auto corpse = std::find_if(loot->items.begin(), loot->items.end(), [&](const LootVisual& row) {
                    return row.kind == LootKind::corpse && row.enemy == enemy.id && row.mesh == replica.mesh;
                });
                if (corpse != loot->items.end()) {
                    // The stock carcass keeps the same body while its interaction actor supplies a separate anchor.
                    if (!replica.corpse_checked) present_animation(actor, replica, enemy.animation, now, log);
                    // A fade can start in the touchdown frame. Commit the actual contact
                    // before it locks the pose, including pitch/roll for a wall or air death.
                    if (enemy.landed && (!corpse->body || (corpse->fade_ms && !replica.corpse_checked)))
                        move_replica(actor, replica, enemy, 1.0f);
                    present_corpse(actor, replica, *corpse, enemy.landed ? 1.0f : blend, now, log);
                    continue;
                }
            }
            if (!enemy.animation && enemy.health.current > 0 && !replica.idle_checked) {
                replica.idle_checked = true;
                auto* body = object_field(actor, L"SkeletalMeshComponent");
                replica.idle = idle_loop(object_field(body, L"SkeletalMesh"), enemy.mesh);
            }
            present_animation(actor, replica, enemy.animation || enemy.health.current <= 0 ? enemy.animation : replica.idle,
                              now, log, pending);
            move_replica(actor, replica, enemy, blend);
        }
        if (now >= next_renew_) {
            next_renew_ = now + 3000;
            for (auto& [id, replica] : replicas_) {
                if (auto* actor = static_cast<AActor*>(replica.actor.Get()); usable(actor)) {
                    renew(actor);
                    for (auto* child : {replica.story_face.Get(), replica.story_weapon.Get()})
                        if (usable(child)) renew(static_cast<AActor*>(child));
                    if (auto* shell = static_cast<AActor*>(replica.shell.Get()); usable(shell)) renew(shell);
                    if (auto* block = static_cast<AActor*>(replica.movement_blocker.Get()); usable(block)) renew(block);
                }
            }
        }
    }

#include "enemy_movement.inc"
    static void move_replica(AActor* actor, Replica& replica, const EnemyVisual& enemy, float blend) {
        const auto& current = replica.pose;
        const auto& target = replica.target;
        // A stock lottery can move an ID to another room. Match the player teleport cutoff.
        if (loot_distance_squared(current, target) > 450.f * 450.f) blend = 1.f;
        const auto yaw = std::remainder(target.yaw - current.yaw, 360.0f);
        const float pitch_delta = std::remainder(enemy.flight_angles[0] * (360.0f / 256.0f) - replica.pitch, 360.0f);
        const float roll_delta = std::remainder(enemy.flight_angles[1] * (360.0f / 256.0f) - replica.roll, 360.0f);
        if (std::hypot(target.x - current.x, target.y - current.y, target.z - current.z) < 0.1f &&
            std::abs(yaw) < 0.1f && std::abs(pitch_delta) < 0.1f && std::abs(roll_delta) < 0.1f) {
            return;
        }
        // Smooth small corrections, but never leave a fast turn more than six degrees
        // behind the latest host sample. Predicting past it would turn after an attack ends.
        const float remaining = std::clamp(yaw * (1.f - blend), -6.f, 6.f);
        const Pose pose{std::lerp(current.x, target.x, blend), std::lerp(current.y, target.y, blend),
                        std::lerp(current.z, target.z, blend), current.yaw + yaw - remaining};
        const float pitch = replica.pitch + pitch_delta * blend, roll = replica.roll + roll_delta * blend;
        if (set_pose(actor, pose, pitch, roll)) {
            replica.pose = pose;
            replica.pitch = pitch;
            replica.roll = roll;
        }
    }

    /// Only restore collision that this placeholder suspended before a same-map handoff.
    static void set_pending_collision(Replica& replica, bool pending) {
        auto* actor = static_cast<AActor*>(replica.actor.Get());
        if (!usable(actor) || (pending && !actor->GetActorEnableCollision())) return;
        actor->SetActorEnableCollision(!pending);
        if (auto* shell = static_cast<AActor*>(replica.shell.Get()); usable(shell)) shell->SetActorEnableCollision(!pending);
        replica.suspended_collision = pending;
    }

    /// The local camera and stock HUD determine which advertised nameplates can be seen.
    void update_labels(UObject* controller, ULONGLONG now, AActor* player = nullptr, const Pose& local = {}) {
        for (auto& [id, replica] : replicas_) {
            replica.label.update(controller, static_cast<AActor*>(replica.actor.Get()),
                                 replica.suspended_collision ? nullptr : replica.presentation.get(),
                                 replica.health, now, territories_, player, local);
        }
    }

    void reconcile_swimmers(AActor* player, UWorld* world, const EnemyView& view, ULONGLONG now) {
        swimmers_.reconcile(player, world, view, now, [&](std::uint32_t id) { return visual_enemy(id, world) != nullptr; });
    }

    void reveal_hit(std::uint32_t id, ULONGLONG now) {
        const auto found = replicas_.find(id);
        if (found != replicas_.end() && !found->second.suspended_collision) found->second.label.reveal(now);
    }

    /// Preserve the last visible stock bodies while the returning host supplies their replicas.
    void transfer_meshes(GuestEnemyView& viewer, UWorld* world, MapId map, ULONGLONG now) const {
        if (captured_.map != map) return;
        for (const auto& row : captured_.enemies) {
            if (row.health.current <= 0 || story_fight(row.mesh) || !row.spawn_anchor) continue;
            const auto source = std::ranges::find(sources_, row.id, &Source::id);
            if (source != sources_.end() && source->live.Get()) viewer.retain_mesh(world, source->live, row, now);
        }
    }

    void release_range() {
        for (auto& source : sources_) source.refresh_bones(nullptr,0);
        range_.restore();
    }

    /// A verified retry retains weak source identities. Ordinary travel and session teardown discard them.
    void clear(bool keep_retry = false, bool keep_replicas = false) {
        prior_melee_item_ = nullptr;
        prior_melee_attack_ = 0;
        prior_melee_at_ = 0;
        prior_melee_center_ = {};
        melee_sample_ = {};
        swimmers_.clear();
        bird_poses_.tick(nullptr, game_time_ms());
        release_range();
        forest_handoff.clear();
        for (auto& site : flight_sites) site.clear();
        parked_flights_.clear();
        transferred_flights_ = awaiting_flight_census_ = false;
        flight_claims_.fill(0);
        rope_raids.clear();
        if (!keep_replicas) {
            for (auto& [id, replica] : replicas_) retire(replica);
            replicas_.clear();
            idle_poses_.clear();
        } else {
            for (auto& [id, replica] : replicas_) {
                replica.landed_until = 0;
                replica.label.clear();
                replica.poison.clear();
                replica.timed.clear();
                replica.notifies.clear();
            }
        }
        spawn_retries_.clear();
        territories_ = {};
        if (keep_retry && retry_map_) {
            std::erase_if(sources_, [&](const Source& source) {
                return std::ranges::none_of(survivors_, [&](const auto& saved) { return saved.enemy.id == source.id; });
            });
            for (auto& source : sources_) source.next_presentation = 0; // Reapply the range on the next live capture.
        } else {
            sources_.clear();
            survivors_.clear();
            retry_map_ = 0;
            retry_held_ = false;
            imported_retry_ = false;
            retry_report_at_ = 0;
        }
        pending_retry_ = {};
        captured_ = {};
        next_animation_sample_ = 0;
        last_pose_slot_ = 0;
        shown_at_ = next_renew_ = 0;
        reported_ = false;
        reported_animation_ = reported_action_ = false;
        reported_collision_ = false;
        reported_sound_ = false;
    }

private:
    /// Reuse the existing detail identity when nothing changed on the native enemy.
    static void save_presentation(Source& source, EnemyPresentation assets) {
        assets.movement = source.movement;
        if (assets == EnemyPresentation{}) source.presentation.reset();
        else if (!source.presentation || !(*source.presentation == assets)) {
            source.presentation = std::make_shared<const EnemyPresentation>(std::move(assets));
        }
    }

    /// Reads render distance, cues, and terminal pose from the live actor's stock components.
    static void sample_presentation(AActor* actor, UObject* mesh, std::string_view mesh_path,
                                    const std::optional<EnemyPoisonEffect>& poison, enemy_labels::Gauge gauge,
                                    std::uint64_t site, bool battle, Source& source) {
        EnemyPresentation assets;
        assets.poison = poison;
        assets.gauge_id = gauge.id;
        assets.gauge_z = gauge.z;
        assets.gauge_site = site;
        assets.splitjaw_battle = battle;
        // Moths already send their selector in the reliable living roster.
        if (mesh_path != StockMothMesh) assets.material_id = stock_material_id(actor, mesh_path);
        if (auto* body = object_field(actor, L"Mesh")) {
            const auto distance = animation_field<float>({body->GetClassPrivate(), body},
                L"CachedMaxDrawDistance", L"FloatProperty"); // Includes any stock cull-volume override.
            if (distance && *distance >= 0.0f && *distance <= MaxEnemyDrawDistance) assets.max_draw_distance = *distance;
            std::array<float, 3> scale{};
            if (components(body, L"/Script/Engine.SceneComponent:K2_GetComponentScale", scale) &&
                scale[0] >= 0.10f && scale[0] <= 2.50f &&
                std::abs(scale[0] - scale[1]) < 0.001f && std::abs(scale[0] - scale[2]) < 0.001f)
                assets.scale_percent = static_cast<std::uint8_t>(std::lround(100.0f * scale[0]));
        }
        assets.sound_bank = enemy_cosmetic_asset(actor, L"EnemySoundAsset", L"/Script/Engine.SoundCue", EnemySoundRoot);
        for (std::uint8_t cue = 1; cue <= EnemyImpactFields.size(); ++cue) assets.impacts[cue - 1] = stock_contact_asset(actor, cue);
        assets.blood = stock_enemy_blood_asset(actor);
        auto* montage = animation_object(actor, L"/Script/MadeInAbyss.MIAEnemyBase:GetDeadMontage");
        if (const auto end = death_terminal(mesh, montage, mesh_path)) {
            assets.death = item_name(end->sequence->GetPathName());
            assets.death_position = end->position;
        }
        save_presentation(source, std::move(assets));
    }

    /// Keeps the same NPC visual and eases it onto the dead native mesh's final transform.
    void present_corpse(AActor* actor, Replica& replica, const LootVisual& corpse,
                        float blend, ULONGLONG now, GameBridge::Log log) {
        replica.death_appearance.update(actor, now, corpse.fade_ms, !corpse.fade_ms, log);
        if (corpse.fade_ms) {
            if (actor->GetActorEnableCollision()) actor->SetActorEnableCollision(false);
            replica.corpse_surface.reset();
        } else if (!replica.corpse_checked || replica.corpse_surface!=corpse.surface) {
            auto* body=object_field(actor,L"SkeletalMeshComponent");
            bind_carcass(actor,body,object_field(body,L"SkeletalMesh"),corpse.surface);
            replica.corpse_surface=corpse.surface;
        }
        if (!replica.corpse_checked) {
            replica.corpse_checked = true;
            auto* body = object_field(actor, L"SkeletalMeshComponent");
            auto* mesh = object_field(body, L"SkeletalMesh");
            const auto& assets = replica.presentation;
            // A mid-air or status death may have a different final clip than the default corpse.
            const bool terminal = replica.animation && !replica.animation->looping &&
                stock_fall_phase(replica.mesh, replica.animation->asset) == FallPhase::end;
            auto* clip = !terminal && assets && stock_enemy_animation(replica.mesh, assets->death) ?
                load_typed_asset(assets->death, L"/Script/Engine.AnimSequence", L"AnimSequence") : nullptr;
            const bool authored = clip && object_field(clip, L"Skeleton") == object_field(mesh, L"Skeleton");
            if (!terminal && !authored) clip = stock_corpse_sequence(mesh, replica.mesh, corpse.corpse_skin);
            if (clip) {
                const auto asset = item_name(clip->GetPathName());
                const auto length = action_length(clip);
                if (length && (!replica.animation || replica.animation->asset != asset || replica.animation->looping)) {
                    const auto instance = replica.animation && replica.animation->instance != UINT32_MAX ?
                        replica.animation->instance + 1 : 1; // Distinct from any active loop of the same clip.
                    replica.corpse_animation = std::make_shared<ActionAnimation>(ActionAnimation{asset, instance,
                        authored ? std::clamp(assets->death_position, 0.0f, *length) : std::max(0.0f, *length - 0.015f),
                        0.0f, 0.0f, *length, 0.0f, false});
                }
            }
        }
        const auto& animation = replica.corpse_animation ? replica.corpse_animation : replica.animation;
        if (animation && !animation->looping) present_animation(actor, replica, animation, now, log);
        // The fade snapshot can still contain the airborne transform it latched at the
        // start of the timeline. A confirmed landing is newer, even after roster removal.
        if (!corpse.body || blend <= 0.0f || (corpse.fade_ms && replica.landed_until)) return;

        const auto& [point, target_angles] = *corpse.body; // Native mesh coordinates, separate from pickup reach.
        const auto rotation = actor->K2_GetActorRotation();
        const std::array<float, 3> angles{static_cast<float>(rotation.GetPitch()),
            static_cast<float>(rotation.GetYaw()), static_cast<float>(rotation.GetRoll())};
        const std::array<float, 3> delta{std::remainder(target_angles[0] - angles[0], 360.0f),
            std::remainder(target_angles[1] - angles[1], 360.0f), std::remainder(target_angles[2] - angles[2], 360.0f)};
        const auto& prior = replica.pose;
        if (std::hypot(point[0] - prior.x, point[1] - prior.y, point[2] - prior.z) < 0.1f &&
            std::max({std::abs(delta[0]), std::abs(delta[1]), std::abs(delta[2])}) < 0.1f) return;
        const Pose next{std::lerp(prior.x, point[0], blend), std::lerp(prior.y, point[1], blend),
                        std::lerp(prior.z, point[2], blend), angles[1] + delta[1] * blend};
        FHitResult hit{};
        if (actor->K2_SetActorLocationAndRotation({next.x, next.y, next.z},
            {angles[0] + delta[0] * blend, next.yaw, angles[2] + delta[2] * blend}, false, hit, true)) {
            replica.pose = next;
        }
    }

    /// Copies the stock sound markers without invoking the original notify objects.
    static void read_enemy_sounds(Replica& replica, UObject* clip, const ActionAnimation& action) {
        const auto end = action_clip_end(action, replica.playback.length);
        const auto rows = animation_rows({clip->GetClassPrivate(), clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 128);
        auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAAN_PlayEnemySe"));
        if (!usable(type)) return;
        for (std::int32_t index = 0; index < rows.count && replica.sound_count < replica.sound_marks.size(); ++index) {
            const auto event = rows.row(index);
            auto* notify = animation_field<UObject*>(event, L"Notify", L"ObjectProperty").value_or(nullptr);
            if (!usable(notify) || notify->GetClassPrivate() != type) continue;
            const auto time = action_notify_time(event, action.clip_start, end);
            const AnimRow data{type, notify};
            const auto kind = animation_field<std::uint8_t>(data, L"Kind", L"EnumProperty")
                .value_or(animation_field<std::uint8_t>(data, L"Kind", L"ByteProperty").value_or(255));
            const auto id = animation_field<std::int32_t>(data, L"ID", L"IntProperty");
            if (!time || kind > 7 || !id || *id < 0 || *id > 63) continue;
            const auto tail = replica.sound_marks.begin() + replica.sound_count;
            if (std::any_of(replica.sound_marks.begin(), tail, [&](const SoundMark& mark) {
                return mark.kind == kind && mark.id == *id && std::abs(mark.at - *time) < 0.001f;
            })) continue;
            replica.sound_marks[replica.sound_count++] = {*time, kind, *id};
        }
    }

    /// A replica is rooted at the mesh's feet. Repair only a failed stock footstep lookup.
    static void resolve_footstep_surface(AActor* actor, UObject* audio) {
        const FName surface(L"SurfaceType", FNAME_Find);
        const auto params = animation_rows({audio->GetClassPrivate(), audio}, L"InstanceParameters",
                                           L"/Script/Engine.AudioComponentParam", 32);
        bool missing = false;
        for (std::int32_t i = 0; i < params.count; ++i) {
            const auto row = params.row(i);
            if (animation_field<FName>(row, L"ParamName", L"NameProperty") != surface) continue;
            missing = animation_field<std::int32_t>(row, L"IntParam", L"IntProperty") == -1;
            break;
        }
        if (!missing || surface == FName{}) return;

        auto* lib = find(L"/Script/MadeInAbyss.Default__LibCollision");
        auto* trace = function(L"/Script/MadeInAbyss.LibCollision:GetSurfaceTypeFrom2Points", 4, 48, true);
        auto* set = function(L"/Script/Engine.AudioComponent:SetIntParameter", 2, 16);
        if (!usable(lib) || !trace || trace->GetOuterPrivate() != lib->GetClassPrivate() || !set ||
            !audio->IsA(static_cast<UClass*>(set->GetOuterPrivate()))) return;
        using Point = std::array<float, 3>;
        const auto bytes = trace->GetParmsSize();
        auto* context = scalar(trace, L"WorldContext", L"ObjectProperty", sizeof(UObject*), bytes);
        auto* start = scalar(trace, L"StartLocation", L"StructProperty", sizeof(Point), bytes);
        auto* end = scalar(trace, L"EndLocation", L"StructProperty", sizeof(Point), bytes);
        auto* result = scalar(trace, L"ReturnValue", L"IntProperty", sizeof(std::int32_t), bytes);
        auto* name = scalar(set, L"InName", L"NameProperty", sizeof(FName), set->GetParmsSize());
        auto* value = scalar(set, L"inInt", L"IntProperty", sizeof(std::int32_t), set->GetParmsSize());
        auto* vector = find(L"/Script/CoreUObject.Vector");
        if (!context || !start || !end || !result || !name || !value || !usable(vector) ||
            static_cast<FStructProperty*>(start)->GetStruct().Get() != vector ||
            static_cast<FStructProperty*>(end)->GetStruct().Get() != vector) return;

        const auto foot = actor_pose(actor);
        if (!finite(foot)) return;
        alignas(16) std::array<std::byte, 48> frame{};
        *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = actor;
        *start->ContainerPtrToValuePtr<Point>(frame.data()) = {foot.x, foot.y, foot.z + 30.0f};
        *end->ContainerPtrToValuePtr<Point>(frame.data()) = {foot.x, foot.y, foot.z - 30.0f};
        lib->ProcessEvent(trace, frame.data());
        const auto type = *result->ContainerPtrToValuePtr<std::int32_t>(frame.data());
        if (type < 0 || type >= 63 || !usable(audio)) return; // EPhysicalSurface::SurfaceType_Max
        frame = {};
        *name->ContainerPtrToValuePtr<FName>(frame.data()) = surface;
        *value->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = type;
        audio->ProcessEvent(set, frame.data());
    }

    /// Lets the stock audio path handle attachment, attenuation, and sound switches.
    static bool play_enemy_sound(AActor* actor, std::string_view bank, const SoundMark& mark) {
        auto* sound = load_typed_asset(bank, L"/Script/Engine.SoundCue", L"SoundCue");
        auto* get = function(L"/Script/MadeInAbyss.MIASingletonObject:GetInstance", 1, 16, true);
        auto* play = function(L"/Script/MadeInAbyss.MIASingletonObject:PlayEnemySe", 5, 48);
        auto* defaults = find(L"/Script/MadeInAbyss.Default__MIASingletonObject");
        if (!sound || !get || !play || !usable(defaults) || !object_field(actor, L"RootComponent") ||
            get->GetOuterPrivate() != defaults->GetClassPrivate() || play->GetOuterPrivate() != defaults->GetClassPrivate()) {
            return false;
        }
        auto* instance_out = scalar(get, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), get->GetParmsSize());
        const auto size = play->GetParmsSize();
        auto* source = scalar(play, L"Actor", L"ObjectProperty", sizeof(UObject*), size);
        auto* cue = scalar(play, L"SoundCue", L"ObjectProperty", sizeof(UObject*), size);
        auto* kind = scalar(play, L"Kind", L"IntProperty", sizeof(mark.kind), size);
        auto* id = scalar(play, L"ID", L"IntProperty", sizeof(mark.id), size);
        auto* audio = scalar(play, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        if (!instance_out || !source || !cue || !kind || !id || !audio) return false;
        alignas(16) std::array<std::byte, 48> frame{};
        defaults->ProcessEvent(get, frame.data());
        auto* instance = *instance_out->ContainerPtrToValuePtr<UObject*>(frame.data());
        if (!usable(instance) || !instance->IsA(defaults->GetClassPrivate())) return false;
        frame = {};
        *source->ContainerPtrToValuePtr<UObject*>(frame.data()) = actor;
        *cue->ContainerPtrToValuePtr<UObject*>(frame.data()) = sound;
        *kind->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = mark.kind;
        *id->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = mark.id;
        instance->ProcessEvent(play, frame.data());
        auto* component = *audio->ContainerPtrToValuePtr<UObject*>(frame.data());
        if (!usable(component)) return false;
        if (mark.kind == 0 && object_field(component, L"Sound") == sound &&
            object_field(component, L"AttachParent") == object_field(actor, L"RootComponent"))
            resolve_footstep_surface(actor, component); // EEnemySeKind::FOOTSTEP
        return true;
    }

    /// Plays newly crossed markers, including each loop, without replaying missed audio.
    void present_enemy_sounds(AActor* actor, Replica& replica, float phase, GameBridge::Log log) {
        if (!replica.sound_count || !replica.presentation || replica.presentation->sound_bank.empty()) return;
        const auto& sound_bank = replica.presentation->sound_bank;
        const bool wrapped = replica.animation->looping && phase + 0.01f < replica.sound_phase;
        const float previous = wrapped ? -1.0f : replica.sound_phase;
        if (phase < previous) return;
        replica.sound_phase = phase;
        for (std::size_t index = 0; index < replica.sound_count; ++index) {
            const auto& mark = replica.sound_marks[index];
            if (mark.at > previous && mark.at <= phase && phase - mark.at <= 0.18f &&
                play_enemy_sound(actor, sound_bank, mark) && log && !reported_sound_) {
                reported_sound_ = true;
                log(("Host enemy stock sound presented: " + sound_bank).c_str());
            }
        }
    }

    /// Death can use a separate airborne or status montage. Never replay the interrupted attack.
    static bool native_death_montage(AActor* actor, UObject* current, UObject* requested) {
        if (!usable(current)) return false;
        if (current == requested) return true;
        for (const auto* slot : {L"DeadAsset", L"NumbnessDeadAsset", L"AirDeadAnim",
                                 L"FallDeadAsset", L"GroundDeadMontage"})
            if (current == object_field(actor, slot)) return true;
        return false;
    }

    /// Sample the stock mesh, not the spawner, capsule or a predicted ground plane.
    static void sample_fall(Source& source, EnemyVisual& row, AActor* actor, UObject* body, ULONGLONG now) {
        std::array<float, 3> point{}, rotation{};
        if (!body || !components(body, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point) ||
            !components(body, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", rotation)) return;
        const Pose pose{point[0], point[1], point[2], rotation[1]};
        if (!finite(pose) || !std::isfinite(rotation[0]) || !std::isfinite(rotation[2])) return;
        row.pose = pose;
        row.flight_angles = flight_angles(rotation);
        if (!row.settling) return;
        // A Stinger can begin Die_End while still several metres in the air.
        // Require a stable sample window even when the movement mode changes first.
        if (!source.still_since || source.still_angles != row.flight_angles ||
            loot_distance_squared(source.still_pose, pose) > 0.25f ||
            std::abs(std::remainder(source.still_pose.yaw - pose.yaw, 360.f)) > 0.5f ||
            native_bool(object_field(actor, L"CharacterMovement"), L"/Script/Engine.NavMovementComponent:IsFalling")) {
            source.still_since = now;
            source.still_pose = pose;
            source.still_angles = row.flight_angles;
            return;
        }
        if (now - source.still_since < 160) return;
        row.settling = false;
        row.landed = true;
        source.death_until = std::max(now + 400, source.clip_until);
    }

    /// Follow the actual stock section transitions until landing. Static deaths still play only once.
    static void record_death(Source& source, EnemyVisual& previous, UWorld* world, ULONGLONG now) {
        const bool active = source.death_until != 0;
        if (active && (source.death_until <= now || !stock_airborne_enemy_death(previous))) return;
        auto* actor = static_cast<AActor*>(source.live.Get());
        if (!usable(actor) || actor->GetWorld() != world) {
            if (active) source.death_until = std::min(source.death_until, now + 200);
            return;
        }
        if (source.in_finisher(actor)) {
            source.last_living_at = 0;
            return;
        }
        if (!active) {
            const auto health = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
            if (!health || *health > 0.0f) return;
            source.last_living_at = 0;
        }
        auto* body = object_field(actor, L"Mesh");
        auto* montage = animation_object(actor, L"/Script/MadeInAbyss.MIAEnemyBase:GetDeadMontage");
        auto sample = capture_action(actor);
        if (sample && !native_death_montage(actor, sample->montage, montage)) sample.reset();
        if (!sample && !active) sample = sample_montage(montage, 0.0f, 1.0f);
        if (!sample || sample->rate <= 0.0f) {
            if (active) sample_fall(source, previous, actor, body, now);
            return;
        }
        const auto asset = item_name(sample->sequence->GetPathName());
        const auto phase = stock_fall_phase(previous.mesh, asset);
        const auto* skeleton = object_field(object_field(body, L"SkeletalMesh"), L"Skeleton");
        const auto duration = (sample->clip_end - sample->clip_start) / sample->rate;
        const bool looping = phase == FallPhase::loop;
        if ((sample->looping && !looping) || !skeleton || object_field(sample->sequence, L"Skeleton") != skeleton ||
            !stock_enemy_animation(previous.mesh, asset) || !std::isfinite(duration) ||
            duration <= 0.0f || duration > 15.0f) return;
        if (active && previous.animation && previous.animation->asset == asset) {
            sample_fall(source, previous, actor, body, now);
            return;
        }
        if (active && (phase == FallPhase::none || phase == FallPhase::start || previous.settling)) return;
        if (++source.animation.instance == 0) ++source.animation.instance;
        previous.health.current = 0.0f;
        previous.animation = std::make_shared<ActionAnimation>(ActionAnimation{asset, source.animation.instance,
            sample->position, sample->rate, sample->clip_start, sample->clip_end, 0.0f, looping});
        source.clip_until = now + static_cast<ULONGLONG>(std::ceil(duration * 1000.0f)) + 400;
        source.death_until = phase == FallPhase::none ? source.clip_until : now + 15000;
        source.still_since = 0;
        previous.settling = phase == FallPhase::end;
        previous.landed = false;
        if (phase != FallPhase::none) sample_fall(source, previous, actor, body, now);
    }

    /// Selects a nearby authored BlendSpace sample for the stock enemy's current movement input.
    static std::optional<ActionSample> locomotion(AActor* actor, UObject* skeleton) {
        auto* body = object_field(actor, L"Mesh");
        auto* anim = animation_object(body, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        auto* ai = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAAnimAIBase"));
        if (!anim || !usable(ai) || !anim->IsA(ai)) return std::nullopt;

        const AnimRow state{anim->GetClassPrivate(), anim}; // Inherited stock AI graph inputs.
        static const FName bird_graph(L"ABP_EnemyBird_C", FNAME_Add);
        const bool flying = state.type->GetNamePrivate() == bird_graph;
        const auto speed = animation_field<float>(state, flying ? L"FlySpeed" : L"WalkSpeed",
                                                  L"FloatProperty").value_or(0.0f);
        const auto direction = flying ? 0.0f :
            animation_field<float>(state, L"WalkAimAngle", L"FloatProperty").value_or(0.0f);
        if (!std::isfinite(speed) || !std::isfinite(direction)) return std::nullopt;
        auto* space = enemy_flag(anim, L"bIsDash").value_or(false) ? object_field(anim, L"IdleDash") : nullptr;
        if (!space) space = object_field(anim, L"IdleWalkRun");
        if (!space) space = object_field(actor, L"IdleWalkRunAsset");
        if (!space) space = object_field(object_field(actor, L"HumanWeaponSet"), L"EquipedIdleWalkRun");
        return movement_sample(space, skeleton, speed, direction);
    }

    static std::optional<ActionSample> movement_sample(UObject* space, UObject* skeleton, float speed, float direction) {
        if (!space || object_field(space, L"Skeleton") != skeleton) return std::nullopt;

        // BS_1530_IdleWalkRun has 18 samples. Rejecting the blend also loses its walk and turn notifies.
        constexpr std::int32_t MaxEnemyBlendSamples = 18;
        const auto rows = animation_rows({space->GetClassPrivate(), space}, L"SampleData",
                                         L"/Script/Engine.BlendSample", MaxEnemyBlendSamples);
        const float axis = std::clamp(std::abs(speed), 0.0f, 1.0f); // Stock enemy Speed axis is normalized.
        const float angle = axis > 0.05f ? std::remainder(direction, 360.0f) / 90.0f : 0.0f;
        float nearest = std::numeric_limits<float>::infinity();
        std::optional<ActionSample> selected;
        for (std::int32_t index = 0; index < rows.count; ++index) {
            const auto row = rows.row(index);
            const auto value = animation_field<std::array<float, 3>>(row, L"SampleValue", L"StructProperty");
            if (!value || !std::isfinite((*value)[0]) || !std::isfinite((*value)[1])) continue;
            const float dx = (*value)[0] - axis, dy = (*value)[1] / 90.0f - angle;
            const float distance = dx * dx + dy * dy;
            if (distance >= nearest) continue;
            auto* clip = animation_field<UObject*>(row, L"Animation", L"ObjectProperty").value_or(nullptr);
            const auto length = action_length(clip);
            if (!length || object_field(clip, L"Skeleton") != skeleton) continue;
            const auto scale = animation_field<float>({clip->GetClassPrivate(), clip}, L"RateScale", L"FloatProperty");
            const auto sample_scale = animation_field<float>(row, L"RateScale", L"FloatProperty");
            const float rate = scale.value_or(1.0f) * sample_scale.value_or(1.0f);
            if (!std::isfinite(rate) || rate < 0.0f || rate > 16.0f) continue;
            nearest = distance;
            selected = ActionSample{nullptr, clip, 0.0f, 0.0f, 0.0f, rate, 0.0f, *length, true};
        }
        return selected;
    }

    /// Check the stock section link once per enemy montage. Complex section graphs stay host-driven.
    static bool self_linked_section(UObject* montage) {
        const auto sections = animation_rows({montage->GetClassPrivate(), montage}, L"CompositeSections",
                                             L"/Script/Engine.CompositeSection", 1);
        if (sections.count != 1) return false;
        const auto row = sections.row(0);
        const auto name = animation_field<FName>(row, L"SectionName", L"NameProperty");
        const auto next = animation_field<FName>(row, L"NextSectionName", L"NameProperty");
        const auto link = animation_field<float>(row, L"LinkValue", L"FloatProperty");
        return name && next && link && enemy_section_loops(*name, *next, *link);
    }

    /// Observes hostile actor poses on the host. The receiver will never run these stock animation events.
    void sample_animation(AActor* actor, UObject* asset, std::string_view mesh, AnimationSource& source, ULONGLONG now) {
        auto* skeleton = object_field(asset, L"Skeleton");
        auto sample = skeleton ? capture_action(actor) : std::nullopt;
        if (mesh == StockCorpseWeeperMesh) bird_poses_.observe(actor, sample ? sample->montage : nullptr, now);
        std::string path; // Filled only for a new stock asset or a changed descriptor.
        if (sample && object_field(sample->sequence, L"Skeleton") != skeleton) sample.reset();
        if (sample && (!source.descriptor || !source.clip.matches(sample->sequence))) {
            path = item_name(sample->sequence->GetPathName());
            if (!stock_enemy_animation(mesh, path)) {
                path.clear();
                sample.reset();
            }
        }
        if (!sample && skeleton) sample = locomotion(actor, skeleton);
        if (!sample) {
            source.descriptor.reset();
            return;
        }
        const bool same_montage = sample->montage ? source.montage.matches(sample->montage) : !source.montage.address;
        const bool section_loop = sample->sole_segment && sample->montage &&
            (same_montage && source.descriptor ? source.descriptor->looping : self_linked_section(sample->montage));
        sample->looping |= section_loop;
        const bool started = !source.descriptor || !same_montage || !source.clip.matches(sample->sequence) ||
            source.segment != sample->segment_start ||
            enemy_segment_restarted(source.elapsed, sample->segment_elapsed, sample->clip_end - sample->clip_start, section_loop) ||
            source.descriptor->clip_start != sample->clip_start || source.descriptor->clip_end != sample->clip_end;
        source.segment = sample->segment_start;
        source.elapsed = sample->segment_elapsed;
        if (!started && std::abs(source.descriptor->play_rate - sample->rate) <= 0.05f &&
            source.descriptor->looping == sample->looping) return;

        if (path.empty()) {
            path = source.descriptor && source.clip.matches(sample->sequence) ? source.descriptor->asset :
                item_name(sample->sequence->GetPathName());
        }
        if (!stock_enemy_animation(mesh, path)) {
            source.descriptor.reset();
            return;
        }
        if (started && ++source.instance == 0) ++source.instance;
        source.montage = sample->montage ? EffectIdentity(sample->montage) : EffectIdentity{};
        source.clip = EffectIdentity(sample->sequence);
        const float fade = sample->montage ? montage_blend_out(sample->montage) : 0.0f;
        source.descriptor = std::make_shared<ActionAnimation>(ActionAnimation{std::move(path), source.instance,
            sample->position, sample->rate, sample->clip_start, sample->clip_end, fade, sample->looping});
    }

    /// Advances host-selected sequences on the inert mesh using the existing paused visual samplers.
    void present_animation(AActor* actor, Replica& replica, const std::shared_ptr<const ActionAnimation>& incoming,
                           ULONGLONG now, GameBridge::Log log, bool pending = false) {
        const auto phase_at = [&] {
            return action_pose_time(presentation_timing(replica.playback, *replica.animation), replica.playback.length,
                                    now - replica.playback.started_at);
        };
        if (incoming != replica.animation && (!incoming || !replica.animation ||
            incoming->instance != replica.animation->instance || incoming->asset != replica.animation->asset)) {
            replica.timed.clear(); // A blend can delay the next clip. Stop the outgoing emitter immediately.
            replica.notifies.clear();
        }
        if (incoming != replica.animation && (replica.health.current <= 0.0f || replica.montage.disabled ||
                                              now >= replica.montage.blend_until)) {
            const auto prior = replica.animation;
            const bool retime = incoming && prior && incoming->instance == prior->instance && incoming->asset == prior->asset &&
                                replica.playback.length > 0.0f;
            const float retained = retime ? phase_at() : 0.0f;
            replica.animation = incoming;
            if (retime) {
                replica.playback.start_position = retained;
                replica.playback.started_at = now;
            } else {
                replica.playback = {};
                replica.sound_count = 0;
                replica.sound_phase = -1.0f;
                replica.bursts.clear();
                replica.burst_phase = -1.0f;
                auto* body = object_field(actor, L"SkeletalMeshComponent");
                auto* skeleton = object_field(object_field(body, L"SkeletalMesh"), L"Skeleton");
                auto* clip = incoming && stock_enemy_animation(replica.mesh, incoming->asset) ?
                    load_typed_asset(incoming->asset, L"/Script/Engine.AnimSequence", L"AnimSequence") : nullptr;
                const auto length = action_length(clip);
                if (length && body && skeleton && object_field(clip, L"Skeleton") == skeleton &&
                    incoming->clip_start < action_clip_end(*incoming, *length)) {
                    const float phase = action_pose_time(*incoming, *length, 0);
                    const auto blend = prior ? action_blend_ms(prior->blend_out) : DefaultActionBlendMs;
                    if (play_montage(body, replica.montage, clip, *length, phase, now, blend, replica.vine_aim.instance(body))) {
                        replica.playback.length = *length;
                        replica.playback.started_at = now;
                    } else {
                        replica.montage.disabled = true;
                        replica.playback = prepare_action(body, clip, *length, now);
                    }
                    replica.playback.start_position = phase;
                    if (replica.playback.length > 0.0f && incoming != replica.idle) {
                        read_enemy_sounds(replica, clip, *incoming);
                        const bool web = incoming->asset == "/Game/MadeInAbyss/Enemies/1070Gokouge/Animations/A_1070_Shot.A_1070_Shot";
                        read_action_particles(replica.playback, clip, *incoming, web, nullptr, &replica.bursts, sdk_map, body);
                        if (!pending && replica.health.current > 0.0f) {
                            replica.timed.read(clip, *incoming, *length, sdk_map);
                            replica.notifies.read(clip, *incoming, *length);
                        }
                    }
                }
            }
        }
        if (!replica.animation || replica.playback.length <= 0.0f) return;
        const float phase = phase_at();
        const bool displayed = replica.montage.disabled ? seek_sequence(replica.playback, phase) : seek_montage(replica.montage, phase);
        if (!displayed) { replica.timed.clear(); replica.notifies.clear(); }
        if (displayed) {
            present_enemy_sounds(actor, replica, phase, log);
            const bool wrapped = replica.animation->looping && phase + 0.01f < replica.burst_phase;
            replica.timed.show(actor, phase, wrapped);
            if (!pending && replica.health.current > 0) replica.notifies.show(actor, phase, wrapped);
            if (wrapped) {
                for (auto& cue : replica.bursts) cue.played = false;
            }
            replica.burst_phase = phase;
            for (auto& cue : replica.bursts) play_action_particle(cue, actor, phase, replica.animation->play_rate);
        }
        if (displayed && log && replica.animation != replica.idle) {
            if (!reported_animation_) {
                reported_animation_ = true;
                log(("Host enemy stock animation presented: " + replica.animation->asset).c_str());
            }
            if (!replica.animation->looping && !reported_action_) {
                reported_action_ = true;
                log(("Host enemy stock action presented: " + replica.animation->asset).c_str());
            }
        }
    }

    struct IdlePose {
        FWeakObjectPtr clip;
        std::shared_ptr<const ActionAnimation> loop;
    };

    /// The inert mesh has no AI graph. Read the neutral sample from the same cooked
    /// IdleWalkRunAsset as the stock setting, without loading an enemy Blueprint.
    std::shared_ptr<const ActionAnimation> idle_loop(UObject* mesh, const std::string& path) {
        constexpr std::string_view Root = "/Game/MadeInAbyss/Enemies/";
        const auto family = stock_enemy_animation_family(path);
        auto* skeleton = object_field(mesh, L"Skeleton");
        if (!skeleton || !family.starts_with(Root) || family.size() < Root.size() + 4) return {};
        auto& cached = idle_poses_[path];
        if (cached.loop) {
            auto* clip = cached.clip.Get();
            // A stock sequence can lack a weak serial. Never dereference a cached raw address.
            if (!usable(clip)) clip = load_typed_asset(cached.loop->asset, L"/Script/Engine.AnimSequence", L"AnimSequence");
            if (usable(clip) && object_field(clip, L"Skeleton") == skeleton) {
                cached.clip = clip;
                return cached.loop;
            }
            cached = {};
        }

        // These families do not ship A_<id>_Idle. The last column is the same stock
        // neutral sequence to use if the reflected blend data is unavailable.
        struct Neutral { std::string_view folder; const char* blend; bool one_axis; const char* sequence; };
        static constexpr Neutral defaults[] = {
            {"1120Madokajaku", "IdleWalkRun", true, "Move_Glide"},
            {"1170BlueBird", "IdleWalkRun", true, "Hover_Idle"},
            {"1180Fuchiitachi", "IdleWalkRun", false, "Wait"},
            {"1190Frog", "IdleWalkRun_A", true, "Idle_A"},
            {"1220Suzumushi", "Walk2D", false, "Idle_A"},
            {"1230Yamori", "IdleWalkRun", false, "Idle_A"},
            {"1300Takaashigani", "IdleWalkRun", false, "Idle_B"},
            {"1310LeafySeadragon", "Walk2D", false, "Fwd"},
            {"1320Ryugunotsukai", "Walk2D", false, "Forward"},
        };
        const auto id = std::string(family.substr(Root.size(), 4));
        const auto selected = std::ranges::find(defaults, family.substr(Root.size()), &Neutral::folder);
        const auto suffix = selected != std::end(defaults) ? selected->sequence :
            (path == DeepOzenMesh || path == DeepBondrewdMesh) ? "Idle1" :
            path == StoryFights[7].mesh ? "Idle_1" : path == StockCorpseWeeperMesh ? "Idle_Neck" :
            path == StockSplitjawMesh ? "Wait" : "Idle";
        const auto object = "A_" + id + "_" + suffix;
        auto clip_path = path == DeepTiareMesh ? std::string(DeepTiareIdle) :
                         std::string(family) + "/Animations/" + object + "." + object;
        if (!stock_enemy_animation(path, clip_path)) return {};
        const auto sequence = [&] { return load_typed_asset(clip_path, L"/Script/Engine.AnimSequence", L"AnimSequence"); };
        const bool special = selected != std::end(defaults);
        auto* clip = special ? nullptr : sequence();
        float rate = 1.0f;
        if (!clip) {
            // Probe only a local blend in the already checked family. Never load an actor class.
            const auto name = "BS_" + id + "_" + (special ? selected->blend : "IdleWalkRun");
            const auto asset = std::string(family) + "/BlendSpaces/" + name + "." + name;
            const auto blend = [&](bool one_axis) {
                return one_axis ? load_typed_asset(asset, L"/Script/Engine.BlendSpace1D", L"BlendSpace1D") :
                                  load_typed_asset(asset, L"/Script/Engine.BlendSpace", L"BlendSpace");
            };
            const bool one_axis = special && selected->one_axis;
            auto* space = blend(one_axis);
            if (!space) space = blend(!one_axis);
            if (const auto sample = movement_sample(space, skeleton, 0.0f, 0.0f)) {
                // Modded blends may replace the neutral clip, but not redirect playback outside this folder.
                if (!usable(sample->sequence) || !std::isfinite(sample->rate) || sample->rate <= 0.0f || sample->rate > 16.0f)
                    return {};
                const auto local = item_name(sample->sequence->GetPathName());
                const auto directory = std::string(family) + "/Animations/";
                if (!stock_enemy_animation(path, local) || !local.starts_with(directory) ||
                    local.find('/', directory.size()) != std::string::npos) return {};
                clip_path = local;
                clip = sample->sequence;
                rate = sample->rate;
            } else if (special) {
                clip = sequence();
            }
        }
        const auto length = action_length(clip);
        if (!length || object_field(clip, L"Skeleton") != skeleton) return {};
        cached.clip = clip;
        cached.loop = std::make_shared<ActionAnimation>(ActionAnimation{clip_path, 0, 0, rate, 0, *length, 0, true});
        return cached.loop;
    }

public:
    // BP_GM_DeadEnemy changes the actual Mesh to WorldStatic. In
    // particular, bPhyColsDisableDeath clears both movement responses.
    // The live capsule and the dismantling prompt are different shapes.
    static CorpseSurface corpse_surface(AActor* actor, UObject* body) {
        CorpseSurface surface;
        if (!usable(actor) || !body || body->GetOuterPrivate()!=actor) return surface;
        std::array<float,3> scale{};
        if (components(body,L"/Script/Engine.SceneComponent:K2_GetComponentScale",scale) &&
            scale[0]>=.1f && scale[0]<=2.5f &&
            std::abs(scale[0]-scale[1])<.001f && std::abs(scale[0]-scale[2])<.001f)
            surface.scale=static_cast<std::uint8_t>(std::lround(scale[0]*100.f));
        if (!actor->GetActorEnableCollision() || enemy_flag(actor,L"bPhyColsDisableDeath")==true ||
            Blocker::get_enum(body,L"/Script/Engine.PrimitiveComponent:GetCollisionObjectType")!=0) return surface;
        const auto mode=Blocker::get_enum(body,L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled");
        if (mode==1 || mode==3) {
            surface.players=Blocker::player_response(body)==Blocker::Block;
            surface.companions=Blocker::player_response(body,{},30)==Blocker::Block;
        }
        return surface;
    }

    static void bind_carcass(AActor* actor, UObject* body, UObject* mesh, CorpseSurface surface) {
        actor->SetActorEnableCollision(false);
        if (body && mesh && set_visual_scale(body,surface.scale*.01f))
            bind_enemy_collision(actor,body,mesh,Collision::carcass,surface);
    }

private:
    /// Use the shipped physics asset for both the living enemy and its dismantleable body.
    static bool bind_enemy_collision(AActor* actor, UObject* body, UObject* mesh, Collision mode,
                                     CorpseSurface surface = {}) {
        if (mode != Collision::shell) {
            auto* physics = object_field(mesh, L"PhysicsAsset");
            auto* physics_type = static_cast<UClass*>(find(L"/Script/Engine.PhysicsAsset"));
            if (!physics || !usable(physics_type) || !physics->IsA(physics_type)) return false;
        }
        if (mode == Collision::pawn && !prevent_character_base(body)) return false;
        constexpr std::uint8_t WorldStatic = 0, Pawn = 2;
        constexpr std::uint8_t PawnPlayer = 29, PawnCharacter = 30; // Stock GameTraceChannel16 and 17.
        constexpr std::uint8_t EnemyBody = 20, DynamicItem = 23; // Stock MIA_EnemyMesh and firearm round channels.
        constexpr std::uint8_t Ignore = 0, Block = 2; // UE4.25 ECollisionResponse.
        constexpr std::uint8_t QueryOnly = 1; // UE4.25 ECollisionEnabled, no simulated body.

        /// Stock collision enums may be reflected as an enum or as a byte carrying an enum.
        const auto field = [](UFunction* call, const wchar_t* name) {
            const auto size = call->GetParmsSize();
            auto* result = scalar(call, name, L"EnumProperty", 1, size);
            return result ? result : scalar(call, name, L"ByteProperty", 1, size);
        };
        const auto set = [&](const wchar_t* path, const wchar_t* name, std::uint8_t value) {
            auto* call = function(path, 1, 8); // Single enum setter on PrimitiveComponent.
            auto* input = call && body->IsA(static_cast<UClass*>(call->GetOuterPrivate())) ? field(call, name) : nullptr;
            if (!input) return false;
            alignas(16) std::array<std::byte, 8> frame{}; // Reflected call storage, including any padding.
            *input->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = value;
            body->ProcessEvent(call, frame.data());
            return true;
        };
        const auto object_type = mode == Collision::carcass ? WorldStatic : mode == Collision::pawn ? Pawn : EnemyBody;
        if (!set(L"/Script/Engine.PrimitiveComponent:SetCollisionResponseToAllChannels", L"NewResponse", Ignore) ||
            !set(L"/Script/Engine.PrimitiveComponent:SetCollisionObjectType", L"Channel", object_type)) return false;

        auto* overlap = function(L"/Script/Engine.PrimitiveComponent:SetGenerateOverlapEvents", 1, 8);
        if (!overlap || !body->IsA(static_cast<UClass*>(overlap->GetOuterPrivate()))) return false;
        auto* generate = scalar(overlap, L"bInGenerateOverlapEvents", L"BoolProperty", 1, overlap->GetParmsSize());
        if (!generate) return false;
        alignas(16) std::array<std::byte, 8> frame{};
        static_cast<FBoolProperty*>(generate)->SetPropertyValueInContainer(frame.data(), false);
        body->ProcessEvent(overlap, frame.data());

        auto* response = function(L"/Script/Engine.PrimitiveComponent:SetCollisionResponseToChannel", 2, 8);
        auto* channel = response && body->IsA(static_cast<UClass*>(response->GetOuterPrivate())) ?
            field(response, L"Channel") : nullptr;
        auto* change = channel ? field(response, L"NewResponse") : nullptr;
        if (!change) return false;
        // BP_GM_DeadEnemy enables overlap with WorldDynamic for DemolitionCollision.
        // Keep cosmetic bodies query-only and never dispatch local gameplay events.
        if (mode == Collision::carcass) {
            constexpr std::uint8_t WorldDynamic = 1, Overlap = 1;
            frame.fill(std::byte{});
            *channel->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = WorldDynamic;
            *change->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = Overlap;
            body->ProcessEvent(response, frame.data());
        }
        for (const auto collision_channel : {Pawn, PawnPlayer, PawnCharacter, DynamicItem}) {
            // Birds block only the projectile query channel.
            if (mode == Collision::carcass) {
                if (!(collision_channel==PawnPlayer && surface.players) &&
                    !(collision_channel==PawnCharacter && surface.companions)) continue;
            } else if ((mode == Collision::bird) != (collision_channel == DynamicItem)) continue;
            frame.fill(std::byte{});
            *channel->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = collision_channel;
            *change->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = Block;
            body->ProcessEvent(response, frame.data());
        }
        if (!set(L"/Script/Engine.PrimitiveComponent:SetCollisionEnabled", L"NewType", QueryOnly)) return false;

        auto* read = function(L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled", 1, 8);
        auto* result = read && body->IsA(static_cast<UClass*>(read->GetOuterPrivate())) ?
            field(read, L"ReturnValue") : nullptr;
        if (!result) return false;
        actor->SetActorEnableCollision(true);
        frame.fill(std::byte{});
        body->ProcessEvent(read, frame.data());
        const bool ready = *result->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) == QueryOnly;
        if (!ready) actor->SetActorEnableCollision(false);
        return ready;
    }

    /// BP_1300TakaashiganiSetting uses a separate convex surface. Keep the legs and
    /// other ordinary enemy contacts unwalkable, and leave the stock mesh responsible for hits.
    static FWeakObjectPtr footing_shell(UWorld* world, UObject* body, Pose pose) {
        // This platform follows Spine even off screen. The stock 1300 refreshes its bones
        // there too, while a default mesh actor leaves the shell at the reference pose.
        auto* tick = scalar(body, L"VisibilityBasedAnimTickOption", L"EnumProperty", sizeof(std::uint8_t),
                            body->GetClassPrivate()->GetPropertiesSize());
        constexpr std::uint8_t AlwaysTickPoseAndRefreshBones = 0; // UE 4.25 EVisibilityBasedAnimTickOption.
        if (tick) *tick->ContainerPtrToValuePtr<std::uint8_t>(body) = AlwaysTickPoseAndRefreshBones;
        constexpr auto path = "/Game/MadeInAbyss/Enemies/1300Takaashigani/Meshes/S_1300_Body_Col.S_1300_Body_Col";
        auto* mesh = load_typed_asset(path, L"/Script/Engine.StaticMesh", L"StaticMesh");
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.StaticMeshActor"));
        auto* actor = mesh && usable(type) ? spawn_actor(world, type, pose, true) : nullptr;
        if (!usable(actor)) return {};
        actor->SetActorHiddenInGame(true);
        actor->SetActorTickEnabled(false);
        auto* shell = object_field(actor, L"StaticMeshComponent");
        HeldItemAppearance offset;
        offset.location[0] = 113.f;
        offset.rotation[0] = 90.f;
        if (shell && bind_item_static_mesh(shell, mesh) && attach_part(shell, body, FName(L"Spine", FNAME_Find)) &&
            apply_item_offset(shell, offset) && bind_enemy_collision(actor, shell, mesh, Collision::shell) && renew(actor)) {
            const auto id = enemy_identity(actor);
            if (id.Get() == actor) return id;
        }
        actor->K2_DestroyActor();
        return {};
    }

    static void retire_shell(Replica& replica) {
        if (auto* shell = static_cast<AActor*>(replica.shell.Get()); usable(shell)) {
            shell->SetActorEnableCollision(false);
            shell->K2_DestroyActor();
        }
        replica.shell = FWeakObjectPtr{};
    }

    /// The live moth selector and the late-join carcass share the same material definitions.
    static bool bind_moth_variant(UObject* body, const EnemyVisual& enemy) {
        if (enemy.moth_variant == MothVariant::stock_1200) return true;
        if (enemy.mesh != StockMothMesh || enemy.moth_variant > MothVariant::strength_sucker) return false;
        return apply_enemy_materials(body, enemy.mesh, enemy.moth_variant == MothVariant::strength_sucker ? 1202 : 1201);
    }

    // A tracked Stingerhead comes out after the ice gives way. Its stock
    // OnFloorBreak owns the mesh, collision and effect. OnTimeup would also
    // run the local player's failure sequence or create a second pack.
    static void show_open_ice(UWorld* world, std::uint64_t key, GameBridge::Log log) {
        constexpr auto creature = L"/Game/MadeInAbyss/Enemies/1150KasshoGashira/AI/BP_1150Kassho.BP_1150Kassho_C";
        constexpr auto spawn = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnKassho.BP_SpawnKassho_C";
        if (!world || !key) return;
        const auto world_path = world->GetPathName();
        if (!world_path.starts_with(MapDirectory)) return;
        const auto map = travel_level(std::wstring_view(world_path).substr(0, world_path.find(L'.')));
        if (map != 41 && map != 46 && map != 47) return;
        const auto level = std::to_wstring(map);
        auto path = std::wstring(MapDirectory) + level + L"/Enemies/M" + level + L"_Enemies.M" + level +
                    L"_Enemies:PersistentLevel.Spawn_Kassho_A";
        while (guest_spawn_native::placement_key(path) != key) {
            if (path.back() == L'C') return;
            ++path.back();
        }
        auto* site = find(path.c_str());
        if (!usable(site) || site->GetWorld()!=world || !site->HasAnyFlags(RF_WasLoaded) ||
            site->GetClassPrivate()->GetPathName()!=spawn || site->GetPathName()!=path ||
            !spawns_only(site,creature) || enemy_flag(site,L"bEventBattle")!=false ||
            enemy_flag(site,L"bRidingOnCap")!=false || enemy_flag(site,L"bIsBreaked")!=false ||
            enemy_flag(site,L"bIsSpawned")!=false) return;
        auto* cover = object_field(site,L"StaticMesh");
        auto* trigger = object_field(site,L"OverlapCollision");
        auto* target = object_field(site,L"BulletCheckCollision");
        auto* play = site->GetFunctionByNameInChain(L"OnFloorBreak");
        const AnimRow row{site->GetClassPrivate(),site};
        const auto hp = animation_field<float>(row,L"Life",L"FloatProperty");
        if (!cover || !trigger || !target || cover->GetOuterPrivate()!=site || trigger->GetOuterPrivate()!=site ||
            target->GetOuterPrivate()!=site || enemy_flag(cover,L"bVisible")!=true || !hp || !(*hp>0) ||
            hp!=animation_field<float>(row,L"MaxLife",L"FloatProperty") || !usable(play) ||
            play->GetNumParms() || play->GetParmsSize() || !play->HasAnyFunctionFlags(FUNC_BlueprintEvent)) return;
        constexpr auto set = L"/Script/Engine.PrimitiveComponent:SetCollisionEnabled";
        const auto mode = Blocker::get_enum(trigger,L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled");
        if (!mode || !*mode || !Blocker::set_enum(trigger,set,L"NewType",0)) return;
        if (!Blocker::set_enum(target,set,L"NewType",0)) {
            Blocker::set_enum(trigger,set,L"NewType",*mode);
            return;
        }
        site->ProcessEvent(play,nullptr);
        if (log) log("Displayed the shared Stingerhead ice break.");
    }

    /// Loads a typed stock mesh without spawning an enemy brain or controller.
    bool spawn(UWorld* world, const EnemyVisual& enemy, GameBridge::Log log, const GuestEnemyView* handoff) {
        const bool swimming = stock_fish_mesh(enemy.mesh);
        auto* mesh = (stock_enemy_mesh(enemy.mesh) || swimming || story_fight(enemy.mesh)) ?
            load_typed_asset(enemy.mesh, L"/Script/Engine.SkeletalMesh", L"SkeletalMesh") : nullptr;
        auto* type = static_cast<UClass*>(find(MeshActorClass));
        const auto start = handoff ? handoff->transfer_pose(enemy) : enemy.pose;
        auto* actor = mesh && usable(type) ? spawn_actor(world, type, start) : nullptr;
        if (!usable(actor)) {
            return false;
        }
        actor->SetActorEnableCollision(false);
        actor->SetActorTickEnabled(false);
        auto* body = object_field(actor, L"SkeletalMeshComponent");
        // Swarm-shockers exclude every physics body from bounds. Their stock character uses
        // the mesh bounds instead. Apply that policy before the new component builds its render state.
        const auto* bounds = stock_array_view(object_field(mesh, L"PhysicsAsset"), L"BoundsBodies",
                                              L"IntProperty", sizeof(std::int32_t));
        if (body && bounds && bounds->Num() == 0) {
            if (auto* fixed = scalar(body, L"bComponentUseFixedSkelBounds", L"BoolProperty", 1,
                                     body->GetClassPrivate()->GetPropertiesSize()))
                static_cast<FBoolProperty*>(fixed)->SetPropertyValueInContainer(body, true);
        }
        if (body && bind_mesh(body, mesh) && bind_moth_variant(body, enemy) && renew(actor)) {
            Replica replica{enemy.mesh, {}, start, enemy.pose, enemy.health, enemy.moth_variant};
            replica.actor = actor;
            if (swimming) {
                if (replica.actor.Get() == actor && set_visual_scale(body, enemy.swim_scale * .01f) &&
                    SwimmingFish::animate(body, mesh, enemy.mesh)) {
                    replica.swim_scale = enemy.swim_scale;
                    replicas_.emplace(enemy.id, std::move(replica));
                    return true;
                }
                actor->K2_DestroyActor();
                return false;
            }
            replica.presentation = enemy.presentation;
            if (enemy.mesh == enemy_materials::Mesh1150 && enemy.health.current > 0 && enemy.presentation)
                show_open_ice(world, enemy.presentation->gauge_site, log);
            if (enemy.health.current > 0 && enemy.mesh != DeepOzenMesh)
                replica.volumes = melee_volumes(body, mesh);
            if (replica.presentation && replica.presentation->material_id)
                apply_enemy_materials(body, enemy.mesh, replica.presentation->material_id);
            if (replica.presentation && replica.presentation->scale_percent != 100)
                set_visual_scale(body, replica.presentation->scale_percent * 0.01f);
            if (replica.actor.Get() == actor) {
                if (const auto* fight = story_fight(enemy.mesh); fight && !fight->face.empty()) {
                    auto* face = load_typed_asset(std::string(fight->face), L"/Script/Engine.SkeletalMesh", L"SkeletalMesh");
                    if (face) replica.story_face = spawn_part(world, type, body, enemy.pose, {face, {}, true});
                    if (!replica.story_face.Get()) {
                        actor->K2_DestroyActor();
                        return false;
                    }
                    if (handoff) {
                        if (const auto* weapon = handoff->challenge_weapon(enemy.id))
                            replica.story_weapon = spawn_held_visual(world, body, enemy.pose, *weapon);
                    }
                }
                if (replica.presentation && replica.presentation->max_draw_distance > 0.0f) {
                    set_draw_distance(body, replica.presentation->max_draw_distance);
                }
                // The stock plant graph supplies its own idle and aim.
                replica.idle_checked = stock_vine_stopper_mesh(enemy.mesh) && replica.vine_aim.bind(body, mesh, enemy.vine_aim);
                if (enemy.health.current > 0.0f && enemy.mesh != DeepOzenMesh) {
                    const auto mode = enemy.mesh == StockCorpseWeeperMesh ? Collision::bird : Collision::pawn;
                    const bool collision = bind_enemy_collision(actor, body, mesh, mode);
                    if (collision && mode == Collision::pawn && enemy.presentation && enemy.presentation->movement &&
                        !enemy.presentation->movement->mesh_blocks) Blocker::player_response(body, Blocker::Ignore);
                    if (enemy.mesh == "/Game/MadeInAbyss/Enemies/1300Takaashigani/Meshes/SK_1300_Body.SK_1300_Body") {
                        replica.shell = footing_shell(world, body, start);
                        if (!replica.shell.Get() && log) log("Footing-slicer shell collision was unavailable.");
                    }
                    if (log && stock_silkfang_mesh(enemy.mesh)) {
                        log(collision ? "Guest Silkfang stock movement collision enabled." :
                                        "Guest Silkfang stock movement collision unavailable.");
                    }
                    if (log && !reported_collision_) {
                        reported_collision_ = true;
                        log(collision ? "Guest enemy stock pawn collision enabled." :
                                        "Guest enemy stock pawn collision unavailable for this mesh.");
                    }
                }
                replicas_.emplace(enemy.id, std::move(replica));
                return true;
            }
        }
        actor->K2_DestroyActor();
        return false;
    }

    /// Never touches actors belonging to the local game or the host's AI.
    static void retire(Replica& replica) {
        retire_blocker(replica);
        retire_shell(replica);
        replica.label.clear();
        replica.poison.clear();
        replica.timed.clear();
        replica.notifies.clear();
        for (auto* child : {replica.story_face.Get(), replica.story_weapon.Get()})
            if (usable(child)) static_cast<AActor*>(child)->K2_DestroyActor();
        if (auto* actor = static_cast<AActor*>(replica.actor.Get()); usable(actor)) {
            actor->SetActorEnableCollision(false);
            actor->SetActorHiddenInGame(true);
            actor->K2_DestroyActor();
        }
    }

    SharedViewDistance range_{10'000.f}; // 100 m for short-range creatures, preserving longer stock ranges.
    std::vector<Source> sources_; // Bounded current capture identities.
    enemy_labels::Territories territories_;
    std::unordered_map<std::uint32_t, Replica> replicas_; // Owned guest visual actors.
    std::unordered_map<std::string, IdlePose> idle_poses_; // Verified once per live mesh family member.
    std::unordered_map<std::uint32_t, ULONGLONG> spawn_retries_; // A failing asset must not starve the rest of the current roster.
    EnemyView captured_; // Last roster and transforms to attach animation-only changes to.
    std::uint32_t next_id_{}; // Avoids reusing previous world identities.
    ULONGLONG next_animation_sample_{}; // Rate limit short active-stock-montage checks.
    ULONGLONG last_pose_slot_{}; // Coalesces several rendered frames in one network tick.
    ULONGLONG next_renew_{}; // Keeps only currently visible proxies alive.
    ULONGLONG shown_at_{}; // Last visual frame for interpolation.
    bool reported_animation_{}; // One successful authoritative visual binding per map.
    bool reported_action_{}; // One successful one-shot action binding per map.
    bool reported_{}; // One spawn confirmation per visited map.
    bool reported_fade_{};
    bool reported_collision_{}; // One physics-query configuration confirmation per map.
    bool reported_sound_{}; // One stock audio confirmation per map.
    UObject* prior_melee_item_{}; // Identity only. Never dereferenced after this frame.
    std::uint32_t prior_melee_attack_{}; // A different swing starts a new sample.
    ULONGLONG prior_melee_at_{};
    std::array<std::optional<MeleePoint>, 3> prior_melee_center_{}; // Group0, Group1 and pick capsule.
    struct MeleeSample {
        unsigned frames{};
        bool swept{}, nearby{}, rejected{}, contact{};
    } melee_sample_;
};

/// Adds one transient modular part and ties it to the body's transform or pose.
FWeakObjectPtr spawn_part(UWorld* world, UClass* type, UObject* body, Pose pose, const CosmeticPart& part, UObject* mount) {
    auto* child = spawn_actor(world, type, pose);
    FWeakObjectPtr identity;
    if (!usable(child)) {
        return identity;
    }
    child->SetActorEnableCollision(false);
    child->SetActorTickEnabled(false);
    auto* component = object_field(child, L"SkeletalMeshComponent");
    if (component && bind_mesh(component, part.asset) &&
        attach_part(component, mount ? mount : body, part.socket) &&
        (!part.follow_pose || use_body_pose(component, body)) && renew(child)) {
        identity = child;
        if (identity.Get() == child) {
            return identity;
        }
    }
    child->K2_DestroyActor();
    return {};
}

#include "bird_clearance.inc"
#include "bird_strike_ignore.inc"
#include "bird_animal_contact.inc"
#include "bird_curse.inc"
#include "bird_companion_curse.inc"
std::optional<bool> checkpoint_player_tag(AActor* actor, const wchar_t* name);
#include "corpse_weeper_carry.inc"
#include "bird_ragdoll.inc"
#include "shared_glass_rocks.inc"
#include "shared_loot_native.inc"
#include "shared_loot_guest.inc"

// The stock attack notifies own the swing. Replaying OnHit would charge the
// weapon again. On a fresh HP receipt play only the local shake and the
// remaining montage pause, never an actor/world time change or a weapon timer.
class GuestHitFeedback {
    FWeakObjectPtr anim_, montage_;
    float rate_{}, paused_{};
    ULONGLONG until_{};
    std::uint32_t shown_{};

    static bool rate(UObject* anim, UObject* montage, float value) {
        auto* set = function(L"/Script/Engine.AnimInstance:Montage_SetPlayRate", 2, 16);
        if (!set || !anim->IsA(static_cast<UClass*>(set->GetOuterPrivate()))) return false;
        auto* clip = scalar(set,L"Montage",L"ObjectProperty",sizeof(montage),set->GetParmsSize());
        auto* speed = scalar(set,L"NewPlayRate",L"FloatProperty",sizeof(float),set->GetParmsSize());
        if (!clip || !speed) return false;
        alignas(16) std::array<std::byte,16> frame{};
        *clip->ContainerPtrToValuePtr<UObject*>(frame.data()) = montage;
        *speed->ContainerPtrToValuePtr<float>(frame.data()) = value;
        anim->ProcessEvent(set,frame.data());
        return true;
    }

    static std::optional<float> speed(UObject* anim, UObject* clip) {
        if (!usable(anim) || !usable(clip) ||
            animation_object(anim,L"/Script/Engine.AnimInstance:GetCurrentActiveMontage") != clip) return {};
        return montage_value(anim,clip,L"/Script/Engine.AnimInstance:Montage_GetPlayRate");
    }

    static bool fill_tag(UFunction* call, void* args, const wchar_t* field, FName name) {
        if (!call || name == FName{}) return false;
        const auto tag = menu_ui::struct_storage(call,args,call->GetParmsSize(),field,L"/Script/GameplayTags.GameplayTag");
        if (!tag.type || tag.type->GetStructureSize()!=sizeof(FName)) return false;
        auto* key = scalar(tag.type,L"TagName",L"NameProperty",sizeof(FName),sizeof(FName));
        if (!key) return false;
        *key->ContainerPtrToValuePtr<FName>(tag.data) = name;
        return true;
    }

public:
    void tick(ULONGLONG now, bool release = false) {
        if (!until_ || (!release && now < until_)) return;
        auto* anim = anim_.Get();
        auto* montage = montage_.Get();
        until_ = 0;
        if (speed(anim,montage) == paused_) rate(anim,montage,rate_);
    }
    void clear() { tick(0,true); shown_ = 0; }

    static FName attack_tag(AActor* player) {
        auto* weapon = object_field(holding_manager(player),L"CurrentHoldingItem");
        if (!weapon || object_field(weapon,L"Owner") != player) return {};
        const auto tag = menu_ui::struct_storage(weapon->GetClassPrivate(),weapon,weapon->GetClassPrivate()->GetPropertiesSize(),
            L"AttackTag",L"/Script/GameplayTags.GameplayTag");
        return tag.type ? animation_field<FName>({tag.type,tag.data},L"TagName",L"NameProperty").value_or(FName{}) : FName{};
    }

    static bool player_charge(AActor* player,const ActionCapture& action,bool pick,FName tag) {
        const auto expected=pick ? L"Attack.Seeker.Pickel.Normal.ChargeAttack1" :
                                   L"Attack.Seeker.Machete.Normal.ChargeAttack1";
        if (tag==FName{} || tag!=FName(expected,FNAME_Find) ||
            !guest_combat_world(player,player->GetWorld()) || !locally_controlled(object_field(player,L"Controller")) ||
            checkpoint_player_tag(player,L"Flag.IsInSequencer")!=false ||
            !native_bool(player,L"/Script/MadeInAbyss.MIASeekerBase:IsValidCurrentCombo")) return false;
        auto* anim=animation_object(object_field(player,L"Mesh"),L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        auto* playing=animation_object(anim,L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
        if (!playing || !action.montage.matches(playing) || playing->GetPathName()!=(pick ?
            L"/Game/MadeInAbyss/Characters/Seeker/Montages/Pickel/AM_Seeker_C_Pickel_QTE_Attack.AM_Seeker_C_Pickel_QTE_Attack" :
            L"/Game/MadeInAbyss/Characters/Seeker/Montages/Machete/AM_Seeker_C_Machete_QTE_Attack.AM_Seeker_C_Machete_QTE_Attack"))
            return false;
        auto* type=function(L"/Script/MadeInAbyss.MIASeekerBase:GetCurrentComboAttackType",1,8);
        auto* result=type ? scalar(type,L"ReturnValue",L"EnumProperty",1,type->GetParmsSize()) : nullptr;
        if (!result || !player->IsA(static_cast<UClass*>(type->GetOuterPrivate()))) return false;
        alignas(8) std::array<std::byte,8> args{};
        player->ProcessEvent(type,args.data());
        return *result->ContainerPtrToValuePtr<std::uint8_t>(args.data())==1; // EMIAComboAttackType::Charge
    }

    void show(AActor* player, const GuestMeleeContact& swing, const ActionCapture& action, bool alive, ULONGLONG now) {
        if (swing.hit.attack == shown_ || swing.hit.attack != action.instance || swing.tag == FName{} ||
            swing.expires <= now || swing.expires - now < 750 || !PeerHealthHud::living(player) ||
            !locally_controlled(object_field(player,L"Controller"))) return;
        auto* anim = animation_object(object_field(player,L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        auto* montage = animation_object(anim,L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
        if (!montage || !action.montage.matches(montage)) return;
        shown_ = swing.hit.attack;
        if (alive) {
            auto* shake = native_interface_method(player,L"/Script/MadeInAbyss.MIAPlayerInterface",
                L"/Script/MadeInAbyss.MIAPlayerInterface:PlayVibration",1,16);
            alignas(16) std::array<std::byte,16> args{};
            if (fill_tag(shake,args.data(),L"Tag",swing.tag)) player->ProcessEvent(shake,args.data());
        }
        auto* query = native_interface_method(player,L"/Script/MadeInAbyss.MIASeekerInterface",
            L"/Script/MadeInAbyss.MIASeekerInterface:GetMeleeAttackParamFromTag",2,512);
        alignas(16) std::array<std::byte,512> args{};
        if (!fill_tag(query,args.data(),L"AttackTag",swing.tag)) return;
        const auto param = menu_ui::struct_storage(query,args.data(),query->GetParmsSize(),
            L"ReturnValue",L"/Script/MadeInAbyss.MIASeekerAttackParam");
        if (!param.type) return;
        param.field->InitializeValue_InContainer(args.data());
        player->ProcessEvent(query,args.data());
        const auto stop = menu_ui::struct_storage(param.type,param.data,param.type->GetStructureSize(),
            L"HitStopParam",L"/Script/MadeInAbyss.MIAHitStopParam");
        float delay{}, dilation{};
        if (stop.type) {
            const AnimRow row{stop.type,stop.data};
            delay = animation_field<float>(row,L"HitStopDuration",L"FloatProperty").value_or(0.f);
            dilation = animation_field<float>(row,L"HitStopTimeDilation",L"FloatProperty").value_or(1.f);
        }
        param.field->DestroyValue_InContainer(args.data());
        if (!(delay>0.f && delay<=.3f && dilation>=0.f && dilation<1.f)) return;
        const auto end = swing.expires - 1000 + static_cast<ULONGLONG>(std::lround(delay*1000.f));
        if (end <= now) return;
        tick(now,true);
        const auto current = speed(anim,montage);
        if (!current || !(*current>0 && *current<=16)) return;
        anim_ = anim;
        montage_ = montage;
        if (anim_.Get()!=anim || montage_.Get()!=montage) return;
        rate_=*current;
        // UE 4.25 accumulates evaluation time while a playing montage has
        // a zero rate, then jumps through the rest of the attack on restore.
        // Keep the same montage running at a positive rate. A full stop
        // advances at most 0.3 ms of animation, including on observing peers.
        paused_=std::min(rate_,std::max(.001f,rate_*dilation));
        if (paused_==rate_) return;
        if (rate(anim,montage,paused_)) until_=end;
    }
};
#include "companion_capture.inc"

bool PeerHealthHud::borrowed_seats(AActor* player, std::array<bool, MaxStockCompanions>& result) {
    const auto* slots = stock_party_slots(stock_party_mode(player, player->GetWorld()));
    auto* entries = slots ? static_cast<UObject* const*>(slots->GetData()) : nullptr;
    if (entries && entries[0] == player) {
        for (std::size_t i = 0; i < result.size(); ++i) {
            auto* pawn = static_cast<AActor*>(entries[i + 1]);
            result[i] = usable(pawn) && CompanionCapture::borrowed(pawn);
        }
        return true;
    }
    return false;
}

// Both the owner's and the visiting players' active supporters occupy
// native Party seats. Keep their movement and camera settings local to
// those exact components, and restore them on reassignment or departure.
class NativePartySettings {
    struct Ledge {
        FWeakObjectPtr movement{};
        bool changed{};

        static FBoolProperty* field(UObject* move) {
            if (!usable(move)) return nullptr;
            const auto size = move->GetClassPrivate()->GetPropertiesSize();
            auto* property = scalar(move, L"bCanWalkOffLedges", L"BoolProperty", 1, size);
            if (!property) property = scalar(move, L"bCanWalkOffLedges", L"BoolProperty", 4, size);
            return static_cast<FBoolProperty*>(property);
        }
        void update(UObject* next) {
            auto* prior = movement.Get();
            if (prior == next && prior) return;
            if (changed) {
                if (auto* flag = field(prior); flag && !flag->GetPropertyValueInContainer(prior))
                    flag->SetPropertyValueInContainer(prior, true);
            }
            changed = false;
            movement = FWeakObjectPtr{};
            if (!next || !menu_ui::is_a(next, L"/Script/Engine.CharacterMovementComponent")) return;
            auto* flag = field(next);
            if (!flag) return;
            movement = next;
            if (movement.Get() == next && flag->GetPropertyValueInContainer(next)) {
                // UE's walking solver tries a lateral step when the floor
                // ends. Actual jumps, launches and falling keep their modes.
                flag->SetPropertyValueInContainer(next, false);
                changed = true;
            }
        }
    };
    // UCelSceneActor forwards camera visibility to the supporter's gear.
    struct Entry {
        FWeakObjectPtr component;
        float original{}, applied{};
        static float* distance(UObject* cel) {
            auto* field = usable(cel) ? scalar(cel, L"CameraFadeLength", L"FloatProperty", sizeof(float),
                                               cel->GetClassPrivate()->GetPropertiesSize()) : nullptr;
            return field ? field->ContainerPtrToValuePtr<float>(cel) : nullptr;
        }
        void restore() {
            if (auto* value = distance(component.Get()); value && *value == applied) *value = original;
            component = FWeakObjectPtr{};
        }
        void update(UObject* cel, float length) {
            if (component.Get() != cel) restore();
            auto* value = distance(cel);
            if (!value || !std::isfinite(*value)) return;
            if (!component.Get() || *value != applied) {
                original = *value;
                component = cel;
            }
            if (component.Get() == cel) *value = applied = std::max(original, length);
        }
    };
    std::array<Entry, MaxStockCompanions> seats_{};
    std::array<Ledge, MaxStockCompanions> ledges_{};
    ULONGLONG next_{};
public:
    void clear() {
        for (auto& seat : seats_) seat.restore();
        for (auto& ledge : ledges_) ledge.update(nullptr);
        next_ = 0;
    }
    void update(AActor* player, const PartyCamera& camera, Pose focus, ULONGLONG now, bool gameplay) {
        if (now < next_) return;
        next_ = now + 33;
        const auto* slots = stock_party_slots(stock_party_mode(player, player->GetWorld()));
        auto* party = slots ? static_cast<UObject* const*>(slots->GetData()) : nullptr;
        std::array<FWeakObjectPtr, MaxStockCompanions> pending{};
        for (std::size_t i = 0; i < seats_.size(); ++i) {
            auto* actor = party && party[0] == player ? static_cast<AActor*>(party[i + 1]) : nullptr;
            const bool supporter = usable(actor) && actor->GetWorld() == player->GetWorld() &&
                menu_ui::is_a(actor, L"/Script/MadeInAbyss.MIAAISupporterBase");
            auto* move = supporter && gameplay ? object_field(actor, L"CharacterMovement") : nullptr;
            if (move && move->GetOuterPrivate() == actor) pending[i] = move;
            if (ledges_[i].movement.Get() != pending[i].Get()) ledges_[i].update(nullptr);
            if (supporter && camera.available) {
                const auto at = actor_pose(actor);
                const auto shape = RemotePlayerCollision::measure(actor, at);
                if (shape && CameraFade::blocks(camera.eye, focus, at, shape->radius, shape->half_height)) {
                    auto* cel = object_field(actor, L"UCelChara");
                    if (cel && cel->GetOuterPrivate() == actor && stock_menu_flag(cel, L"UseCameraFade")) {
                        seats_[i].update(cel, std::hypot(at.x-camera.eye[0], at.y-camera.eye[1], at.z-camera.eye[2]) +
                                              shape->half_height);
                        continue;
                    }
                }
            }
            seats_[i].restore();
        }
        // A supporter may move into a lower seat on the same update.
        for (std::size_t i = 0; i < pending.size(); ++i)
            if (auto* move = pending[i].Get()) ledges_[i].update(move);
    }
};
#include "pvp_supporters.inc"
#include "companion_visual.inc"
#include "companion_guard.inc"
#include "player_reflections.inc"
#include "festive_hat.inc"
#include "player_checkpoint_native.inc"
#include "enemy_melee_result.inc"
#include "shared_loot_animation.inc"
#include "player_colors.inc"
#include "player_checkpoint_live.inc"

/// A balloon is consumed before the menu opens. Its ID can still be in the hand manager
/// until the menu closes. Check the saved bags here and when loading older checkpoints.
std::shared_ptr<const PlayerStockCheckpoint> recovery_stock(
    AActor* actor, std::shared_ptr<const PlayerStockCheckpoint> stock) {
    if (!stock || stock->selected_item == recovery_selection(*stock, 0)) return stock;
    auto corrected = std::make_shared<PlayerStockCheckpoint>(*stock);
    corrected->selected_item = recovery_selection(*stock, checkpoint_native::selected_weapon(status_manager(actor)));
    return corrected;
}

/// Sample the possessed pawn at the save event, independently of the lower-rate network caches.
std::optional<PlayerCheckpoint> capture_recovery(AActor* actor, MapId map, std::uint32_t level, Campaign campaign) {
    if (!usable(actor) || !map || !supported_level(level)) return std::nullopt;
    const auto health = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
    if (!health || !(*health > 0)) return std::nullopt;
    PlayerCheckpoint point{map, level, campaign, actor_pose(actor)};
    point.pose.velocity = {};
    point.vitals = read_vitals(status_manager(actor), *health);
    point.stock = recovery_stock(actor, capture_player_stock(actor));
    point.live = capture_player_live(actor);
    if (!finite(point.pose) || !point.stock || !point.live || !point.vitals ||
        !valid_player_vitals(*point.vitals) || !valid_player_details(point)) return std::nullopt;
    return point;
}

// Old checkpoints and late movement packets can contain midair coordinates without a climb flag.
bool supported_position(AActor* actor, const Pose& p) {
    if (!finite(p)) return false;
    const auto half = native_float(object_field(actor, L"CapsuleComponent"),
                                   L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
    if (!half || !(*half > 0.f)) return false;
    bool supported = false;
    stock_visibility(actor, {p.x,p.y,p.z}, {p.x,p.y,p.z - *half - 30.f},
                     std::array{actor}, {}, false, &supported);
    return supported;
}

// K2_FindFloor sweeps the live pawn's capsule at the candidate without reusing CurrentFloor.
bool recovery_floor(AActor* player, const Pose& at, bool last_standing) {
    if (!finite(at)) return false;
    using Point = std::array<float,3>;
    auto* move = object_field(player,L"CharacterMovement");
    auto* query = function(L"/Script/Engine.CharacterMovementComponent:K2_FindFloor",2,192);
    auto* type = static_cast<UScriptStruct*>(find(L"/Script/Engine.FindFloorResult"));
    if (!move || move->GetOuterPrivate()!=player || !query || !usable(type) ||
        !move->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return false;
    const auto size = type->GetStructureSize();
    auto* origin = scalar(query,L"CapsuleLocation",L"StructProperty",sizeof(Point),query->GetParmsSize());
    auto* result = scalar(query,L"FloorResult",L"StructProperty",size,query->GetParmsSize());
    if (!origin || !result || static_cast<FStructProperty*>(result)->GetStruct().Get()!=type) return false;
    alignas(16) std::array<std::byte,192> frame{};
    *origin->ContainerPtrToValuePtr<Point>(frame.data()) = {at.x,at.y,at.z};
    move->ProcessEvent(query,frame.data());
    auto* floor = result->ContainerPtrToValuePtr<void>(frame.data());
    const auto flag = [&](const wchar_t* key) {
        auto* bit = scalar(type,key,L"BoolProperty",1,size);
        if (!bit) bit = scalar(type,key,L"BoolProperty",4,size);
        return bit && static_cast<FBoolProperty*>(bit)->GetPropertyValueInContainer(floor);
    };
    if (!flag(L"bBlockingHit") || !flag(L"bWalkableFloor")) return false;
    if (!last_standing) return true;

    // Recheck the native standing witness from the new sweep center. The stored
    // LastStandingLocation already includes capsule height and can predate travel.
    auto* hit = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
    auto* field = usable(hit) ? scalar(type,L"HitResult",L"StructProperty",hit->GetStructureSize(),size) : nullptr;
    if (!field || static_cast<FStructProperty*>(field)->GetStruct().Get()!=hit) return false;
    const auto center = animation_field<Point>({hit,field->ContainerPtrToValuePtr<void>(floor)},L"Location",L"StructProperty");
    auto* capsule = object_field(player,L"CapsuleComponent");
    const auto half = native_float(capsule,L"/Script/Engine.CapsuleComponent:GetUnscaledCapsuleHalfHeight");
    const auto radius = native_float(capsule,L"/Script/Engine.CapsuleComponent:GetUnscaledCapsuleRadius");
    if (!center || !half || !radius || *radius<=0 || *half<*radius ||
        !std::ranges::all_of(*center,[](float v){return std::isfinite(v);})) return false;
    auto end = *center;
    end[2] -= *half + *radius;
    return stock_line_hit(player,*center,end,StockTrace::ik,std::array{player}) == true;
}

bool supported_checkpoint(AActor* actor, const PlayerCheckpoint& point) {
    return !(point.live && (point.live->flags & PlayerLiveCheckpoint::Climbing)) &&
           supported_position(actor, point.pose);
}

/// Restore the death checkpoint once. Refill gauges only after equipment has set the new maximum.
bool restore_retry_checkpoint(AActor* actor, const PlayerCheckpoint& point) {
    if (!usable(actor) || !finite(point.pose) || !point.stock || !point.live || !point.vitals ||
        !valid_player_details(point) || !valid_player_vitals(*point.vitals)) return false;
    const auto& at = point.pose;
    if (supported_checkpoint(actor, point)) {
        if (!actor->K2_TeleportTo({at.x, at.y, at.z}, {0.0, at.yaw, 0.0})) return false;
        const auto landed = actor_pose(actor);
        menu_ui::set(actor, L"/Script/MadeInAbyss.MIAPlayerBase:ASResetLocationInfo", L"Location",
                     L"StructProperty", std::array<float, 3>{landed.x, landed.y, landed.z});
    }
    const auto saved = recovery_stock(actor, point.stock);
    const auto matches = [&] {
        const auto current = capture_player_stock(actor);
        return current && current->matches_saved(*saved);
    };
    bool inventory = matches() || restore_player_stock(actor, *saved);
    // ChangeSelectItemById sets the ring selection, but the replacement pawn can still
    // display the weapon it spawned with. Change the hand once without consuming a stack.
    if (inventory && saved->selected_item > 0 && checkpoint_native::held_item_id(actor) != saved->selected_item)
        inventory = checkpoint_native::change_hand(actor, saved->selected_item);
    auto live = *point.live;
    live.clear_blue_poison();
    return restore_player_live(actor, live) && inventory && matches();
}
#include "player_status_particles.inc"
#include "party_challenge.inc"

/// Protects the callback code and native spawn detour for the process lifetime.
bool pin_callbacks() {
    HMODULE module{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                             reinterpret_cast<LPCWSTR>(&pin_callbacks), &module) != FALSE;
}

} // namespace

/// Owns engine handles on the game thread and exports only plain snapshots.
struct GameBridge::Impl {
    /// Authenticated multiplayer role, independent of the active enemy simulator.
    using SpawnRole = SessionRole;
    std::atomic<bool> session_running{false}; // Multiplayer menus keep this shared world running.
    std::atomic<bool> enemy_capture{false}; // Only the current map owner captures native combat for other players.
    std::atomic<bool> guest_triggers_host_spawns{false}; // Enabled only for the verified shipping executable.
    std::atomic<bool> guest_reports_stock_spawns{false}; // The installed gate can intercept local stock creation.
    SpawnRole spawn_role{SpawnRole::idle}; // Authenticated role, guarded by the mailbox.
    bool spawn_gate_ready{}; // Checked native hook, guarded by the mailbox.
    bool spawn_gate_attempted{}; // The game thread attempts installation once.
    std::shared_ptr<const EnemyView> local_enemy_view; // Published only when game-thread capture changes.
    /// One natural stock spawn observed on the guest's current map.
    struct SpawnNotice {
        MapId map{};
        std::uint64_t placement{}; // Identity of a cooked stock spawner.
        ULONGLONG retry_at{}, expires{};
    };

    std::vector<SpawnNotice> local_spawn_notices; // Native guest requests waiting for the session pump.
    std::vector<GuestSpawnRequest> pending_spawn_requests; // Authenticated requests waiting for the game thread.
    EnemyAuthority desired_enemy_authority; // Authenticated assignment, guarded by the mailbox.
    EnemyAuthority applied_enemy_authority; // Game-thread assignment used to identify replica changes.
    MapId enemy_spawn_map{}; // Current playable map included in the mailbox's spawn policy.
    std::shared_ptr<const EnemyView> desired_enemies; // Immutable remote snapshot shared by both threads.
    std::optional<EnemyView> pending_enemy_restore; // Retained roster for the next local capture tick after a handoff.
    RopeSeed pending_rope_seed; // An empty installation list can still be a valid assignment.
    float local_raid_time{};
    bool accepted_enemy_restore{}; // A repeated publication must not restore the same generation again.
    PeerId enemy_host{}; // Current map owner used for the shared encounter radius.
    MapId enemy_authority_map{}; // Reliable world lease, independent of render heartbeat freshness.
    std::vector<EnemyHit> local_hits; // Contacts from the guest's live stock weapon.
    /// Validated guest melee contact waiting for native target admission.
    struct PendingGuestStrike {
        GuestEnemyHit hit; // Session-validated contact, weapon damage and guest appearance.
        ULONGLONG expires{}; // The game thread can wait briefly for a native proxy slot.
    };
    std::vector<PendingGuestStrike> accepted_hits; // Network-validated intents for the host game thread.
    std::vector<PendingGuestStrike> pending_proxy_hits; // Game-thread-only strikes awaiting their matching pawn.
    static constexpr ULONGLONG PvpLifetime = 250; // Contact is only meaningful near the captured frame.
    std::atomic<std::uint32_t> pvp_rule{};
    PeerId pvp_local_id{}; // Shared under the mailbox lock.
    bool pvp_host{};
    std::atomic<std::uint32_t> last_pvp_attack{}; // Only an accepted swing is consumed.
    PvpSupporters pvp_supporters; // Game-thread threat deadlines and temporary supporter targets.
    StockMeleeSphere previous_pvp_sphere{}; // Previous active frame for swept contact.
    ULONGLONG previous_pvp_at{};
    std::uint32_t previous_pvp_swing{}; // A sweep must stay inside one action.
    std::optional<PvpContact> pvp_contact;
    ULONGLONG pvp_contact_until{};
    struct TimedPvpStrike {
        PvpStrike strike;
        ULONGLONG expires{};
    };
    std::vector<TimedPvpStrike> pvp_incoming;
    std::vector<TimedPvpStrike> pvp_approved;
    GuestEnemyView guest_enemy_view; // Suspends local ordinary enemies in the shared encounter.
    VisitorBossField visitor_field;
    OzenParty ozen_party;
    EnemyGuestTargets guest_targets; // Host owns each guest's native AI target and its stock party lease.
    PlayerZeroEnemyTargets player_zero_targets; // Owns the audited stock target substitutions on the host.
    EnemyCombatTargets combat_targets;
    GuestSpawnAuthority guest_spawn_authority; // Current same-map permissions for real stock host spawners.
    EnemyProjectileCapture projectile_capture; // Observes real host projectiles on the game thread.
    EnemyProjectileDisplay projectile_display; // Guest-only visual effects without stock projectile actors.
    PlayerThrows player_throws;
    EncounterEffects encounter_effects;
    BambooTraps bamboo_traps;
    struct QueuedCue { SceneCue cue; ULONGLONG expires; };
    std::vector<SceneCue> outgoing_cues;
    std::vector<QueuedCue> incoming_cues, pending_cues;
    std::vector<StockProjectileEvent> outgoing_projectiles;
    std::vector<StockProjectileEvent> incoming_projectiles;
    std::uint32_t incoming_projectile_appearance{}; // Matches the host appearance in the same party snapshot.
    std::vector<HostEnemyDamage> host_enemy_damage; // Confirmed stock attacks for the session pump.
    std::vector<EnemyDamage> incoming_enemy_damage; // Authenticated hits for the local native pawn.
    FWeakObjectPtr relayed_death_pawn_; ///< Local pawn whose lethal receipt can supply a stock death cause.
    std::uint16_t relayed_death_enemy_{}; ///< Native species ID, held only through that pawn's real death.
    SilkfangTrapBridge silkfang_trap; // Mirrors only the verified stock trap on its victim.
    struct BirdPursuit {
        FWeakObjectPtr pawn; ///< Exact native incarnation of this shared bird ID.
        CorpseWeeperCarry flight; ///< Owns only this bird's pursuit, steering and strike collision.
        BirdActorCollision collision; ///< Known moving actors the body can pass through.
        BirdAnimalContact animal_contact; ///< Last actual flight sample for native animal contact.
    };
    std::map<std::uint32_t, BirdPursuit> bird_pursuits; ///< Only living native birds in the current owner's roster.
    std::vector<FWeakObjectPtr> bird_wildlife_; ///< Stock enemies near an active bird, including outside the display roster.
    ULONGLONG next_bird_wildlife_{}; ///< Throttles the stock wildlife census.
    CorpseWeeperCarry captive_movement; ///< Only the locally owned captive's movement and animation lease.
    bool updating_birds{}, bird_cleanup_pending{}; ///< A stock death callback can run inside a native move.
    std::map<std::tuple<PeerId, std::uint8_t, std::uint32_t>, BirdRagdoll> fallen_allies; // Private physics actors, keyed by death rather than the living pawn.
    std::atomic<bool> carry_fallen_enabled{};
    std::vector<BirdBody> desired_bodies, reported_bodies; // Network snapshots and pending local witnesses, guarded by mailbox.
    std::array<FWeakObjectPtr, MaxStockCompanions + 1> reported_dead_pawns{}; // One report per native life, including duplicate death callbacks.
    std::uint32_t next_death_serial{};
    ULONGLONG next_party_life_check_{};
    std::uint32_t carrying_bird{}, grab_serial{}, shot_serial{}; // Current roster ID and lifetime counters.
    BirdCarry grip{}, abandoned_grip{}; // The latter prevents a blocked captive from reattaching to a stale grip.
    FWeakObjectPtr last_bullet; // Ignore parent and child callbacks for the same impact.
    ULONGLONG next_grab_check{}, grip_started_{}; ///< Local time this grip began or arrived from the map owner.
    ULONGLONG next_bird_target_report_{}; ///< Rate-limits changes to companion target availability.
    std::array<unsigned, 3> bird_supporter_counts{}; ///< Last counts recorded by the map owner's bird scan.
    float bird_pickup_z_{}; ///< Owner's bird height at contact, used to report the actual lift.
    std::uint32_t captive_appearance{}; // Peer visit to which this native grab belongs.
    bool bullet_hit_carrier{}; // Owner's own verified contact, consumed on the next native tick.
    std::optional<BirdShot> outgoing_bird_shot; // One interruption is sufficient for the active grip.
    std::optional<BirdShot> accepted_bird_shot; // Validated by the session before reaching the game thread.
    std::vector<HostSilkfangTrap> outgoing_silkfang_traps; // Host's game-thread receipts for the pump.
    std::vector<SilkfangTrap> incoming_silkfang_traps; // Guest's authenticated same-map binds and releases.
    std::vector<HostEnemyHitConfirmation> host_hit_confirmations; // Approved local guest impact cues.
    std::vector<EnemyHitConfirmation> incoming_hit_confirmations; // Guest impact cues awaiting the game thread.
    /// A stock hit and the player who already sees it through local combat.
    struct WitnessedHit {
        SharedHitEffect effect;
        PeerId exclude{};
    };
    struct ShotContact {
        EffectIdentity victim, wrapper;
        float before;
        SharedHitEffect effect;
    };
    std::optional<ShotContact> shot_contact; // Paired synchronous stock point and any-damage events.
    std::vector<WitnessedHit> witnessed_hits; // Host effects pending same-map delivery.
    std::vector<SharedHitEffect> observed_hits; // Authenticated cosmetic feedback awaiting the guest tick.
    MapId incoming_hit_confirmation_map{};
    MapId incoming_damage_map{}; // Each batch belongs to the world observed by the session.
    EnemyMirror enemy_mirror; // Owns the sampled and visual enemy identities on the game thread.
    SplitjawMusic splitjaw_music;
    SharedLootNative loot_native; // Real host stocks and reversible local pickup suppression.
    SharedLootDisplay loot_display; // Guest mirrors do not run stock native pickup code.
    SharedLootPrompt loot_prompt; // Existing stock interaction UI on the guest pawn.
    std::atomic<unsigned> loot_button{}; // Latched pickup shortcut and keyboard interaction edges.
    std::uint32_t stock_loot_request{}; // Exact prompted ID from a stock action on the game thread.
    /// Owns one guest's stock pickup or carve until the montage ends.
    struct LootAction {
        std::uint32_t id{}; // Cleared after dispatch, while the animation can still own movement.
        StockLootAnimation animation; // The exact dynamic montage with the stock contact marker.
        ULONGLONG expires_at{}; // Releases movement if native playback stalls.
    };
    LootMovementLock loot_movement; // Owns one stock controller input lock.
    LootHand loot_hand;
    std::optional<LootAction> loot_action; // At most one local loot interaction at a time.
    std::optional<LootView> host_loot; // Mailbox snapshot from the latest checked world scan.
    std::optional<LootView> solo_ropes; // Owner-only installation changes, never a replacement loot roster.
    std::shared_ptr<const LootView> desired_loot; // Mailbox snapshot from the authenticated host.
    std::uint32_t local_loot_request{}; // Chosen on the game thread from the current host view.
    std::vector<GuestLootClaim> accepted_loot_claims; // Bounded mailbox into the host game thread.
    std::vector<GuestMiningCompletion> accepted_mining; // Stock excavation reports awaiting host world validation.
    std::vector<MiningCompletion> local_mining; // Local stock completions awaiting the network pump.
    std::vector<GuestRouteRequest> accepted_routes;
    std::vector<RouteRequest> local_routes;
    std::vector<LootGrant> host_loot_grants; // Committed stock grants for the session pump.
    std::vector<LootGrant> loot_receipts; // Native writes confirmed on the game thread.
    std::vector<LootGrant> incoming_loot_grants; // Bounded mailbox into the guest game thread.
    std::vector<LootGrant> pending_loot_inventory; // Accepted grants awaiting a ready pawn or a measured shortfall.
    bool reset_loot_inventory{}; // Mailbox flag. Only the game thread can retire a pending batch.
    ULONGLONG next_loot_inventory{}; // A full backpack is checked at a low rate.
    bool reported_loot_{}; // Confirms a claimable floor pickup per visited map.
    ULONGLONG next_enemy_capture{}; // Limits game-world enemy discovery to five times per second.
    std::uint32_t last_contact_attack{};
    GuestHitFeedback guest_feedback;
    std::array<SwingContact, MaxSwingEnemies> contacted_enemies{};
    std::size_t contacted_count{};
    std::array<GuestMeleeContact, MaxPendingEnemyHits> melee_contacts{}; // Bounded recent world-space contacts.
    std::size_t next_melee_contact{}; // Rotating write index for the next segment of the local swing.
    /// Captures actual native health on either side of one stock EventSendDamage call.
    struct NativeEnemyReceipt {
        const void* frame{}; // Matches the corresponding ProcessEvent post callback.
        FWeakObjectPtr pawn; // Never follows a recycled native target.
        PeerId peer{}; // Only this guest receives the native damage.
        MapId map{}; // Host world when the strike began.
        std::uint32_t appearance{}; // Rejects a receipt after the target leaves or respawns.
        std::uint32_t enemy{};
        float before{};
        bool silkfang{}; // A QTE taking over the stock attack cancels this normal damage receipt.
        float landing{}; // Audited stock JumpPress damage before the proxy's own hit recovery.
        float damage{}; // BP_OnPostTakeDamage can exceed the proxy's remaining HP.
        EnemyImpact impact{}; // Snapshot AttackID before the sender can advance to a different attack.
    };
    struct LandingContact {
        PeerId peer;
        std::uint32_t appearance, enemy;
        ULONGLONG until;
    };
    std::vector<LandingContact> landings;
    std::vector<NativeEnemyReceipt> native_enemy_receipts; // At most one open receipt per proxy.
    std::vector<FWeakObjectPtr> refill_guest_targets; // Refill only proxies that took a stock hit.
    explicit Impl(Log logger) : log(logger) {}

    /// A connection can cancel this request while native map travel is in progress.
    struct RestoreRequest {
        PlayerCheckpoint checkpoint; // Host-selected destination and transform.
        ULONGLONG deadline{}; // Latest time at which this restore is valid.
        std::uint64_t generation{}; // Distinguishes work from a previous connection.
        bool travel_started{}; // Request at most one native map transition.
        bool same_map_only{}; // Menu teleports may never initiate stock map travel.
        bool joining{}, room_choice{}; // Only initial admission can yield to a native room selection.
        bool retry_grip{}; // Retry already restored inventory and gauges. Only resume the native movement.
        ULONGLONG landing_until{}, next_landing{}; // Streamed player starts may arrive after the pawn.
        bool reload_world{};
        FWeakObjectPtr previous_world{};
        bool guest_character{};
    };

    /// Snapshot data shared with the network update thread.
    mutable std::mutex mailbox;

    /// World teardown and shutdown share these queues. Keep retry and pending awards separate.
    void clear_encounter_mailbox_locked() {
        incoming_support.clear();
        outgoing_support.clear();
        local_enemy_view = {};
        local_spawn_notices.clear();
        pending_spawn_requests.clear();
        outgoing_projectiles.clear();
        incoming_projectiles.clear();
        incoming_projectile_appearance = 0;
        local_hits.clear();
        accepted_hits.clear();
        host_enemy_damage.clear();
        incoming_enemy_damage.clear();
        host_hit_confirmations.clear();
        incoming_hit_confirmations.clear();
        witnessed_hits.clear();
        observed_hits.clear();
        incoming_hit_confirmation_map = 0;
        incoming_damage_map = 0;
        host_loot.reset();
        solo_ropes.reset();
    }

    /// Retire requests from the old simulator. Already awarded inventory remains owed to this player.
    void clear_authority_mailbox_locked() {
        clear_encounter_mailbox_locked();
        pending_rope_seed = {};
        pending_enemy_restore.reset();
        accepted_enemy_restore = false;
        outgoing_bird_shot.reset();
        accepted_bird_shot.reset();
        incoming_silkfang_traps.clear();
        outgoing_silkfang_traps.clear();
        incoming_cues.clear();
        outgoing_cues.clear();
        desired_loot.reset();
        local_loot_request = 0;
        local_mining.clear();
        accepted_mining.clear();
        accepted_loot_claims.clear();
        // Native awards are already consumed. Only a session change may discard them.
        accepted_routes.clear();
        local_routes.clear();
    }

    template<class T>
    T take(T& pending) {
        const std::lock_guard lock(mailbox);
        return std::exchange(pending, T{});
    }

    template<class T>
    void enqueue_limited(std::vector<T>& queue, const std::vector<T>& incoming, std::size_t limit) {
        if (incoming.empty()) return;
        const std::lock_guard lock(mailbox);
        for (const auto& row : incoming) {
            if (queue.size() >= limit) break;
            queue.push_back(row);
        }
    }

    template<class T>
    void queue_impacts(MapId map_id, MapId& pending_map, std::vector<T>& pending, const std::vector<T>& incoming) {
        if (!map_id || incoming.empty()) return;
        const std::lock_guard lock(mailbox);
        if (pending_map != map_id) pending.clear();
        pending_map = map_id;
        for (const auto& impact : incoming) {
            if (pending.size() >= MaxPendingEnemyHits) break;
            pending.push_back(impact);
        }
    }

    std::optional<LocalPlayer> local;
    std::atomic<MapId> heal_map_{}; // One host-authorized heal latched for the playable local pawn.
    std::vector<RemotePlayer> desired;
    std::vector<PeerHealth> desired_health; // The connected party, including peers on other maps.
    std::shared_ptr<const MenuView> menu_view = std::make_shared<const MenuView>(); // Safe before Steam is ready.
    std::wstring title_version;
    std::atomic<bool> title_version_changed{};
    PartyChat chat;
    FightAlert fight_alert;
    std::atomic<std::uint64_t> fight_offer{};
    PlayerEmotes emotes;
    ULONGLONG wheel_closed_at{};
    std::atomic<SocialInput> social{SocialInput::none};
    std::atomic<ChatKey> chat_key{ChatKey::none};
    std::atomic<bool> chat_pending{};
    std::vector<ChatLine> incoming_chat;
    std::wstring outgoing_chat;
    std::atomic<unsigned> chat_epoch{};
    unsigned shown_chat_epoch{};
    std::vector<MenuCommand> menu_commands; // Completed clicks waiting for the session owner.
    std::vector<ServerSaveCommand> server_save_commands; // Operations run only on Unreal's game thread.
    ULONGLONG exit_deadline{}; // Wait for an active stock save or travel before leaving the world.
    std::uint64_t exit_request{}; // Request to acknowledge when the stock title is reached.
    bool title_dispatched{}; // Open the title exactly once per exit.
    bool save_on_close{}; // Fallback for a departure that did not already write a terminal capture.
    std::vector<ServerSaveResult> server_save_results; // Native completions for the lobby and roster.
    std::atomic<ULONGLONG> menu_toggle_until{0}; // F6 expires while stock gameplay is paused.
    std::atomic<bool> menu_close{false}; // Explicit menu close, including F8.
    std::atomic<bool> menu_escape{false}; // Escape dismisses a confirmation before the menu itself.
    enum class MenuSurface { closed, controls, browser };
    std::atomic<MenuSurface> menu_surface{MenuSurface::closed}; // Publish input ownership and browse state together.
    ULONGLONG local_at{};
    /// The exact player death and native simulation assignment that are allowed to survive a retry.
    struct PlayerDeath {
        MapId map{}; // The shared gameplay map before the death.
        Campaign campaign{};
        EffectIdentity pawn;
        ULONGLONG observed_at{};
        bool host_loot{};
        bool owner_enemies{};
        std::uint32_t generation{}; // Distinguishes successive guest owners on the same map.
        bool health_restored{}; // Never heal subsequent hits while waiting to publish a replacement.
        bool jumping_rock_down{}; // Confirmed by the map owner before this Retry.
    };
    std::optional<PlayerDeath> player_death; // Guarded by the network mailbox.
    std::vector<RemotePlayer> guardian_parties, guardian_updates; // Exchanged through the mailbox.
    CompanionGuards companion_guards;
    LiveSupport live_support;
    bool check_support_after_ai{};
    std::vector<SupportMessage> incoming_support, outgoing_support;
    std::optional<RestoreRequest> restore_request; // Pending local game-thread work.
    std::optional<bool> restore_result; // Consumed once by the network pump.
    std::uint64_t restore_generation{}; // Increasing request identity.

    /// Hook and shutdown state visible across threads.
    Log log{};
    bool registered{};
    bool proxy_death_guard{}; // Set before enabling game-thread callbacks that can admit a combat proxy.
    std::array<Hook::GlobalCallbackId, 6> callbacks{}; // Own only this bridge's loader registrations.
    UFunction* significance_query{};
    UFunction* combo_tick{};
    struct EmitterHook { UFunction* call{}; CallbackId id{InvalidCallbackId}; };
    std::array<EmitterHook, 2> emitter_hooks{};
    std::array<EmitterHook, 2> challenge_hooks{};
    bool challenge_aim{};
    void release_challenge_aim() {
        challenge_aim = false;
        for (auto& hook : challenge_hooks)
            if (hook.id != InvalidCallbackId) hook.call->UnregisterHook(std::exchange(hook.id, InvalidCallbackId));
    }
    // The gameplay player lookups run frequently on every map. Observe
    // them only while an incapacitated host still owns this fight.
    static void sync_challenge_aim(const std::shared_ptr<Impl>& shared, bool enabled) {
        if (shared->challenge_aim == enabled) return;
        if (!enabled) return shared->release_challenge_aim();
        if (!shared->active.load()) return;
        shared->challenge_aim = true;
        // Only Ozen's own aiming calls may follow a living fighter instead of the downed host.
        for (const bool pawn : {false,true}) {
            auto* call = function(pawn ? L"/Script/Engine.GameplayStatics:GetPlayerPawn" :
                                        L"/Script/Engine.GameplayStatics:GetPlayerCharacter", 3, 32, true);
            if (!call || call->GetOuterPrivate() != find(L"/Script/Engine.GameplayStatics")) continue;
            auto* index = scalar(call, L"PlayerIndex", L"IntProperty", 4, call->GetParmsSize());
            auto* context = scalar(call, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
            if (!index || !context || !scalar(call,L"ReturnValue",L"ObjectProperty",sizeof(AActor*),call->GetParmsSize())) continue;
            auto& aim = shared->challenge_hooks[pawn ? 1 : 0];
            aim.call = call;
            aim.id = call->RegisterPostHook([shared,call,index,context](UnrealScriptFunctionCallableContext& event, void*) {
                if (shared->game_thread.load() != GetCurrentThreadId() || !shared->ozen_party.down() ||
                    !shared->active.load() || !event.RESULT_DECL || event.TheStack.Node() != call) return;
                auto* data = event.TheStack.Locals();
                if (!data || *index->ContainerPtrToValuePtr<int>(data)) return;
                auto* caller = *context->ContainerPtrToValuePtr<UObject*>(data);
                if (auto* target = shared->ozen_party.aim(caller, *static_cast<AActor**>(event.RESULT_DECL), shared->guest_targets))
                    event.SetReturnValue(target);
            }, nullptr);
        }
    }
    EffectIdentity facing_ability{}, facing_montage{};
    FName facing_section{};
    CallbackId significance_hook{InvalidCallbackId};
    bool reported_party_views{};
    UFunction* territory_query{};
    CallbackId territory_hook{InvalidCallbackId};
    UFunction* nearby_query{};
    CallbackId nearby_hook{InvalidCallbackId};
    UFunction* crouch_distance_query{};
    CallbackId crouch_distance_hook{InvalidCallbackId};
    UFunction* rope_save_query{};
    CallbackId rope_save_hook{InvalidCallbackId};
    std::atomic<bool> cleanup_queued{};
    ULONGLONG next_cleanup{};
    std::atomic<bool> active{false};
    std::atomic<DWORD> game_thread{0};

    /// These identities, poses, and throttles belong to the game thread.
    AActor* pawn_hint{};
    FWeakObjectPtr pawn_identity; // Validates a retained pawn without dereferencing a stale address.
    UWorld* world_hint{};
    FWeakObjectPtr world_identity; // Valid through delayed seat retirement, even after clear_world drops the hint.
    UClass* player_class{};
    bool menu_session_running{}; // Last session role reconciled on the local game thread.
    bool applying_menu_pause{}; // A reflected pause call can issue another ProcessEvent.
    bool menu_pause_suppressed{}; // Restores the stock pause if the session ends inside the menu.
    MapId map{};
    std::uint32_t level{}; // Native travel ID if supported.
    Campaign campaign{}; // Game mode of the current possessed pawn.
    ULONGLONG possessed_at{}; // Earliest observation of the current pawn in this world.
    FWeakObjectPtr script_level; // Stock level that owns scripted travel, including same-map room changes.
    ULONGLONG next_level_lookup{}; // Retry only while the native level is still being constructed.
    ULONGLONG contact_after{}; // Earliest safe time to rearm remote movement capsules after a warp.
    ULONGLONG last_frame{};
    ULONGLONG next_pawn_check{}; // Earliest possession check during a pause in pawn ticks.
    ULONGLONG next_class_lookup{};
    ULONGLONG next_outfit_sample{}; // Avoid inspecting components on every movement frame.
    std::shared_ptr<const CharacterAppearance> outfit; // Reused until visible equipment changes.
    EffectIdentity captured_locomotion_clip; // Live asset identity, including assets without a weak serial.
    std::shared_ptr<const std::string> locomotion_animation; // Reused until the stock locomotion loop changes.
    ULONGLONG next_locomotion_sample{}; // Bounds reflected locomotion lookups.
    std::uint16_t sampled_rope_anchor{};
    struct RopeView {
        FWeakObjectPtr rider, anchor;
        ULONGLONG next{}, until{};
        std::optional<float> start_yaw;
    } rope_view;

    // Catch completes before the local TPS camera and its collision sweep have
    // necessarily updated. Recheck only this grip and stop on manual panning.
    void settle_rope_camera(AActor* rider, UObject* pc, ULONGLONG now) {
        if (!rope_view.until || now < rope_view.next) return;
        if (now > rope_view.until || rope_view.rider.Get() != rider || !locally_controlled(pc) ||
            !loot_native.gripped_anchor(rider,rope_view.anchor.Get(),true) ||
            stock_menu_flag(pc,L"bShowedMenu") || stock_menu_flag(pc,L"bIsEventPlay")) {
            rope_view = {};
            return;
        }
        rope_view.next = now + 100;
        std::array<float,3> rotation{};
        if (!components(pc,L"/Script/Engine.Controller:GetControlRotation",rotation)) return;
        if (rope_view.start_yaw && std::abs(std::remainder(rotation[1]-*rope_view.start_yaw,360.f)) > 8.f) {
            rope_view = {};
            return;
        }
        rope_view.start_yaw = rotation[1];
        const auto view = rope_restore_view(rider, pc, [&](const auto& start, const auto& end) {
            return stock_line_hit(rider, start, end, StockTrace::camera, std::array{rider});
        });
        if (view && menu_ui::set(pc,L"/Script/Engine.Controller:SetControlRotation",L"NewRotation",L"StructProperty",*view)) {
            rope_view = {};
            if (log) log("Turned the blocked rope camera toward an open sightline.");
        }
    }
    ULONGLONG next_head_sample{};
    HeadSample sampled_head{};
    Headlamp sampled_lamp{};
    Stride sampled_stride{}; ///< Latest inputs sampled from the active animation graph.
    std::shared_ptr<const ActionAnimation> captured_action; // Reused until an action transition.
    ActionCapture action_capture;
    ULONGLONG next_action_sample{}; // Bounds montage inspection to about 30 Hz.
    bool logged_action{}; // Confirms the first remote stock action without per-action logging.
    std::uint32_t logged_action_sounds{}; // Reports successful native audio by cue kind once per run.
    unsigned logged_action_particles{}; // Reports the first few stock cues to identify their actual templates.
    bool logged_remote_particle{}; // Confirms the first successful remote particle spawn.
    bool logged_remote_trail{}; // Confirms the first successful remote trail start.
    ULONGLONG next_held_sample{}; // Item checks run separately from the fast motion path.
    std::shared_ptr<const HeldItemAppearance> held_item; // Reused until the visible grip changes.
    PeerHealthHud health_hud; // Owns only the multiplayer widgets appended to the stock panel.
    MultiplayerMenu multiplayer_menu; // Owns the stock-styled F6 widget tree.
    SettingsMultiplayerTab settings_tab; // Adds a page to the current live Settings layout.
    TitleMultiplayerMenu title_multiplayer; // Adds the entry to the live title menu.
    PauseMultiplayerMenu pause_multiplayer; // Owns the extra row on the live system menu.
    StockLoadFilter stock_load;
    bool pause_overlay{}; // Keep the stock pause screen mounted while its server panel is open.
    std::atomic<bool> title_multiplayer_ready{false};
    FWeakObjectPtr settings_owner; // Local player controller while the Settings page is active.
    FWeakObjectPtr orth_selector; // The stock destination menu that owns keyboard focus in Orth.
    int settings_key_index{-1}; // Stock cursor recorded before Settings handles one key.
    bool stock_hud_hidden{}; // Follows the current local HUD's explicit hide/show events.
    bool party_hud_hidden{}; // A sequence can hide the stock HUD without animating its extra gauges.
    std::vector<PeerHealth> name_roster; // Reuses display names from the local Steam health roster.
    std::optional<PlayerHealth> sampled_health; // Last valid local character reading.
    std::optional<PlayerVitals> sampled_vitals; // Last complete checkpoint snapshot of the local gauges.
    std::shared_ptr<const PlayerStockCheckpoint> sampled_stock; // Inventory data is reused by unchanged snapshots.
    std::optional<PlayerLiveCheckpoint> sampled_live; // Map-local condition and action state.
    bool sampled_raid_traversal{}; // Actual rider tags, independent of the installation marker.
    ULONGLONG next_stock_sample{}; // Keeps inventory traversal off the movement cadence.
    ULONGLONG next_live_sample{}; // Captures climbing and conditions independently of inventory.
    ULONGLONG next_health_sample{}; // Limits native reads to once per tenth of a second.
    ULONGLONG next_health_hud{}; // Coalesces UI work outside the movement update frequency.
    std::optional<HeldItemAppearance> pending_grip; // A grip-only change waiting for a second matching sample.
    ULONGLONG next_effect_sample{}; // Throttles reflected attachment scans.
    EffectCapture observed_effects; // Uses serials to recognize retained live effects.
    std::shared_ptr<const CharacterEffects> effects; // Reused until the active set changes.
    bool logged_local_trail{}; // Reports useful trail evidence once per world.
    bool footstep_hook{}; // Whether the loader can report stock Blueprint notifications.
    bool logged_local_dust{}; // Confirms actual dust was observed once per world.
    UFunction* footstep_notify{}; // Exact stock Blueprint event, resolved once it loads.
    FProperty* footstep_mesh_arg{}; // Checked MeshComp position in its parameter block.
    ULONGLONG next_footstep_lookup{}; // Bounds lookups while the animation loads.
    void* footstep_frame{}; // Matches one stock notify's before and after callbacks.
    std::array<EffectIdentity, 128> footstep_children{}; // Attachments already present before the notify.
    std::size_t footstep_child_count{};
    std::array<RetainedFootstep, 4> footsteps{}; // Short bursts awaiting publication.
    ULONGLONG next_spawn{};
    ULONGLONG last_error{};
    std::unordered_map<PeerId, Proxy> proxies;
    FestiveHats hats;
    NativePartySettings native_party;
    std::atomic<bool> festive_enabled{};
    PlayerReflections player_reflections; // Owns the remote mesh entries in scoped reflections.
    PlayerMapPortraits player_map_portraits_; ///< Locally rendered head icons shared by both maps.
    PlayerMinimap player_minimap_; ///< Same-map icons on the stock HUD.
    PlayerDetailMap player_detail_map_; ///< Same-map icons on the stock detail map.
#include "map_stamps.inc"
    ULONGLONG next_player_map_{}; ///< Portrait maintenance, atlas calibration and full map refresh only.
    CompanionCapture companion_capture; // Only the local player's stock party can publish companions.
    CompanionDisplay companion_display; // Remote companions are visual actors owned by this bridge.
    std::atomic_flag busy = ATOMIC_FLAG_INIT;

    /// Publishes a stable, shared outfit snapshot rather than rebuilding it on each tick.
    std::shared_ptr<const CharacterAppearance> local_appearance(AActor* actor, Pose pose, ULONGLONG now) {
        if (now >= next_outfit_sample) {
            next_outfit_sample = now + 1000;
            const auto look = appearance(actor, pose);
            CharacterAppearance current{};
            current.meshes[0] = mesh_path(look.asset);
            if (!current.meshes[0].empty()) {
                if (campaign == Campaign::deep && current.meshes[0].starts_with(player_colors::SeekerMeshes))
                    current.colors = player_colors::capture(actor);
                for (std::size_t slot = 1; slot < look.parts.size(); ++slot) {
                    current.meshes[slot] = mesh_path(look.parts[slot].asset);
                }
                if (!outfit || !(*outfit == current)) {
                    outfit = std::make_shared<const CharacterAppearance>(std::move(current));
                }
            }
        }
        return outfit;
    }

    /// Only an asset change needs a reliable update. The two graph inputs follow the pose.
    void sample_locomotion(AActor* actor, LocalPlayer& player, ULONGLONG now) {
        if (now >= next_locomotion_sample) {
            next_locomotion_sample = now + 16;
            sampled_rope_anchor = loot_native.gripped_rope(actor);
            sampled_stride = {};
            auto* clip = capture_locomotion_clip(actor, sampled_stride, captured_locomotion_clip.weak.Get());
            if (!clip) {
                locomotion_animation.reset();
                captured_locomotion_clip = {};
            } else if (!captured_locomotion_clip.matches(clip)) {
                auto key = held_stance_key(clip);
                if (!player_blend_key(key)) key = action_path(clip); // Directional stock sequence.
                locomotion_animation = key.empty() ? nullptr : std::make_shared<const std::string>(std::move(key));
                captured_locomotion_clip = EffectIdentity(clip);
            }
        }
        player.pose.stride = player.pose.velocity == Velocity{} ? Stride{} : sampled_stride;
        player.locomotion_animation = locomotion_animation;
        player.rope_anchor = sampled_rope_anchor;
        player.crawl_at_middle_waist = retained_crawl_height(actor, locomotion_animation);
        // Both scopes layer the fishing idle over the grip. Sending it as a full-body
        // montage prevents the viewer from evaluating the stock held-item locomotion.
        if (player.action_animation && player.held_item && player.held_item->is_monocular() &&
            player.action_animation->asset ==
                "/Game/MadeInAbyss/Characters/Seeker/Animations/Fishing/A_Seeker_C_Fishing_Idle.A_Seeker_C_Fishing_Idle")
            player.action_animation.reset();
    }

    /// Reads the local MIACharacterBase health pair through its SDK-declared native functions.
    std::optional<PlayerHealth> local_health(AActor* actor, ULONGLONG now) {
        if (now >= next_health_sample) {
            next_health_sample = now + 100;
            const auto current = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
            const auto maximum = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth");
            if (current && maximum && *maximum > 0.0f) {
                sampled_health = PlayerHealth{std::clamp(*current, 0.0f, *maximum), *maximum};
            }
            sampled_vitals = current && *current > 0.0f ? read_vitals(status_manager(actor), *current) : std::nullopt;
        }
        return sampled_health;
    }

    // OnAttacked runs before the native target decision. The combo task's
    // first OnTick consumes TargetRotation after that decision and performs
    // its own interpolation. Leave all player input, charge and locks alone.
    void face_guest_combo(UObject* ability) {
        auto* player = pawn_hint;
        if (!usable(player) || !usable(ability) || object_field(ability, L"RefPlayer") != player) return;
        auto* montage = object_field(ability, L"PlayMontage");
        if (!usable(montage)) return;
        auto* cls = ability->GetClassPrivate();
        const auto section = animation_field<FName>({cls, ability}, L"StartSectionName", L"NameProperty");
        if (!section || (facing_ability.matches(ability) && facing_montage.matches(montage) && facing_section == *section)) return;
        facing_ability = EffectIdentity(ability);
        facing_montage = EffectIdentity(montage);
        facing_section = *section;
        auto* controller = object_field(player, L"Controller");
        if (!guest_combat_world(player, world_hint) || !locally_controlled(controller) ||
            object_field(controller, L"Pawn") != player || pawn_identity.Get() != player ||
            movement_mode(object_field(player, L"CharacterMovement")) != 1 ||
            !native_bool(player, L"/Script/MadeInAbyss.MIASeekerBase:IsValidCurrentCombo") ||
            checkpoint_player_tag(player, L"Flag.LockOn") != false ||
            checkpoint_player_tag(player, L"Flag.IsInSequencer") != false ||
            animation_object(ability, L"/Script/MadeInAbyss.MIAGA_Player_AttackBase:GetTarget")) return;
        const auto input = animation_field<std::array<float,2>>({player->GetClassPrivate(), player},
                                                               L"RawInputMoveAxis", L"StructProperty");
        if (!input || !((*input)[0]*(*input)[0] + (*input)[1]*(*input)[1] <= .01f)) return;
        auto* charge = cls->GetPropertyByNameInChain(L"ChargeInfo");
        if (!charge || charge->GetClass().GetFName().ToString() != L"StructProperty") return;
        auto* info = static_cast<FStructProperty*>(charge)->GetStruct().Get();
        if (!info || info != find(L"/Script/MadeInAbyss.MIAPlayerForwardChargeInfo")) return;
        auto* valid = scalar(info, L"bValid", L"BoolProperty", 1, info->GetStructureSize());
        if (!valid || static_cast<FBoolProperty*>(valid)->GetPropertyValueInContainer(
                charge->ContainerPtrToValuePtr<void>(ability))) return;
        auto* rot = scalar(cls, L"TargetRotation", L"StructProperty", sizeof(std::array<float,3>), cls->GetStructureSize());
        if (!rot || static_cast<FStructProperty*>(rot)->GetStruct().Get() != find(L"/Script/CoreUObject.Rotator")) return;
        auto* anim = animation_object(object_field(player, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        if (animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage") != montage) return;
        const auto phase = montage_value(anim, montage, L"/Script/Engine.AnimInstance:Montage_GetPosition");
        auto& yaw = (*rot->ContainerPtrToValuePtr<std::array<float,3>>(ability))[1];
        const auto pawn = actor_pose(player);
        // One slow tick can already be 150 ms into the swing, in addition
        // to the montage's initial section offset. Never turn a later tick.
        if (!phase || !(*phase >= 0 && *phase <= .2f) || !finite(pawn) ||
            !(std::abs(std::remainder(yaw - pawn.yaw, 360.f)) <= 1.f)) return;
        if (const auto turn = enemy_mirror.swing_yaw(player, pawn)) yaw = *turn;
    }

    /// Reports action transitions instead of sending the animation playhead every frame.
    std::shared_ptr<const ActionAnimation> local_action_animation(AActor* actor, ULONGLONG now) {
        if (now < next_action_sample) {
            return captured_action;
        }
        next_action_sample = now + 32;
        const auto current = capture_action(actor);
        if (!current) {
            captured_action.reset();
            facing_ability = {};
            return {};
        }
        action_capture.update(*current, captured_action);
        return captured_action;
    }

    /// Captures item changes without re-running reflection on every pawn tick.
    std::shared_ptr<const HeldItemAppearance> local_held_item(AActor* actor, ULONGLONG now) {
        if (now >= next_held_sample) {
            next_held_sample = now + 100;
            update_held_grip(held_item, pending_grip, capture_held_item(actor));
        }
        return held_item;
    }

    /// Checks the Blueprint signature before inspecting any calls to the footstep event.
    void discover_footstep_notify(ULONGLONG now) {
        if (!footstep_hook || footstep_notify || now < next_footstep_lookup) {
            return;
        }
        next_footstep_lookup = now + 1000;
        auto* event = find(FootstepNotify);
        if (!usable(event) || !event->IsA<UFunction>()) {
            return;
        }
        auto* notify = static_cast<UFunction*>(event);
        if (notify->GetNumParms() != 3 || notify->GetParmsSize() > 32 ||
            notify->HasAnyFunctionFlags(FUNC_Native | FUNC_Static)) {
            return;
        }
        footstep_mesh_arg = scalar(notify, L"MeshComp", L"ObjectProperty", sizeof(UObject*), notify->GetParmsSize());
        if (footstep_mesh_arg) {
            footstep_notify = notify;
        }
    }

    /// Retains a real new emitter from the notify's surface selection and attachment.
    void retain_footstep(UObject* body) {
        const auto* children = effect_children(body);
        if (!children) {
            return;
        }
        auto* particle_type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystemComponent"));
        if (!usable(particle_type)) {
            return;
        }
        auto* data = static_cast<UObject* const*>(children->GetData());
        for (int index = children->Num(); index-- > 0;) {
            auto* child = data[index];
            if (!usable(child) || !child->IsA(particle_type) ||
                std::any_of(footstep_children.begin(), footstep_children.begin() + footstep_child_count,
                            [&](const EffectIdentity& existing) { return existing.matches(child); })) {
                continue;
            }
            auto* asset = object_field(child, L"Template");
            const auto path = asset ? asset->GetPathName() : std::wstring{};
            if (path != FootstepDust && path != FootstepDustAlternate) {
                continue;
            }
            const AnimRow emitter{child->GetClassPrivate(), child};
            const auto socket = animation_field<FName>(emitter, L"AttachSocketName", L"NameProperty");
            const auto location = animation_field<std::array<float, 3>>(emitter, L"RelativeLocation", L"StructProperty");
            if (!socket || !location) {
                return;
            }
            CharacterEffect effect{}; // The stock notify uses zero rotation and unit scale.
            effect.asset = item_name(path);
            effect.socket = *socket == FName{} ? std::string{} : item_name(socket->ToString());
            effect.location = *location;
            effect.anchor = EffectAnchor::body;
            if (!valid_local_effect(effect)) {
                return;
            }
            effect.instance = observed_effects.next();
            auto slot = std::min_element(footsteps.begin(), footsteps.end(),
                [](const RetainedFootstep& a, const RetainedFootstep& b) { return a.until < b.until; });
            *slot = {{EffectIdentity(child), EffectIdentity(asset),
                      std::make_shared<const CharacterEffect>(std::move(effect)), {}}, game_time_ms() + FootstepHold};
            next_effect_sample = 0;
            return;
        }
    }

    /// Observes the stock notify on the tracked local mesh without replaying its gameplay tags.
    void on_footstep(UFunction* notify, void* frame, bool finished) noexcept {
        if (!active.load() || game_thread.load() != GetCurrentThreadId() || !frame || !footstep_notify ||
            notify != footstep_notify || !map || !pawn_hint || !session_running.load()) {
            return;
        }
        try {
            if (finished && frame != footstep_frame) {
                return;
            }
            if (finished) {
                footstep_frame = nullptr;
            } else if (footstep_frame) {
                return;
            }
            auto* body = *footstep_mesh_arg->ContainerPtrToValuePtr<UObject*>(frame);
            if (!body || body != object_field(pawn_hint, L"Mesh")) {
                return;
            }
            if (finished) {
                retain_footstep(body);
                return;
            }
            footstep_frame = frame;
            footstep_child_count = 0;
            if (const auto* children = effect_children(body)) {
                auto* data = static_cast<UObject* const*>(children->GetData());
                for (int index = 0; index < children->Num(); ++index) {
                    if (usable(data[index])) {
                        footstep_children[footstep_child_count++] = EffectIdentity(data[index]);
                    }
                }
            }
        } catch (...) {
            footstep_frame = nullptr;
            report("Could not observe a stock footstep effect.");
        }
    }

    /// Looks only under this pawn's body and its own native held-item actor.
    std::shared_ptr<const CharacterEffects> local_effects(AActor* actor, ULONGLONG now) {
        if (now < next_effect_sample) {
            return effects;
        }
        next_effect_sample = now + (captured_action ? 16 : 32);
        discover_footstep_notify(now);
        auto* body = object_field(actor, L"Mesh");
        auto* manager = object_field(actor, L"HoldingItemManagerComponent");
        auto* item = object_field(manager, L"CurrentHoldingItem");
        auto* item_type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAHoldingItemBase"));
        auto* held_root = item && usable(item_type) && item->IsA(item_type) && object_field(item, L"Owner") == actor ?
                          object_field(item, L"RootComponent") : nullptr;
        auto* held_mesh = held_root && held_item ? object_field(item, held_item->skeletal ? L"SkeletalMeshComponent" : L"StaticMeshComponent") : nullptr;
        if (held_mesh) {
            auto* mesh = object_field(held_mesh, held_item->skeletal ? L"SkeletalMesh" : L"StaticMesh");
            if (!mesh || mesh->GetPathName() != std::wstring(held_item->mesh.begin(), held_item->mesh.end())) {
                held_mesh = nullptr;
            }
        }

        EffectCapture current;
        current.serial = observed_effects.serial;
        collect_player_status_particles(actor, body, observed_effects, current);
        const auto trails = active_trails(body);
        collect_trails(body, held_mesh, trails, observed_effects, current);
        for (const auto& step : footsteps) {
            if (now < step.until && current.count < current.active.size()) {
                current.active[current.count++] = step.effect;
                if (!logged_local_dust && log) {
                    logged_local_dust = true;
                    log("Local running dust captured from the stock footstep notify.");
                }
            }
        }
        auto* root = object_field(actor, L"RootComponent");
        collect_effects(root && root->GetOuterPrivate() == actor ? root : body, body, held_root,
                        EffectAnchor::body, observed_effects, current);
        if (held_mesh) {
            collect_effects(held_root, held_mesh, nullptr, EffectAnchor::held_item, observed_effects, current);
        }
        if (observed_effects.replace(std::move(current))) {
            effects.reset();
            if (observed_effects.count) {
                auto next = std::make_shared<CharacterEffects>();
                for (std::size_t index = 0; index < observed_effects.count; ++index) {
                    const auto& entry = observed_effects.active[index];
                    if (!logged_local_trail && log && !entry.details->trail_start.empty()) {
                        logged_local_trail = true;
                        log(entry.notify_body.address ? "Local trail captured from active stock notify." :
                                                       "Local trail captured from active stock emitter.");
                    }
                    next->active.push_back(*entry.details);
                }
                effects = std::move(next);
            }
        }
        return effects;
    }

    /// Limits errors from unusual runtime layouts to one line per second.
    void report(const char* line) {
        const auto now = game_time_ms();
        if (log && now - last_error >= 1000) {
            last_error = now;
            log(line);
        }
    }

    /// Retires a proxy only while its weak reference still identifies a live actor.
    static void retire(Proxy& proxy) {
        proxy.collision.clear();
        for (auto& lamp : proxy.lamps) lamp.clear();
        sync_remote_effects(proxy, {}, 0);
        retire_name_tag(proxy.name_tag);
        retire_held_visual(proxy);
        for (auto& part : proxy.parts) {
            if (auto* child = static_cast<AActor*>(part.Get()); usable(child)) {
                child->SetActorHiddenInGame(true);
                child->K2_DestroyActor();
            }
        }
        if (auto* actor = static_cast<AActor*>(proxy.actor.Get()); usable(actor)) {
            actor->SetActorHiddenInGame(true);
            actor->K2_DestroyActor();
        }
    }

    /// Releases only the movement lock owned by the shared interaction.
    void cancel_loot_action(bool completed = false) {
        // Restoring a held item can dispatch new gameplay events. Drop only our lock first.
        loot_action.reset();
        loot_movement.release();
        if (loot_hand.active()) {
            loot_hand.restore(completed);
            next_held_sample = next_stock_sample = 0;
        }
    }

    /// Releases only the native flight and movement resources held for this particular encounter.
    void release_bird(bool recover = false) {
        captive_movement.release_victim();
        if (auto carrier = bird_pursuits.find(carrying_bird); carrier != bird_pursuits.end()) {
            if (recover && applied_enemy_authority.capture) carrier->second.flight.finish_carry(game_time_ms());
            else carrier->second.flight.end_flight();
        }
        carrying_bird = 0;
        grip = abandoned_grip = {};
        bullet_hit_carrier = false;
        grip_started_ = 0;
        captive_appearance = 0;
    }

    /// Return every script-owned flight and the local captive to stock control before a world or role change.
    void clear_bird_pursuits() {
        if (updating_birds) { bird_cleanup_pending = true; return; }
        const auto carrier = carrying_bird;
        release_bird();
        for (auto& [id, pursuit] : bird_pursuits) {
            if (id != carrier) pursuit.flight.end_flight();
            pursuit.collision.clear();
        }
        bird_pursuits.clear();
        bird_wildlife_.clear();
        next_bird_wildlife_ = 0;
    }

    /// Resolves the actual local party member whose movement this client can change.
    AActor* local_captive(AActor* player, BirdCarry target) const {
        if (target.death_serial) return nullptr;
        return target.companion_slot ? companion_capture.party_pawn(target.companion_slot, target.companion_instance) : player;
    }

    /// Bodies have separate skeletal actors. Respawning never lends the bird a live pawn.
    void sync_fallen_bodies(UWorld* world, const std::vector<BirdBody>& bodies) {
        for (auto it = fallen_allies.begin(); it != fallen_allies.end();) {
            const bool present = std::any_of(bodies.begin(), bodies.end(), [&](const BirdBody& body) {
                return body.map == map && body.campaign == campaign && std::tie(body.owner, body.companion_slot, body.death_serial) == it->first;
            });
            if (present) ++it;
            else { it->second.clear(); it = fallen_allies.erase(it); }
        }
        for (const auto& body : bodies) {
            if (!body.death_serial || !body.owner || body.map != map || body.campaign != campaign) continue;
            auto& ragdoll = fallen_allies.try_emplace({body.owner, body.companion_slot, body.death_serial}).first->second;
            const bool held = !body.spent && carrying_bird && grip.victim == body.owner && grip.companion_slot == body.companion_slot && grip.death_serial == body.death_serial;
            auto* bird = !held ? nullptr : applied_enemy_authority.capture ? enemy_mirror.live_enemy(world, carrying_bird) :
                                                                            enemy_mirror.visual_enemy(carrying_bird, world);
            const bool was_held = ragdoll.held();
            ragdoll.update(world, body, bird, game_time_ms());
            if (log && was_held != ragdoll.held()) log(ragdoll.held() ? "Attached the fallen ally to the stock talons." :
                                                                       "Released the fallen ally into its stock physics fall.");
        }
    }

    /// Players use the reliable health channel. Only native Party supporters need a separate report.
    void record_fallen(AActor* pawn) {
        if (!carry_fallen_enabled.load() || !usable(pawn) || !map || campaign != Campaign::deep || pawn->GetWorld() != world_hint) return;
        BirdBody body{};
        if (pawn == pawn_identity.Get() || !companion_capture.describe_death(pawn, body)) return;
        auto& seen = reported_dead_pawns[body.companion_slot];
        if (seen.Get() == pawn) return;
        auto* mesh = object_field(pawn, L"Mesh");
        std::array<float, 3> position{}, rotation{};
        if (!mesh || !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", position) ||
            !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", rotation)) return;
        body.map = map;
        body.campaign = campaign;
        body.pose = {position[0], position[1], position[2], rotation[1]};
        const std::lock_guard<std::mutex> lock(mailbox);
        if (!pvp_local_id || !carry_fallen_enabled || reported_bodies.size() >= MaxStockCompanions + 1) return;
        // Spare the party an extra physics body when no living Corpse-Weeper can pick it up.
        const auto& view = desired_enemy_authority.capture ? local_enemy_view : desired_enemies;
        if (!view || view->map != map || std::ranges::none_of(view->enemies, [](const EnemyVisual& enemy) {
                return enemy.mesh == StockCorpseWeeperMesh && enemy.health.current > 0;
            })) return;
        body.owner = pvp_local_id;
        if (!body.assets && local && local->map == map) body.assets = local->appearance_assets;
        if (!body.assets) return;
        if (++next_death_serial == 0) ++next_death_serial;
        body.death_serial = next_death_serial;
        reported_bodies.push_back(std::move(body));
        seen = pawn;
    }

    /// Catches companion deaths reported by HP before their stock AI clears the Party slot.
    void check_party_lives(const CompanionRoster& party, ULONGLONG now) {
        if (!carry_fallen_enabled || now < next_party_life_check_) return;
        next_party_life_check_ = now + 200;
        for (std::size_t i = 1; i < reported_dead_pawns.size(); ++i) {
            auto* actor = companion_capture.party_pawn(static_cast<std::uint8_t>(i), party[i-1].instance);
            if (!usable(actor)) continue;
            const auto hp = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
            if (!hp) continue;
            if (*hp <= 0) record_fallen(actor);
            else if (reported_dead_pawns[i].Get() == actor && PeerHealthHud::living(actor)) reported_dead_pawns[i] = FWeakObjectPtr{};
        }
    }

    /// Assemble one bounded list from the genuine local party and the most recent same-map peer samples.
    std::vector<CorpseWeeperCarry::Candidate> bird_targets(AActor* player, PeerId self, const CompanionRoster& party,
                                                           const std::vector<RemotePlayer>& peers, const std::vector<BirdBody>& bodies) {
        std::vector<CorpseWeeperCarry::Candidate> candidates;
        std::array<unsigned, 3> supporter_counts{}; // Native Party, authenticated remote Party, and slots without a live capsule.
        const auto local_body = CorpseWeeperCarry::capsule_target(player, {self, 0});
        if (local_body) candidates.push_back(*local_body);
        const auto add_party = [&](PeerId owner, const CompanionRoster& companions, const RemotePlayer* peer) {
            for (std::size_t i = 0; i < companions.size(); ++i) {
                const auto& companion = companions[i];
                if (!companion.stock_id || !companion.instance) continue;
                const BirdCarry target{owner, 0, static_cast<std::uint8_t>(i + 1), companion.instance};
                if (!peer) {
                    auto* pawn = local_captive(player, target);
                    const auto body = pawn && pawn->GetActorEnableCollision() ?
                        CorpseWeeperCarry::capsule_target(pawn, target) : std::nullopt;
                    if (body) {
                        candidates.push_back(*body);
                        ++supporter_counts[0];
                    } else ++supporter_counts[2];
                } else if (companion.capsule && valid_companion_capsule(*companion.capsule) && finite(companion.pose)) {
                    const auto& shape = *companion.capsule;
                    const auto center = aligned(companion.pose, {shape.offset[0], shape.offset[1], shape.offset[2]});
                    const auto [visual, blocker] = companion_display.swoop_target(*peer, i);
                    candidates.push_back({target, center, shape.radius, shape.half_height, visual, nullptr, blocker});
                    ++supporter_counts[1];
                } else ++supporter_counts[2];
            }
        };
        add_party(self, party, nullptr);
        for (const auto& peer : peers) {
            if (!peer.peer || peer.map != map || !peer.appearance || !peer.combat_alive) continue;
            if (finite(peer.pose)) {
                const auto proxy = proxies.find(peer.peer);
                const auto* display = proxy != proxies.end() && proxy->second.appearance == peer.appearance ? &proxy->second : nullptr;
                const auto native = guest_targets.active_target(peer.peer);
                auto* contact = native && native->map == map && native->appearance == peer.appearance ? native->pawn : nullptr;
                candidates.push_back({{peer.peer, 0}, peer.pose, local_body ? local_body->radius : LootPlayerRadiusCm,
                                      local_body ? local_body->half_height : LootPlayerHalfHeightCm,
                                      display ? static_cast<AActor*>(display->actor.Get()) : nullptr,
                                      contact, display ? display->collision.actor() : nullptr});
            }
            add_party(peer.peer, peer.companions, &peer);
        }
        for (const auto& body : bodies) {
            if (!carry_fallen_enabled || body.spent || body.map != map || body.campaign != campaign) continue;
            const auto found = fallen_allies.find({body.owner, body.companion_slot, body.death_serial});
            if (found == fallen_allies.end()) continue;
            const auto center = found->second.center();
            if (center && finite(*center)) candidates.push_back({{body.owner, 0, body.companion_slot, body.companion_instance,
                body.death_serial}, *center, 36.0f, 40.0f, found->second.actor()});
        }
        const auto now = game_time_ms();
        if (log && supporter_counts != bird_supporter_counts && now >= next_bird_target_report_) {
            next_bird_target_report_ = now + 2000;
            bird_supporter_counts = supporter_counts;
            char line[124];
            std::snprintf(line, sizeof(line), "Corpse-Weeper companion targets: %u local, %u remote, %u without a live capsule.",
                          supporter_counts[0], supporter_counts[1], supporter_counts[2]);
            log(line);
        }
        return candidates;
    }

    /// Runs native talon contact and flight on the map owner. A grip transition forces a roster update.
    void update_owner_bird(AActor* player, UWorld* world, PeerId self, const std::vector<RemotePlayer>& peers,
                           const CompanionRoster& party, const std::vector<BirdBody>& bodies, const std::optional<BirdShot>& shot, ULONGLONG now,
                           std::optional<EnemyView>& sample, Velocity player_velocity) {
        const auto previous = grip;
        const auto& roster = enemy_mirror.roster();
        const bool playable_map = self && roster.map == map && campaign == Campaign::deep && guest_combat_world(player, world);
        std::vector<std::pair<std::uint32_t, AActor*>> birds;
        if (playable_map) {
            for (const auto& row : roster.enemies) {
                if (row.mesh != StockCorpseWeeperMesh || row.health.current <= 0.0f) continue;
                if (auto* bird = enemy_mirror.live_enemy(world, row.id)) birds.emplace_back(row.id, bird);
            }
        }
        if (birds.empty()) {
            if (!bird_pursuits.empty()) clear_bird_pursuits();
            if (!sample && previous.victim) sample = roster;
            return;
        }
        auto candidates = bird_targets(player, self, party, peers, bodies);
        if (!candidates.empty() && candidates.front().actor == player)
            candidates.front().center.velocity = player_velocity;
        std::vector<AActor*> bystanders;
        bystanders.reserve(candidates.size() * 3 + bird_wildlife_.size());
        for (const auto& candidate : candidates) {
            if (candidate.target.death_serial) continue;
            for (auto* actor : {candidate.actor, candidate.contact_pawn, candidate.blocker}) {
                if (usable(actor) && actor->GetWorld() == world) bystanders.push_back(actor);
            }
        }
        if (now >= next_bird_wildlife_) {
            next_bird_wildlife_ = now + 250;
            std::vector<Pose> origins;
            for (const auto& [id, bird] : birds) origins.push_back(actor_pose(bird));
            bird_wildlife_.clear();
            for_each_enemy(player, world, [&](AActor* enemy) {
                constexpr float Range = 3000.0f;
                if (bird_wildlife_.size() >= MaxSharedEnemies * 2) return;
                const auto pose = actor_pose(enemy);
                if (std::ranges::any_of(origins, [&](const Pose& origin) {
                    return loot_distance_squared(pose, origin) < Range * Range;
                }) && ordinary_enemy(enemy, world)) bird_wildlife_.emplace_back(enemy);
            });
        }
        std::vector<AActor*> animals;
        animals.reserve(bird_wildlife_.size());
        for (const auto& identity : bird_wildlife_) {
            auto* animal = static_cast<AActor*>(identity.Get());
            if (!usable(animal) || animal->GetWorld() != world) continue;
            animals.push_back(animal);
            bystanders.push_back(animal);
        }
        updating_birds = true;
        for (auto it = bird_pursuits.begin(); it != bird_pursuits.end();) {
            const auto row = std::ranges::find_if(birds, [&](const auto& live) { return live.first == it->first; });
            auto* live = row != birds.end() ? row->second : nullptr;
            if (!live || live != it->second.pawn.Get()) {
                if (carrying_bird == it->first) release_bird();
                else it->second.flight.end_flight();
                it->second.collision.clear();
                it = bird_pursuits.erase(it);
            } else {
                ++it;
            }
        }
        for (const auto& [id, bird] : birds) {
            if (bird_cleanup_pending) break;
            auto& pursuit = bird_pursuits.try_emplace(id).first->second;
            pursuit.pawn = bird;
            pursuit.collision.update(bird, bystanders);
            pursuit.flight.expire_approach(now, bystanders);
            if (pursuit.animal_contact.update(bird, animals, now, bystanders)) {
                next_enemy_capture = 0;
                if (log) log("Corpse-Weeper body contact killed native wildlife.");
            }
        }
        if (carrying_bird) {
            const auto carrier = bird_pursuits.find(carrying_bird);
            auto* bird = carrier != bird_pursuits.end() ? static_cast<AActor*>(carrier->second.pawn.Get()) : nullptr;
            auto* captive = grip.victim == self ? local_captive(player, grip) : nullptr;
            const bool captive_present = grip.death_serial ? std::any_of(bodies.begin(), bodies.end(), [&](const BirdBody& body) {
                return body.owner == grip.victim && body.companion_slot == grip.companion_slot && body.death_serial == grip.death_serial && !body.spent;
            }) : grip.victim == self ?
                captive && native_float(captive, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) > 0 :
                std::any_of(peers.begin(), peers.end(), [&](const RemotePlayer& peer) {
                    if (peer.peer != grip.victim || peer.appearance != captive_appearance || peer.map != map) return false;
                    if (!grip.companion_slot) return peer.combat_alive;
                    return grip.companion_slot <= peer.companions.size() &&
                           peer.companions[grip.companion_slot - 1].instance == grip.companion_instance;
                });
            const bool playable = bird && guest_combat_world(player, world);
            const char* release = nullptr;
            if (!playable || !captive_present) release = "bird or captive left play";
            else if (bullet_hit_carrier || (shot && shot->attack && shot->enemy == carrying_bird && shot->carry == grip)) release = "shot";
            else if (shot && shot->enemy == carrying_bird && shot->carry == grip) release = "guest could not follow";
            else if (!carrier->second.flight.flight_active(now, bystanders)) release = "ascent ended";
            else if (captive && !captive_movement.try_follow(captive, bird, now, player)) release = "captive could not follow";
            if (release) {
                if (log && bird) {
                    char line[160];
                    std::snprintf(line, sizeof(line), "Corpse-Weeper released grip %u after %.2f s, bird climbed %.0f cm (%s).",
                                  grip.serial, (now - grip_started_) / 1000.0, actor_pose(bird).z - bird_pickup_z_, release);
                    log(line);
                }
                // A rejected pickup should release the AI immediately and let another target take a turn.
                const bool rejected = (shot && !shot->attack && shot->enemy == carrying_bird && shot->carry == grip) ||
                                      !captive_present;
                if (rejected && bird) carrier->second.flight.record_pickup(grip, now, false);
                release_bird(playable && !rejected);
            }
        }
        {
            // Movement input is consumed every frame. Only throttle the search for a new attack.
            const bool search = now >= next_grab_check;
            if (search) next_grab_check = now + 33;
            auto held = grip;
            held.serial = 0;
            if (held.victim) std::erase_if(candidates, [&](const auto& c) { return c.target == held; });
            for (const auto& [id, bird] : birds) {
                if (bird_cleanup_pending) break;
                if (id == carrying_bird) continue;
                const auto existing = bird_pursuits.find(id);
                if (existing == bird_pursuits.end()) continue;
                auto& pursuit = existing->second;
                if (!search && !pursuit.flight.approaching()) continue;
                if (candidates.empty()) { pursuit.flight.cancel_approach(); continue; }
                const auto victim = pursuit.flight.contact(bird, candidates, now, log, !carrying_bird, bystanders);
                if (!victim) continue;
                if (!pursuit.flight.start_flight(bird, now, bystanders)) {
                    pursuit.flight.record_pickup(*victim, now, false);
                    if (log && victim->companion_slot) log("Corpse-Weeper touched a companion but could not begin the lift.");
                    pursuit.flight.end_flight();
                    continue;
                }
                if (!victim->death_serial && victim->victim == self && !captive_movement.try_follow(local_captive(player, *victim), bird, now, player)) {
                    pursuit.flight.record_pickup(*victim, now, false);
                    if (log && victim->companion_slot) log("Corpse-Weeper contacted a local companion whose stock movement could not enter a carry.");
                    captive_movement.release_victim();
                    pursuit.flight.end_flight();
                    continue;
                }
                pursuit.flight.record_pickup(*victim, now, true);
                if (++grab_serial == 0) ++grab_serial;
                carrying_bird = id;
                grip_started_ = now;
                bird_pickup_z_ = actor_pose(bird).z;
                grip = *victim;
                grip.serial = grab_serial;
                const auto remote = std::ranges::find(peers, grip.victim, &RemotePlayer::peer);
                captive_appearance = remote == peers.end() ? 0 : remote->appearance;
                if (log) {
                    char line[150];
                    std::snprintf(line, sizeof(line), "Corpse-Weeper %u caught %s (grip %u) and began climbing. %s party slot %u.",
                                  carrying_bird, grip.companion_slot ? "a companion" : "a player", grip.serial,
                                  grip.victim == self ? "local" : "remote", static_cast<unsigned>(grip.companion_slot));
                    log(line);
                }
                std::erase_if(candidates, [&](const auto& c) { return c.target == *victim; });
            }
        }
        updating_birds = false;
        if (std::exchange(bird_cleanup_pending, false)) clear_bird_pursuits();
        if (!sample && !(previous == grip)) sample = roster;
        if (sample && carrying_bird) {
            const auto row = std::ranges::find(sample->enemies, carrying_bird, &EnemyVisual::id);
            if (row != sample->enemies.end()) row->carry = grip;
        }
    }

    /// The captive drives their real capsule. Other viewers already receive the player's pose stream.
    void update_viewer_bird(AActor* player, UWorld* world, PeerId self, const EnemyView& view, ULONGLONG now) {
        const auto row = std::find_if(view.enemies.begin(), view.enemies.end(), [](const EnemyVisual& enemy) {
            return enemy.carry.victim && enemy.health.current > 0 && enemy.mesh == StockCorpseWeeperMesh;
        });
        if (row == view.enemies.end()) {
            if (carrying_bird) release_bird();
            return;
        }
        if (carrying_bird != row->id || !(grip == row->carry)) {
            release_bird();
            carrying_bird = row->id;
            grip = row->carry;
            grip_started_ = now;
            if (log) {
                char line[128];
                std::snprintf(line, sizeof(line), "Received Corpse-Weeper %u carrying %s (grip %u).", carrying_bird,
                              grip.companion_slot ? "a companion" : "a player", grip.serial);
                log(line);
            }
        }
        if (grip.death_serial || grip.victim != self || grip == abandoned_grip) return;
        auto* bird = enemy_mirror.visual_enemy(carrying_bird, world);
        auto* captive = local_captive(player, grip);
        if (captive && guest_combat_world(player, world) && now - grip_started_ < 10000 &&
            native_float(captive, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0) > 0) {
            const bool attached = captive_movement.has_victim();
            if (bird && captive_movement.try_follow(captive, bird, now, player)) {
                if (log && !attached) log("Local captive attached to the Corpse-Weeper's talons.");
                return;
            }
            if (bird_wait_for_contact(grip.companion_slot != 0, attached, now - grip_started_)) return;
            if (log) log(attached ? "Guest released a captive that could no longer follow the moving talons." :
                                    "Guest could not establish contact with the moving talons.");
        }
        captive_movement.release_victim();
        abandoned_grip = grip;
        const std::lock_guard<std::mutex> lock(mailbox);
        outgoing_bird_shot = BirdShot{carrying_bird, grip, 0, self}; // The captive's capsule could not follow.
    }

    /// A new session needs a fresh appearance even when it reuses the same pawn.
    void clear_local_presentation() {
        guest_feedback.clear();
        hats.clear();
        native_party.clear();
        loot_native.clear_ropes();
        live_support.clear();
        companion_guards.clear();
        player_throws.clear();
        encounter_effects.clear();
        visitor_field.clear();
        ozen_party.clear();
        bamboo_traps.clear();
        loot_native.release_range();
        loot_native.clear_impacts();
        pending_cues.clear();
        companion_capture.clear();
        outfit.reset();
        next_outfit_sample = 0;
        locomotion_animation.reset();
        captured_locomotion_clip = {};
        next_locomotion_sample = 0;
        sampled_rope_anchor = 0;
        sampled_stride = {};
        captured_action.reset();
        facing_ability = {};
        action_capture.montage = {};
        action_capture.sequence = {};
        next_action_sample = 0;
        held_item.reset();
        pending_grip.reset();
        next_held_sample = 0;
        effects.reset();
        observed_effects.active = {};
        observed_effects.count = 0;
        observed_effects.bound = {};
        observed_effects.bound_count = 0;
        next_effect_sample = 0;
        logged_local_trail = false;
        footsteps = {};
        footstep_frame = nullptr;
        footstep_notify = nullptr;
        footstep_mesh_arg = nullptr;
        next_footstep_lookup = 0;
        logged_local_dust = false;
    }

    /// Clears the previous map even if a network frame is still in flight.
    void clear_world(std::optional<PlayerDeath> retry = {}) {
        check_support_after_ai = false;
        splitjaw_music.reset();
        pvp_supporters.clear();
        previous_pvp_sphere = {};
        clear_bird_pursuits();
        for (auto& entry : fallen_allies) entry.second.clear();
        fallen_allies.clear();
        bird_supporter_counts = {};
        next_bird_target_report_ = 0;
        next_grab_check = 0;
        if (retry || stock_load.game_over()) dismiss_defeat_overlay();
        else if (multiplayer_menu.detached()) multiplayer_menu.close_external(settings_tab.selected());
        else multiplayer_menu.close();
        chat.detach(false);
        emotes.clear(false);
        social.store(SocialInput::none);
        pause_overlay = false;
        pause_multiplayer.clear();
        title_multiplayer.suspend_panel(false);
        settings_tab.clear();
        menu_surface.store(MenuSurface::closed);
        menu_session_running = false;
        menu_pause_suppressed = false;
        guest_enemy_view.clear();
        combat_targets.clear();
        player_zero_targets.clear();
        silkfang_trap.clear();
        guest_targets.clear();
        guest_spawn_authority.clear();
        projectile_capture.clear();
        projectile_display.clear();
        pending_proxy_hits.clear();
        relayed_death_pawn_ = FWeakObjectPtr{};
        relayed_death_enemy_ = 0;
        if (!retry || !retry->host_loot) loot_native.clear();
        loot_display.clear();
        loot_prompt.clear();
        cancel_loot_action();
        next_loot_inventory = 0;
        reported_loot_ = false;
        stock_loot_request = 0;
        native_enemy_receipts.clear();
        shot_contact.reset();
        landings.clear();
        refill_guest_targets.clear();
        const bool retain_enemies = retry && retry->owner_enemies;
        enemy_mirror.clear(retain_enemies);
        if (!retain_enemies) applied_enemy_authority = {};
        next_enemy_capture = 0;
        last_contact_attack = 0;
        last_pvp_attack = 0;
        melee_contacts = {};
        next_melee_contact = 0;
        health_hud.clear();
        stock_hud_hidden = false;
        party_hud_hidden = false;
        name_roster.clear();
        sampled_health.reset();
        sampled_vitals.reset();
        sampled_stock.reset();
        sampled_live.reset();
        sampled_raid_traversal = false;
        next_stock_sample = next_live_sample = 0;
        next_health_sample = next_health_hud = 0;
        player_reflections.clear();
        player_minimap_.clear();
        player_detail_map_.clear();
        player_map_portraits_.clear();
        next_player_map_ = 0;
        for (auto& [peer, proxy] : proxies) {
            retire(proxy);
        }
        proxies.clear();
        clear_local_presentation();
        companion_display.clear();
        pawn_hint = nullptr;
        pawn_identity = FWeakObjectPtr{};
        world_hint = nullptr;
        map = 0;
        level = 0;
        campaign = Campaign::unknown;
        next_head_sample = 0;
        sampled_head = {};
        sampled_lamp = {};
        possessed_at = 0;
        script_level = FWeakObjectPtr{};
        next_level_lookup = contact_after = 0;
        last_frame = 0;
        next_pawn_check = 0;
        std::lock_guard<std::mutex> lock(mailbox);
        enemy_spawn_map = 0;
        outgoing_bird_shot.reset();
        accepted_bird_shot.reset();
        apply_spawn_role_locked();
        local.reset();
        heal_map_.store(0);
        clear_encounter_mailbox_locked();
        incoming_cues.clear();
        outgoing_cues.clear();
        incoming_silkfang_traps.clear();
        outgoing_silkfang_traps.clear();
        pvp_contact.reset();
        pvp_incoming.clear();
        pvp_approved.clear();
        if (!retry) player_death.reset();
        accepted_loot_claims.clear();
        accepted_mining.clear();
        local_mining.clear();
        accepted_routes.clear();
        local_routes.clear();
        local_loot_request = 0;
        loot_button.store(false);
    }

    /// Reads the death hold without leaving the mailbox locked during native work.
    std::optional<PlayerDeath> retry_snapshot() {
        const std::lock_guard<std::mutex> lock(mailbox);
        return player_death;
    }

    /// Publishes a completed position before signaling the join handshake.
    void finish_restore(std::uint64_t generation, std::optional<LocalPlayer> restored, ULONGLONG now,
                        bool gauges_restored = true) {
        std::lock_guard<std::mutex> lock(mailbox);
        if (!restore_request || restore_request->generation != generation) {
            return;
        }
        if (restore_request->retry_grip) {
            restore_request.reset(); // No join or party command is waiting for this local result.
            return;
        }
        restore_result = restored.has_value() && gauges_restored;
        if (restore_request->guest_character && *restore_result) native_server_save.protect_guest(false);
        if (restored) {
            local = std::move(restored);
            local_at = now;
        }
        restore_request.reset();
    }

    /// WarpPlayer can move the party to one PlayerStart without changing the map or pawn.
    bool scripted_placement(UWorld* world, UObject* controller, ULONGLONG now) {
        if (stock_menu_flag(controller, L"bIsEventPlay")) return true;
        auto* script = script_level.Get();
        if (!script && now >= next_level_lookup) {
            next_level_lookup = now + PawnRecheckInterval;
            script = resolve_script_level(world);
            if (script) script_level = script;
        }
        return script && stock_menu_flag(script, L"bIsPlayEvent");
    }

    /// Release the mod's own blockers before the engine places the real player.
    void suspend_party_contact(ULONGLONG now) {
        for (auto& [id, proxy] : proxies) proxy.collision.suspend();
        companion_display.suspend_contact();
        contact_after = now + RestorePawnReady;
    }

    struct TraversalResume {
        std::uint64_t generation{};
        ULONGLONG started{}, climbing_since{};
        FWeakObjectPtr player, anchor;
        Pose fallback{};
        bool requested{}, bound_anchor{};
        std::uint8_t catch_ticks{};
    } traversal_resume;

    // A full ApplyLoadData may cancel State.Climbing after possession. Retry and
    // later map travel can load a snapshot without going through our launch queue.
    bool waiting_for_player_load(UWorld* world) {
        auto* game = object_field(world, L"OwningGameInstance");
        if (game && !native_server_save.loading() &&
            (!native_server_save.active() || game == native_server_save.instance())) {
            const auto pending = checked_native_bool(game, L"/Script/MadeInAbyss.MIAGameInstance:IsGameLoaded");
            if (pending ? !*pending : !object_field(game, L"CurrentSaveGame")) return false;
        }
        // A second load can interrupt a catch or its fallback on the same pawn.
        if (traversal_resume.generation) {
            const std::lock_guard lock(mailbox);
            if (restore_request && restore_request->generation == traversal_resume.generation)
                restore_request->next_landing = restore_request->landing_until = 0;
            traversal_resume = {};
        }
        return true;
    }

    // Only the local rider can run the native catch. Verify the physical attachment separately.
    enum class CatchResult { waiting, attached, failed };
    CatchResult resume_rope(AActor* actor, const RestoreRequest& request, ULONGLONG now, Pose& fallback) {
        const auto index=static_cast<std::uint16_t>(request.checkpoint.live->rope_anchor);
        auto& state=traversal_resume;
        auto* movement=object_field(actor,L"CharacterMovement");
        auto* pc=local_player_controller(actor);
        auto* cable=object_field(actor,L"RopeActor");
        auto* swing=object_field(actor,L"RopeSwingHelper");
        if (!movement || !locally_controlled(pc) || object_field(pc,L"Pawn")!=actor ||
            object_field(cable,L"Owner")!=actor || cable->GetWorld()!=actor->GetWorld() ||
            !swing || swing->GetWorld()!=actor->GetWorld()) return CatchResult::failed;
        if (state.generation!=request.generation || state.player.Get()!=actor) {
            state={};
            state.generation=request.generation;
            state.player=actor;
            state.started=now;
            state.fallback=fallback;
            Pose top=fallback;
            const auto& p=request.checkpoint.pose;
            auto* anchor=loot_native.resume_anchor(actor,index,p,top,!request.retry_grip);
            if (auto half=native_float(object_field(actor,L"CapsuleComponent"),
                                      L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight"); half && top!=fallback) {
                top.z+=*half+3.f;
                if (recovery_floor(actor,top)) state.fallback=top;
            }
            fallback=state.fallback;
            if (!anchor || request.deadline<now+2000 ||
                checkpoint_player_tag(actor,L"Flag.Player.Stamina.Penalty")==true) return CatchResult::failed;
            state.anchor=anchor;
            if (!loot_native.gripped_anchor(actor,anchor)) {
                if (enemy_flag(cable,L"bGrabbed")!=false || checkpoint_player_tag(actor,L"State.RegRope")!=false)
                    return CatchResult::failed;
                const auto previous = movement_mode(movement);
                if (!previous || !*previous || movement_mode(movement,3)!=3) return CatchResult::failed;
                if (!actor->K2_TeleportTo({p.x,p.y,p.z},{0.,p.yaw,0.})) {
                    movement_mode(movement,*previous);
                    return CatchResult::failed;
                }
                menu_ui::no_args(movement,L"/Script/Engine.MovementComponent:StopMovementImmediately");
                menu_ui::set(actor,L"/Script/MadeInAbyss.MIAPlayerBase:ASResetLocationInfo",L"Location",
                             L"StructProperty",std::array<float,3>{p.x,p.y,p.z});
            }
        }
        fallback=state.fallback;
        auto* anchor=state.anchor.Get();
        const auto elapsed=now-state.started;
        const bool attached=loot_native.gripped_anchor(actor,anchor,true);
        if (attached && checkpoint_player_tag(actor,L"State.Roping")==true &&
            active_traversal(actor,L"/Game/MadeInAbyss/Core/Abilities/GA_Player_RopeClimb.GA_Player_RopeClimb_C") &&
            movement_mode(movement).value_or(0)!=0 && checked_native_bool(pc,L"/Script/Engine.Controller:IsMoveInputIgnored")==false) {
            rope_view = {enemy_identity(actor), state.anchor, now, now+1500, {}};
            settle_rope_camera(actor,pc,now);
            return CatchResult::attached;
        }
        if (usable(anchor) && state.requested && elapsed<1450 && state.catch_ticks<2) {
            // StartCatch latches on its first native tick and requests State.Roping on the second.
            ++state.catch_ticks;
            return CatchResult::waiting;
        }
        // Keep the pawn at the catch volume while overlap and the short jump latch settle.
        if (usable(anchor) && !state.requested && elapsed<600 && actor_pose(actor).z>=request.checkpoint.pose.z-85.f) {
            const auto started = enemy_flag(cable,L"bGrabbed")==false && movement_mode(movement)==3 ?
                loot_native.request_rope_catch(actor,anchor,state.bound_anchor) : std::nullopt;
            if (!started.has_value()) {
                if (!attached) menu_ui::no_args(movement,L"/Script/Engine.MovementComponent:StopMovementImmediately");
                return CatchResult::waiting;
            }
            if (*started) {
                state.requested=true;
                return CatchResult::waiting;
            }
            if (log) log("Saved rope catch request was rejected.");
        } else if (usable(anchor) && state.requested && elapsed<1450 &&
                   actor_pose(actor).z>=request.checkpoint.pose.z-85.f) return CatchResult::waiting;
        else if (log) log(state.requested ? "Saved rope catch did not produce a usable grip." :
                                           "Saved rope catch never became eligible.");
        if (state.requested && usable(anchor) && checkpoint_player_tag(actor,L"Action.Rope.Catch")==true &&
            animation_object(actor,L"/Script/MadeInAbyss.MIAPlayerBase:GetRopeInteractingGimmick")==anchor)
            cancel_player_tag(actor,L"Action.Rope.Catch");
        if (loot_native.gripped_anchor(actor,anchor)) {
            if (state.requested) cancel_player_tag(actor,L"State.Roping");
            if (loot_native.gripped_anchor(actor,anchor))
                menu_ui::set(actor,L"/Script/MadeInAbyss.MIAPlayerBase:ReleaseRope",L"bWantAutoRetrieveRope",L"BoolProperty",false);
        }
        if (state.bound_anchor && usable(anchor) && enemy_flag(cable,L"bGrabbed")==false &&
            animation_object(actor,L"/Script/MadeInAbyss.MIAPlayerBase:GetRopeInteractingGimmick")==anchor)
            menu_ui::set(actor,L"/Script/MadeInAbyss.MIAPlayerBase:SetRopeInteractingGimmick",L"Gimmick",L"ObjectProperty",
                         static_cast<UObject*>(nullptr));
        menu_ui::no_args(movement,L"/Script/Engine.MovementComponent:StopMovementImmediately");
        return CatchResult::failed;
    }

    // Use the same entry event as a Wall PlayerStart. Its native component needs fresh
    // contact ticks at the destination before the saved location is usable.
    CatchResult resume_wall(AActor* player, const RestoreRequest& request, ULONGLONG now, Pose& fallback) {
        auto& state = traversal_resume;
        auto* pc = local_player_controller(player);
        auto* wall = object_field(player, L"ClimbWallComponent");
        auto* move = object_field(player, L"CharacterMovement");
        const auto& at = request.checkpoint.pose;
        if (!wall || !move || wall->GetOuterPrivate() != player || object_field(pc,L"Pawn") != player ||
            !locally_controlled(pc) || !movement_mode(move).value_or(0)) return CatchResult::failed;
        const auto current = actor_pose(player);
        const auto distance = std::hypot(at.x-current.x, at.y-current.y, at.z-current.z);
        const auto climbing_tag = checkpoint_player_tag(player,L"State.Climbing");
        const bool climbing = climbing_tag == true && active_wall_climb(player);
        const auto yaw = at.yaw * DegreesToRadians;
        const auto dx = std::cos(yaw), dy = std::sin(yaw);
        if (state.generation != request.generation || state.player.Get() != player) {
            state = {};
            state.player = player;
            state.generation = request.generation;
            state.started = now;
            state.fallback = fallback;
            if (climbing && distance < 75.f) {
                state.requested = true;
                state.climbing_since = now;
                return CatchResult::waiting;
            }
            if (request.deadline < now+1500 || climbing_tag != false ||
                checkpoint_player_tag(player,L"Flag.Player.OverWeight") != false ||
                checkpoint_player_tag(player,L"Flag.Player.Stamina.Penalty") != false) return CatchResult::failed;
            const auto kill_z = stock_kill_z(player->GetWorld());
            if (!player->GetActorEnableCollision() || (kill_z && at.z <= *kill_z)) return CatchResult::failed;
            if (!player->K2_TeleportTo({at.x,at.y,at.z},{0.,at.yaw,0.})) {
                // A saved grip fits the narrow climbing capsule. After release the
                // wider pawn may need room to approach the same wall face.
                const auto radius = native_float(object_field(player,L"CapsuleComponent"),
                    L"/Script/Engine.CapsuleComponent:GetScaledCapsuleRadius");
                const auto grip_radius = animation_field<float>({wall->GetClassPrivate(),wall},L"CapsuleRadius",L"FloatProperty");
                if (!radius || !grip_radius || !(*grip_radius > 0.f && *grip_radius < *radius && *radius + 2.f < 50.f))
                    return CatchResult::failed; // The native front sweep reaches 30 cm plus its 20 cm radius.
                const auto clearance = *radius - *grip_radius + 2.f;
                if (!player->K2_TeleportTo({at.x-dx*clearance,at.y-dy*clearance,at.z},{0.,at.yaw,0.}))
                    return CatchResult::failed;
            }
            const auto placed = actor_pose(player); // UE can adjust either placement for collision.
            if (!finite(placed) || (kill_z && placed.z <= *kill_z) ||
                std::hypot(at.x-placed.x,at.y-placed.y,at.z-placed.z) >= 75.f) return CatchResult::failed;
            menu_ui::set(player,L"/Script/MadeInAbyss.MIAPlayerBase:ASResetLocationInfo",L"Location",
                         L"StructProperty",std::array<float,3>{placed.x,placed.y,placed.z});
            menu_ui::no_args(move,L"/Script/Engine.MovementComponent:StopMovementImmediately");
            return CatchResult::waiting;
        }
        fallback = state.fallback;
        // A real falling catch can slide below the approach radius while the
        // stock ability checks the hands and releases its input lock.
        const bool settling = state.requested && climbing && current.z < at.z &&
                              std::hypot(at.x-current.x,at.y-current.y) < 75.f && distance < 100.f;
        const auto phase_start = state.climbing_since ? state.climbing_since : state.started;
        if (now-phase_start < 1200 && now+150 < request.deadline && (distance < 75.f || settling)) {
            // The player's native tick may have caught the wall after the teleport.
            if (climbing) state.requested = true;
            if (state.requested) {
                // A falling catch can briefly own State.Climbing, then cancel on the
                // 0.2 s slip check. Wait for the actual movement mode and released input.
                if (!climbing) {
                    if (state.climbing_since) return CatchResult::failed;
                    return CatchResult::waiting;
                }
                if (!state.climbing_since) state.climbing_since = now;
                if (now - state.climbing_since >= 250 && movement_mode(move) == 6 &&
                    animation_field<std::uint8_t>({move->GetClassPrivate(),move}, L"CustomMovementMode", L"ByteProperty") == 1 &&
                    checkpoint_player_tag(player,L"Flag.Player.ClimbSlipping") == false &&
                    checked_native_bool(pc,L"/Script/Engine.Controller:IsMoveInputIgnored") == false)
                    return CatchResult::attached;
                return CatchResult::waiting;
            }
            if (climbing_tag != false) return CatchResult::waiting; // Mantling also owns this tag.
            menu_ui::no_args(move,L"/Script/Engine.MovementComponent:StopMovementImmediately");
            if (++state.catch_ticks < 2 || !native_bool(wall,L"/Script/MadeInAbyss.MIAClimbWallComponent:IsFrontFacingWall"))
                return CatchResult::waiting;
            const AnimRow row{wall->GetClassPrivate(),wall};
            using Point = std::array<float,3>;
            const auto normal = animation_field<Point>(row,L"ClimbWallNormal",L"StructProperty");
            const auto location = animation_field<Point>(row,L"ClimbStartLocation",L"StructProperty");
            const auto rotation = animation_field<Point>(row,L"ClimbStartRotation",L"StructProperty");
            auto* start = player->GetFunctionByNameInChain(L"BP_OnPlayerStartOnWall");
            if (!normal || !location || !rotation || !(std::abs((*normal)[2]) <= .866f &&
                (*normal)[0]*dx+(*normal)[1]*dy < 0 &&
                std::hypot((*location)[0]-at.x,(*location)[1]-at.y,(*location)[2]-at.z)<100.f) ||
                !std::all_of(rotation->begin(),rotation->end(),[](float a){ return std::isfinite(a); }) ||
                checked_native_bool(wall,L"/Script/MadeInAbyss.MIAClimbWallComponent:IsLedge") != false ||
                !usable(start) || start != find(L"/Game/MadeInAbyss/Core/Characters/Player/BP_PlayerCoreLogic.BP_PlayerCoreLogic_C:BP_OnPlayerStartOnWall") ||
                start->GetNumParms() || start->GetParmsSize()) return CatchResult::failed;
            state.requested = true;
            player->ProcessEvent(start,nullptr);
            return CatchResult::waiting;
        }
        if (state.requested && active_wall_climb(player)) cancel_player_tag(player,L"State.Climbing");
        return CatchResult::failed;
    }

    // A native save can itself be suspended. Never use its spawn as proof of a floor.
    bool recover_landing(AActor* player, UWorld* world, const Pose& preferred) {
        if (!usable(player) || !usable(world) || player->GetWorld()!=world) return false;
        const auto kill_z = stock_kill_z(world);
        auto* move = object_field(player,L"CharacterMovement");
        const auto land = [&](const Pose& at, bool last_standing = false) {
            if (!finite(at) || (kill_z && at.z <= *kill_z) || !player->GetActorEnableCollision() ||
                !recovery_floor(player,at,last_standing) ||
                !player->K2_TeleportTo({at.x,at.y,at.z},{0.,at.yaw,0.})) return false;
            const auto placed = actor_pose(player); // UE may adjust a blocked capsule.
            if ((kill_z && placed.z <= *kill_z) || !recovery_floor(player,placed,last_standing)) return false;
            menu_ui::no_args(move,L"/Script/Engine.MovementComponent:StopMovementImmediately");
            menu_ui::set(player,L"/Script/MadeInAbyss.MIAPlayerBase:ASResetLocationInfo",L"Location",
                         L"StructProperty",std::array<float,3>{placed.x,placed.y,placed.z});
            return true;
        };
        if (land(preferred)) return true;
        if (const auto saved = native_server_save.saved_landing(map,level,campaign); saved && land(*saved)) return true;
        // LastStandingLocation belongs to the live pawn and may be unset after loading.
        const auto standing = animation_field<std::array<float,3>>({player->GetClassPrivate(),player},
            L"LastStandingLocation", L"StructProperty");
        if (standing && *standing != std::array<float,3>{} &&
            land({(*standing)[0], (*standing)[1], (*standing)[2], preferred.yaw}, true)) return true;

        // Legacy saves can have only the suspended row. Prefer the game's transition
        // start, then nearby ordinary starts in this world.
        auto* mode = stock_party_mode(player,world);
        auto* call = function(L"/Script/MadeInAbyss.MIAGameModeBase:GetDefaultPlayerStart",2,16);
        auto* result = call ? scalar(call,L"ReturnValue",L"ObjectProperty",sizeof(AActor*),call->GetParmsSize()) : nullptr;
        AActor* preferred_start{};
        if (mode && result && mode->IsA(static_cast<UClass*>(call->GetOuterPrivate())) &&
            scalar(call,L"StartActor",L"ObjectProperty",sizeof(AActor*),call->GetParmsSize())) {
            alignas(16) std::array<std::byte,16> args{};
            mode->ProcessEvent(call,args.data());
            preferred_start = *result->ContainerPtrToValuePtr<AActor*>(args.data());
        }
        const auto origin = actor_pose(player);
        constexpr auto HalfHeight = L"/Script/Engine.CapsuleComponent:GetUnscaledCapsuleHalfHeight";
        const auto player_half = native_float(object_field(player,L"CapsuleComponent"),HalfHeight);
        if (!player_half || *player_half <= 0.f) return false;
        std::vector<std::pair<float,Pose>> starts;
        for_each_stock_actor(player,world,L"/Script/Engine.PlayerStart",[&](AActor* start) {
            static const FName wall(L"Wall",FNAME_Add);
            const auto tag = animation_field<FName>({start->GetClassPrivate(),start},L"PlayerStartTag",L"NameProperty");
            if (!tag || *tag == wall) return;
            const auto start_half = native_float(object_field(start,L"CapsuleComponent"),HalfHeight);
            if (!start_half || *start_half <= 0.f) return;
            auto p = actor_pose(start);
            // SetReturnPoint stores the marker's base. The player archive restores the pawn center.
            p.z += *player_half - *start_half;
            if (finite(p)) starts.emplace_back(start == preferred_start ? -1.f :
                std::hypot(p.x-origin.x,p.y-origin.y,p.z-origin.z),p);
        });
        std::ranges::sort(starts,{},&std::pair<float,Pose>::first);
        for (const auto& start : starts) if (land(start.second)) return true;
        return false;
    }

    /// Waits for a usable pawn, then travels or teleports on the game thread once.
    bool restore_player(AActor* actor, UObject* controller, UWorld* world, ULONGLONG now, bool scripted,
                        bool& local_warp) {
        std::optional<RestoreRequest> request; // Copy under the lock before calling Unreal.
        {
            const std::lock_guard<std::mutex> lock(mailbox);
            request = restore_request;
        }
        if (!request) {
            return false;
        }
        if (level == 80 && native_server_save.in_opening()) {
            if (log) log("Keeping the player in the stock opening instead of applying a multiplayer checkpoint.");
            finish_restore(request->generation, std::nullopt, now);
            return true;
        }
        const bool destination_map = map == request->checkpoint.map && level == request->checkpoint.level;
        local_warp = destination_map && request->same_map_only && !request->joining;
        // A hosted save already loaded the character. A stock battle warp is
        // authoritative even when the player is still in the opening movie.
        // In particular DeepEvent19 warps to EvPos_C402420 after sequence 402411.
        if (destination_map && request->joining && request->same_map_only && !request->retry_grip &&
            !request->checkpoint.stock && !request->checkpoint.vitals && campaign == request->checkpoint.campaign &&
            campaign == Campaign::deep && native_server_save.active() &&
            (GuestEnemyView::active_challenge(world, level) ||
             (scripted && stock_menu_flag(script_level.Get(), L"bNotSaveInEvent")))) {
            const std::lock_guard lock(mailbox);
            if (restore_request && restore_request->generation == request->generation) {
                restore_request.reset();
                restore_result = true;
                if (log) log("Kept the stock encounter's player placement on world load.");
            }
            return false;
        }
        // ASEventLevelActor.SelectRoom waits for this controller flag to clear. Never hide
        // its input behind our own loading cover or count the user's choice as load time.
        if (request->joining && (level == 80 || level == 16) && stock_menu_flag(controller, L"bIsChgMapBusy")) {
            const std::lock_guard lock(mailbox);
            if (!restore_request || restore_request->generation != request->generation) return true;
            if (guest_cover_until.exchange(0) && log) log("Guest join yielded to the stock room picker.");
            restore_request->room_choice |= destination_map;
            restore_request->deadline = now + RestoreTimeout;
            return true;
        }
        if (now >= request->deadline || (request->room_choice && !destination_map) ||
            (campaign != Campaign::unknown && campaign != request->checkpoint.campaign)) {
            if (log) log(now >= request->deadline ? "Checkpoint restore timed out waiting for player control." :
                         "Checkpoint restore stopped because the destination changed.");
            finish_restore(request->generation, std::nullopt, now);
            return true;
        }
        if (waiting_for_player_load(world) || scripted || campaign == Campaign::unknown) {
            return true;
        }
        const auto& checkpoint = request->checkpoint;
        if (request->reload_world && destination_map) {
            if (!request->travel_started) {
                if (waiting_for_melee(world)) return true;
                {
                    const std::lock_guard lock(mailbox);
                    if (!restore_request || restore_request->generation!=request->generation) return true;
                    restore_request->previous_world=world;
                    restore_request->travel_started=true;
                }
                if (!change_level(world,checkpoint.level)) finish_restore(request->generation,std::nullopt,now);
                else if (log) log("Reloading this map for the host's world checkpoint.");
                return true;
            }
            if (request->previous_world.Get()==world) return true;
        }
        const bool on_wall = !request->room_choice && checkpoint.live && checkpoint.live->wall();
        const bool on_rope = !request->room_choice && checkpoint.live && checkpoint.live->rope_anchor;
        const bool continuing = traversal_resume.generation == request->generation && traversal_resume.player.Get() == actor;
        // ASResetLocationInfo suspends remote collision again. Both catches need
        // the next local tick while the placed pawn is still in the grip volume.
        if (now < contact_after && !(destination_map && (on_wall || on_rope) && continuing && !request->landing_until)) return true;
        if (request->same_map_only && !destination_map) {
            finish_restore(request->generation, std::nullopt, now);
            return true;
        }
        if (destination_map) {
            auto* status = checkpoint.vitals ? status_manager(actor) : nullptr;
            std::optional<PlayerVitals> current;
            float maximum{};
            if (checkpoint.vitals) {
                /// A newly possessed pawn may have a status object before its native gauges are ready.
                const auto health = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0.0f);
                maximum = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth").value_or(0.0f);
                current = read_vitals(status, health);
                if (!current || maximum <= 0.0f) {
                    return true;
                }
            }
            {
                const std::lock_guard<std::mutex> lock(mailbox);
                if (!restore_request || restore_request->generation != request->generation) {
                    return true;
                }
            }
            // A reconnect may already be airborne in the local save. Prefer the last
            // verified entrance/balloon position without rolling back inventory or vitals.
            const Pose* destination = &checkpoint.pose;
            std::optional<PlayerCheckpoint> recovery;
            const bool party_warp = request->same_map_only && !checkpoint.live && !checkpoint.stock && !checkpoint.vitals;
            const bool traversal = !request->room_choice && checkpoint.live &&
                                   (checkpoint.live->flags & PlayerLiveCheckpoint::Climbing);
            if (request->room_choice) {
                destination = nullptr; // Native WarpPlayer already chose the new room. Still apply the saved player data.
            } else if (traversal && continuing) {
                destination = &traversal_resume.fallback;
            } else if (!supported_checkpoint(actor, checkpoint)) {
                if (party_warp) {
                    if (log) log("Party teleport skipped because the destination has no verified footing.");
                    finish_restore(request->generation, std::nullopt, now);
                    return true;
                }
                recovery = native_server_save.recovery_point(map, level, campaign);
                destination = recovery && supported_checkpoint(actor, *recovery) ? &recovery->pose : nullptr;
                if (log && destination && !traversal) log("Unsupported join position. Using the grounded recovery point.");
            }
            Pose fallback{};
            bool attached=false;
            if (traversal) {
                fallback = destination ? *destination : actor_pose(actor);
                if (now < request->next_landing) {
                    menu_ui::no_args(object_field(actor,L"CharacterMovement"),L"/Script/Engine.MovementComponent:StopMovementImmediately");
                    return true;
                }
                const auto result = request->landing_until ? CatchResult::failed :
                                    on_wall ? resume_wall(actor,*request,now,fallback) :
                                    on_rope ? resume_rope(actor,*request,now,fallback) : CatchResult::failed;
                if (result == CatchResult::waiting) return true;
                attached = result == CatchResult::attached;
                if (!attached) {
                    if (!request->landing_until) suspend_party_contact(now);
                    if (!recover_landing(actor,world,fallback)) {
                        // Give a streamed entrance a bounded chance to become usable. Do not
                        // repeat the climb ability, change gravity or take an input lock.
                        const auto until = request->landing_until ? request->landing_until : now + 1500;
                        if (now < until && now+150 < request->deadline) {
                            menu_ui::no_args(object_field(actor,L"CharacterMovement"),L"/Script/Engine.MovementComponent:StopMovementImmediately");
                            const std::lock_guard lock(mailbox);
                            if (restore_request && restore_request->generation == request->generation) {
                                restore_request->landing_until = until;
                                restore_request->next_landing = now+125;
                            }
                            return true;
                        }
                        if (log) log("Grip restore failed and no safe landing was found. Checkpoint not restored.");
                        finish_restore(request->generation,std::nullopt,now);
                        return true;
                    }
                }
                destination = nullptr; // The grip or the verified landing already placed the player.
                if (log) log(!attached ? "Saved grip unavailable. Verified a grounded recovery position." :
                    on_wall ? "Restored native wall grip and verified movement input." :
                              "Restored rope grip and verified movement input.");
            }
            const bool keep_spawn = !destination;
            const auto floor = stock_kill_z(world);
            if (destination && floor && destination->z <= *floor) {
                // Keep the stock landing point after an older checkpoint captured the guest mid-fall.
                if (log) log("Saved position is below this map's death boundary. Keeping the stock spawn.");
                finish_restore(request->generation, std::nullopt, now);
                return true;
            }
            if (party_warp) {
                if (!end_climb_for_warp(actor)) {
                    if (log) log("Party teleport skipped because the active climb could not end safely.");
                    finish_restore(request->generation, std::nullopt, now);
                    return true;
                }
            } else if (!traversal && !keep_spawn && checkpoint_player_tag(actor, L"State.Climbing").value_or(false)) return true;
            if (keep_spawn && !traversal && !request->room_choice && log)
                log("Checkpoint has no verified footing. Keeping the stock landing position.");
            if (!keep_spawn) suspend_party_contact(now);
            const bool moved = keep_spawn || actor->K2_TeleportTo(
                {destination->x, destination->y, destination->z}, {0.0, destination->yaw, 0.0});
            if (!moved) {
                if (log) log("The stock pawn rejected the saved position.");
                finish_restore(request->generation, std::nullopt, now);
                return true;
            }
            if (party_warp) {
                menu_ui::no_args(object_field(actor,L"CharacterMovement"),L"/Script/Engine.MovementComponent:StopMovementImmediately");
                next_live_sample = 0;
            }
            const auto pose = actor_pose(actor); // The engine may adjust the spot for collision.
            if (!finite(pose)) {
                finish_restore(request->generation, std::nullopt, now);
                return true;
            }
            // Match ASEventLevelActor::WarpPlayer so the teleport does not count as a fall or ascent.
            if (!keep_spawn) {
                menu_ui::set(actor, L"/Script/MadeInAbyss.MIAPlayerBase:ASResetLocationInfo", L"Location",
                             L"StructProperty", std::array<float, 3>{pose.x, pose.y, pose.z});
            }
            // Temporary AI seats must be empty before restoring the player's own hired roster.
            if (checkpoint.stock) { live_support.clear(); companion_guards.clear(); }
            const bool stock_restored = !checkpoint.stock || restore_player_stock(actor, *checkpoint.stock);
            const bool live_restored = !checkpoint.live || (request->same_map_only && (traversal || request->joining)) ||
                                       restore_player_live(actor, *checkpoint.live);
            if (log && checkpoint.stock) {
                log(stock_restored ? "Saved player inventory and profile restored." : "Could not apply the saved player inventory and profile.");
            }
            if (log && checkpoint.live && !live_restored) log("Could not apply every saved status effect.");
            bool gauges_restored = true;
            if (current) {
                const auto health = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0.0f);
                maximum = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth").value_or(0.0f);
                current = read_vitals(status, health);
                gauges_restored = current && maximum > 0.0f &&
                                  restore_vitals(actor, status, *current, *checkpoint.vitals, maximum);
                if (log) {
                    log(gauges_restored ? "Saved player vitals restored." : "Could not verify the saved player vitals.");
                }
                next_health_sample = 0;
            }
            next_outfit_sample = next_held_sample = next_stock_sample = next_live_sample = 0;
            sample_checkpoint_details(actor, now);
            LocalPlayer restored{map, pose, level, campaign, local_appearance(actor, pose, now),
                                 local_held_item(actor, now), local_action_animation(actor, now),
                                 local_effects(actor, now), local_health(actor, now),
                                 nullptr, sampled_vitals};
            sample_locomotion(actor, restored, now);
            if (request->same_map_only) restored.companions = companion_capture.sample(actor, now);
            restored.stock = sampled_stock;
            restored.live = sampled_live;
            finish_restore(request->generation, std::move(restored), now, gauges_restored && stock_restored && live_restored);
            return true;
        }
        if (level == checkpoint.level) {
            finish_restore(request->generation, std::nullopt, now);
            return true;
        }
        if (request->travel_started) {
            return true;
        }
        {
            const std::lock_guard<std::mutex> lock(mailbox);
            if (!restore_request || restore_request->generation != request->generation) {
                return true;
            }
            restore_request->travel_started = true;
        }
        if (!change_level(world, checkpoint.level)) {
            finish_restore(request->generation, std::nullopt, now);
        }
        return true;
    }


    /// Keep one compatible stock ground blend bound through speed changes and reversals.
    static bool play_stride(Proxy& proxy, AActor* actor, std::string_view key, Stride input) {
        const bool start = !proxy.applied_stride || proxy.gait_stance != key;
        if (!start && proxy.applied_stride->speed == input.speed && proxy.applied_stride->rate == input.rate)
            return true;
        auto* body = object_field(actor, L"SkeletalMeshComponent");
        if (!body) return false;
        if (start) {
            auto* skeleton = object_field(object_field(body, L"SkeletalMesh"), L"Skeleton");
            auto* asset = seeker_blend(key);
            const auto samples = skeleton ? stance_samples(asset, skeleton) : std::nullopt;
            if (!samples || samples->front().first != 0.0f || !(*samples)[1].second ||
                !play(body, asset)) return false;
            // Single-node playback replaces the private montage slot and its paused track.
            proxy.montage = {};
            proxy.gait.reset();
            proxy.step_cycle.reset();
            proxy.clip = asset;
            proxy.gait_stance = key;
        }
        const bool rate_changed = start || proxy.applied_stride->rate != input.rate;
        if (!set_blend_input(body, input.speed, rate_changed ? std::optional{input.rate} : std::nullopt))
            return false;
        proxy.applied_stride = input;
        return true;
    }

    /// Evaluate the buffered stride on the same timeline as the remote body.
    void animate(Proxy& proxy, AActor* actor, const Pose& pose, ULONGLONG now,
                 const std::shared_ptr<const ActionAnimation>& action, const HeldItemAppearance* held,
                 const std::string* locomotion) {
        const auto current_phase = [&] {
            return action_pose_time(presentation_timing(proxy.playback, *proxy.action), proxy.playback.length,
                                    now - proxy.playback.started_at);
        };
        const auto advance_loop = [&] {
            if (proxy.step_cycle) {
                advance_gait(proxy.montage, now - proxy.step_cycle->started, proxy.step_cycle->phase);
            } else {
                advance_gait(proxy.montage, now - proxy.gait_epoch);
            }
        };
        auto gait_blend_ms = DefaultActionBlendMs; // A completed action can supply its authored fade duration.
        const bool leaving_action = !action && proxy.playback.length > 0.0f;
        /// A rate or loop update for the same playback continues from its local phase.
        if (action && proxy.action && action != proxy.action && proxy.playback.length > 0.0f &&
            action->instance == proxy.action->instance && action->asset == proxy.action->asset &&
            action->clip_start == proxy.action->clip_start && action->clip_end == proxy.action->clip_end) {
            proxy.playback.start_position = current_phase();
            proxy.action = action;
            proxy.playback.started_at = now;
        }
        if (action != proxy.action) {
            /// Let a partial blend settle while holding the outgoing action's last pose.
            if (!proxy.montage.disabled && now < proxy.montage.blend_until) {
                if (!proxy.action && proxy.gait) {
                    advance_loop();
                }
                return;
            }
            if (proxy.playback.length > 0.0f) {
                if (!action && proxy.action) {
                    gait_blend_ms = action_blend_ms(proxy.action->blend_out);
                }
                proxy.gait.reset();
                proxy.step_cycle.reset();
                proxy.clip = FWeakObjectPtr{};
                proxy.next_clip_attempt = 0;
            }
            proxy.action = action;
            proxy.playback = {};
            if (action && (stock_action_path(action->asset) || is_emote(action->asset)) && std::isfinite(action->position) &&
                action->position >= 0.0f && action->position <= 600.0f && std::isfinite(action->play_rate) &&
                action->play_rate >= 0.0f && action->play_rate <= 16.0f) {
                auto* body = object_field(actor, L"SkeletalMeshComponent");
                auto* skeleton = object_field(object_field(body, L"SkeletalMesh"), L"Skeleton");
                auto* clip = is_emote(action->asset) ? PlayerEmotes::clip(action->asset) :
                    load_typed_asset(action->asset, L"/Script/Engine.AnimSequence", L"AnimSequence");
                const auto length = action_length(clip);
                if (length && body && skeleton && action->clip_start < action_clip_end(*action, *length) &&
                    object_field(clip, L"Skeleton") == skeleton) {
                    proxy.applied_stride.reset();
                    const auto phase = action_pose_time(*action, *length, 0);
                    if (play_montage(body, proxy.montage, clip, *length, phase, now)) {
                        proxy.playback.length = *length;
                        proxy.playback.started_at = now;
                    } else {
                        proxy.montage.disabled = true;
                        proxy.playback = prepare_action(body, clip, *length, now);
                    }
                    proxy.playback.start_position = phase;
                    if (proxy.playback.length > 0.0f) {
                        read_action_sounds(proxy.playback, clip, *action, pawn_hint, proxy.masculine);
                        read_action_particles(proxy.playback, clip, *action);
                    }
                }
                if (proxy.playback.length > 0.0f && !logged_action && log) {
                    logged_action = true;
                    log(proxy.montage.disabled ? "Remote player stock action animation bound." :
                        "Remote player stock action animation bound with native pose blending.");
                }
            }
        }
        if (action && proxy.playback.length > 0.0f) {
            const auto phase = current_phase();
            const bool sampled = proxy.montage.disabled ? seek_sequence(proxy.playback, phase) :
                                                         seek_montage(proxy.montage, phase);
            if (sampled) {
                for (auto& cue : proxy.playback.sounds) {
                    if (phase >= cue.at && (cue.kind >= 0 || !cue.asset.empty())) {
                        const auto flag = 1u << (cue.kind + 1); // Direct sounds use the first bit.
                        if (phase - cue.at <= 0.18f && play_action_sound(actor, cue) &&
                            !(logged_action_sounds & flag) && log) {
                            logged_action_sounds |= flag;
                            log(("Remote stock action sound: " + action->asset).c_str());
                        }
                        cue.asset.clear(); // A pose correction cannot replay a consumed cue.
                        cue.kind = -1;
                    }
                }
                for (auto& cue : proxy.playback.particles) {
                    if (play_action_particle(cue, actor, phase, action->play_rate) && log && logged_action_particles < 4) {
                        ++logged_action_particles;
                        log(("Remote stock action particle: " + cue.effect.asset).c_str());
                    }
                }
                return;
            }
            proxy.playback = {};
        }
        const std::string_view stock_path = locomotion ? std::string_view(*locomotion) : std::string_view{};
        const bool ground = player_blend_key(stock_path);
        // Preserve the authored fade back from an action before releasing the montage slot.
        const bool try_blend = ground && !leaving_action && now >= proxy.montage.blend_until && now >= proxy.next_clip_attempt;
        if (try_blend) {
            bool run{};
            const auto stride = scope_stride(held, stock_path, pose, &run);
            if (run && play_stride(proxy, actor, held_run_key(stock_path), stride)) return;
            if (play_stride(proxy, actor, stock_path, stride)) return;
            proxy.next_clip_attempt = now + 500;
        }
        if (proxy.applied_stride) {
            proxy.applied_stride.reset();
            proxy.clip = FWeakObjectPtr{};
        }
        const auto speed = std::hypot(pose.velocity.x, pose.velocity.y);
        const auto previous = proxy.gait.value_or(Gait::idle);
        /// Hysteresis prevents a noisy velocity from restarting loops near a threshold.
        const auto gait = speed < (previous == Gait::idle ? 22.0f : 12.0f) ? Gait::idle :
                          speed > (previous == Gait::jog ? 220.0f : 265.0f) ? Gait::jog : Gait::walk;
        const std::string_view stance = held ? std::string_view(held->stance) : std::string_view{};
        const auto gait_state = stock_path.empty() ? stance : stock_path;
        const bool same_gait = proxy.gait == gait && proxy.gait_stance == gait_state;
        if (proxy.gait && (same_gait || now < proxy.montage.blend_until || now < proxy.next_clip_attempt)) {
            advance_loop();
            return;
        }
        if (!try_blend && now < proxy.next_clip_attempt) {
            return;
        }
        auto* body = object_field(actor, L"SkeletalMeshComponent");
        auto* skeleton = object_field(object_field(body, L"SkeletalMesh"), L"Skeleton");
        auto* clip = stock_action_path(stock_path) ?
            load_typed_asset(stock_path, L"/Script/Engine.AnimSequence", L"AnimSequence") : nullptr;
        // The outgoing action's slot accepts a sequence only. Fade to the closest pose in this same stance.
        if (leaving_action && ground && skeleton) {
            if (const auto samples = stance_samples(seeker_blend(stock_path), skeleton)) {
                float nearest = 2.0f; // The normalized speed axis spans zero to one.
                for (const auto& [input, sample] : *samples) {
                    const auto delta = std::abs(input - pose.stride.speed);
                    if (sample && delta < nearest) {
                        nearest = delta;
                        clip = sample;
                    }
                }
            }
        }
        auto length = skeleton && object_field(clip, L"Skeleton") == skeleton ? action_length(clip) : std::nullopt;
        const bool stock_loop = length.has_value();
        if (!length) {
            clip = held_locomotion_clip(stance, gait, skeleton);
            length = action_length(clip);
        }
        const bool stock_held = !stock_loop && length.has_value();
        if (!length) {
            clip = locomotion_clip(gait, proxy.masculine, skeleton);
            length = action_length(clip);
        }
        bool bound = clip && proxy.clip.Get() == clip;
        if (clip && !bound) {
            const bool steps = length && (stock_loop ? grounded_step_cycle(stock_path) : grounded_step_cycle(action_path(clip)));
            const auto marker = steps ? right_foot_phase(clip, *length) : std::nullopt;
            float phase{}; // First ground step starts at the authored clip opening.
            if (steps && proxy.step_cycle && !proxy.montage.disabled && proxy.montage.length > 0.0f) {
                advance_loop(); // Leave the outgoing crossfade at the same place in its step.
                auto progress = std::clamp(proxy.montage.presented / proxy.montage.length, 0.0f, 1.0f);
                if (marker && proxy.step_cycle->right_foot) progress += *marker - *proxy.step_cycle->right_foot;
                phase = std::fmod(progress + 1.0f, 1.0f) * *length;
            }
            bound = length && play_montage(body, proxy.montage, clip, *length, phase, now, gait_blend_ms);
            if (bound && steps) proxy.step_cycle = Proxy::StepCycle{now, phase, marker};
            else proxy.step_cycle.reset();
            if (!bound) {
                proxy.montage.disabled = true;
                bound = play(body, clip);
            }
        }
        if (bound) {
            if (log && (!proxy.gait || proxy.gait_stance != gait_state)) {
                if (stock_loop) {
                    const auto name = stock_path.substr(stock_path.rfind('/') + 1);
                    char line[220];
                    std::snprintf(line, sizeof(line), "Remote player stock locomotion: %.*s", static_cast<int>(name.size()), name.data());
                    log(line);
                } else {
                    log(stock_held ? "Remote player stock held-item locomotion bound." :
                                     "Remote player locomotion bound to the local human skeleton.");
                }
            }
            if (!proxy.gait_epoch) {
                proxy.gait_epoch = now;
            }
            proxy.clip = clip;
            proxy.gait = gait;
            proxy.gait_stance = gait_state;
            advance_loop();
        } else {
            proxy.next_clip_attempt = now + 500;
            report("Compatible remote locomotion clip is unavailable.");
        }
    }

    /// Creates a transient, noninteractive replica for a same-map peer.
    void spawn(AActor* player, UWorld* world, const RemotePlayer& peer, Appearance look, ULONGLONG now) {
        auto* type = static_cast<UClass*>(find(MeshActorClass));
        if (!usable(type) || !look.asset) {
            report("Remote body is unavailable in this world.");
            return;
        }
        const auto heights = stock_mesh_heights(player);
        // A peer arriving while the viewer crawls must not inherit the viewer's lowered mesh.
        look.offset.z = heights.standing.value_or(look.offset.z);
        auto display_offset = look.offset;
        display_offset.z = heights.offset(peer, display_offset.z);
        auto* actor = spawn_actor(world, type, aligned(peer.pose, display_offset));
        if (!usable(actor)) {
            report("Unreal could not spawn the remote body.");
            return;
        }
        actor->SetActorEnableCollision(false);
        actor->SetActorTickEnabled(false);
        auto* component = object_field(actor, L"SkeletalMeshComponent");
        if (!component || !bind_mesh(component, look.asset) || !renew(actor)) {
            actor->K2_DestroyActor();
            report("Remote body component setup failed.");
            return;
        }
        /// SetLifeSpan binds a timer to the actor and obtains an engine weak serial.
        Proxy proxy{};
        proxy.actor = actor;
        if (proxy.actor.Get() != actor) {
            actor->K2_DestroyActor();
            report("Remote body had no safe weak identity.");
            return;
        }
        proxy.pose = peer.pose;
        proxy.offset = look.offset;
        proxy.mesh_heights = heights;
        proxy.display_mesh_z = display_offset.z;
        proxy.motion.reset(peer, now);
        proxy.appearance = peer.appearance;
        proxy.assets = peer.appearance_assets;
        proxy.renewed = now;
        if (!proxy.collision.start(world, player, peer.pose)) report("Remote player movement collision is unavailable.");
        const auto& face = look.parts[static_cast<std::size_t>(MeshSlot::face)];
        proxy.masculine = face.asset ? face.asset->GetName().ends_with(L"_M") :
                                      look.asset->GetName().ends_with(L"_M");
        animate(proxy, actor, peer.pose, now, peer.action_animation, peer.held_item.get(), peer.locomotion_animation.get());
        for (std::size_t index = 1; index < look.parts.size(); ++index) {
            if (look.parts[index].asset) {
                const auto slot = static_cast<MeshSlot>(index);
                const auto& part = look.parts[index];
                // Face and hair share the animated body's bones. Attach headwear below
                // the same pivot so one correction moves the whole head and nothing else.
                const bool on_head = slot == MeshSlot::hair || slot == MeshSlot::hat ||
                                     slot == MeshSlot::glasses || slot == MeshSlot::headlamp;
                auto* mount = on_head ? proxy.head_mesh.Get() : nullptr;
                proxy.parts[index] = spawn_part(world, type, component, aligned(peer.pose, display_offset), part, mount);
                if (!mount && part.follow_pose && (slot == MeshSlot::face || slot == MeshSlot::hair)) {
                    auto* mesh = object_field(proxy.parts[index].Get(), L"SkeletalMeshComponent");
                    if (mesh && has_item_socket(mesh, player_head_socket()))
                        proxy.head_mesh = enemy_identity(static_cast<AActor*>(proxy.parts[index].Get()), mesh);
                }
            }
        }
        player_colors::apply(proxy, component);
        proxies.emplace(peer.peer, proxy);
        if (log) {
            log("Remote player body created on the current map.");
            char text[96]{};
            const auto count = std::count_if(proxy.parts.begin(), proxy.parts.end(), [](const FWeakObjectPtr& part) {
                return part.Get() != nullptr;
            });
            const bool backpack = proxy.parts[static_cast<std::size_t>(MeshSlot::backpack)].Get() != nullptr;
            std::snprintf(text, sizeof(text), "Remote player cosmetic parts attached: %d, backpack: %s",
                          static_cast<int>(count), backpack ? "yes" : "no");
            log(text);
        }
    }

    /// Release only multiplayer UI on a cutscene boundary, leaving stock gauges and remote actors alone.
    void hide_party_hud(bool hidden) {
        if (party_hud_hidden == hidden) return;
        party_hud_hidden = hidden;
        next_health_hud = next_player_map_ = 0;
        if (!hidden) return;
        enemy_mirror.update_labels(nullptr, 0);
        health_hud.clear();
        name_roster.clear();
        player_minimap_.clear();
        player_detail_map_.clear();
        for (auto& [peer, proxy] : proxies) retire_name_tag(proxy.name_tag);
    }

    /// Draw the minimap from the poses presented this frame. Reuse portraits between UI refreshes.
    void update_player_map(AActor* local_player, const Pose& origin, const std::vector<RemotePlayer>& peers, ULONGLONG now) {
        const bool refresh = now >= next_player_map_;
        if (refresh) {
            next_player_map_ = now + 50;
            player_map_portraits_.prune(peers);
        }
        std::array<PlayerMapPin, MaxGuests> pins{};
        std::size_t count{};
        for (const auto& peer : peers) {
            if (count == pins.size()) break;
            if (!peer.peer || peer.map != map || !peer.combat_alive || !finite(peer.pose)) continue;
            const auto replica = proxies.find(peer.peer);
            const bool current = replica != proxies.end() && replica->second.appearance == peer.appearance &&
                                 usable(replica->second.actor.Get());
            if (current && refresh) {
                auto& proxy = replica->second;
                proxy.map_portrait = player_map_portraits_.texture(local_player, peer, proxy, now);
            }
            pins[count++] = {peer.peer, current ? replica->second.pose : peer.pose,
                             current ? replica->second.map_portrait.Get() : nullptr};
        }
        const auto visible = std::span<const PlayerMapPin>(pins).first(count);
        player_minimap_.update(local_player, map, origin, visible, refresh);
        if (refresh || visible.empty()) player_detail_map_.update(local_player, map, visible);
    }

    /// Interpolates the last received transform and expires invisible peers.
    void present(AActor* player, UWorld* world, Pose pose, const std::vector<RemotePlayer>& players,
                 ULONGLONG now, bool contact, ReplicaBudget& budget, const PartyCamera& camera) {
        const auto permitted = [this](const RemotePlayer& peer) {
            return peer.peer != 0 && peer.map == map && peer.combat_alive && finite(peer.pose);
        };
        for (auto it = proxies.begin(); it != proxies.end();) {
            const auto found = std::find_if(players.begin(), players.end(), [&](const auto& candidate) {
                return candidate.peer == it->first && permitted(candidate);
            });
            if (found == players.end() || found->appearance != it->second.appearance ||
                found->appearance_assets != it->second.assets ||
                !usable(it->second.actor.Get())) {
                retire(it->second);
                it = proxies.erase(it);
            } else {
                ++it;
            }
        }

        std::optional<Appearance> look;
        for (const auto& peer : players) {
            if (!permitted(peer)) {
                continue;
            }
            auto existing = proxies.find(peer.peer);
            if (existing == proxies.end()) {
                if (now >= next_spawn && budget.take(ReplicaBudget::character)) {
                    if (!look) {
                        look = appearance(player, pose);
                    }
                    spawn(player, world, peer, peer.appearance_assets ? peer_appearance(*look, *peer.appearance_assets) : *look, now);
                    if (!proxies.contains(peer.peer)) next_spawn = now + 150;
                }
                continue;
            }
            auto& proxy = existing->second;
            auto* actor = static_cast<AActor*>(proxy.actor.Get());
            if (!usable(actor) || actor->GetWorld() != world) {
                continue;
            }
            auto* old_tool = proxy.held_actor.Get();
            const bool gesturing = peer.action_animation && is_emote(peer.action_animation->asset);
            sync_held_visual(proxy, world, actor, aligned(proxy.pose, proxy.offset), gesturing ? nullptr : peer.held_item, now);
            if (now - proxy.renewed >= 3000) {
                renew(actor);
                proxy.collision.refresh();
                for (auto& lamp : proxy.lamps) {
                    if (auto* light = static_cast<AActor*>(lamp.actor.Get()); usable(light)) renew(light);
                }
                if (auto* tag = static_cast<AActor*>(proxy.name_tag.actor.Get()); usable(tag)) {
                    renew(tag);
                }
                if (auto* item = static_cast<AActor*>(proxy.held_actor.Get()); usable(item)) {
                    renew(item);
                }
                for (auto& part : proxy.parts) {
                    if (auto* child = static_cast<AActor*>(part.Get()); usable(child)) {
                        renew(child);
                    }
                }
                proxy.renewed = now;
            }
            /// The buffer ignores duplicate publications and late sequence numbers.
            proxy.motion.push(peer, now);
            const auto next = proxy.motion.sample(now);
            auto display_offset = proxy.offset;
            display_offset.z = proxy.mesh_heights.buffered_offset(peer, next, display_offset.z, proxy.display_mesh_z);
            const float dx = next.x - proxy.pose.x;
            const float dy = next.y - proxy.pose.y;
            const float dz = next.z - proxy.pose.z;
            const float yaw = std::remainder(next.yaw - proxy.pose.yaw, 360.0f);
            const float distance = dx * dx + dy * dy + dz * dz;
            if (distance >= 0.05f || std::abs(yaw) >= 0.02f || display_offset.z != proxy.display_mesh_z) {
                if (set_pose(actor, aligned(next, display_offset))) {
                    proxy.pose = next;
                    proxy.display_mesh_z = display_offset.z;
                } else {
                    report("Unreal rejected a remote body transform.");
                }
            }
            const auto shared_rope = peer.rope_anchor == sampled_rope_anchor ? peer.rope_anchor : std::uint16_t{};
            proxy.collision.update(proxy.pose, pose, contact && peer.combat_alive, shared_rope);
            fade_party_member(proxy, camera, pose, proxy.pose, now, old_tool != proxy.held_actor.Get());
            animate(proxy, actor, next, now, peer.action_animation, peer.held_item.get(), peer.locomotion_animation.get());
            present_head(proxy, actor, peer.combat_alive ? peer.head : HeadSample{}, now);
            present_headlamp(proxy, world, peer.lamp, now);
            if (!party_hud_hidden) {
                const auto name = std::ranges::find(name_roster, peer.peer, &PeerHealth::peer);
                const auto label = name == name_roster.end() ? nullptr : name->display_name;
                sync_name_tag(proxy, actor, world, pose, camera.eye, label, now);
            }
            const auto effects_started = sync_remote_effects(proxy, peer.effects, now);
            if (log && effects_started.particle && !logged_remote_particle) {
                logged_remote_particle = true;
                log("Remote player stock particle started.");
            }
            if (log && effects_started.trail && !logged_remote_trail) {
                logged_remote_trail = true;
                log("Remote player stock trail started.");
            }
        }
    }

    /// Resolves one exact live party appearance in the current world.
    AActor* pvp_body(UWorld* world, const RemotePlayer& peer) {
        if (!peer.combat_alive || peer.map != map) return nullptr;
        const auto proxy = proxies.find(peer.peer);
        if (proxy == proxies.end() || proxy->second.appearance != peer.appearance) return nullptr;
        auto* body = static_cast<AActor*>(proxy->second.actor.Get());
        return usable(body) && body->GetWorld() == world ? body : nullptr;
    }

    /// Sample stock contacts locally. Only the host can settle a hit between two parties.
    void update_pvp(AActor* player, UWorld* world, const std::vector<RemotePlayer>& remotes,
                    std::uint32_t attack, ULONGLONG now) {
        const auto rule = pvp_rule.load();
        auto* controller = rule ? object_field(player, L"Controller") : nullptr;
        if (!rule || remotes.empty() || !sampled_health || sampled_health->current <= 0 || !controller ||
            enemy_flag(controller, L"bIsEventPlay").value_or(true)) {
            if (!pvp_supporters.threats.empty()) pvp_supporters.clear();
            previous_pvp_sphere = {};
            return;
        }
        PeerId local_id{};
        bool hosting{};
        std::vector<TimedPvpStrike> strikes;
        {
            const std::lock_guard lock(mailbox);
            if (pvp_rule.load() != rule) return;
            local_id = pvp_local_id;
            hosting = pvp_host;
            strikes.swap(pvp_incoming);
        }
        auto& threats = pvp_supporters.threats;
        const bool scan = pvp_supporters.ready(rule, now);
        if (!threats.empty()) {
            threats.expire(now, [&](PeerId owner, std::uint32_t visit) {
                return owner == local_id || std::ranges::any_of(remotes, [&](const auto& peer) {
                    return peer.peer == owner && peer.appearance == visit && peer.map == map && peer.combat_alive;
                });
            });
            if (threats.empty()) {
                pvp_supporters.clear();
                pvp_supporters.ready(rule, now);
            }
        }
        const auto sphere = attack && attack != last_pvp_attack ? stock_melee_sphere(player) : std::nullopt;
        if (!sphere) previous_pvp_sphere = {};
        if (!sphere && strikes.empty() && !scan) return;

        // Resolve only live actor identities. Slot indices alone are not stable across replacements.
        std::array<PvpFighter, MaxPlayers * (1 + MaxStockCompanions)> storage;
        std::size_t count{};
        const auto add_party = [&](PeerId owner, const RemotePlayer* peer, const CompanionRoster& roster) {
            const auto visit = peer ? peer->appearance : 0;
            auto* pawn = peer ? pvp_body(world, *peer) : player;
            if (!pawn) return;
            storage[count++] = {owner, visit, 0, 0, pawn, peer ? peer->pose : actor_pose(player)};
            for (std::size_t i = 0; i < roster.size(); ++i) {
                const auto& member = roster[i];
                if (!member.instance || !member.capsule) continue;
                const auto slot = static_cast<std::uint8_t>(i + 1);
                auto* body = peer ? companion_display.swoop_target(*peer, i).first :
                                    companion_capture.party_pawn(slot, member.instance);
                if (!usable(body) || body->GetWorld() != world) continue;
                const auto& offset = member.capsule->offset;
                auto center = aligned(member.pose, {offset[0], offset[1], offset[2]});
                if (!peer) center = actor_pose(body);
                storage[count++] = {owner, visit, slot, member.instance, body, center, &member};
            }
        };
        add_party(local_id, nullptr, companion_capture.roster());
        for (const auto& peer : remotes) {
            if (count + 1 + MaxStockCompanions > storage.size()) break;
            add_party(peer.peer, &peer, peer.companions);
        }
        const std::span<const PvpFighter> party{storage.data(), count};
        const auto resolve = [&](PeerId owner, std::uint32_t visit, std::uint8_t slot, std::uint32_t instance) {
            return std::ranges::find_if(party, [&](const PvpFighter& unit) {
                return unit.owner == owner && (owner == local_id || unit.appearance == visit) &&
                       unit.slot == slot && unit.instance == instance;
            });
        };
        // Ignore the invisible enemy-combat pawns at the endpoints, never scenery or walls.
        const auto blocker = [&](const PvpFighter& unit) -> AActor* {
            if (unit.slot || unit.owner == local_id) return nullptr;
            const auto proxy = guest_targets.active_target(unit.owner);
            return proxy && proxy->map == map && proxy->appearance == unit.appearance ? proxy->pawn : nullptr;
        };
        const auto apply = [&](const PvpFighter& from, const PvpFighter& to, const PvpStrike& strike) {
            if (pvp_rule.load() != rule) return false;
            const auto& start = strike.origin;
            const auto end = to.center;
            const auto range = std::hypot(start.x - end.x, start.y - end.y, start.z - end.z);
            const bool ranged = from.supporter && from.supporter->stock_id == 10;
            if (!std::isfinite(range) || range > (ranged ? 1300.f : 325.f)) return false;
            if (hosting && !stock_visibility(player, {start.x, start.y, start.z}, {end.x, end.y, end.z},
                    std::array{player, from.body, to.body, blocker(from), blocker(to)})) return false;
            if (to.owner == local_id) {
                if (to.slot) {
                    if (!pvp_supporters.damage(to.body, from.body, start, strike.damage)) return false;
                } else if (!apply_stock_point_damage(to.body, from.body, nullptr, start, strike.damage)) return false;
                if (!to.slot) next_health_sample = 0;
                if (log) log(to.slot ? "PvP strike reduced a local companion's native health." :
                                       "PvP strike reduced the local player's native health.");
                return true;
            }
            if (!hosting) return false;
            const std::lock_guard lock(mailbox);
            if (pvp_rule.load() != rule || pvp_approved.size() >= MaxPendingPartyHits) return false;
            pvp_approved.push_back({strike, now + PvpLifetime});
            return true;
        };
        for (const auto& pending : strikes) {
            const auto& strike = pending.strike;
            const auto& c = strike.contact;
            if (now >= pending.expires || c.rule != rule || c.map != map || c.target == strike.attacker) continue;
            const auto from = resolve(strike.attacker, strike.attacker_appearance, c.source_slot, c.source_instance);
            const auto to = resolve(c.target, c.appearance, c.target_slot, c.target_instance);
            if (from != party.end() && to != party.end() && apply(*from, *to, strike)) threats.record(strike, now);
        }
        if (scan && !threats.empty()) {
            pvp_supporters.update(party, local_id, hosting, now, [&](const PvpFighter& from, const PvpFighter& to,
                                                                    const PvpThreat& threat, std::uint32_t swing) {
                const PvpContact hit{map, to.owner, threat.attacker_visit, swing, rule, to.slot, to.instance,
                                     from.slot, from.instance};
                constexpr float SupportDamage = 25.f; // Restrict supporter PvP damage to basic melee offense.
                apply(from, to, {hit, from.owner, threat.defender_visit, from.center, SupportDamage});
            });
        }
        if (!sphere) return;
        auto midpoint = sphere->center;
        const auto& prior = previous_pvp_sphere;
        if (attack == previous_pvp_swing && prior.item == sphere->item && now - previous_pvp_at <= 50 &&
            std::hypot(prior.center[0] - midpoint[0], prior.center[1] - midpoint[1], prior.center[2] - midpoint[2]) <= 120.f) {
            for (std::size_t i = 0; i < midpoint.size(); ++i) midpoint[i] = (midpoint[i] + prior.center[i]) * .5f;
        }
        previous_pvp_sphere = *sphere;
        previous_pvp_swing = attack;
        previous_pvp_at = now;
        const PvpFighter* victim{};
        float nearest = sphere->radius * sphere->radius;
        for (const auto& other : party) {
            if (other.owner == local_id) continue;
            const auto box = actor_box(other.body);
            if (!box) continue;
            const float distance = std::min(box_distance_squared(*box, sphere->center), box_distance_squared(*box, midpoint));
            if (distance <= nearest && (!victim || distance < nearest)) {
                victim = &other;
                nearest = distance;
            }
        }
        if (victim) {
            const std::lock_guard lock(mailbox);
            if (pvp_rule.load() == rule && attack != last_pvp_attack) {
                pvp_contact = PvpContact{map, victim->owner, victim->appearance, attack, rule, victim->slot, victim->instance};
                pvp_contact_until = now + PvpLifetime;
            }
        }
    }

    /// Removes map presence only for a lost pawn or possession, regardless of frame timing.
    void recheck_tracked_pawn(ULONGLONG now) {
        if (now < next_pawn_check) {
            return;
        }
        next_pawn_check = now + PawnRecheckInterval;
        auto* pawn = static_cast<AActor*>(pawn_identity.Get());
        auto* controller = usable(pawn) ? object_field(pawn, L"Controller") : nullptr;
        if (!controller || pawn->GetWorld() != world_hint ||
            object_field(controller, L"Pawn") != pawn || !locally_controlled(controller)) {
            clear_world(retry_snapshot());
            if (log) {
                log("Local gameplay pawn left its world or lost possession.");
            }
        }
    }

    /// Reconciles only a normal menu opened by the possessed local player.
    void sync_stock_menu_pause(AActor* actor) {
        const bool shared_world = active.load() && session_running.load();
        if (applying_menu_pause || (!shared_world && !menu_pause_suppressed) || !map ||
            !usable(actor) || actor->GetWorld() != world_hint) {
            return;
        }
        auto* controller = object_field(actor, L"Controller");
        if (!controller || object_field(controller, L"Pawn") != actor || !locally_controlled(controller) ||
            stock_menu_flag(controller, L"bIsEventPlay")) {
            return;
        }
        if (!stock_menu_flag(controller, L"bOpenedSystemMenu") && !stock_menu_flag(controller, L"bShowedMenu")) {
            menu_pause_suppressed = false;
            return;
        }
        applying_menu_pause = true;
        /// Restores the thread-local event guard when this scope exits.
        struct ResetFlag {
            bool& flag;
            ~ResetFlag() { flag = false; }
        } reset{applying_menu_pause};
        const auto paused = stock_pause(actor);
        if (!paused) {
            return;
        }
        if (shared_world && *paused) {
            if (stock_pause(actor, false).value_or(false)) {
                if (!menu_pause_suppressed && log) {
                    log("Stock menu opened while the multiplayer world kept running.");
                }
                menu_pause_suppressed = true;
            }
        } else if (!shared_world && menu_pause_suppressed) {
            menu_pause_suppressed = !*paused && !stock_pause(actor, true).value_or(false);
        }
    }

    /// Handles only stock transitions, even when regular actor ticks have paused.
    void after_stock_menu(UObject* receiver, UFunction* event) noexcept {
        if (!active.load() || game_thread.load() != GetCurrentThreadId() ||
            (!session_running.load() && !menu_pause_suppressed) || applying_menu_pause ||
            !map || !receiver || !event) {
            return;
        }
        try {
            // Room selection may suspend pawn ticks. Release replicas before the stock warp.
            if (event->HasAnyFunctionFlags(FUNC_Native)) {
                if (receiver == pawn_hint) {
                    static const FName start(L"ASSequenceStart", FNAME_Add);
                    static const FName placed(L"ASResetLocationInfo", FNAME_Add);
                    const auto& name = event->GetNamePrivate();
                    if (name == start) {
                        hide_party_hud(true);
                        // SelectRoom disables input and starts this sequence before pawn ticks can stop.
                        const std::unique_lock lock(mailbox, std::try_to_lock);
                        if (lock && local) settle_locomotion(*local);
                    }
                    if (name == start || name == placed) suspend_party_contact(game_time_ms());
                }
                return;
            }
            static const FName open_pause(L"OpenPauseMenu", FNAME_Add);
            static const FName open_system(L"OpenSysMenu", FNAME_Add);
            static const FName close_pause(L"ClosedMenu", FNAME_Add);
            static const FName close_system(L"ClosedSysMenu", FNAME_Add);
            static const FName inventory_input(L"InpActEvt_PAD_SELECT_K2Node_InputActionEvent_0", FNAME_Add);
            static const FName system_input(L"InpActEvt_PAD_START_K2Node_InputActionEvent_1", FNAME_Add);
            static const FName construct(L"Construct", FNAME_Add);
            const auto& event_name = event->GetNamePrivate();
            const bool controller_event = event_name == open_pause || event_name == open_system ||
                event_name == close_pause || event_name == close_system ||
                event_name == inventory_input || event_name == system_input;
            if (!controller_event && event_name != construct) {
                return;
            }
            auto* type = receiver->GetClassPrivate();
            if (!type) {
                return;
            }
            static const FName controller_name(L"BP_AbyssPlayerController_C", FNAME_Add);
            static const FName inventory_name(L"WBP_MenuLayout_C", FNAME_Add);
            static const FName system_name(L"WBP_SysMenuLayout_C", FNAME_Add);
            const auto& name = type->GetNamePrivate();
            if (controller_event ? name != controller_name : (name != inventory_name && name != system_name)) {
                return;
            }
            auto* player = static_cast<AActor*>(pawn_identity.Get());
            if (!usable(player)) {
                return;
            }
            auto* controller = object_field(player, L"Controller");
            if (!controller) {
                return;
            }
            if (controller_event) {
                if (receiver != controller) {
                    return;
                }
            } else {
                auto* widget_type = static_cast<UClass*>(find(L"/Script/UMG.UserWidget"));
                if (!usable(widget_type) || !receiver->IsA(widget_type) ||
                    animation_object(receiver, L"/Script/UMG.Widget:GetOwningPlayer") != controller) {
                    return;
                }
            }
            sync_stock_menu_pause(player);
        } catch (...) {
            /// A missing or replaced stock UI object must leave the engine's normal state intact.
        }
    }

    /// Opens or closes multiplayer inside the same Settings layout.
    bool select_settings_tab(bool selected, bool restore_focus = true) {
        settings_key_index = -1;
        if (!selected) {
            multiplayer_menu.close();
            settings_tab.select(false, restore_focus);
            settings_owner = FWeakObjectPtr{};
            menu_surface.store(MenuSurface::closed);
            return true;
        }
        if (multiplayer_menu.visible() || !settings_tab.accepts_input()) return false;
        auto* controller = SettingsMultiplayerTab::owning_player(settings_tab.root());
        if (!controller || !locally_controlled(controller) || !settings_tab.page()) {
            report("Could not open Multiplayer Options without the local Settings controller.");
            return false;
        }
        std::shared_ptr<const MenuView> view;
        {
            const std::lock_guard lock(mailbox);
            view = menu_view;
        }
        menu_escape.store(false); // Escape on the previous stock screen belongs to that screen.
        settings_tab.select(true);
        if (!view || !multiplayer_menu.open_in_options(controller, settings_tab.page(), view)) {
            settings_tab.select(false);
            menu_surface.store(MenuSurface::closed);
            report("Could not mount the multiplayer controls inside Settings.");
            return false;
        }
        settings_owner = controller;
        menu_surface.store(MenuSurface::controls);
        report("Opened Multiplayer Options in stock Settings.");
        return true;
    }

    /// Lets the stock shoulder controls reach the separate multiplayer page at either end.
    bool before_settings_key(UObject* receiver, UFunction* event, void* frame) {
        static const FName key_down(L"OnKeyDown", FNAME_Add);
        if (!event || event->GetNamePrivate() != key_down || !SettingsMultiplayerTab::matches(receiver)) return false;
        const auto thread = game_thread.load();
        if (!active.load() || (thread && thread != GetCurrentThreadId())) return false;
        if (settings_tab.root() != receiver &&
            !settings_tab.attach(receiver, SettingsMultiplayerTab::owning_player(receiver))) return false;
        settings_key_index = -1;
        if (!settings_tab.accepts_input()) return false;
        if (!settings_tab.selected()) {
            settings_key_index = settings_tab.current_stock_index();
            return false; // Observe actual stock wrap, including each player's own key mapping.
        }
        const auto action = stock_options_button(receiver, event, frame);
        // The stock layout can receive Cancel directly after a tab switch.
        if (action == SettingsButton::cancel && !multiplayer_menu.editing()) {
            if (!handle_stock_options_reply(event, frame)) return false;
            if (!stock_menu_repeat(event, frame)) multiplayer_menu.key(0, 2);
            return true;
        }
        if (action == SettingsButton::reset) return handle_stock_options_reply(event, frame);
        if (action != SettingsButton::previous && action != SettingsButton::next) return false;
        if (!handle_stock_options_reply(event, frame)) return false;
        const bool previous = action == SettingsButton::previous;
        select_settings_tab(false);
        const int target = previous ? 3 : 0;
        for (int step = 0; step < 3 && settings_tab.current_stock_index() != target; ++step) {
            if (!move_stock_options_tab(receiver, previous)) break;
        }
        return true;
    }

    /// Attaches and removes the added controls with the authored Settings widget.
    void after_settings_event(UObject* receiver, UFunction* event) {
        const auto thread = game_thread.load();
        if (!active.load() || !event || (thread && thread != GetCurrentThreadId())) return;
        if (settings_tab.clicked(receiver, event)) {
            if (!settings_tab.selected() || settings_tab.accepts_input()) select_settings_tab(!settings_tab.selected());
            return;
        }
        settings_tab.update_hover(receiver, event);
        if (!SettingsMultiplayerTab::matches(receiver)) return;
        static const FName construct(L"Construct", FNAME_Add);
        static const FName destruct(L"Destruct", FNAME_Add);
        static const FName key_down(L"OnKeyDown", FNAME_Add);
        static const FName changed(L"SetOptionList", FNAME_Add);
        if (event->GetNamePrivate() == construct) {
            if (settings_tab.selected() && settings_tab.root() != receiver) select_settings_tab(false);
            auto* owner = SettingsMultiplayerTab::owning_player(receiver);
            if (settings_tab.attach(receiver, owner)) report("Multiplayer Options tab attached to stock Settings.");
        } else if (event->GetNamePrivate() == changed && settings_tab.root() == receiver && settings_tab.selected()) {
            // A stock tab click (including PCControls) switches lists without sending a shoulder key.
            select_settings_tab(false);
        } else if (event->GetNamePrivate() == destruct && settings_tab.root() == receiver) {
            settings_key_index = -1;
            if (settings_tab.selected()) select_settings_tab(false);
            settings_tab.clear();
        } else if (event->GetNamePrivate() == key_down && settings_tab.root() == receiver) {
            const int before = std::exchange(settings_key_index, -1);
            const int after = settings_tab.current_stock_index();
            if (!settings_tab.selected() && ((before == 3 && after == 0) || (before == 0 && after == 3))) {
                select_settings_tab(true);
            }
        }
    }

    UObject* title_owner() const { return title_multiplayer.owner(); }

    /// Keep text input and ephemeral HUD content out of stock menus, events and map transitions.
    void tick_social() {
        const auto epoch = chat_epoch.load();
        if (shown_chat_epoch != epoch) {
            chat.reset();
            fight_alert.reset();
            emotes.clear(true);
            shown_chat_epoch = epoch;
            social.store(SocialInput::none);
        }
        const auto key = chat_key.exchange(ChatKey::none);
        const bool running = session_running.load();
        const auto fight=running ? (ozen_party.down() ? FightAlert::Down : fight_offer.load()) : 0;
        if (!fight && !fight_alert.visible() && key == ChatKey::none && !chat_pending.load() &&
            !chat.needs_tick() && !emotes.needs_tick()) return;
        auto* actor = static_cast<AActor*>(pawn_identity.Get());
        auto* pc = actor && map ? object_field(actor, L"Controller") : nullptr;
        const bool local = pc && actor->GetWorld() == world_hint && object_field(pc, L"Pawn") == actor &&
                           locally_controlled(pc);
        const bool other_ui = settings_tab.selected() || pause_overlay || multiplayer_menu.visible() ||
            stock_load.game_over() || (local && (stock_menu_flag(pc, L"bShowedMenu") ||
            stock_menu_flag(pc, L"bOpenedSystemMenu") || stock_menu_flag(pc, L"bIsEventPlay")));
        const bool allowed = local && !other_ui && !party_hud_hidden && !stock_hud_hidden &&
            !guest_cover.Get() && !native_server_save.loading() && !stock_menu_flag(pc, L"bIsChgMapBusy") &&
            !stock_menu_flag(actor, L"bIsDisabled") && PeerHealthHud::living(actor);
        const auto now = game_time_ms();
        const bool was_open = emotes.open();
        emotes.tick(local ? actor : nullptr, pc, allowed && !chat.editing() && key == ChatKey::none, now);
        if (was_open && !emotes.open()) wheel_closed_at = now;
        std::vector<ChatLine> lines;
        if (chat_pending.exchange(false)) lines = take(incoming_chat);
        ChatSettings settings;
        { const std::lock_guard lock(mailbox); if (menu_view) settings = menu_view->chat; }
        auto entry = chat.tick(local && !other_ui ? pc : nullptr, running && allowed && !emotes.open(),
            now < wheel_closed_at + 150 ? ChatKey::none : key, std::move(lines), now, settings);
        social.store(emotes.open() ? SocialInput::wheel : chat.editing() ? SocialInput::chat : SocialInput::none);
        if (fight_alert.tick(allowed && !chat.editing() && !emotes.open() && key==ChatKey::none ? pc : nullptr,
                             fight,now)) {
            const std::lock_guard lock(mailbox);
            if (epoch==chat_epoch.load() && menu_commands.size()<8)
                menu_commands.push_back({MenuAction::join_fight,fight,{}});
        }
        if (!entry.empty()) {
            const std::lock_guard lock(mailbox);
            if (epoch == chat_epoch.load() && outgoing_chat.empty()) outgoing_chat = std::move(entry);
        }
    }

    /// Use the native menu assignments before Slate treats Space as a button click.
    bool before_menu_key(UObject* receiver, UFunction* event, void* frame) {
        static const FName preview(L"OnPreviewKeyDown", FNAME_Add);
        static const FName down(L"OnKeyDown", FNAME_Add);
        if (!event || !frame || !active.load()) return false;
        const auto name = event->GetNamePrivate();
        if (name != preview && name != down) return false;
        const auto thread = game_thread.load();
        if (thread && thread != GetCurrentThreadId()) return false;
        if (!multiplayer_menu.visible()) {
            if (receiver != pause_multiplayer.root() || name != down) return false;
            bool activate{};
            const bool handled = pause_multiplayer.before_key(receiver, event, frame, activate);
            if (activate) open_pause_multiplayer();
            return handled;
        }
        const bool settings_key = settings_tab.selected() && name == down && receiver == settings_tab.root();
        // The native parent can regain focus during a transition. Route its keys to the visible menu.
        const bool parent = name == down && (receiver == title_multiplayer.root() || receiver == pause_multiplayer.root());
        if (receiver != multiplayer_menu.shell() && !settings_key && !parent) return false;
        if (settings_tab.selected() && !settings_tab.accepts_input()) return false;
        const auto direction = stock_menu_assignment(event, frame, true);
        const auto button = direction ? std::uint8_t{} : stock_menu_assignment(event, frame, false);
        if ((!direction && !button) || (multiplayer_menu.editing() && button != 1))
            return parent && handle_stock_options_reply(event, frame);
        if (!handle_stock_options_reply(event, frame)) return false;
        if (direction || !stock_menu_repeat(event, frame)) multiplayer_menu.key(direction, button);
        return true;
    }

    /// The stock system menu can pause pawn ticks. Use the engine tick until the overlay closes.
    void open_pause_multiplayer() {
        if (pause_overlay || multiplayer_menu.visible() || !pause_multiplayer.owner()) return;
        pause_overlay = true;
        menu_toggle_until.store(game_time_ms() + 1000);
        play_menu_sound(0);
    }

    /// Routes title-screen selection into the same widget used by the F6 shortcut.
    void open_title_multiplayer() {
        const auto now = game_time_ms();
        if (!multiplayer_menu.visible() && menu_toggle_until.load() <= now) {
            menu_toggle_until.store(now + 1000);
            TitleMultiplayerMenu::play_confirm_sound();
        }
    }

    /// Lets the injected title row consume only its own selection and activation keys.
    bool before_title_key(UObject* receiver, UFunction* event, void* frame) {
        const auto thread = game_thread.load();
        if (!active.load() || !event || (thread && thread != GetCurrentThreadId()) ||
            receiver != title_multiplayer.root() || multiplayer_menu.visible()) return false;
        static const FName key_down(L"OnKeyDown", FNAME_Add);
        if (native_server_save.leaving_title() && event->GetNamePrivate() == key_down)
            return handle_stock_options_reply(event, frame);
        bool activate{};
        const bool consumed = title_multiplayer.before_key(receiver, event, frame, activate);
        if (activate) open_title_multiplayer();
        return consumed;
    }

    /// Keeps the added title row scoped to the stock widget's lifetime.
    void after_title_event(UObject* receiver, UFunction* event, void* frame) {
        const auto thread = game_thread.load();
        if (!active.load() || !event || (thread && thread != GetCurrentThreadId())) return;
        if (title_multiplayer.button_event(receiver, event)) {
            open_title_multiplayer();
            return;
        }
        static const FName construct(L"Construct", FNAME_Add);
        static const FName destruct(L"Destruct", FNAME_Add);
        static const FName edit(L"FinishedNameEditable", FNAME_Add);
        const auto& name = event->GetNamePrivate();
        if (name == edit) {
            native_server_save.name_commit(receiver, event, frame, true);
            return;
        }
        if ((name == construct || name == destruct) && usable(receiver)) {
            static const FName making(L"WBP_MakingLayout_C", FNAME_Add);
            if (receiver->GetClassPrivate()->GetNamePrivate() == making) {
                native_server_save.character_screen(receiver, name == construct);
                return;
            }
            static const FName orth(L"WBP_StageSelectOrth_C", FNAME_Add);
            if (receiver->GetClassPrivate()->GetNamePrivate() == orth) {
                if (name == construct) orth_selector = receiver;
                else if (orth_selector.Get() == receiver) orth_selector = FWeakObjectPtr{};
                return;
            }
        }
        if (!TitleMultiplayerMenu::matches(receiver)) return;
        if (name == construct) {
            title_multiplayer.attach(receiver, log);
            title_multiplayer_ready.store(title_owner() != nullptr);
        } else if (name == destruct && title_multiplayer.root() == receiver) {
            multiplayer_menu.close();
            menu_surface.store(MenuSurface::closed);
            title_multiplayer.clear();
            title_multiplayer_ready.store(false);
        } else if (title_multiplayer.root() == receiver) {
            title_multiplayer.after_key(receiver, event, frame);
        }
    }

    // Pawn ticks can stop halfway through the F6 fade. Only the stock defeat screen
    // may take input now. Never run pause-menu focus restoration during this exit.
    void dismiss_defeat_overlay() {
        menu_toggle_until.store(0);
        menu_escape.store(false);
        menu_close.store(false);
        const bool was_open = multiplayer_menu.visible() || pause_overlay;
        menu_surface.store(MenuSurface::closed);
        multiplayer_menu.close_external(true);
        if (settings_tab.selected()) select_settings_tab(false, false);
        if (pause_overlay) {
            pause_overlay = false;
            pause_multiplayer.suspend_panel(false);
        }
        if (!was_open) return;
        auto* screen = stock_load.game_over();
        if (usable(screen) && menu_ui::button_state(screen, L"/Script/UMG.UserWidget:IsInViewport")) {
            auto* focus = screen->GetFunctionByNameInChain(L"SetSelfWidgetFocus");
            if (usable(focus) && focus->GetOuterPrivate() == screen->GetClassPrivate() && !focus->GetNumParms())
                screen->ProcessEvent(focus, nullptr);
        }
        if (log) log("Closed multiplayer overlay for the stock defeat screen.");
    }

    /// Services pending native menu work on the game thread.
    void tick_multiplayer_menu(UObject* controller) {
        const bool toggle = menu_toggle_until.exchange(0) > game_time_ms();
        const bool close = menu_close.exchange(false);
        const bool escape = menu_escape.exchange(false);
        if (!toggle && !close && !escape && menu_surface.load() == MenuSurface::closed) return;
        if (stock_load.game_over() || retry_snapshot()) {
            dismiss_defeat_overlay();
            return;
        }
        std::shared_ptr<const MenuView> view;
        {
            const std::lock_guard lock(mailbox);
            view = menu_view;
        }
        if (!view) return;
        multiplayer_menu.tick(controller, toggle, close, escape, view, log, pause_overlay);
        auto commands = multiplayer_menu.take_commands();
        if (multiplayer_menu.take_settings_exit() && settings_tab.selected() && settings_tab.accepts_input()) {
            // PAD_CANCEL in WBP_OptionLayout calls CloseOption. Give the layout its
            // original widgets back first, outside the Slate key or click callback.
            auto* layout = settings_tab.root();
            select_settings_tab(false);
            // CloseOption is a Blueprint event, so the native-only UMG helper cannot resolve it.
            auto* exit = layout && layout == settings_tab.root() ? layout->GetFunctionByNameInChain(L"CloseOption") : nullptr;
            if (usable(exit) && exit->GetOuterPrivate() == layout->GetClassPrivate() && !exit->GetNumParms())
                layout->ProcessEvent(exit, nullptr);
            else report("The stock Settings close event was unavailable.");
        } else if (!multiplayer_menu.visible()) {
            if (settings_tab.selected()) select_settings_tab(false);
            menu_surface.store(MenuSurface::closed);
        } else {
            menu_surface.store(multiplayer_menu.on_landing_page() ? MenuSurface::browser : MenuSurface::controls);
        }
        if (!commands.empty()) {
            const std::lock_guard lock(mailbox);
            if (menu_commands.size() + commands.size() <= 8) {
                menu_commands.insert(menu_commands.end(), std::make_move_iterator(commands.begin()),
                                     std::make_move_iterator(commands.end()));
            }
        }
    }

    /// Pumps the title overlay without waiting for a gameplay pawn and restores stock focus on close.
    void tick_title_menu() {
        // Engine ticks continue even when the controlled pawn stops ticking.
        if (loot_movement.active() && (!loot_action || game_time_ms() >= loot_action->expires_at ||
            !loot_movement.owns(static_cast<AActor*>(pawn_identity.Get())))) {
            cancel_loot_action();
            if (log) log("Released expired or unpossessed multiplayer loot input.");
        }
        stock_load.update(session_running.load()); // Game Over can outlive the player's pawn.
        if ((pause_overlay || menu_toggle_until.load() || menu_surface.load() != MenuSurface::closed) &&
            (stock_load.game_over() || retry_snapshot())) {
            dismiss_defeat_overlay();
            return;
        }
        if (multiplayer_menu.detached()) {
            multiplayer_menu.close_external(!map || settings_tab.selected() || pause_overlay ||
                retry_snapshot().has_value() || native_server_save.defeated(world_hint));
            menu_surface.store(MenuSurface::closed);
            if (log) log("Dropped a detached multiplayer menu after a screen transition.");
        }
        title_multiplayer.animate();
        pause_multiplayer.animate();
        if (pause_overlay) {
            auto* owner = pause_multiplayer.owner();
            if (owner && pause_multiplayer.root()) tick_multiplayer_menu(owner);
            else {
                multiplayer_menu.close();
                menu_toggle_until.store(0);
                menu_surface.store(MenuSurface::closed);
            }
            pause_overlay = multiplayer_menu.visible();
            pause_multiplayer.suspend_panel(pause_overlay);
            if (!pause_overlay && owner) pause_multiplayer.restore_focus();
            return;
        }
        const bool settings_visible = settings_tab.selected() ||
            menu_ui::button_state(settings_tab.root(), L"/Script/UMG.UserWidget:IsInViewport");
        if (!map && !settings_visible) {
            title_multiplayer.retry(game_time_ms(), log);
            title_multiplayer_ready.store(title_owner() != nullptr);
        }
        auto* root = title_multiplayer.root();
        auto* owner = title_owner();
        const bool title_visible = root && owner && !settings_visible && !native_server_save.leaving_title() &&
                                   title_multiplayer.available();
        if (root) {
            if (title_version_changed.exchange(false) || !title_multiplayer.version_attached()) {
                std::wstring label;
                { const std::lock_guard lock(mailbox); label = title_version; }
                title_multiplayer.set_version(label);
            }
            title_multiplayer.show_version(title_visible && !multiplayer_menu.visible());
        }
        if (root && native_server_save.leaving_title()) {
            // The stock load dialog cannot share a pending multiplayer save transaction.
            if (multiplayer_menu.visible()) multiplayer_menu.close();
            menu_surface.store(MenuSurface::closed);
            menu_toggle_until.store(0);
            title_multiplayer.suspend_panel(true);
            return;
        }
        if (settings_visible) return;
        if (root) {
            if (!title_visible) return;
        } else if (!map && native_server_save.active() && (menu_toggle_until.load() || multiplayer_menu.visible())) {
            owner = local_player_controller(native_server_save.instance());
        }
        if (!owner) return;
        const bool was_open = multiplayer_menu.visible() || (root && title_multiplayer.suspended());
        tick_multiplayer_menu(owner);
        if (root) title_multiplayer.suspend_panel(multiplayer_menu.visible());
        if (!was_open || multiplayer_menu.visible()) return;
        if (root) {
            title_multiplayer.restore_focus();
        } else if (auto* orth = orth_selector.Get(); usable(orth) && orth->GetWorld() == owner->GetWorld() &&
                   menu_ui::button_state(orth, L"/Script/UMG.UserWidget:IsInViewport")) {
            auto* focus = orth->GetFunctionByNameInChain(L"SetSelfWidgetFocus");
            if (usable(focus) && !focus->GetNumParms()) orth->ProcessEvent(focus, nullptr);
        }
    }

    /// Reject a stale, dead or partially initialized pawn at the instant of the native snapshot.
    bool server_snapshot_ready(UWorld* world, ULONGLONG now, bool exiting) {
        if (!usable(world) || world != world_hint || !map || !supported_level(level) || native_server_save.defeated(world) ||
            native_server_save.guest_protected() || native_server_save.loading() || native_server_save.in_opening(true) || now < contact_after ||
            loot_hand.active() || object_field(native_server_save.instance(), L"CurrentSaveGame")) return false;
        {
            const std::lock_guard lock(mailbox);
            if (player_death || restore_request || !local ||
                local->map != map || local->level != level || local->campaign != campaign) return false;
        }
        auto* player = static_cast<AActor*>(pawn_identity.Get());
        auto* controller = object_field(player, L"Controller");
        if (!controller || player->GetWorld() != world || object_field(controller, L"Pawn") != player ||
            !locally_controlled(controller) || !PeerHealthHud::living(player) ||
            (!exiting && stock_menu_flag(player, L"bIsDisabled")) || stock_menu_flag(controller, L"bIsChgMapBusy") ||
            scripted_placement(world, controller, now)) return false;
        const auto hp = native_float(player, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        return hp && *hp > 0.0f && std::isfinite(*hp);
    }

    /// Flush before stock teardown while the instance, world and local pawn still belong together.
    void before_server_save_event(UObject* receiver, UFunction* event, void* frame) {
        if (!event || !receiver) return;
        static const FName make(L"MakeSaveData", FNAME_Add);
        if (event->GetNamePrivate() == make && receiver == native_server_save.instance()) {
            // Never serialize another player's temporary, non-refundable cable.
            loot_native.clear_ropes(true);
            return;
        }
        if (!native_server_save.active() || native_server_save.loading() || exit_deadline) return;
        static const FName shutdown(L"ReceiveShutdown", FNAME_Add), leave(L"CallOpenLevel", FNAME_Add);
        static const FName placed(L"ASResetLocationInfo", FNAME_Add);
        const auto name = event->GetNamePrivate();
        // The stock WarpPlayer and developer teleport finish with ASResetLocationInfo.
        // Our own join, Retry and corrective placements must never trigger an extra save.
        if (name == placed && receiver == pawn_hint && event->HasAnyFunctionFlags(FUNC_Native) &&
            !busy.test(std::memory_order_relaxed) && native_server_save.current_visit(world_hint, map)) {
            const std::unique_lock lock(mailbox, std::try_to_lock);
            if (lock && local && local->map == map && !player_death && !restore_request &&
                spawn_role != SpawnRole::idle) native_server_save.schedule(world_hint).request(game_time_ms(), 0);
            return;
        }
        if (name != shutdown && name != leave) {
            static const FName begin(L"K2_ActivateAbility", FNAME_Add), end(L"K2_OnEndAbility", FNAME_Add);
            if (name == begin || name == end) {
                auto* player = static_cast<AActor*>(pawn_identity.Get());
                native_server_save.balloon_event(receiver, event, frame, player);
                if (native_server_save.balloon_hud_hidden(player)) hide_party_hud(true);
            }
            return;
        }
        {
            const std::lock_guard lock(mailbox);
            if (spawn_role == SpawnRole::idle) return;
        }
        auto* game = native_server_save.instance();
        if (!game || event->GetNumParms() || event->GetOuterPrivate() != receiver->GetClassPrivate()) return;
        if (name == shutdown) {
            if (receiver != game) return;
        } else {
            // CallOpenLevel sets bReturnTitle only after invoking OnClosedSysMenu. Read the action it will use.
            constexpr auto layout = L"/Game/MadeInAbyss/UI/HUD/WBP_SysMenuLayout.WBP_SysMenuLayout_C";
            if (receiver->GetClassPrivate() != find(layout) || receiver->GetWorld() != game->GetWorld() ||
                animation_field<std::int32_t>({receiver->GetClassPrivate(), receiver}, L"SelectIndex", L"IntProperty") != 5)
                return;
        }
        auto* world = game->GetWorld();
        if (!server_snapshot_ready(world, game_time_ms(), true)) {
            if (log) log("Exit during death or travel. Keeping the last completed multiplayer save.");
            return;
        }
        auto point = capture_recovery(static_cast<AActor*>(pawn_identity.Get()), map, level, campaign);
        if (point && native_server_save.persist(world, log)) {
            const std::lock_guard lock(mailbox);
            if (server_save_results.size() < 8)
                server_save_results.push_back({ServerSaveOperation::persist, 0, true, {},
                    PlayerSave{SaveReason::departure, std::move(*point)}});
            if (log) log("Saved the multiplayer character before stock exit.");
        }
    }

    /// Only a requested departure can resume a paused world to drain its timers.
    bool waiting_for_melee(UWorld* world) {
        if (!map || world != world_hint || !melee_hit_stops.pending(world)) return false;
        if (stock_pause(world) == true) stock_pause(world, false);
        return true;
    }

    /// Keep the save guard active until the title has replaced the multiplayer world.
    std::optional<bool> finish_server_exit(UWorld* world) {
        if (!native_server_save.active()) return true;
        const auto now = game_time_ms();
        if (now >= exit_deadline) return false;
        auto* game = native_server_save.instance();
        if (title_dispatched || native_server_save.loading() || !usable(world) || !game ||
            object_field(game, L"CurrentSaveGame") || waiting_for_melee(world)) return std::nullopt;
        // Do not overwrite a valid character with an unfinished introduction or a death scene.
        const bool playing = server_snapshot_ready(world, now, true);
        if (save_on_close && playing && !native_server_save.persist(world, log)) return false;
        if (!playing && log) log("Leaving during a transition. Keeping the last completed multiplayer save.");
        menu_pause_suppressed = false;
        if (!open_stock_title(world)) return false;
        title_dispatched = true;
        return std::nullopt;
    }

    // ASEventLevelActor fades each world in independently. Cover both loads without
    // pausing travel, taking keyboard focus or changing the game's fade callbacks.
    std::atomic<ULONGLONG> guest_cover_until{};
    std::atomic<ULONGLONG> checkpoint_retry_until{};
    ULONGLONG next_retry_menu{};

    // Wait through the death movie. A host-selected checkpoint can take
    // the normal Retry route only when the defeated guest's menu is ready.
    void retry_for_checkpoint(ULONGLONG now) {
        const auto until = checkpoint_retry_until.load();
        if (!until || now < next_retry_menu) return;
        if (ozen_party.down() && now < until) {
            ozen_party.clear();
            next_health_sample = 0;
            checkpoint_retry_until.store(0);
            return;
        }
        if (now >= until || !retry_snapshot() || !session_running.load() || !native_server_save.active()) {
            checkpoint_retry_until.store(0);
            return;
        }
        next_retry_menu = now + 350;
        if (native_server_save.loading()) return;
        auto* instance = native_server_save.instance();
        auto* type = find(L"/Game/MadeInAbyss/Maps/GameOver/WBP_GameOver.WBP_GameOver_C");
        if (!usable(instance) || !usable(type)) return;
        std::vector<UObject*> menus;
        UObjectGlobals::FindAllOf(L"WBP_GameOver_C", menus);
        for (auto* panel : menus) {
            if (!usable(panel) || panel->GetClassPrivate() != type || panel->HasAnyFlags(RF_ClassDefaultObject) ||
                panel->GetWorld() != instance->GetWorld() || object_field(panel, L"SubWindow") ||
                !native_bool(panel, L"/Script/UMG.UserWidget:IsInViewport") ||
                !native_bool(panel, L"/Script/MadeInAbyss.PauseUserWidget:GetWidgetPadEnabled") ||
                native_bool(panel, L"/Script/UMG.UserWidget:IsAnyAnimationPlaying")) continue;
            auto* retry = panel->GetFunctionByNameInChain(L"Retry");
            if (!usable(retry) || retry->GetOuterPrivate() != type || retry->GetNumParms() != 0 ||
                !locally_controlled(animation_object(panel, L"/Script/UMG.Widget:GetOwningPlayer"))) continue;
            if (!checkpoint_retry_until.exchange(0)) return;
            panel->ProcessEvent(retry, nullptr);
            if (log) log("Host selected a checkpoint. Started the guest's stock Retry.");
            return;
        }
    }
    FWeakObjectPtr guest_cover{};
    void update_guest_cover() {
        const auto until = guest_cover_until.load();
        auto* existing = guest_cover.Get();
        if (!until && !existing) return;
        if (until && game_time_ms() >= until) {
            auto expected = until;
            guest_cover_until.compare_exchange_strong(expected, 0);
        }
        auto* game = native_server_save.instance();
        auto* world = game ? game->GetWorld() : nullptr;
        const bool covering = until > game_time_ms() && usable(world) && native_server_save.active() &&
            !world->GetPathName().starts_with(L"/Game/MadeInAbyss/Maps/Title/") &&
            !native_server_save.in_opening(true);
        // The controller can open the picker before the first possessed pawn tick.
        auto* pc = covering ? local_player_controller(game) : nullptr;
        const bool current = usable(pc) && pc->GetWorld() == world;
        const bool directing = covering && current && !native_server_save.loading() &&
            (stock_menu_flag(pc, L"bIsEventPlay") || stock_menu_flag(pc, L"bShowedMenu") ||
             (world == world_hint && stock_menu_flag(script_level.Get(), L"bIsPlayEvent")));
        if (directing) {
            auto expected = until;
            guest_cover_until.compare_exchange_strong(expected, 0);
        }
        const bool waiting = covering && !directing && !(current && stock_menu_flag(pc, L"bIsChgMapBusy"));
        if (usable(existing)) {
            if (waiting && existing->GetWorld() == world &&
                native_bool(existing, L"/Script/UMG.UserWidget:IsInViewport")) return;
            menu_ui::no_args(existing, L"/Script/UMG.Widget:RemoveFromParent");
            guest_cover = FWeakObjectPtr{};
        }
        if (!waiting || !usable(pc) || pc->GetWorld() != world) return;
        auto* shell = menu_ui::create_shell(pc);
        if (!shell) return;
        auto* tree = object_field(shell, L"WidgetTree");
        auto* panel = menu_ui::make_widget(tree, L"/Script/UMG.Overlay");
        auto* shade = menu_ui::make_widget(tree, L"/Script/UMG.Image");
        auto* label = menu_ui::make_widget(tree, L"/Script/UMG.TextBlock");
        if (!panel || !shade || !label) return;
        menu_ui::set_font(label, 20);
        const auto place = [&](UObject* child, std::uint8_t alignment) {
            auto* slot = menu_ui::add(panel, child);
            return menu_ui::set(slot, L"/Script/UMG.OverlaySlot:SetHorizontalAlignment", L"InHorizontalAlignment",
                                L"ByteProperty", alignment) &&
                   menu_ui::set(slot, L"/Script/UMG.OverlaySlot:SetVerticalAlignment", L"InVerticalAlignment",
                                L"ByteProperty", alignment);
        };
        if (!menu_ui::set(shade, L"/Script/UMG.Image:SetColorAndOpacity", L"InColorAndOpacity",
                          L"StructProperty", std::array<float,4>{0,0,0,1}) || !place(shade, 0)) return;
        // Only the passive flower animation. WBP_LoadingScreen itself owns the game's load callbacks.
        constexpr auto flowers = L"/Game/MadeInAbyss/UI/LoadingScreen/WBP_Loading.WBP_Loading_C";
        if (auto* indicator = menu_ui::create_shell(pc, flowers)) place(indicator, 0);
        if (menu_ui::set_text(label, L"/Script/UMG.TextBlock:SetText", L"InText", L"Joining server…") &&
            place(label, 2) && menu_ui::set_root(shell, panel) &&
            menu_ui::set(shell, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty", std::uint8_t{3}) &&
            menu_ui::set(shell, L"/Script/UMG.UserWidget:AddToViewport", L"ZOrder", L"IntProperty", std::int32_t{500}))
            guest_cover = shell;
    }

    /// Saves against the actual native world, including the Orth and title menus without a pawn.
    void pump_server_save() {
        auto* context = native_server_save.instance();
        if (!context) context = title_owner();
        if (!context) context = pawn_identity.Get();
        auto* world = context ? context->GetWorld() : nullptr;
        auto completed = native_server_save.update(world, log);
        const auto now = game_time_ms();
        if (checkpoint_retry_until.load()) retry_for_checkpoint(now);
        auto* schedule = native_server_save.active() && !native_server_save.loading() && session_running.load() &&
            !exit_deadline && world && world == world_hint && map && supported_level(level) ?
            &native_server_save.schedule(world) : nullptr;
        const bool entrance = schedule && native_server_save.entry_due(world, map, now);
        auto reason = SaveReason::none;
        if (!multiplayer_menu.visible() && !menu_toggle_until.load()) native_server_save.finish_name_edit();
        if (exit_deadline) {
            const auto result = finish_server_exit(world);
            if (result) {
                exit_deadline = 0;
                title_dispatched = false;
                const std::lock_guard lock(mailbox);
                server_save_results.push_back({ServerSaveOperation::return_title, exit_request, *result});
            }
        }
        std::optional<ServerSaveCommand> command;
        {
            std::unique_lock lock(mailbox);
            if (completed) server_save_results.push_back(*completed);
            if (exit_deadline || server_save_results.size() >= 8) return;
            if (server_save_commands.empty()) {
                if (!schedule || (reason = schedule->poll(now, entrance)) == SaveReason::none) return;
                command.emplace(ServerSaveCommand{ServerSaveOperation::persist});
            } else {
                if (server_save_commands.front().operation == ServerSaveOperation::launch) {
                    if (!usable(world)) return;
                    // Leave the request cancellable while the previous world drains.
                    const auto request = server_save_commands.front().request;
                    lock.unlock();
                    if (waiting_for_melee(world)) return;
                    lock.lock();
                    if (server_save_commands.empty() || server_save_commands.front().request != request ||
                        server_save_commands.front().operation != ServerSaveOperation::launch) return;
                }
                command = std::move(server_save_commands.front());
                server_save_commands.erase(server_save_commands.begin());
                if (command->automatic()) {
                    if (schedule && command->capture.map == map && native_server_save.current_visit(world, map, command->slot))
                        schedule->request(now, command->capture.serial);
                    return;
                }
            }
        }
        const auto operation = command->operation;
        const auto request = command->request;
        // Possession, health and travel can change between scheduling and this game-thread tick.
        if (command->automatic() && !server_snapshot_ready(world, now, false)) return;
        std::optional<bool> result;
        std::optional<PlayerSave> captured;
        try {
            switch (operation) {
            case ServerSaveOperation::launch: {
                auto* pawn = pawn_identity.Get();
                auto* controller = object_field(pawn, L"Controller");
                const bool playable = map && pawn && pawn->GetWorld() == world && controller &&
                                      object_field(controller, L"Pawn") == pawn && locally_controlled(controller);
                live_support.clear();
                companion_guards.clear();
                result = native_server_save.launch(world, std::move(*command), playable, log);
                if (!result && playable) {
                    // The stock travel Blueprint needs an unpaused tick to finish the fade.
                    menu_pause_suppressed = false;
                    if (stock_pause(world).value_or(false)) stock_pause(world, false);
                    const std::lock_guard lock(mailbox);
                    local.reset();
                }
                break;
            }
            case ServerSaveOperation::persist:
                if (request && command->capture.map) {
                    // A named slot or clean leave needs a same-frame native snapshot, even with
                    // input disabled by the menu. Never sample an incoming or unpossessed pawn.
                    result = false;
                    if (command->capture.map != map || !server_snapshot_ready(world, now, true)) break;
                    auto point = capture_recovery(static_cast<AActor*>(pawn_identity.Get()), map, level, campaign);
                    if (!point) break;
                    if (native_server_save.active()) {
                        if (command->slot.empty() || !native_server_save.current_visit(world, map, command->slot) ||
                            !native_server_save.persist(world,log,command->slot,nullptr,SaveReason::none,command->world_revision)) break;
                    } else if (!command->slot.empty()) break;
                    captured = PlayerSave{command->closing ? SaveReason::departure : SaveReason::manual,
                                          std::move(*point)};
                    result = true;
                    break;
                }
                result = !retry_snapshot() && native_server_save.persist(world, log, command->slot,
                    reason != SaveReason::none ? static_cast<AActor*>(pawn_identity.Get()) : nullptr, reason);
                if (*result && log && reason != SaveReason::none)
                    log(reason == SaveReason::arrival ? "Saved the multiplayer character after map entry." :
                        reason == SaveReason::teleport ? "Saved this player after teleport." :
                        reason == SaveReason::party ? "Saved this player for the party balloon." :
                                                     "Saved the multiplayer character after Mail Balloon use.");
                break;
            case ServerSaveOperation::duplicate:
                result = !native_server_save.defeated(world) && !retry_snapshot() && native_server_save.duplicate(world, *command, log);
                break;
            case ServerSaveOperation::return_title:
                save_on_close = command->closing;
                exit_request = request;
                exit_deadline = game_time_ms() + 45000;
                break;
            }
        } catch (...) {
            // Resolve the request so a failed engine call cannot strand all future saves.
            result = false;
        }
        if (result) {
            if (!*result) report("Could not complete the dedicated multiplayer save operation.");
            const std::lock_guard lock(mailbox);
            server_save_results.push_back({operation, request, *result, native_server_save.routes(), std::move(captured)});
        }
    }

    /// Restores the prior single-player title flags before the native title widget reads them.
    void before_stock_title(UObject* receiver, UFunction* event) {
        static const FName construct(L"Construct", FNAME_Add);
        static const FName title(L"WBP_TitleLayout_C", FNAME_Add);
        if (!native_server_save.active() || !event || event->GetNamePrivate() != construct ||
            !receiver || !receiver->GetClassPrivate() || receiver->GetClassPrivate()->GetNamePrivate() != title) return;
        if (auto result = native_server_save.update(receiver->GetWorld(), log)) {
            const std::lock_guard lock(mailbox);
            server_save_results.push_back(*result);
        }
    }

    /// Samples native checkpoint values off the movement path.
    void sample_checkpoint_details(AActor* actor, ULONGLONG now) {
        PlayerCheckpoint samples;
        if (now >= next_stock_sample && !loot_hand.active()) {
            next_stock_sample = now + 1250;
            samples.stock = capture_player_stock(actor);
            if (samples.stock && valid_player_details(samples) && !same_stock_checkpoint(samples.stock, sampled_stock)) {
                if (!sampled_stock && log) log("Captured native player inventory and profile for checkpoints.");
                sampled_stock = std::move(samples.stock);
            }
        }
        if (now >= next_live_sample) {
            next_live_sample = now + 200;
            samples.stock.reset();
            samples.live = capture_player_live(actor, &sampled_raid_traversal);
            if (samples.live && valid_player_details(samples)) sampled_live = samples.live;
        }
    }

    void release_script_hooks() {
        const auto detach = [](UFunction* call, CallbackId& id) {
            if (id != InvalidCallbackId) call->UnregisterHook(std::exchange(id, InvalidCallbackId));
        };
        for (auto& hook : emitter_hooks) detach(hook.call, hook.id);
        detach(significance_query, significance_hook);
        detach(rope_save_query, rope_save_hook);
        detach(nearby_query, nearby_hook);
        detach(crouch_distance_query, crouch_distance_hook);
        detach(territory_query, territory_hook);
    }

    // Both unload paths run here on the game thread. A stopped bridge can outlive
    // the mod while the last stock melee timer or AI target still owns a pawn.
    bool finish_shutdown() {
        const auto now = game_time_ms();
        if (now < next_cleanup) return false;
        if (!next_cleanup) {
            release_challenge_aim();
            release_script_hooks();
            discard_guest_spawn_notices();
            // Travel drops the editor and wheel without taking input from the next
            // screen. On unload return input before clear_world forgets their owners.
            chat.reset();
            fight_alert.reset();
            emotes.clear(true);
            guest_cover_until.store(0);
            update_guest_cover();
            stock_load.update(false);
            title_multiplayer.clear();
            title_multiplayer_ready.store(false);
            auto* world = world_identity.Get();
            if (world_hint && (world != world_hint || !usable(world))) {
                // This world was destroyed between stop() and the deferred callback.
                multiplayer_menu.close_external(true);
                pause_multiplayer.clear();
                settings_tab.clear();
                ozen_party.clear();
                return true;
            }
            sync_stock_menu_pause(static_cast<AActor*>(pawn_identity.Get()));
            clear_world();
        } else {
            if (!usable(world_identity.Get())) return true;
            guest_targets.clear();
            if (live_support.active()) live_support.clear();
            if (companion_guards.borrowed_mask()) companion_guards.clear();
        }
        if (!guest_targets.retirement_pending() && !live_support.active() && !companion_guards.borrowed_mask())
            return true;
        next_cleanup = now + 200;
        return false;
    }

    bool try_finish_shutdown() {
        try { return finish_shutdown(); }
        catch (...) {
            report("Could not finish game-thread cleanup. Retrying on the next tick.");
            return false;
        }
    }

    void shutdown_tick(auto& hook) {
        if (!cleanup_queued.load() || game_thread.load() != GetCurrentThreadId() || busy.test_and_set()) return;
        if (try_finish_shutdown()) {
            cleanup_queued.store(false);
            hook.RemoveSelf(); // UnregisterCallback would wait for this very invocation.
        }
        busy.clear();
    }

    /// Handles one proven local player tick. All gameplay calls stay on this thread.
    void tick(AActor* actor, DWORD thread) {
        if (!active.load()) return;
        const auto now = game_time_ms();
        if (pawn_hint && pawn_hint != actor) {
            if (now - last_frame < PawnTickGap) {
                return;
            }
            recheck_tracked_pawn(now);
        }
        if (!player_class && now >= next_class_lookup) {
            next_class_lookup = now + 500;
            player_class = static_cast<UClass*>(find(PlayerClass));
        }
        if (!player_class || !usable(actor) || !actor->IsA(player_class)) {
            return;
        }
        auto* controller = object_field(actor, L"Controller");
        auto* world = actor->GetWorld();
        if (!usable(world) || !controller || object_field(controller, L"Pawn") != actor ||
            !locally_controlled(controller)) {
            if (actor == pawn_hint) {
                clear_world(retry_snapshot());
            }
            return;
        }
        /// A possessed local gameplay pawn ticks on Unreal's game thread.
        if (!bind_game_thread(thread)) {
            return;
        }
        prepare_spawn_gate();
        if (actor != pawn_hint || world != world_hint) {
            clear_world(retry_snapshot());
            pawn_hint = actor;
            pawn_identity = actor;
            world_hint = world;
            world_identity = world;
            map = map_identity(world, actor, level, enemy_mirror.sdk_map, log);
            campaign = map ? player_campaign(world) : Campaign::unknown;
            possessed_at = now;
            contact_after = now + RestorePawnReady;
            const std::lock_guard<std::mutex> lock(mailbox);
            enemy_spawn_map = map;
            apply_spawn_role_locked();
        }
        last_frame = now;
        const auto death = retry_snapshot();
        if (death && loot_movement.active()) cancel_loot_action();
        if (death && live_support.active()) live_support.clear();
        const bool retry_pawn = death && !death->pawn.matches(actor);
        if (death && (!map || !supported_level(level) ||
            (retry_pawn && map == death->map && campaign == death->campaign && now - possessed_at < RestorePawnReady))) {
            return; // Ignore stock game-over pawns and wait for the replacement's world to initialize.
        }
        const bool same_retry = death && map == death->map && campaign == death->campaign;
        if (same_retry && (now - death->observed_at < RestorePawnReady || !PeerHealthHud::living(actor))) return;
        const auto shared_menu_world = session_running.load();
        guest_feedback.tick(now, !shared_menu_world || death.has_value());
        if (shared_menu_world && !death) settle_rope_camera(actor,controller,now);
        else rope_view = {};
        if (map && shared_menu_world && !death) sync_map_stamps(actor, controller, world, now);
        if (menu_session_running != shared_menu_world) {
            menu_session_running = shared_menu_world;
            if (!shared_menu_world) clear_local_presentation();
            sync_stock_menu_pause(actor);
        }
        if (map && !death && !settings_tab.selected() && !pause_overlay) tick_multiplayer_menu(controller);
        const bool scripted = map && shared_menu_world && scripted_placement(world, controller, now);
        hide_party_hud(scripted || stock_hud_hidden || native_server_save.balloon_hud_hidden(actor));
        if (scripted) {
            if (now >= contact_after) suspend_party_contact(now);
            contact_after = now + RestorePawnReady;
        }
        // DeepEvent19 restores HP before the defeat movie. Wait for player control, even on the same pawn.
        if (death && (waiting_for_player_load(world) || scripted ||
                      stock_menu_flag(actor, L"bIsDisabled") || stock_menu_flag(controller, L"bIsChgMapBusy"))) return;
        bool local_warp{};
        if (!map || restore_player(actor, controller, world, now, scripted, local_warp)) {
            cancel_loot_action();
            // Join Fight and same-map teleports only move the local pawn.
            // Releasing the parked actors here wakes a duplicate and destroys
            // the visitor's boss visual on the following frame.
            if (local_warp && shared_menu_world && applied_enemy_authority.map == map) return;
            ozen_party.clear();
            visitor_field.clear();
            live_support.clear();
            if (carrying_bird || !bird_pursuits.empty()) { clear_bird_pursuits(); next_enemy_capture = 0; }
            guest_spawn_authority.clear();
            guest_enemy_view.clear();
            return;
        }
        if (death && now < contact_after) return; // Retry uses the same wall checks before resuming party contact.
        if (heal_map_.load() && heal_map_.exchange(0) == map && session_running.load()) {
            heal_living_player(actor, log);
            next_health_sample = next_live_sample = 0;
        }
        Pose pose = actor_pose(actor);
        std::array<float, 3> velocity{};
        if (components(actor, L"/Script/Engine.Actor:GetVelocity", velocity)) {
            pose.velocity = {velocity[0], velocity[1], velocity[2]};
        }
        if (!finite(pose)) {
            live_support.clear();
            cancel_loot_action();
            guest_spawn_authority.clear();
            guest_enemy_view.clear();
            return;
        }
        if (shared_menu_world && !scripted && now >= contact_after &&
            native_server_save.observe_entry(world, map, level, campaign, same_retry)) {
            // Hosted saves can load directly through the game without a network restore.
            if (!supported_position(actor, pose) &&
                native_bool(object_field(actor, L"CharacterMovement"), L"/Script/Engine.NavMovementComponent:IsFalling") &&
                checkpoint_player_tag(actor,L"State.Climbing") != true && !loot_native.gripped_rope(actor)) {
                const auto safe = native_server_save.recovery_point(map, level, campaign);
                if (safe && supported_checkpoint(actor, *safe)) {
                    const auto& at = safe->pose;
                    if (actor->K2_TeleportTo({at.x, at.y, at.z}, {0.0, at.yaw, 0.0})) {
                        pose = actor_pose(actor);
                        menu_ui::set(actor, L"/Script/MadeInAbyss.MIAPlayerBase:ASResetLocationInfo", L"Location",
                                     L"StructProperty", std::array<float, 3>{pose.x, pose.y, pose.z});
                        if (log) log("Airborne server load. Returned to grounded recovery point.");
                    }
                }
            }
            if (!recover_blue_poison(actor, false) && log) log("Could not verify blue poison removal on server load.");
            next_effect_sample = next_live_sample = 0;
            sampled_live.reset();
        }
        if (death && (retry_pawn || same_retry) && !death->health_restored && death->campaign == campaign &&
            shared_menu_world && PeerHealthHud::living(actor)) {
            // Hold publication briefly if the replacement's native status component is still initializing.
            if (!restore_respawn_health(actor, *death, now - possessed_at < 1000)) return;
            pose = actor_pose(actor); // Publish the actual recovery location on the first living frame.
        }
        const auto health = local_health(actor, now); // Session health changes travel reliably.
        // Some scripted deaths skip the player's Blueprint notifications. Require both
        // native signals before yielding a live map, never just a missing health sample.
        if (!death && shared_menu_world && health && health->current <= 0.0f && PeerHealthHud::dead(actor) == true) {
            hold_player_death(actor);
            return;
        }
        if (same_retry && (!health || health->current <= 0.0f)) {
            return; // The stock retry still owns this pawn until its living health is available.
        }
        LocalPlayer current{map, pose, level, campaign};
        current.health = health;
        // Publish a downed human as unavailable for attacks and saves.
        // The native host pawn remains alive to run the encounter.
        if (ozen_party.down() && current.health) current.health->current = 0;
        current.vitals = sampled_vitals;
        // Opening sequences and departing pawns never publish appearance or checkpoints.
        const bool publish = !scripted && !native_server_save.loading();
        if (shared_menu_world) current.action_animation = local_action_animation(actor, now);
        if (shared_menu_world && publish) {
            if (auto* manager = object_field(native_server_save.instance(), L"SpawnManager"))
                current.raid_clock = animation_field<float>({manager->GetClassPrivate(), manager},
                    L"MapStayTime", L"FloatProperty").value_or(-1.f);
            current.appearance_assets = local_appearance(actor, pose, now);
            if (player_throws.pending_shot()) next_held_sample = 0;
            current.held_item = local_held_item(actor, now);
            current.effects = local_effects(actor, now);
            sample_locomotion(actor, current, now);
            // A room choice can remain open after the initial sequence stops owning the pawn.
            if (stock_menu_flag(controller, L"bIsChgMapBusy")) settle_locomotion(current);
        }
        if (shared_menu_world) {
            current.companions = companion_capture.sample(actor, now, live_support.suspended);
            live_support.present(current.companions);
        }
        const auto attack = current.action_animation ? current.action_animation->instance : 0;
        const auto attack_mask = current.action_animation ? melee_group_mask(current.action_animation->asset) : std::uint8_t{};
        const std::string_view clip=current.action_animation ? std::string_view(current.action_animation->asset) : std::string_view{};
        const auto release=clip.substr(0,clip.find('.'));
        const bool pick_release=release==PickChargeRelease;
        const bool charged_release=pick_release || release==BladeChargeRelease;
        check_party_lives(current.companions, now);
        if (shared_menu_world && publish && health && health->current > 0.0f) sample_checkpoint_details(actor, now);
        current.stock = sampled_stock;
        current.live = sampled_live;
        current.raid_traversal = publish && health && health->current > 0.f && sampled_raid_traversal;
        const bool traversal_attack = current.raid_traversal && current.action_animation &&
            (traversal_melee_clip(current.action_animation->asset, true) ||
             traversal_melee_clip(current.action_animation->asset, false));
        const bool refresh_health_hud = !party_hud_hidden && now >= next_health_hud;
        std::vector<RemotePlayer> remotes, dead_parties;
        std::vector<SupportMessage> support;
        std::vector<GuestSpawnRequest> spawn_requests;
        std::vector<StockProjectileEvent> remote_projectiles;
        shot_contact.reset(); // A point/any-damage pair cannot span game ticks.
        std::vector<SharedHitEffect> remote_hits;
        std::vector<SilkfangTrap> remote_silkfang_traps;
        std::vector<StockProjectileEvent> stock_projectiles;
        std::vector<QueuedCue> effects;
        std::vector<PeerHealth> party_health; // Copied only when the HUD is due for an update.
        std::optional<EnemyView> enemies_sample; // Read the native world outside the mailbox lock.
        EnemyAuthority authority; // Copy the complete lease before touching native actors.
        bool lobby_host{};
        std::optional<EnemyView> restore_seed;
        RopeSeed rope_seed;
        float raid_time{};
        std::vector<BirdBody> bodies;
        PeerId local_peer{};
        std::optional<BirdShot> shot;
        {
            const std::lock_guard<std::mutex> lock(mailbox);
            remotes = desired;
            dead_parties = guardian_parties;
            support.swap(incoming_support);
            effects.swap(incoming_cues);
            bodies = desired_bodies;
            lobby_host = spawn_role == SpawnRole::host;
            if (desired_enemy_authority.map == map) {
                authority = desired_enemy_authority;
                if (authority.capture) {
                    restore_seed = std::exchange(pending_enemy_restore, std::nullopt);
                    rope_seed = std::exchange(pending_rope_seed, {});
                    raid_time = local_raid_time;
                }
            }
            local_peer = pvp_local_id;
            shot = std::exchange(accepted_bird_shot, std::nullopt);
            spawn_requests.swap(pending_spawn_requests);
            if (authority.remote && authority.remote == enemy_host && enemy_authority_map == map &&
                std::any_of(remotes.begin(), remotes.end(), [&](const auto& peer) {
                    return peer.peer == enemy_host && peer.map == map && peer.appearance == incoming_projectile_appearance;
                })) {
                remote_projectiles.swap(incoming_projectiles);
                remote_hits.swap(observed_hits);
                remote_silkfang_traps.swap(incoming_silkfang_traps);
            }
        }
        const bool delegated = authority.generation != 0;
        if (lobby_host && delegated && authority.remote && !authority.capture && campaign == Campaign::deep &&
            !scripted && publish && now >= next_enemy_capture) {
            next_enemy_capture = now + 200;
            current.host_fight = GuestEnemyView::active_challenge(world, level);
        }
        if (authority != applied_enemy_authority || rope_seed.map)
            loot_native.handoff_ropes(world, map, rope_seed);
        if (authority != applied_enemy_authority) {
            combat_targets.clear();
            encounter_effects.clear();
            live_support.clear();
            player_zero_targets.clear();
            guest_targets.clear();
            pending_proxy_hits.clear();
            pending_cues.clear();
            projectile_capture.clear();
            projectile_display.clear();
            silkfang_trap.clear();
            cancel_loot_action();
            stock_loot_request = 0;
            loot_native.clear_board_contacts();
            clear_bird_pursuits();
            // Return the owner's spawner ticks before a viewer records their original state.
            if (applied_enemy_authority.capture) guest_spawn_authority.clear();
            // Changing from one remote owner to another must not wake local duplicate spawners.
            if (!authority.remote || !applied_enemy_authority.remote || applied_enemy_authority.map != map)
                guest_enemy_view.clear();
            if (applied_enemy_authority.capture && applied_enemy_authority.map == map && authority.remote)
                enemy_mirror.transfer_meshes(guest_enemy_view, world, map, now);
            enemy_mirror.clear(false, applied_enemy_authority.map == map && (authority.remote || restore_seed.has_value()));
            native_enemy_receipts.clear();
            shot_contact.reset();
            landings.clear();
            refill_guest_targets.clear();
            last_contact_attack = 0;
            melee_contacts = {};
            next_melee_contact = 0;
            applied_enemy_authority = authority;
            next_enemy_capture = 0;
            if (log && delegated) {
                log(authority.capture ? "This guest owns stock enemy simulation for the current map." :
                                        "The current map mirrors a guest's stock enemy simulation.");
            }
        }
        if (restore_seed) {
            enemy_mirror.import_retry(*restore_seed);
            next_enemy_capture = 0;
            if (log) log("Restoring the previous map owner's enemies from their stock placements.");
        }
        // Give the imported roster first claim on queued stock enemies before ordinary proximity requests.
        if (authority.capture && guest_triggers_host_spawns.load() && !restore_seed) {
            if (guest_spawn_authority.update(actor, world, map, remotes, now, spawn_requests, guest_targets, log)) {
                next_enemy_capture = 0;
                if (log) log("Guest activity triggered a real queued host spawn.");
            }
        } else if (!restore_seed) {
            guest_spawn_authority.clear();
        }
        const bool hosting = authority.capture && enemy_capture.load();
        const PartyCamera camera(actor, pose, !remotes.empty() || !dead_parties.empty());
        if (publish && !remotes.empty()) {
            if (now >= next_head_sample) {
                next_head_sample = now + 40;
                sampled_head = capture_head(actor);
                sampled_lamp = capture_headlamp(actor, pose);
            }
            current.head = sampled_head;
            current.lamp = sampled_lamp;
        }
        if (camera.available && publish && !remotes.empty()) {
            const float x = camera.eye[0] - pose.x, y = camera.eye[1] - pose.y, z = camera.eye[2] - pose.z;
            if (x*x + y*y + z*z <= 590.f * 590.f) {
                const auto pack = [](float axis) { return static_cast<std::int8_t>(std::lround(axis / 5.f)); };
                current.camera_offset = {pack(x), pack(y), pack(z)};
            }
        }
        ReplicaBudget budget;
        update_guest_combat(actor, world, remotes, now, hosting, budget);
        if (hosting) {
            const auto record = [&](const auto& event) {
                if (stock_projectiles.size() < MaxStockProjectiles * 2) stock_projectiles.push_back({map, event});
            };
            projectile_capture.tick(world, now, record, record);
        } else {
            projectile_capture.clear();
        }
        enemy_mirror.update_bird_poses(authority.capture ? world : nullptr, now);
        const bool scan_enemies = authority.capture && now >= next_enemy_capture;
        if (scan_enemies) {
            next_enemy_capture = now + 200;
            if (publish && game_thread.load() == GetCurrentThreadId() && guest_combat_world(actor,world))
                rope_raids.update(actor,world,current,local_peer,raid_time,remotes,guest_targets,
                                  enemy_mirror.retry_records(),enemy_mirror.roster().enemies.size() >= MaxSharedEnemies,now,log);
            enemies_sample = enemy_mirror.capture(actor, world, map, pose, remotes, now, delegated, log);
            if (hosting && !remotes.empty() && enemy_mirror.roster().map == map)
                combat_targets.update(actor, world, map, guest_targets, enemy_mirror);
            else combat_targets.clear();
        } else if (authority.capture && !remotes.empty()) {
            // A solo map still sends the latest census for arrivals without sampling every motion tick.
            enemies_sample = enemy_mirror.refresh(world, now);
        }
        if (authority.capture) update_owner_bird(actor, world, local_peer, remotes, current.companions, bodies, shot, now,
                                                 enemies_sample, pose.velocity);
        std::shared_ptr<const EnemyView> remote_enemies;
        std::shared_ptr<const LootView> corpse_view; // The same authoritative loot view controls retained death visuals.
        std::vector<EnemyDamage> damage_for_guest;
        std::vector<EnemyHitConfirmation> hit_confirmations;
        PeerId host{};
        {
            std::lock_guard<std::mutex> lock(mailbox);
            if (restore_request) {
                return;
            }
            // Do not publish the departing pawn as the character in the new server.
            if (publish && !native_server_save.loading()) {
                local = std::move(current);
                local_at = now;
                if (death) {
                    native_server_save.block_defeat(nullptr);
                    player_death.reset(); // Publish the new pose and end the death hold together.
                    if (log) log(same_retry && death->owner_enemies ? "Map owner respawned on the retained enemy map." :
                                             "The gameplay pawn returned after the stock death sequence.");
                }
            } else if (local) {
                settle_locomotion(*local);
            }
            if (authority != desired_enemy_authority) return; // The owner changed during the native census.
            if (enemies_sample) {
                local_enemy_view = std::make_shared<EnemyView>(std::move(*enemies_sample));
            }
            for (const auto& event : stock_projectiles) {
                if (outgoing_projectiles.size() >= MaxStockProjectiles * 2) break;
                outgoing_projectiles.push_back(event);
            }
            if (authority.remote && authority.remote == enemy_host && enemy_authority_map == map &&
                std::ranges::any_of(remotes, [&](const RemotePlayer& peer) {
                    return peer.peer == enemy_host && peer.map == map && peer.appearance == incoming_projectile_appearance;
                })) {
                host = enemy_host;
            }
            if (incoming_damage_map == map && host) {
                damage_for_guest.swap(incoming_enemy_damage);
            }
            if (incoming_hit_confirmation_map == map && host) hit_confirmations.swap(incoming_hit_confirmations);
            if (authority.remote && desired_enemies && desired_enemies->map == map) {
                remote_enemies = desired_enemies;
            }
            corpse_view = desired_loot;
            if (refresh_health_hud) {
                party_health = desired_health;
            }
        }
        // Publish the current weapon before the flight can reach the network pump.
        if (shared_menu_world) player_throws.update(actor, map, remotes, now, log, budget, hosting);
        static const EnemyView empty_enemies;
        const auto& enemies = remote_enemies ? *remote_enemies : empty_enemies;
        if (level == 8 || level == 20) {
            const auto& encounter = authority.capture ? enemy_mirror.roster() : enemies;
            splitjaw_music.update(world, script_level.Get(), level, shared_menu_world ? encounter : empty_enemies,
                                  scripted || native_server_save.loading(), now);
        }
        if (refresh_health_hud) {
            next_health_hud = now + 100;
            name_roster = std::move(party_health);
        }
        const bool party_contact = shared_menu_world && !remotes.empty() && now >= contact_after &&
                                   actor->GetActorEnableCollision() && !stock_menu_flag(actor, L"bIsDisabled");
        present(actor, world, pose, remotes, now, party_contact, budget, camera);
        loot_native.show_rope_grips(actor, world, remotes, proxies, now);
        if (!party_hud_hidden) update_player_map(actor, pose, remotes, now);
        const bool bound = live_support.active();
        const bool can_borrow = !support.empty() || bound || (host &&
            std::ranges::any_of(companion_capture.roster(), [](const auto& ally) { return ally.instance && ally.capsule; }));
        // ASResetLocationInfo suspends player blockers while the pawn settles.
        // Keep an existing supporter and its montage on this same visit. Wait
        // for contact to resume before adding a new seat or solid display.
        if (can_borrow && (party_contact || (bound && shared_menu_world && !scripted && !remotes.empty())) &&
            publish && local_peer && !death && !delegated && !pvp_rule.load() &&
            (hosting || host) && !carrying_bird && guest_combat_world(actor, world)) {
            live_support.update(actor, world, map, local_peer, host, hosting, party_contact, guest_targets, companion_capture, remotes,
                support, now, budget, log, camera, [&](const SupportMessage& note) {
                    const std::lock_guard lock(mailbox);
                    if (authority == desired_enemy_authority && outgoing_support.size() < MaxStockCompanions * 2)
                        outgoing_support.push_back(note);
                });
            if (hosting && authority.capture && !authority.remote && live_support.active()) {
                if (scan_enemies) live_support.refresh_targets(actor, world, map, guest_targets, enemy_mirror, true);
                check_support_after_ai = true;
            }
        } else if (bound) live_support.clear();
        companion_display.show(actor, world, map, pose, remotes, now, log, party_contact, budget, camera);
        companion_guards.update(actor, world, map, dead_parties, remotes, now, authority.capture, log, budget, enemy_mirror, camera);
        // Admission creates a stock row synchronously. Mask it before this
        // frame is drawn, even between the slower peer-health samples.
        if (!party_hud_hidden)
            health_hud.sync(actor, name_roster, now, live_support.borrowed_mask() | companion_guards.borrowed_mask());
        if (authority.capture && !dead_parties.empty()) {
            const std::lock_guard lock(mailbox);
            guardian_updates = std::move(dead_parties);
        }
        update_pvp(actor, world, remotes, attack, now);
        if (shared_menu_world) native_party.update(actor, camera, pose, now, map && !scripted);
        else native_party.clear();
        if (shared_menu_world && festive_enabled.load())
            hats.update(actor, local_peer, proxies, {&companion_display, &companion_guards.display(), &live_support.display()}, now, log);
        else hats.clear();
        player_reflections.update(actor, world, proxies, companion_display, now);
        auto bound_challenge = guest_enemy_view.bind_challenge(actor, world,
            host && !delegated && campaign == Campaign::deep && enemies.map == map ? enemies : empty_enemies, now, log);
        if (!authority.capture || !enemy_mirror.show_pending_retry(world, map, now, log, budget)) {
            enemy_mirror.show(world, map, enemies, corpse_view.get(), now, delegated, log, budget,
                              bound_challenge, false, &guest_enemy_view);
            if (authority.remote) {
                enemy_mirror.reconcile_swimmers(actor, world, enemies, now);
                enemy_mirror.movement_contacts(actor, pose, party_contact && !scripted && !death && !party_hud_hidden,
                                               now, budget);
            }
            if (bound_challenge && !enemy_mirror.visual_enemy(bound_challenge, world)) {
                guest_enemy_view.challenge_display_unavailable(now);
                bound_challenge = 0;
            }
        }
        guest_enemy_view.finish_transfers(enemies, now, [&](std::uint32_t id) {
            return enemy_mirror.visual_enemy(id, world) != nullptr;
        });
        const bool visiting_ozen = level == DeepOzen.level && guest_enemy_view.visiting(bound_challenge) &&
            std::ranges::any_of(enemies.enemies, [bound_challenge](const EnemyVisual& row) {
                return row.id == bound_challenge && row.mesh == DeepOzenMesh && row.health.current > 0.f;
            });
        visitor_field.update(world, visiting_ozen ? bound_challenge : 0, pose, now, log);
        if (level == DeepOzen.level && campaign == Campaign::deep && shared_menu_world && !delegated && !death &&
            ((lobby_host && authority.capture) || (!lobby_host && authority.remote))) {
            ozen_party.update(actor, world, map, lobby_host, lobby_host ? enemy_mirror.roster() : enemies,
                              bound_challenge, enemy_mirror, guest_targets, remotes, scripted, now, log);
        } else ozen_party.clear();
        if (!party_hud_hidden) enemy_mirror.update_labels(controller, now, actor, pose);
        if (authority.remote) update_viewer_bird(actor, world, local_peer, enemies, now);
        if (!bodies.empty() || !fallen_allies.empty()) sync_fallen_bodies(world, bodies);
        const auto host_player = std::find_if(remotes.begin(), remotes.end(),
            [host, this](const RemotePlayer& peer) { return host && peer.peer == host && peer.map == map; });
        const bool shared_world = host_player != remotes.end();
        silkfang_trap.update_guest(actor, shared_world, now);
        if (shared_world) {
            for (const auto& trap : remote_silkfang_traps) {
                if (trap.map == map && (!trap.duration_ms || guest_combat_world(actor, world)) &&
                    silkfang_trap.apply(actor, trap, now) && log) log("Guest applied a native Silkfang web bind.");
            }
        }
        projectile_display.update(actor, map, shared_world ? host : 0, shared_world ? host_player->appearance : 0,
                                  remote_projectiles, now, log);
        update_shared_loot(actor, world, pose, remotes, now, hosting, budget);
        if (shared_menu_world) {
            const auto emit = [&](const SceneCue& cue) {
                const std::lock_guard lock(mailbox);
                if (authority == desired_enemy_authority && outgoing_cues.size() < MaxSceneCues) outgoing_cues.push_back(cue);
            };
            encounter_effects.update(world, map, hosting, now, enemy_mirror, emit);
            if (!scripted && !death && map && (hosting || shared_world))
                bamboo_traps.update(actor,world,map,authority.remote,authority.generation,remotes,now,emit);
            else bamboo_traps.clear();
            loot_native.update_impacts(world, map, now, emit);
            for (const auto& event : effects) {
                if (event.cue.map == map && event.cue.generation == authority.generation && pending_cues.size() < MaxSceneCues)
                    pending_cues.push_back(event);
            }
            std::erase_if(pending_cues, [&](const QueuedCue& queued) {
                const auto& cue = queued.cue;
                if (now >= queued.expires || cue.map != map || cue.generation != authority.generation || scripted ||
                    !std::ranges::any_of(remotes, [&](const auto& peer) {
                        return peer.peer == cue.peer && peer.appearance == cue.appearance && peer.map == cue.map;
                    })) return true;
                if (cue.kind != SceneCueKind::mine && (authority.capture || authority.remote != cue.peer)) return true;
                if (cue.kind == SceneCueKind::bamboo) return bamboo_traps.receive(cue,world);
                if (!budget.take(ReplicaBudget::pickup)) return false;
                if (cue.kind == SceneCueKind::mine) return loot_native.show_mining(cue, world, now);
                if (cue.kind == SceneCueKind::enemy_burst) {
                    auto* replica = enemy_mirror.visual_enemy(cue.enemy, world);
                    if (!replica) return false; // Keep the existing short queue deadline while the body loads.
                    return EncounterEffects::show_burst(replica, cue) != EncounterEffects::BurstResult::waiting;
                } else encounter_effects.show(actor, cue, now);
                return true;
            });
        }
        if (shared_world) {
            const auto presentation = [&](std::uint32_t id) -> const EnemyPresentation* {
                const auto row = std::ranges::find(enemies.enemies, id, &EnemyVisual::id);
                return row == enemies.enemies.end() ? nullptr : row->presentation.get();
            };
            for (const auto& effect : remote_hits) {
                if (effect.map != map) continue;
                const auto* assets = presentation(effect.enemy);
                play_stock_impact(actor, effect, assets ? std::string_view(assets->blood) : std::string_view{});
                auto* enemy = enemy_mirror.visual_enemy(effect.enemy, world);
                if (enemy) play_stock_contact(enemy, enemy_stock_impact(assets, effect.cue));
            }
            for (const auto& impact : hit_confirmations) {
                auto pending = std::span(contacted_enemies).first(contacted_count);
                auto it = std::ranges::find(pending,impact.hit.enemy,&SwingContact::enemy);
                const bool same = it!=pending.end() && attack==impact.hit.attack && last_contact_attack==attack;
                if (impact.scene_miss) {
                    if (same) {
                        // A second contact can precede the owner's reply. Use
                        // it once, or leave the active notify free to sample.
                        if (const auto next=it->resolve(attack,pose,now)) {
                            const std::lock_guard lock(mailbox);
                            if (authority==desired_enemy_authority && local_hits.size()<MaxPendingEnemyHits) {
                                local_hits.push_back(*next);
                                it->sent=0;
                                continue;
                            }
                        }
                        *it=contacted_enemies[--contacted_count];
                        for (auto& cached : melee_contacts)
                            if (cached.hit.attack==attack && cached.hit.enemy==impact.hit.enemy) cached.expires=0;
                    }
                    continue;
                }
                if (same) it->sent=0;
                if (!party_hud_hidden) enemy_mirror.reveal_hit(impact.hit.enemy, now);
                auto* enemy = enemy_mirror.visual_enemy(impact.hit.enemy, world);
                const auto* assets = presentation(impact.hit.enemy);
                if (play_stock_contact(enemy ? enemy : actor, enemy_stock_impact(assets, impact.cue)) && log) {
                    log("Guest played a stock melee impact after confirmed enemy HP loss.");
                }
                const auto contact = std::find_if(melee_contacts.begin(), melee_contacts.end(), [&](const auto& guess) {
                    return guess.expires > now && guess.hit.attack == impact.hit.attack && guess.hit.enemy == impact.hit.enemy;
                });
                if (contact != melee_contacts.end() || impact.contact) {
                    const auto& point = impact.contact ? impact.contact->point : contact->point;
                    const auto& rotation = impact.contact ? impact.contact->rotation : contact->blood_rotation;
                    const SharedHitEffect effect{map, impact.hit.enemy, point, rotation, 0, impact.blood, impact.spark};
                    if (play_stock_impact(actor, effect, assets ? std::string_view(assets->blood) : std::string_view{}) && log) {
                        log("Guest played stock melee impact particles at confirmed contact.");
                    }
                    if (contact != melee_contacts.end()) {
                        if (!party_hud_hidden && impact.contact)
                            guest_feedback.show(actor, *contact, action_capture, impact.contact->survived, now);
                        contact->expires = 0;
                    }
                }
            }
            constexpr auto health_path = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
            for (const auto& damage : damage_for_guest) {
                if (story_fight(damage.stock_enemy_id) && damage.enemy != bound_challenge) continue;
                const auto before = native_float(actor, health_path);
                if (!before || *before <= 0.0f) break;
                if (damage.stock_enemy_id) {
                    relayed_death_pawn_ = actor; // The stock death callback may run inside ApplyDamage.
                    relayed_death_enemy_ = damage.stock_enemy_id;
                }
                auto impact = damage.impact;
                if (impact.attack) {
                    const auto row = std::ranges::find(enemies.enemies, damage.enemy, &EnemyVisual::id);
                    if (row != enemies.enemies.end() && enemies.map == map &&
                        (!row->presentation || !row->presentation->gauge_id || row->presentation->gauge_id == damage.stock_enemy_id)) {
                        auto* resident = guest_enemy_view.damage_source(world, *row, damage.stock_enemy_id, impact.monster);
                        impact.kind = guest_damage_kind(actor, resident, impact, authority.generation != 0);
                    }
                    impact.attack = 0;
                    impact.monster = 0;
                }
                const bool applied = apply_shared_enemy_damage(actor, enemy_mirror.visual_enemy(damage.enemy, world),
                                                              damage.amount, impact);
                const auto after = native_float(actor, health_path);
                if (!applied || !after || *after > 0.0f) {
                    relayed_death_pawn_ = FWeakObjectPtr{};
                    relayed_death_enemy_ = 0;
                }
                if (applied) {
                    next_health_sample = 0;
                    if (log && after) {
                        char line[115]; // Actual HP may differ from the stock proxy's loss.
                        std::snprintf(line, sizeof(line), "Guest native HP %.2f -> %.2f from a confirmed host enemy hit.",
                                      *before, *after);
                        log(line);
                    }
                }
            }
        }
        const auto previous_local_enemies = guest_enemy_view.count();
        const auto previous_spawners = guest_enemy_view.spawner_count();
        guest_enemy_view.update(actor, world, shared_world || static_cast<bool>(authority.remote),
                                guest_reports_stock_spawns.load(), now);
        if (publish && party_contact && shared_world && host && authority.remote == host && !authority.capture)
            companion_capture.release_parked_targets(actor, world, guest_enemy_view, now);
        if (shared_world && guest_reports_stock_spawns.load()) {
            collect_guest_spawn_notices(pose, [&](const NativeGuestSpawnNotice& notice) {
                if (notice.level != level) return false;
                const std::lock_guard<std::mutex> lock(mailbox);
                if (authority != desired_enemy_authority || local_spawn_notices.size() >= MaxPendingSpawnRequests) return false;
                if (std::none_of(local_spawn_notices.begin(), local_spawn_notices.end(), [&](const SpawnNotice& row) {
                    return row.map == map && row.placement == notice.spawner;
                })) local_spawn_notices.push_back({map, notice.spawner, 0, now + 1500});
                return true;
            });
        }
        if (log && guest_enemy_view.spawner_count() != previous_spawners) {
            char line[80];
            std::snprintf(line, sizeof(line), "Guest ordinary spawners paused: %zu", guest_enemy_view.spawner_count());
            log(line);
        }
        if (log && guest_enemy_view.count() != previous_local_enemies) {
            char line[80];
            std::snprintf(line, sizeof(line), "Guest local enemies suspended: %zu", guest_enemy_view.count());
            log(line);
        }
        if (attack != last_contact_attack) {
            enemy_mirror.finish_melee_sample(log);
            last_contact_attack = attack;
            contacted_count = 0;
        }
        if (shared_world && publish && !death && !ozen_party.down() && attack && contacted_count < contacted_enemies.size()) {
            std::array<std::uint32_t,MaxSwingEnemies> skip{};
            std::size_t done{};
            for (const auto& prior:std::span(contacted_enemies).first(contacted_count))
                if (!prior.sample_next(now)) skip[done++]=prior.enemy;
            const auto touched = enemy_mirror.melee_contact(actor, attack, now, traversal_attack, attack_mask,
                std::span(skip).first(done));
            if (!touched.empty()) {
                const auto tag = GuestHitFeedback::attack_tag(actor);
                if (charged_release && !GuestHitFeedback::player_charge(actor,action_capture,pick_release,tag)) return;
                const std::lock_guard<std::mutex> lock(mailbox);
                for (const auto& contact : touched) {
                    if (authority != desired_enemy_authority || local_hits.size() >= MaxPendingEnemyHits ||
                        contacted_count >= contacted_enemies.size()) break;
                    auto seen=std::span(contacted_enemies).first(contacted_count);
                    const auto prior=std::ranges::find(seen,contact.hit.enemy,&SwingContact::enemy);
                    if (prior!=seen.end()) {
                        prior->next=contact.hit;
                        prior->origin={pose.x,pose.y,pose.z};
                        continue;
                    }
                    contacted_enemies[contacted_count++] = {contact.hit.enemy,now};
                    auto& saved = melee_contacts[next_melee_contact++ % melee_contacts.size()];
                    saved = contact;
                    saved.tag = tag;
                    local_hits.push_back(contact.hit);
                    if (log) log("Guest melee touched a host enemy visual.");
                }
            }
        }
    }

    /// Stocks and claims live on the host game thread. The guest's duplicate actors are suspended.
    void update_shared_loot(AActor* player, UWorld* world, Pose pose, const std::vector<RemotePlayer>& remotes,
                            ULONGLONG now, bool hosting, ReplicaBudget& budget) {
        std::shared_ptr<const LootView> view;
        std::vector<GuestLootClaim> claims;
        std::vector<GuestMiningCompletion> excavations;
        std::vector<GuestRouteRequest> routes;
        std::vector<LootGrant> incoming;
        PeerId loot_host{}; // A retained roster can outlast the host's pawn during a stock retry.
        {
            const std::lock_guard<std::mutex> lock(mailbox);
            if (applied_enemy_authority != desired_enemy_authority) return;
            view = desired_loot;
            loot_host = enemy_host;
            claims.swap(accepted_loot_claims);
            excavations.swap(accepted_mining);
            routes.swap(accepted_routes);
            if (std::exchange(reset_loot_inventory, false)) pending_loot_inventory.clear();
            incoming.swap(incoming_loot_grants);
        }
        const unsigned input = loot_button.exchange(0);
        const bool shortcut = (input & 1u) != 0;
        const bool interact_key = (input & 2u) != 0;
        const auto prompted = std::exchange(stock_loot_request, 0);
        const auto has_pickups = [](const LootView& stock) {
            return std::any_of(stock.items.begin(), stock.items.end(), [](const LootVisual& item) {
                return !carve_loot(item.kind);
            });
        };
        for (auto& grant : incoming) pending_loot_inventory.push_back(std::move(grant));
        if (!pending_loot_inventory.empty() && (!incoming.empty() || now >= next_loot_inventory)) {
            next_loot_inventory = now + 300;
            std::erase_if(pending_loot_inventory, [&](auto& grant) {
                if (grant.map != map || grant.campaign != campaign) return false;
                const auto result = apply_stock_loot(player, grant, log);
                if (result == StockLootResult::granted) {
                    next_stock_sample = 0;
                    const std::lock_guard lock(mailbox);
                    if (!reset_loot_inventory) loot_receipts.push_back(grant);
                    if (log) log("Received verified shared loot in stock inventory.");
                }
                if (result == StockLootResult::unverified && log) log("Guest could not verify the stock inventory grant.");
                return result != StockLootResult::waiting;
            });
        }
        if (hosting || (applied_enemy_authority.capture && remotes.empty())) {
            cancel_loot_action();
            loot_display.clear();
            loot_prompt.clear();
            loot_native.own_loot(player, world, map, now, log);
            if (remotes.empty()) {
                // Keep paid installations through a solo visit without scanning every pickup.
                loot_native.release_range();
                if (auto ropes = loot_native.capture_solo_ropes(player, world, map, now)) {
                    const std::lock_guard lock(mailbox);
                    if (applied_enemy_authority == desired_enemy_authority && !pending_rope_seed.map)
                        solo_ropes = std::move(ropes);
                }
                return;
            }
            for (const auto& event : routes) {
                if (event.request.map != map || now > event.expires || std::none_of(remotes.begin(), remotes.end(), [&](const RemotePlayer& peer) {
                    return peer.peer == event.peer && peer.map == map && peer.appearance == event.appearance &&
                           (event.kind != RouteKind::rope || peer.combat_alive);
                })) continue;
                if (loot_native.finish_route(player, event, world) && event.kind != RouteKind::seesaw && log) log("Map owner applied a guest's route change.");
            }
            loot_native.update_board_weights(player, world, map, remotes, now);
            for (const auto& completed : excavations) {
                if (std::none_of(remotes.begin(), remotes.end(), [&](const RemotePlayer& peer) {
                    return peer.peer == completed.peer && peer.map == map && peer.appearance == completed.appearance;
                })) continue;
                if (loot_native.finish_mining(completed, world) && log) log("Host committed a guest's stock excavation.");
            }
            std::vector<LootGrant> grants;
            for (const auto& claim : claims) {
                if (claim.map != map || std::none_of(remotes.begin(), remotes.end(), [&](const auto& peer) {
                    return peer.peer == claim.peer && peer.map == map && peer.appearance == claim.appearance;
                })) continue;
                if (auto grant = loot_native.claim(player, world, claim, log)) {
                    grant->claimant = claim.appearance;
                    grant->campaign = campaign;
                    grants.push_back(std::move(*grant));
                    if (log) log("Host committed one shared loot claim.");
                } else {
                    grants.push_back({claim.peer, claim.map, claim.id, {}}); // Release the request for a later retry.
                }
            }
            // Keep the first full gimmick census off the admission and outfit frames.
            // Claims, mining results and subsequent authoritative updates never wait for visuals.
            if (budget.used() && claims.empty() && excavations.empty() && !loot_native.tracking(world, map)) return;
            auto stock = loot_native.capture(player, world, map, remotes, enemy_mirror, now);
            if (stock && log && !reported_loot_ && has_pickups(*stock)) {
                reported_loot_ = true;
                log("Host found a claimable stock pickup.");
            }
            if (stock || !grants.empty()) {
                const std::lock_guard<std::mutex> lock(mailbox);
                for (auto& grant : grants) host_loot_grants.push_back(std::move(grant));
                if (applied_enemy_authority != desired_enemy_authority) return;
                if (stock && !pending_rope_seed.map) {
                    solo_ropes.reset();
                    host_loot = std::move(stock);
                }
            }
            return;
        }

        loot_native.release_range(); // Ownership can change without changing this pawn or level.
        const bool authoritative = view && view->map == map;
        loot_native.suppress(player, world, authoritative ? view.get() : nullptr, now, log);
        const auto changes = loot_native.take_route_changes();
        const auto completed = loot_native.take_completed_mines();
        if (!changes.empty() || !completed.empty()) {
            const std::lock_guard<std::mutex> lock(mailbox);
            if (applied_enemy_authority != desired_enemy_authority) return;
            for (const auto& change : changes) {
                if (local_routes.size() < MaxRouteStates) local_routes.push_back(change);
            }
            for (const auto& mine : completed) {
                if (local_mining.size() >= MaxPendingMining) break;
                local_mining.push_back(mine);
            }
        }
        if (!authoritative) {
            cancel_loot_action();
            loot_display.clear();
            loot_prompt.clear();
            if (input && log) log("Host loot is unavailable on the guest's current map.");
        }
        else {
            if (log && !reported_loot_ && has_pickups(*view)) {
                reported_loot_ = true;
                log("Guest received claimable stock pickups from the host.");
            }
            loot_display.show_harvested(world, pose, view->harvested_plants, loot_native, now, budget);
            loot_display.show(world, map, pose, *view, enemy_mirror, loot_native, now, log, budget);
            if (std::none_of(remotes.begin(), remotes.end(), [&](const auto& peer) {
                return loot_host && peer.peer == loot_host && peer.map == map;
            })) {
                cancel_loot_action();
                loot_prompt.clear();
                return;
            }
            auto* controller = object_field(player, L"Controller");
            if (controller && !stock_menu_flag(controller, L"bShowedMenu") &&
                !stock_menu_flag(controller, L"bOpenedSystemMenu") && !stock_menu_flag(controller, L"bIsEventPlay")) {
                auto* interaction = object_field(player, L"GimmickInteraction");
                auto* current = object_field(interaction, L"CurrentGimmick");
                const bool stock = !interaction || (current && !loot_native.suppressed_loot(current));
                if (loot_action) {
                    const bool owns_source = !loot_action->id || (!stock && std::any_of(view->items.begin(), view->items.end(), [&](const LootVisual& row) {
                        return row.id == loot_action->id && !row.fade_ms && close_to_loot(pose, row);
                    }));
                    const auto phase = stock_loot_animation_phase(player, loot_action->animation);
                    if (!loot_movement.owns(player) || !owns_source || !phase || now >= loot_action->expires_at) {
                        cancel_loot_action(!phase && !loot_action->id && loot_movement.owns(player) && !stock);
                    } else if (loot_action->id && *phase >= loot_action->animation.marker) {
                        const std::lock_guard<std::mutex> lock(mailbox);
                        if (applied_enemy_authority == desired_enemy_authority)
                            local_loot_request = std::exchange(loot_action->id, 0);
                    }
                    return;
                }
                std::optional<std::vector<UObject*>> contacts; // Query only when at least one body is nearby.
                auto nearby = stock ? 0u : nearest_loot(*view, map, pose, [&](const LootVisual& row) {
                    if (!contacts) contacts = SharedLootNative::carcass_contacts(player, pose, true);
                    return SharedLootNative::stock_corpse_reachable(
                        loot_display.carcass_actor(world, row, enemy_mirror), *contacts);
                });
                Pose facing = pose;
                if (!nearby && !stock && view->map == map)
                    nearby = loot_display.facing_carcass(player, world, *view, enemy_mirror, facing);
                const auto item = std::ranges::find(view->items, nearby, &LootVisual::id);
                loot_prompt.update(player, nearby, item == view->items.end() ? LootKind::ground : item->kind, stock);
                const bool selected_prompt = prompted && prompted == nearby;
                const auto claim = shortcut || (!stock && (interact_key || selected_prompt)) ? nearby : 0;
                if (claim) {
                    if (stock || item == view->items.end()) return;
                    if (item->kind == LootKind::gather) {
                        // An unclassified stock gathering source has no verified montage to replay.
                        const std::lock_guard<std::mutex> lock(mailbox);
                        if (applied_enemy_authority == desired_enemy_authority) local_loot_request = claim;
                        return;
                    }
                    const bool ore = item->kind == LootKind::ore;
                    if (!loot_movement.acquire(player)) return;
                    if (!loot_hand.prepare(player, item->kind)) {
                        cancel_loot_action();
                        return;
                    }
                    if (loot_hand.active()) next_held_sample = 0;
                    const auto animation = play_stock_loot_animation(player, item->kind);
                    if (!animation) {
                        cancel_loot_action();
                        if (log) log("Guest pickup could not start its stock animation.");
                        return;
                    }
                    const auto dx = item->pose.x - pose.x;
                    const auto dy = item->pose.y - pose.y;
                    // Rotate only on interaction. The server checks the real pose at the cut marker.
                    if (item->kind == LootKind::corpse && facing.yaw != pose.yaw) {
                        player->K2_SetActorRotation({0, facing.yaw, 0}, true);
                    } else if (!ore && item->kind != LootKind::corpse && std::hypot(dx, dy) > 1.0f) {
                        player->K2_SetActorRotation({0, std::atan2(dy, dx) / DegreesToRadians, 0}, true);
                    }
                    loot_action = LootAction{claim, *animation,
                        now + static_cast<ULONGLONG>(animation->duration * 1000.0f) + 750};
                    loot_prompt.clear();
                } else if (input && log) {
                    if (stock && !shortcut) {
                        log("Guest deferred shared pickup to the current stock interaction.");
                    } else {
                        float closest = std::numeric_limits<float>::infinity();
                        for (const auto& row : view->items) {
                            if (!row.fade_ms) closest = std::min(closest, loot_distance_squared(pose, row.pose));
                        }
                        char text[100];
                        if (std::isfinite(closest)) {
                            std::snprintf(text, sizeof(text), "Nearest shared loot is %.0f cm away and outside its stock interaction area.",
                                          std::sqrt(closest));
                            log(text);
                        } else {
                            log("The host has no claimable loot in the current view.");
                        }
                    }
                }
            } else {
                cancel_loot_action();
                loot_prompt.clear();
                if (input && log) log("Guest pickup input was blocked by a stock menu or event.");
            }
        }
    }

    /// Only while the proxy is unavailable. Never retry a rejected native hit.
    /// The host derives base offense from the weapon and swing, with no weak bonus.
    bool guest_body_hit(AActor* host, AActor* enemy, AActor* pawn, const GuestEnemyHit& hit, StockHitPoint& contact) {
        // MIAHoldingItem_MeleeWeaponBase::IsInvincible checks these two target tags.
        if (!usable(enemy) || !ordinary_enemy_damage_target(enemy) || !enemy_has_no_qte(enemy) ||
            !enemy->GetActorEnableCollision() || checkpoint_player_tag(enemy, L"State.Sleeping") != false ||
            checkpoint_player_tag(enemy, L"State.Guard") != false) return false;
        const MeleeSurfaces surfaces;
        FName group{};
        if (!contact_shape(host, enemy, pawn ? pawn : host, hit, nullptr, contact, surfaces, group, enemy_mirror, log) ||
            !usable(host) || enemy_mirror.live_enemy(host->GetWorld(), hit.hit.enemy) != enemy ||
            !ordinary_enemy_damage_target(enemy) || !enemy_has_no_qte(enemy)) return false;
        return apply_stock_point_damage(enemy, pawn, nullptr, hit.attacker, hit.damage, &contact);
    }

    /// Prefer the native weapon calculation once the combat pawn has its own hand.
    void update_guest_combat(AActor* host, UWorld* world, const std::vector<RemotePlayer>& remotes,
                             ULONGLONG now, bool hosting, ReplicaBudget& budget) {
        if (!hosting || !proxy_death_guard) {
            pending_proxy_hits.clear();
            if (silkfang_trap.host_bound()) {
                for (const auto& release : silkfang_trap.update_host(EnemyGuestTargetList{}, map, now)) {
                    send_silkfang_trap(release);
                }
            }
            guest_targets.update(host, world, map, {}, now, log, budget);
            player_zero_targets.clear();
            return;
        }

        const auto current = [&](const PendingGuestStrike& strike) {
            const auto& hit = strike.hit;
            return now < strike.expires && hit.map == map && hit.appearance &&
                   std::any_of(remotes.begin(), remotes.end(), [&](const RemotePlayer& peer) {
                       return peer.combat_alive && peer.peer == hit.peer && peer.map == map && peer.appearance == hit.appearance;
                   }) && enemy_mirror.live_enemy(world, hit.hit.enemy);
        };
        std::erase_if(pending_proxy_hits, [&](const auto& strike) {
            if (current(strike)) return false;
            if (log && now >= strike.expires) log("Guest melee expired while waiting for the native pawn or weapon.");
            return true;
        });
        std::vector<PendingGuestStrike> received; // Hold the mailbox only while moving the pending snapshot.
        {
            const std::lock_guard<std::mutex> lock(mailbox);
            if (applied_enemy_authority != desired_enemy_authority) return;
            received.swap(accepted_hits);
        }
        for (const auto& strike : received) {
            if (pending_proxy_hits.size() >= MaxPendingPartyHits) break;
            if (!current(strike)) {
                if (log) log("Host skipped a guest strike with stale combat state.");
                continue;
            }
            if (log) {
                auto* victim = enemy_mirror.live_enemy(world, strike.hit.hit.enemy);
                const auto species = victim ? animation_field<std::int32_t>(
                    {victim->GetClassPrivate(), victim}, L"EnemyId", L"IntProperty").value_or(0) : 0;
                char line[128]{};
                std::snprintf(line, sizeof(line), "Host queued guest melee against species %d (enemy %u) with item %u.",
                              species, strike.hit.hit.enemy, static_cast<unsigned>(strike.hit.item));
                log(line);
            }
            pending_proxy_hits.push_back(strike);
        }

        restore_guest_target_health();
        std::array<PeerId, MaxGuests> melee_peers{}; // Prioritize guests with validated strikes waiting.
        std::size_t melee_count{};
        for (const auto& strike : pending_proxy_hits) {
            const auto end = melee_peers.begin() + melee_count;
            if (melee_count < melee_peers.size() &&
                std::find(melee_peers.begin(), end, strike.hit.peer) == end) {
                melee_peers[melee_count++] = strike.hit.peer;
            }
        }
        // Pending hits have first claim. Use the wind-up to admit a nearby
        // attacker before the 100 ms fallback would use only base offense.
        const auto& roster=enemy_mirror.roster();
        if (roster.map==map) for (const auto& peer : remotes) {
            if (!peer.preparing_melee || peer.map!=map || !peer.combat_alive ||
                melee_count==melee_peers.size() || guest_targets.active_target(peer.peer) ||
                std::find(melee_peers.begin(),melee_peers.begin()+melee_count,peer.peer)!=melee_peers.begin()+melee_count)
                continue;
            if (std::ranges::any_of(roster.enemies,[&](const EnemyVisual& enemy) {
                const auto limit=std::max(550.f,stock_body_melee_limit(enemy.mesh));
                return enemy.health.current>0 && !stock_fish_mesh(enemy.mesh) &&
                       loot_distance_squared(peer.pose,enemy.pose)<=limit*limit;
            })) melee_peers[melee_count++]=peer.peer;
        }
        guest_targets.update(host, world, map, remotes, now, log, budget, std::span(melee_peers).first(melee_count));
        const bool web_bound = silkfang_trap.host_bound();
        const bool scan_targets = player_zero_targets.needs_scan(now);
        if (web_bound || scan_targets) {
            const auto targets = guest_targets.active_targets();
            if (web_bound) {
                for (const auto& release : silkfang_trap.update_host(targets, map, now)) {
                    send_silkfang_trap(release);
                }
            }
            if (targets.empty()) {
                player_zero_targets.clear();
            } else if (scan_targets) {
                player_zero_targets.update(host, world, targets, now, log, [&](auto visit) {
                    enemy_mirror.visit_living(world, visit);
                });
            }
        }
        if (pending_proxy_hits.empty() || !enemy_capture.load()) return;
        const bool fallback_allowed = guest_combat_world(host, world);

        std::erase_if(pending_proxy_hits, [&](const auto& strike) {
            const auto& hit = strike.hit;
            auto* enemy = enemy_mirror.live_enemy(world, hit.hit.enemy);
            const auto target = guest_targets.active_target(hit.peer);
            auto* companion = target && target->map == map && target->appearance == hit.appearance ? target->pawn : nullptr;
            const bool ordinary = enemy && ordinary_enemy_damage_target(enemy);
            // Give the native pawn one priority admission interval before using base damage.
            const bool can_fallback = fallback_allowed && now + GuestStrikeLifetime >= strike.expires + 100 &&
                ordinary;
            if (!companion && !can_fallback) return false;
            const auto& origin = hit.attacker; // The authenticated pose at receipt omits later render and proxy drift.
            const auto causer = companion ? actor_pose(companion) : origin;
            StockHitPoint contact;
            // Ordinary strikes prove reach and visibility at the struck component.
            // A different surface nearer the pivot cannot veto a valid arm or tail.
            if (!enemy || !finite(causer) || std::hypot(causer.x - origin.x, causer.y - origin.y, causer.z - origin.z) > 220.0f ||
                (!ordinary && !ordinary_enemy_damage_target(enemy,true))) {
                if (log) log("Host guest strike did not pass live reach and visibility.");
            } else {
                const bool native_cue = companion != nullptr;
                // Possession can finish on the next tick. Keep the existing strike deadline.
                if (native_cue && !enemy_target_context(enemy, object_field(enemy, L"Controller"))) return false;
                const bool hand_pending = native_cue &&
                    !guest_targets.prepare_melee_hand(companion, hit, now, strike.expires);
                if (hand_pending && !can_fallback) return false;
                if (native_cue && enemy_mirror.live_enemy(world, hit.hit.enemy) != enemy) return true;
                const bool base_hit = !companion || hand_pending;
                if (hand_pending) {
                    const auto current_target = guest_targets.active_target(hit.peer);
                    if (!current_target || current_target->pawn != companion ||
                        current_target->appearance != hit.appearance || current_target->map != map) return false;
                }
                // Never send an untyped causer through the stock hit-reaction gate.
                // Wait for the real hand within this strike's existing expiry, without
                // retrying a dispatched hit or queuing through sleep, guard or death.
                if (base_hit && checkpoint_player_tag(enemy, L"State.Damage") == true)
                    return checkpoint_player_tag(enemy, L"State.Sleeping") != false ||
                           checkpoint_player_tag(enemy, L"State.Guard") != false ||
                           checkpoint_player_tag(enemy, L"State.Death") == true;
                if (base_hit && log) log(companion ? "Host checking guest body hit without a ready weapon." :
                                                    "Host checking guest body hit without a combat pawn.");
                const auto cue = static_cast<std::uint8_t>(hit.machete ? 2 : 1);
                const auto cue_asset = stock_contact_asset(enemy, cue);
                const auto blood_asset = stock_enemy_blood_asset(enemy); // Read before a lethal hit can retire the actor.
                const auto blood = static_cast<std::uint8_t>(!blood_asset.empty());
                const auto confirmed_cue = cue_asset.empty() ? std::uint8_t{} : cue;
                bool critical{};
                if (base_hit ? guest_body_hit(host, enemy, companion, hit, contact)
                             : apply_enemy_hit(host, enemy, companion, hit, contact, enemy_mirror, guest_targets, critical, log)) {
                    next_enemy_capture = 0;
                    PlayerZeroEnemyTargets::alert_splitjaw(enemy, companion, world);
                    const SharedHitEffect effect{map, hit.hit.enemy, contact.point, stock_blood_rotation(contact.normal),
                                                 confirmed_cue, blood, static_cast<std::uint8_t>(critical ? 2 : 1)};
                    play_stock_impact(host, effect, blood_asset); // The host applied damage directly, outside the stock weapon effect.
                    // The native damage wrapper supplies the melee sound on this machine.
                    if (!native_cue) play_stock_contact(usable(enemy) ? enemy : host, cue_asset);
                    const bool survived = enemy_mirror.live_enemy(world, hit.hit.enemy) == enemy &&
                        native_float(enemy, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0.f) > 0.f;
                    const std::lock_guard<std::mutex> lock(mailbox);
                    if (applied_enemy_authority != desired_enemy_authority) return true;
                    if (host_hit_confirmations.size() < MaxPendingPartyHits)
                        host_hit_confirmations.push_back({hit, confirmed_cue, blood, effect.spark,
                            StockContact{effect.point,effect.rotation,survived}});
                    if (witnessed_hits.size() < MaxPendingPartyHits) witnessed_hits.push_back({effect, hit.peer});
                    if (log) log(base_hit ? "Host confirmed guest body damage using stock point damage." :
                                            "Host applied a guest melee hit through its combat proxy.");
                } else if (contact.blocked) {
                    // Use the same no-blood, no-hit-stop spark as a native blocked swing.
                    // Include the attacker, who otherwise receives no impact acknowledgement.
                    const SharedHitEffect block{map, hit.hit.enemy, contact.point, stock_blood_rotation(contact.normal), 0, 0, 3};
                    play_stock_impact(host, block, {});
                    const std::lock_guard lock(mailbox);
                    if (applied_enemy_authority == desired_enemy_authority && witnessed_hits.size() < MaxPendingPartyHits)
                        witnessed_hits.push_back({block, 0});
                } else if (contact.scene_miss && !hit.hit.follow_through) {
                    const std::lock_guard lock(mailbox);
                    if (applied_enemy_authority == desired_enemy_authority && host_hit_confirmations.size() < MaxPendingPartyHits)
                        host_hit_confirmations.push_back({hit,0,0,1,{},true});
                } else if (log) {
                    log("Host guest strike left native enemy HP unchanged.");
                }
            }
            return true;
        });
    }

    /// Restores only invisible combat targets that the host measured losing native HP.
    void restore_guest_target_health() {
        if (refill_guest_targets.empty()) return;
        constexpr auto health = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
        auto* recovery = function(L"/Script/MadeInAbyss.MIACharacterStatus:RecoveryLife", 1, 8);
        auto* amount = recovery ? scalar(recovery, L"deltaLife", L"FloatProperty", sizeof(float), recovery->GetParmsSize()) : nullptr;
        const auto to_refill = std::exchange(refill_guest_targets, {});
        if (!amount) return;
        for (const auto& identity : to_refill) {
            auto* pawn = static_cast<AActor*>(identity.Get());
            const auto target = guest_targets.target_for(pawn);
            if (!target || target->map != map) continue;
            const auto current = native_float(pawn, health);
            const auto maximum = native_float(pawn, L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth");
            auto* status = status_manager(pawn);
            if (!current || !maximum || *current <= 0.0f || *maximum <= *current || !status) continue;
            alignas(16) std::array<std::byte, 8> frame{};
            *amount->ContainerPtrToValuePtr<float>(frame.data()) = *maximum - *current;
            status->ProcessEvent(recovery, frame.data());
            if (const auto restored = native_float(pawn, health)) guest_targets.replace_target_health(pawn, *restored);
        }
    }

    /// Relay the native result. The guest's own damage handler judges invulnerability on jump contact.
    void report_guest_proxy_loss(const EnemyGuestTarget& target, UObject* causer,
                                 std::uint32_t enemy, float before, float after, float landing = 0, float damage = 0,
                                 EnemyImpact impact = {}) {
        float amount = before == after ? landing : before - after;
        // A real hit can exhaust the 100 HP stand-in long before it would kill the visitor.
        if (after == 0.f && before > 0.f && damage > before && damage <= 1000.f) amount = damage;
        if (!usable(target.pawn) || after < 0.0f || !std::isfinite(amount) || amount <= 0.0f || amount > 1000.0f) return;
        if (before > after && refill_guest_targets.size() < MaxGuests &&
            std::none_of(refill_guest_targets.begin(), refill_guest_targets.end(),
                [&](const auto& identity) { return identity.Get() == target.pawn; })) {
            refill_guest_targets.push_back(enemy_identity(target.pawn));
        }
        if (landing > 0) {
            // The 392 ms stock contact window can notify twice, including after a proxy refill.
            const auto now = game_time_ms();
            std::erase_if(landings, [now](const auto& row) { return row.until <= now; });
            if (landings.size() >= MaxSharedEnemies * MaxGuests || std::ranges::any_of(landings, [&](const auto& row) {
                return row.peer == target.peer && row.appearance == target.appearance && row.enemy == enemy;
            })) return;
            landings.push_back({target.peer, target.appearance, enemy, now + 500});
        }
        const auto species = usable(causer) ? animation_field<std::int32_t>(
            {causer->GetClassPrivate(), causer}, L"EnemyId", L"IntProperty").value_or(0) : 0;
        const auto stock_id = static_cast<std::uint16_t>(usable(causer) && causer->GetClassPrivate()->GetPathName() == DeepOzenClass ?
            1650 : species >= 1000 && species <= 1999 ? species : 0);
        const std::lock_guard<std::mutex> lock(mailbox);
        if (applied_enemy_authority != desired_enemy_authority || host_enemy_damage.size() >= MaxPendingPartyHits) return;
        if (applied_enemy_authority.generation) {
            impact.kind = 0;
            impact.direction = {};
        }
        host_enemy_damage.push_back({target.peer, target.map, enemy, amount, target.appearance, stock_id,
                                     stock_id ? impact : EnemyImpact{}});
        if (log && usable(causer)) {
            char line[160]; // The class distinguishes Man-toyer and both Vine-binder variants.
            const auto name = causer->GetClassPrivate()->GetNamePrivate().ToString();
            std::snprintf(line, sizeof(line), "Host enemy %ls hit the combat proxy (HP %.2f to %.2f).",
                          name.c_str(), before, after);
            log(line);
        }
    }

    /// Some stock attacks reach the pawn's native response without the observed sender event.
    void observe_guest_proxy_response(UObject* recipient, UFunction* event, void* frame) {
        if (event->GetNumParms() != 6) return;
        const auto target = guest_targets.target_for(recipient);
        if (!target || target->map != map ||
            recipient->GetFunctionByNameInChain(L"BP_OnPostTakeDamage") != event) return;
        auto* value = scalar(event, L"Damage", L"FloatProperty", sizeof(float), event->GetParmsSize());
        const float damage = value ? *value->ContainerPtrToValuePtr<float>(frame) : 0.f;
        bool normal{};
        const auto impact = stock_enemy_impact(event, frame, &normal);
        for (auto& receipt : native_enemy_receipts) {
            if (receipt.pawn.Get() != recipient) continue;
            receipt.damage = damage;
            if (!normal) {
                receipt.impact.attack = 0;
                receipt.impact.monster = 0;
                if (!receipt.impact.kind) receipt.impact.kind = impact.kind;
            }
            return; // The enclosing attack or area effect issues the single receipt.
        }
        auto* field = scalar(event, L"DamageCauser", L"ObjectProperty", sizeof(UObject*), event->GetParmsSize());
        const auto after = native_float(target->pawn, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        if (!field || !after) return;
        const auto before = guest_targets.replace_target_health(target->pawn, *after); // Also settles unsupported damage.
        auto* causer = *field->ContainerPtrToValuePtr<UObject*>(frame);
        auto* enemy = stock_enemy_causer(causer, target->pawn->GetWorld());
        if (!enemy) return;
        const auto id = enemy_mirror.live_enemy_id(enemy);
        if (id) {
            report_guest_proxy_loss(*target, enemy, id, before, *after, 0.f, damage, impact);
        }
    }

    /// Admits an observed normal hit from the exact shared Silkfang outside its stock QTE.
    static bool stock_proxy_damage_source(AActor* enemy, UWorld* world) {
        return stock_ambient_guest_damage_source(enemy, world) || view_only_silkfang(enemy, world);
    }

    /// Resolves the stock enemy behind direct damage or a stock projectile's native damage wrapper.
    static AActor* stock_enemy_causer(UObject* causer, UWorld* world) {
        if (!usable(causer)) return nullptr;
        auto* direct = static_cast<AActor*>(causer);
        if (stock_proxy_damage_source(direct, world)) return direct;

        UObject* projectile = causer;
        UObject* wrapper{};
        auto* wrapper_type = find(L"/Script/MadeInAbyss.MIADamageCauser");
        if (causer->GetClassPrivate() == wrapper_type) {
            if (direct->GetWorld() != world) return nullptr;
            wrapper = causer;
            projectile = object_field(wrapper, L"Causer");
        }
        // BP_ProjectileBase and the native area-overlap path share this SDK base.
        // Only the victim's HP loss is a receipt. The owner's OnHit is feedback.
        auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAProjectileBase"));
        if (!projectile || !usable(base) || !projectile->IsA(base) || projectile->GetWorld() != world ||
            !projectile->GetClassPrivate()->GetPathName().starts_with(L"/Game/MadeInAbyss/")) return nullptr;
        auto* owner = object_field(projectile, L"Owner");
        auto* instigator = object_field(projectile, L"Instigator");
        if (!owner || (instigator && instigator != owner) ||
            (wrapper && object_field(wrapper, L"Instigator") != owner)) return nullptr;
        auto* enemy = static_cast<AActor*>(owner);
        return stock_proxy_damage_source(enemy, world) ? enemy : nullptr;
    }

    /// Hands one verified native trap event to the network pump.
    void send_silkfang_trap(const HostSilkfangTrap& event) {
        const std::lock_guard<std::mutex> lock(mailbox);
        if (applied_enemy_authority != desired_enemy_authority || outgoing_silkfang_traps.size() >= MaxPendingPartyHits) return;
        outgoing_silkfang_traps.push_back(event);
        if (log) log(event.trap.duration_ms ? "Host confirmed a native Silkfang web bind on the guest companion." :
                                              "Host queued the release of a confirmed Silkfang web bind.");
    }

    // The cooked character manager passes a single camera. Extend the temporary
    // UE4SS native frame only. Gimmick scoring and the caller's array stay intact.
    void include_party_views(UnrealScriptFunctionCallableContext& call, FProperty* field) {
        auto& frame = call.TheStack;
        if (!active.load() || !enemy_capture.load() || game_thread.load() != GetCurrentThreadId() ||
            !map || frame.Node() != significance_query || !frame.Locals() || frame.Code()) return;
        auto* caller = frame.PreviousFrame();
        static const FName update(L"UpdateSignificanceManager", FNAME_Add);
        if (!caller || !usable(caller->Node()) || caller->Node()->GetNamePrivate() != update ||
            !usable(caller->Object()) || caller->Object()->GetWorld() != world_hint ||
            object_field(caller->Object(), L"SignificanceManager") != call.Context) return;
        auto* views = field->ContainerPtrToValuePtr<FScriptArray>(frame.Locals());
        auto* ref = frame.OutParms();
        if (!ref || ref->Property != field || !ref->PropAddr || ref->NextOutParm) return;
        auto* original = reinterpret_cast<FScriptArray*>(ref->PropAddr);
        if (original->Num() != 1 || original->Max() < 1 || !original->GetData()) return;

        std::array<std::array<float, 3>, MaxGuests> positions{};
        int count = 0;
        {
            const std::lock_guard lock(mailbox);
            if (desired_enemy_authority != applied_enemy_authority || !applied_enemy_authority.capture ||
                applied_enemy_authority.map != map || desired.size() > MaxGuests) return;
            for (const auto& peer : desired) {
                if (!peer.peer || !peer.appearance || !peer.combat_alive || peer.map != map || !finite(peer.pose)) continue;
                const auto& d = peer.camera_offset;
                positions[count++] = {peer.pose.x + 5.f*d[0], peer.pose.y + 5.f*d[1], peer.pose.z + 5.f*d[2]};
            }
        }
        if (!count) return;
        // Const-ref Kismet parameters may point into the calling Blueprint.
        // The loader initializes and destroys the callee's locals around this call.
        if (original == views || views->GetData() == original->GetData()) return;
        if (!views->Num()) field->CopyCompleteValue(views, original);
        if (views->Num() != 1 || views->Max() < 1 || !views->GetData()) return;
        views->Add(count, sizeof(ItemTransform), alignof(ItemTransform));
        auto* data = static_cast<ItemTransform*>(views->GetData());
        for (int i = 0; i < count; ++i) {
            const auto& pos = positions[i];
            // Character significance reads translation only.
            std::construct_at(data + i + 1);
            data[i + 1] = data[0];
            data[i + 1].Translation = {pos[0],pos[1],pos[2]};
        }
        ref->PropAddr = reinterpret_cast<std::uint8_t*>(views);
        if (!std::exchange(reported_party_views, true) && log)
            log("Included remote players in the stock character visibility update.");
    }

    /// A newly arrived guest can enter a territory before the native pawn is ready.
    std::vector<RemotePlayer> spawn_visitors() {
        const std::unique_lock lock(mailbox, std::try_to_lock);
        return lock ? desired : std::vector<RemotePlayer>{};
    }

    /// BP_SpawnPlayerIsInside reads only player zero. Include other standing
    /// occupants in that one condition on the simulator. Stock owns the wave.
    void include_guest_occupants(UObject* receiver, UFunction* event, void* frame) {
        const auto& owner = applied_enemy_authority;
        if (!owner.capture || owner.remote || !map || owner.map != map || !session_running.load() ||
            event->GetNumParms() != 1 || !usable(receiver) || event->GetOuterPrivate() != receiver->GetClassPrivate() ||
            receiver->GetClassPrivate()->GetPathName() != KuongatariSpawner) return;
        auto* result = static_cast<FBoolProperty*>(scalar(event, L"ReturnValue", L"BoolProperty", 1, event->GetParmsSize()));
        auto* site = static_cast<AActor*>(receiver);
        if (!result || result->GetPropertyValueInContainer(frame) || placement_world(site) != world_hint ||
            !kuongatari_wave(site) || enemy_flag(site, L"bUseBoxTerritory") != false ||
            !guest_combat_world(pawn_hint, world_hint)) return;
        const StockSpawnTerritory territory;
        for (const auto& peer : spawn_visitors()) {
            if (!peer.peer || peer.map != map || !peer.appearance || !peer.combat_alive || peer.crawl_at_middle_waist ||
                (peer.locomotion_animation && stock_crawl_loop(*peer.locomotion_animation))) continue;
            if (territory.contains(site, peer.pose)) {
                result->SetPropertyValueInContainer(frame, true);
                break;
            }
        }
    }

    /// Observes audited stock enemies damaging any currently leased guest pawn.
    void watch_guest_target_damage(UObject* receiver, UFunction* event, void* frame, bool finished) {
        if (game_thread.load() != GetCurrentThreadId() || !receiver || !event || !frame) return;
        if (finished) combat_targets.end(receiver, event, frame);
        if (!active.load() || !enemy_capture.load()) return;
        static const FName point(L"ReceivePointDamage", FNAME_Add), any(L"ReceiveAnyDamage", FNAME_Add);
        if ((!finished && event->GetNamePrivate() == point && event->GetNumParms() == 10) ||
            (finished && shot_contact && event->GetNamePrivate() == any && event->GetNumParms() == 4)) {
            if (map && session_running.load() && usable(receiver) &&
                receiver->GetFunctionByNameInChain(finished ? L"ReceiveAnyDamage" : L"ReceivePointDamage") == event)
                observe_projectile_hit(receiver, event, frame, finished);
            return;
        }
        static const FName spawn_condition(L"IsConditionMatch", FNAME_Add);
        if (finished && event->GetNamePrivate() == spawn_condition)
            return include_guest_occupants(receiver, event, frame);
        static const FName send_damage(L"EventSendDamage", FNAME_Add);
        static const FName pawn_response(L"BP_OnPostTakeDamage", FNAME_Add);
        static const FName gas(L"BndEvt__Sphere_K2Node_ComponentBoundEvent_0_ComponentBeginOverlapSignature__DelegateSignature", FNAME_Add);
        static const FName scales(L"BndEvt__Sphere_K2Node_ComponentBoundEvent_1_ComponentBeginOverlapSignature__DelegateSignature", FNAME_Add);
        static const FName execute_ai(L"ReceiveExecuteAI", FNAME_Add);
        static const FName tick_ai(L"ReceiveTickAI", FNAME_Add);
        static const FName check_ai(L"PerformConditionCheckAI", FNAME_Add);
        const bool checking = event->GetNamePrivate() == check_ai;
        const bool executing = event->GetNamePrivate() == execute_ai;
        const bool moving = !finished && event->GetNamePrivate() == tick_ai;
        if (checking || executing || moving) {
            const auto& owner = applied_enemy_authority;
            if (owner.capture && !owner.remote && owner.map == map && session_running.load()) {
                if (!finished) combat_targets.begin(receiver, event, frame, pawn_hint, world_hint, map, guest_targets);
                else if (checking) EnemyCombatTargets::keep_nearby_guest(receiver, event, frame, pawn_hint, world_hint, map, guest_targets);
            }
            if (checking) return;
            player_zero_targets.aim_rock_walker(receiver, event, frame, pawn_hint, world_hint, map, guest_targets, finished, moving);
            return;
        }
        static const FName trap_bind(L"OnBindByTrap", FNAME_Add);
        static const FName trap_release(L"OnReleaseTrap", FNAME_Add);
        if (finished && (event->GetNamePrivate() == trap_bind || event->GetNamePrivate() == trap_release)) {
            const auto target = guest_targets.target_for(receiver);
            if (target && target->map == map) {
                if (const auto trap = silkfang_trap.observe(pawn_hint, *target, event, frame, game_time_ms())) {
                    send_silkfang_trap(*trap);
                }
            }
            return;
        }
        // Octoliar gas passes null as DamageCauser. Measure the stock HP delta around
        // the real sphere overlap, just as for a direct hit, including Tidal-freezer scales.
        const bool area = event->GetNamePrivate() == gas || event->GetNamePrivate() == scales;
        if (event->GetNamePrivate() != send_damage && !area) {
            if (finished && event->GetNamePrivate() == pawn_response) observe_guest_proxy_response(receiver, event, frame);
            return;
        }
        if (area) {
            const bool ink = event->GetNamePrivate() == gas;
            const auto* type = ink
                ? L"/Game/MadeInAbyss/Enemies/1340Tako/Blueprints/BP_1340Gas.BP_1340Gas_C"
                : L"/Game/MadeInAbyss/Enemies/1310LeafySeadragon/Blueprints/BP_Ene1310_Scales.BP_Ene1310_Scales_C";
            if (event->GetOuterPrivate() != find(type) || receiver->GetClassPrivate() != event->GetOuterPrivate()) return;
        }
        constexpr auto health = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
        if (finished) {
            const auto found = std::find_if(native_enemy_receipts.begin(), native_enemy_receipts.end(),
                [&](const auto& receipt) { return receipt.frame == frame; });
            if (found == native_enemy_receipts.end()) return;
            const auto receipt = *found;
            native_enemy_receipts.erase(found);
            auto* pawn = static_cast<AActor*>(receipt.pawn.Get());
            const auto target = guest_targets.target_for(pawn);
            if (!target || target->peer != receipt.peer || target->map != receipt.map || target->map != map ||
                target->appearance != receipt.appearance) return;
            const auto after = native_float(pawn, health);
            if (!after) return;
            guest_targets.replace_target_health(pawn, *after);
            if (receipt.silkfang && !view_only_silkfang(static_cast<AActor*>(receiver), pawn->GetWorld())) return;
            auto* source = area ? enemy_mirror.live_enemy(pawn->GetWorld(), receipt.enemy) : receiver;
            if (source) {
                report_guest_proxy_loss(*target, source, receipt.enemy, receipt.before, *after,
                                        receipt.landing, receipt.damage, receipt.impact);
            }
            return;
        }
        if (native_enemy_receipts.size() >= MaxGuests || event->GetNumParms() != (area ? 6 : 5)) return;
        auto* damaged = scalar(event, area ? L"OtherActor" : L"DamagedActor", L"ObjectProperty", sizeof(UObject*), event->GetParmsSize());
        if (!damaged) return;
        auto* victim = *damaged->ContainerPtrToValuePtr<UObject*>(frame);
        const auto target = guest_targets.target_for(victim);
        if (!target || target->map != map ||
            std::any_of(native_enemy_receipts.begin(), native_enemy_receipts.end(),
                [&](const auto& receipt) { return receipt.pawn.Get() == victim; })) return;
        auto* enemy = static_cast<AActor*>(area ? object_field(receiver, L"Owner") : receiver);
        if (!stock_proxy_damage_source(enemy, target->pawn->GetWorld())) return;
        if (area && (receiver->GetWorld() != enemy->GetWorld() ||
            enemy->GetClassPrivate()->GetPathName() != (event->GetNamePrivate() == gas ? OctoliarClass : TidalFreezerClass))) return;
        const auto id = enemy_mirror.live_enemy_id(enemy);
        const auto before = native_float(target->pawn, health);
        if (id && before && *before > 0.0f) {
            native_enemy_receipts.push_back({frame, enemy_identity(target->pawn), target->peer, target->map,
                target->appearance, id, *before, enemy->GetClassPrivate()->GetPathName() == SilkfangClass,
                area ? 0.f : croaker_landing_damage(enemy, event, frame), 0.f,
                area ? EnemyImpact{} : direct_enemy_impact(enemy, event, frame)});
        }
    }

    /// Yield the assigned map even when death beats the first native census.
    void hold_player_death(AActor* player) {
        splitjaw_music.reset(); // The stock game-over sequence owns the following music.
        bool hold_enemies{};
        {
            const std::lock_guard<std::mutex> lock(mailbox);
            if (player_death || spawn_role == SpawnRole::idle || !map || !supported_level(level)) return;
            native_server_save.block_defeat(world_hint);
            const bool hold_loot = spawn_role == SpawnRole::host;
            hold_enemies = desired_enemy_authority.map == map && desired_enemy_authority.capture;
            player_death = PlayerDeath{map, campaign, EffectIdentity(player), game_time_ms(), hold_loot,
                                       hold_enemies, desired_enemy_authority.generation};
            if (level == 8 && desired_enemy_authority.remote && desired_loot && desired_loot->map == map)
                player_death->jumping_rock_down = std::ranges::any_of(desired_loot->routes, [](const RouteState& row) {
                    return row.kind == RouteKind::domino && row.index == 7 && row.value == 1 && !row.phase;
                });
            hold_enemies = hold_enemies && desired_enemy_authority == applied_enemy_authority;
            menu_toggle_until.store(0);
            local.reset(); // Never reuse the pre-death animation during a cinematic or a retry.
        }
        if (hold_enemies) {
            enemy_mirror.hold_retry(world_hint, map);
            clear_bird_pursuits();
            next_enemy_capture = 0;
            if (log) log("Keeping the shared animals through the map owner's death.");
        }
    }

    /// A stock Retry may reuse the original pawn. In either case refill just once.
    bool restore_respawn_health(AActor* player, const PlayerDeath& death, bool wait_for_gauges = true) {
        constexpr auto Health = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
        constexpr auto Maximum = L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth";
        if (wait_for_gauges && (!checkpoint_abnormal_manager(player) ||
            !read_vitals(status_manager(player), native_float(player, Health).value_or(0.f)) ||
            native_float(player, Maximum).value_or(0.f) <= 0.f)) return false;
        {
            const std::lock_guard lock(mailbox);
            if (!player_death || player_death->observed_at != death.observed_at ||
                player_death->health_restored || restore_request || spawn_role == SpawnRole::idle) return true;
            player_death->health_restored = true;
        }
        std::optional<float> stamina;
        std::optional<PlayerCheckpoint> saved_grip;
        if (!death.pawn.matches(player) && death.map == map) {
            if (auto saved = native_server_save.recovery_point(map, level, campaign)) {
                live_support.clear();
                companion_guards.clear();
                suspend_party_contact(game_time_ms());
                const bool applied = restore_retry_checkpoint(player, *saved);
                if (applied && saved->vitals) stamina = saved->vitals->stamina;
                if (saved->live && (saved->live->flags & PlayerLiveCheckpoint::Climbing)) {
                    saved->stock.reset();
                    saved->vitals.reset();
                    saved_grip = std::move(*saved);
                }
                next_stock_sample = next_outfit_sample = next_held_sample = 0;
                sampled_stock.reset();
                if (log) log(applied ? "Restored the personal inventory and status on Retry." :
                                       "Could not apply the complete personal inventory and status on Retry.");
            }
        }
        if (!recover_blue_poison(player, true) && log) log("Could not verify blue poison removal on Retry.");
        auto* status = status_manager(player);
        const auto hp = native_float(player, Health);
        const auto maximum = native_float(player, Maximum);
        bool restored = false;
        if (status && hp && maximum && *hp >= 0.f && *maximum > 0.f) {
            if (const auto vitals = read_vitals(status, *hp))
                restored = restore_vitals(player, status, *vitals, {*maximum, 100.f, stamina.value_or(vitals->stamina)}, *maximum);
            // Even if a secondary gauge is unavailable, don't strand the player at low HP.
            if (!restored && status_manager(player) == status) {
                const auto actual = native_float(player, Health);
                if (actual && *actual < *maximum) recover_life(status, *maximum - *actual);
                if (const auto applied = native_float(player, Health)) refresh_player_health_gauge(player, *applied);
            }
        }
        next_health_sample = next_live_sample = next_effect_sample = 0;
        sampled_live.reset();
        if (log) log(restored ? "Verified full HP and satiety on Retry." : "Could not verify all respawn gauges.");
        // Retry runs locally. Reuse the bounded catch sequence, keeping death continuity
        // until the real grip or fallback landing is known. Do not acknowledge a network command.
        if (saved_grip) {
            const std::lock_guard lock(mailbox);
            if (player_death && player_death->observed_at == death.observed_at && !restore_request) {
                restore_request = RestoreRequest{std::move(*saved_grip), game_time_ms() + RestoreTimeout, ++restore_generation};
                restore_request->same_map_only = true;
                restore_request->retry_grip = true;
                return false;
            }
        }
        return true;
    }

    /// Clears the local rows at death and cancels the same event on the owned combat proxy.
    bool handle_stock_player_death(UObject* receiver, UFunction* event) {
        if (!active.load() || game_thread.load() != GetCurrentThreadId() || !receiver || !event) return false;
        static const FName died(L"BP_OnDied", FNAME_Add);
        static const FName dead(L"BP_OnDead", FNAME_Add);
        const auto name = event->GetNamePrivate();
        static const FName supporter_dead(L"OnDeaded", FNAME_Add);
        if (carry_fallen_enabled && name == supporter_dead && event->GetNumParms() == 0 &&
            receiver->GetFunctionByNameInChain(L"OnDeaded") == event && companion_capture.owns(receiver)) {
            record_fallen(static_cast<AActor*>(receiver));
            return false;
        }
        if ((name != died && name != dead) || event->GetNumParms() != 0) return false;
        constexpr auto PlayerLogic = L"/Game/MadeInAbyss/Core/Characters/Player/BP_PlayerLogic.BP_PlayerLogic_C";
        if (event->GetOuterPrivate() != find(PlayerLogic)) return false;
        if (guest_targets.owns_pawn(receiver)) {
            if (log && name == died) log("Host isolated the combat proxy's stock death event.");
            return true;
        }
        if (receiver == pawn_hint && receiver == pawn_identity.Get()) {
            auto* player = static_cast<AActor*>(receiver);
            pvp_supporters.clear(); // The owner's defeat ends every local retaliation order.
            bool corrected{};
            if (relayed_death_enemy_ && relayed_death_pawn_.Get() == receiver) {
                try { corrected = apply_enemy_death_cause(player, relayed_death_enemy_); }
                catch (...) { /* The game's death event can still use its native cause. */ }
            }
            if (corrected) {
                if (log) {
                    char line[105];
                    std::snprintf(line, sizeof(line), "Guest stock game-over source set to native enemy %u.",
                                  static_cast<unsigned>(relayed_death_enemy_));
                    log(line);
                }
                relayed_death_enemy_ = 0;
                relayed_death_pawn_ = FWeakObjectPtr{};
            }
            stock_hud_hidden = true;
            hide_party_hud(true);
            hold_player_death(player);
        }
        return false;
    }

    /// The stock directing animation targets a fixed widget array; follow it for the extra peer rows.
    void after_stock_hud(UObject* receiver, UFunction* event) {
        if (!active.load() || game_thread.load() != GetCurrentThreadId() || !receiver || !event) return;
        static const FName hide(L"HideHUD", FNAME_Add), show(L"ShowHUD", FNAME_Add);
        static const FName out(L"AnimeOut", FNAME_Add), in(L"AnimeIn", FNAME_Add);
        static const FName skip_in(L"AnimeSkipIn", FNAME_Add), force_hide(L"ForceHideProcess", FNAME_Add);
        const auto name = event->GetNamePrivate();
        const bool controller_event = name == hide || name == show;
        const bool hidden = name == hide || name == out || name == force_hide;
        if (!controller_event && !hidden && name != in && name != skip_in) return;
        auto* player = pawn_identity.Get();
        auto* controller = object_field(player, L"Controller");
        if (!controller || object_field(controller, L"Pawn") != player || !locally_controlled(controller)) return;
        if (controller_event) {
            if (receiver != controller || !menu_ui::is_a(controller, L"/Script/MadeInAbyss.MIAPlayerController")) return;
        } else {
            constexpr auto Stock = L"/Game/MadeInAbyss/UI/HUD/WBP_HUDLayout.WBP_HUDLayout_C";
            if (receiver != object_field(controller, L"WBP_HUDLayout") || event->GetOuterPrivate() != find(Stock)) return;
        }
        stock_hud_hidden = hidden;
        if (hidden) hide_party_hud(true);
    }

    /// Binds the known game-thread hooks without moving retained engine handles across threads.
    bool bind_game_thread(DWORD thread) {
        auto bound = game_thread.load();
        if (!bound && game_thread.compare_exchange_strong(bound, thread)) bound = thread;
        return bound == thread && active.load();
    }

    /// Publishes creation authority without relying on a rendered pawn or enemy roster.
    void apply_spawn_role_locked() {
        const auto role = active.load() ? spawn_role : SpawnRole::idle;
        const bool assigned = enemy_spawn_map && enemy_spawn_map == desired_enemy_authority.map;
        const bool viewing = role != SpawnRole::idle && assigned && desired_enemy_authority.remote;
        const bool owner = role != SpawnRole::idle && assigned && desired_enemy_authority.capture;
        // Authority belongs to the live map visit, including delegated maps.
        // Before assignment the lobby host can still load its own native world.
        set_guest_spawn_gate(owner || (!assigned && role == SpawnRole::host), viewing, game_thread.load());
        guest_triggers_host_spawns.store(owner && spawn_gate_ready);
        guest_reports_stock_spawns.store(viewing && spawn_gate_ready);
        enemy_capture.store(owner && !desired.empty());
    }

    /// Installs on a known game-thread hook and preserves stock behavior on unsupported builds.
    void prepare_spawn_gate() {
        if (!active.load() || spawn_gate_attempted) return;
        spawn_gate_attempted = true;
        bool ready{};
        try {
            ready = install_guest_spawn_gate();
        } catch (...) {
            /// The native gate is optional on unverified game builds.
        }
        {
            const std::lock_guard<std::mutex> lock(mailbox);
            spawn_gate_ready = ready;
            apply_spawn_role_locked();
        }
        if (log && active.load()) {
            log(ready ? "Native ordinary spawn gate ready." : "Native ordinary spawn gate unavailable.");
        }
    }

    /// Title and gameplay initialization precede native spawner wake-up.
    void on_init_game_state(AGameModeBase* mode) noexcept {
        try {
            if (active.load() && usable(mode) && bind_game_thread(GetCurrentThreadId())) {
                auto* world = mode->GetWorld();
                if (usable(world) && world != world_hint) {
                    native_server_save.prepare_routes(world, log);
                    const std::lock_guard<std::mutex> lock(mailbox);
                    if (world->GetPathName().starts_with(L"/Game/MadeInAbyss/Maps/Title/")) player_death.reset();
                    enemy_spawn_map = 0; // The previous map's gate must not mute stock creation in the next map.
                    apply_spawn_role_locked();
                }
                prepare_spawn_gate();
            }
        } catch (...) {
            report("Could not prepare the native spawn gate during world initialization.");
        }
    }

    /// Handles new guest-owned stock actors before their first presented world frame where possible.
    void on_begin_play(AActor* actor) noexcept {
        if (!active.load() || game_thread.load() != GetCurrentThreadId()) return;
        // Stock enemy effects can start synchronously inside a guest hit applied by the map owner.
        if (enemy_capture.load()) {
            try { encounter_effects.observe(actor, pawn_hint, world_hint, map, guest_targets); }
            catch (...) { /* Preserve the native effect. */ }
        }
        if (busy.test_and_set()) return;
        try {
            static const FName stones(L"BP_GM_DominoStones_C", FNAME_Add);
            if (session_running.load() && usable(actor) && actor->GetClassPrivate()->GetNamePrivate() == stones) {
                const auto retry = retry_snapshot();
                if (retry && retry->jumping_rock_down)
                    SharedLootNative::show_retry_bridge(actor, retry->campaign);
            }
            if (enemy_capture.load()) projectile_capture.observe(actor);
            if (session_running.load()) player_throws.observe(actor, static_cast<AActor*>(pawn_identity.Get()), map);
            guest_enemy_view.actor_started(actor);
            loot_native.actor_started(actor);
        } catch (...) {
            /// The next game-thread pawn tick retries discovery through the ordinary world scan.
        }
        busy.clear();
    }

    /// Reads only the exact host projectile terminal event on the game thread.
    void on_projectile_end(UObject* receiver, UFunction* event, void* frame) noexcept {
        if (!active.load() || !enemy_capture.load() || game_thread.load() != GetCurrentThreadId() || !receiver || !event) return;
        static const FName destroyed(L"ReceiveDestroyed", FNAME_Add);
        static const FName hit(L"ReceiveHit", FNAME_Add);
        if (event->GetNamePrivate() != destroyed && event->GetNamePrivate() != hit) return;
        try { projectile_capture.observe_end(receiver, event, frame); }
        catch (...) { /* The next host tick can still retire the unobserved instance. */ }
    }

    /// Observe the host's victory before AngelScript unloads the encounter. Never consume or alter the event.
    void observe_challenge_victory(UObject* receiver, UFunction* event, void* frame) {
        static const FName death(L"EnemyDeathEvent", FNAME_Add);
        if (!event || !frame || event->GetNamePrivate()!=death || campaign!=Campaign::deep ||
            !enemy_capture.load() || !applied_enemy_authority.capture || applied_enemy_authority.generation ||
            receiver!=resolve_script_level(world_hint)) return;
        for (const auto& fight : StoryFights) {
            if (fight.level!=level || !story_victory(static_cast<AActor*>(receiver),event,frame,fight)) continue;
            if (enemy_mirror.finish_challenge(world_hint,fight,game_time_ms())) {
                next_enemy_capture=0;
                if (log) log("Host observed the matching native challenge victory.");
            }
            return;
        }
    }

    /// Records the actual stock fade event even when a death has no native dismantle source.
    void on_enemy_death_fade(UObject* receiver, UFunction* event) noexcept {
        if (!active.load() || !enemy_capture.load() || game_thread.load() != GetCurrentThreadId() ||
            !map || !receiver || !event) return;
        static const FName update(L"TimeLineDeadFadeOut__UpdateFunc", FNAME_Add);
        if (event->GetNamePrivate() != update || event->GetNumParms() != 0) return;
        try {
            constexpr auto Stock = L"/Game/MadeInAbyss/Core/Characters/Enemy/"
                L"BP_EnemyCoreLogic.BP_EnemyCoreLogic_C:TimeLineDeadFadeOut__UpdateFunc";
            if (event != find(Stock) || !usable(receiver) ||
                !receiver->IsA(static_cast<UClass*>(event->GetOuterPrivate()))) return;
            auto* enemy = static_cast<AActor*>(receiver);
            if (loot_native.observe_fade(enemy, enemy_mirror.live_enemy_id(enemy), game_time_ms()) && log) {
                log("Host observed a stock enemy death fade.");
            }
        } catch (...) {
            // Keep stock destruction independent of the shared visual.
        }
    }

    /// Only a damaging local round or arrow touching this exact carrier can interrupt a grab.
    void on_bird_shot(UObject* projectile, UFunction* event, void* frame) {
        if (!active.load() || game_thread.load() != GetCurrentThreadId() || !carrying_bird || !event || !frame) return;
        static const FName hit(L"ReceiveHit", FNAME_Add);
        if (event->GetNamePrivate() != hit || !usable(projectile) || projectile == last_bullet.Get() ||
            projectile->GetFunctionByNameInChain(L"ReceiveHit") != event || projectile->GetWorld() != world_hint) return;
        if (!stock_player_projectile(projectile, pawn_identity.Get()) ||
            enemy_flag(projectile, L"bCanDoDamage") != true) return;
        auto* other = scalar(event, L"Other", L"ObjectProperty", sizeof(UObject*), event->GetParmsSize());
        auto* target = other ? *other->ContainerPtrToValuePtr<UObject*>(frame) : nullptr;
        auto* carrier = applied_enemy_authority.capture ? enemy_mirror.live_enemy(world_hint, carrying_bird) :
                                                        enemy_mirror.visual_enemy(carrying_bird, world_hint);
        if (!carrier || target != carrier) return;
        last_bullet = projectile;
        if (applied_enemy_authority.capture) bullet_hit_carrier = true;
        else {
            if (++shot_serial == 0) ++shot_serial;
            const std::lock_guard<std::mutex> lock(mailbox);
            if (desired_enemy_authority == applied_enemy_authority && !outgoing_bird_shot)
                outgoing_bird_shot = BirdShot{carrying_bird, grip, shot_serial, pvp_local_id};
        }
    }

    /// Relays the host's native melee cue without re-playing it for the host.
    void on_stock_hit(UObject* weapon, UFunction* event, void* frame) noexcept {
        if (!active.load() || game_thread.load() != GetCurrentThreadId() ||
            !map || !weapon || !event || !frame) return;
        static const FName hit(L"BP_OnHit", FNAME_Add);
        if (event->GetNamePrivate() != hit || event->GetNumParms() != 4) return;
        try {
            constexpr auto Stock =
                L"/Game/MadeInAbyss/Core/Items/Holding/BP_HoldingItem_MeleeWeaponBase.BP_HoldingItem_MeleeWeaponBase_C:BP_OnHit";
            if (event != find(Stock) || !usable(weapon) || !weapon->IsA(static_cast<UClass*>(event->GetOuterPrivate()))) return;
            auto* owner = static_cast<AActor*>(object_field(weapon, L"Owner"));
            // Stock supporters can finish a swing after the remote roster is withdrawn.
            if (owner && owner->GetWorld() == world_hint && weapon->GetWorld() == world_hint &&
                (enemy_capture.load() || native_server_save.active()) &&
                (menu_ui::is_a(owner, PlayerClass) || menu_ui::is_a(owner, L"/Script/MadeInAbyss.MIAAISupporterBase")))
                melee_hit_stops.observe(owner);
            if (!enemy_capture.load()) return;
            auto* controller = object_field(owner, L"Controller");
            auto* manager = object_field(owner, L"HoldingItemManagerComponent");
            if (!owner || !controller || object_field(controller, L"Pawn") != owner ||
                object_field(manager, L"CurrentHoldingItem") != weapon || !locally_controlled(controller)) return;
            auto* victim = scalar(event, L"inDamagedActor", L"ObjectProperty", sizeof(UObject*), event->GetParmsSize());
            auto* target = victim ? *victim->ContainerPtrToValuePtr<AActor*>(frame) : nullptr;
            if (!usable(target) || target->GetWorld() != owner->GetWorld()) return;
            const auto id = enemy_mirror.live_enemy_id(target);
            if (!id) return;
            if (const auto effect = capture_stock_weapon_hit(weapon, event, frame, target, map, id)) {
                const std::lock_guard<std::mutex> lock(mailbox);
                if (applied_enemy_authority == desired_enemy_authority && witnessed_hits.size() < MaxPendingPartyHits)
                    witnessed_hits.push_back({*effect, 0});
            }
        } catch (...) {
            // A missed visual cue cannot interrupt the original hit.
        }
    }

    // The stock bullet delivers HitInfo first. Its damage wrapper reaches
    // ReceiveAnyDamage next, where the enemy Blueprint actually subtracts HP.
    void observe_projectile_hit(UObject* receiver, UFunction* event, void* frame, bool finished) {
        auto* field = scalar(event, L"DamageCauser", L"ObjectProperty", sizeof(UObject*), event->GetParmsSize());
        auto* causer = field ? *field->ContainerPtrToValuePtr<UObject*>(frame) : nullptr;
        if (!usable(receiver) || !usable(causer) || !receiver->IsA<AActor>()) return;
        constexpr auto hp = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
        if (finished) {
            if (!shot_contact || !shot_contact->victim.matches(receiver) || !shot_contact->wrapper.matches(causer)) return;
            const auto contact = *shot_contact;
            shot_contact.reset();
            const auto after = native_float(receiver, hp);
            if (!after || *after >= contact.before || contact.effect.map != map ||
                enemy_mirror.live_enemy_id(static_cast<AActor*>(receiver)) != contact.effect.enemy) return;
            const std::lock_guard<std::mutex> lock(mailbox);
            if (applied_enemy_authority == desired_enemy_authority && witnessed_hits.size() < MaxPendingPartyHits)
                witnessed_hits.push_back({contact.effect, 0});
            return;
        }
        if (!menu_ui::is_a(causer, L"/Script/MadeInAbyss.MIADamageCauser")) return;
        auto* attacker = object_field(causer, L"Instigator");
        auto* shot = object_field(causer, L"Causer");
        if (attacker != pawn_identity.Get() || !stock_player_projectile(shot, attacker)) return;
        auto* victim = static_cast<AActor*>(receiver);
        const auto enemy = enemy_mirror.live_enemy_id(victim);
        auto* type = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
        if (!enemy || !usable(type) || victim->GetWorld() != shot->GetWorld()) return;
        const auto hit = companion_hit_point(event, frame, type, victim);
        const auto before = native_float(victim, hp);
        if (!hit || !before || *before <= 0.f) return;
        const auto result = checkpoint_native::struct_record(checkpoint_native::object_record(causer),
            L"AttackResult", L"/Script/MadeInAbyss.AttackResult");
        const bool arrow = menu_ui::is_a(shot, L"/Game/MadeInAbyss/Core/Items/Projectile/BP_Projectile_ArrowBase.BP_Projectile_ArrowBase_C");
        const SharedHitEffect effect{map, enemy, hit->point, stock_blood_rotation(hit->normal),
            static_cast<std::uint8_t>(arrow ? 4 : 3), stock_enemy_blood(victim),
            static_cast<std::uint8_t>(stock_critical_hit(result.type, result.data) ? 2 : 0)};
        shot_contact = ShotContact{EffectIdentity(victim), EffectIdentity(causer), *before, effect};
    }

    /// Mirror native supporter hits separately from player weapons.
    void on_stock_damage(UObject* recipient, UFunction* event, void* frame) noexcept {
        if (!active.load() || !session_running.load() || game_thread.load() != GetCurrentThreadId() ||
            !map || !recipient || !event || !frame) return;
        static const FName damaged(L"OnDamaged", FNAME_Add);
        if (event->GetNamePrivate() != damaged || event->GetNumParms() != 5) return;
        try {
            const bool victim_is_companion = companion_capture.owns(recipient);
            const auto size = event->GetParmsSize();
            auto* source = scalar(event, L"instigatorCharacter", L"ObjectProperty", sizeof(UObject*), size);
            auto* attacker = source ? *source->ContainerPtrToValuePtr<UObject*>(frame) : nullptr;
            if (!victim_is_companion && (!attacker || !enemy_capture.load() || !companion_capture.owns(attacker))) return;
            if (!usable(recipient) || recipient->GetFunctionByNameInChain(L"OnDamaged") != event) return;
            auto* damage = scalar(event, L"damageAmount", L"FloatProperty", sizeof(float), size);
            auto* hit_type = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
            if (!damage || !usable(hit_type)) return;
            const auto value = *damage->ContainerPtrToValuePtr<float>(frame);
            if (!std::isfinite(value) || value <= 0.0f) return;
            auto* victim = static_cast<AActor*>(recipient);
            const auto hit = companion_hit_point(event, frame, hit_type, victim);
            if (!hit) return;
            if (victim_is_companion) {
                companion_capture.observe_damage(victim, hit->point, hit->normal, game_time_ms());
                return;
            }
            const auto enemy = enemy_mirror.live_enemy_id(victim);
            const auto blood = enemy ? stock_enemy_blood(victim) : 0;
            if (!enemy || !blood) return;
            SharedHitEffect effect{map, enemy, hit->point, stock_blood_rotation(hit->normal), 0,
                                   static_cast<std::uint8_t>(blood), 0};
            const std::lock_guard<std::mutex> lock(mailbox);
            if (applied_enemy_authority == desired_enemy_authority && witnessed_hits.size() < MaxPendingPartyHits)
                witnessed_hits.push_back({effect, 0});
        } catch (...) {
            // Visual feedback never changes the stock hit or damage result.
        }
    }

    /// Contains bridge exceptions within the UE4SS lifecycle callback.
    void on_tick(AActor* actor) noexcept {
        const auto thread = GetCurrentThreadId();
        const auto bound_thread = game_thread.load();
        if ((bound_thread && bound_thread != thread) || busy.test_and_set()) {
            return;
        }
        /// Prevent reentry when a reflected call immediately ticks or registers an actor.
        try {
            tick(actor, thread);
        } catch (const std::exception& error) {
            report(error.what());
        } catch (...) {
            report("Unexpected game integration failure.");
        }
        busy.clear();
    }
};

GameBridge::GameBridge(Log log) : impl_(std::make_shared<Impl>(log)) {}
GameBridge::~GameBridge() { stop(); }

void GameBridge::start() {
    auto shared = impl_;
    if (shared->registered) {
        return;
    }
    if (!AActor::TickInternal.is_ready() || !pin_callbacks()) {
        shared->report("UE4SS actor tick discovery is unavailable.");
        return;
    }
    // Never keep the bridge alive solely for a behavior-tree query.
    static std::atomic<std::weak_ptr<Impl>> current;
    current.store(shared);
    guest_spawn_native::has_visitor.store([](UObject* node, UObject* behavior) {
        const auto state = current.load().lock();
        return state && state->active.load() && state->session_running.load() && state->enemy_capture.load() &&
            state->game_thread.load() == GetCurrentThreadId() && state->guest_targets.has_active_lease() &&
            PlayerZeroEnemyTargets::table_visitor(node, behavior, state->world_hint, state->map, state->guest_targets);
    });
    const auto options = [](const wchar_t* name) {
        return Hook::FCallbackOptions{false, false, L"AbyssMultiplayer", name};
    };
    auto& [tick, init, begin, event_pre, event_post, engine_tick] = shared->callbacks;
    tick = Hook::RegisterAActorTickPostCallback([shared](auto& hook, AActor* actor, float) {
        if (shared->active.load()) shared->on_tick(actor);
        else shared->shutdown_tick(hook);
    }, options(L"Gameplay pawn tick"));
    if (tick == Hook::ERROR_ID) {
        shared->report("UE4SS actor tick hook could not be installed.");
        return;
    }
    if (AGameModeBase::InitGameStateInternal.is_ready()) {
        init = Hook::RegisterInitGameStatePreCallback([shared](auto&, AGameModeBase* mode) {
            shared->on_init_game_state(mode);
        }, options(L"Install stock spawn gate"));
    }
    if (AActor::BeginPlayInternal.is_ready()) {
        begin = Hook::RegisterBeginPlayPostCallback([shared](auto&, AActor* actor) {
            shared->on_begin_play(actor);
        }, options(L"Observe stock actor creation"));
    }
    if (UObject::ProcessEventInternal.is_ready()) {
        shared->combo_tick = function(L"/Script/MadeInAbyss.MIAGA_Player_Combo:OnTick", 1, 8);
        event_pre = Hook::RegisterProcessEventPreCallback([shared](auto& hook, UObject* receiver, UFunction* notify, void* frame) {
            static const FName edit(L"FinishedNameEditable", FNAME_Add);
            if (notify && notify->GetNamePrivate() == edit && shared->active.load() &&
                native_server_save.name_commit(receiver, notify, frame, false)) {
                hook.PreventOriginalFunctionCall();
                return;
            }
            try { shared->before_stock_title(receiver, notify); }
            catch (...) { shared->report("Could not restore the stock title save state."); }
            try {
                if (shared->before_menu_key(receiver, notify, frame) || shared->before_title_key(receiver, notify, frame)) {
                    hook.PreventOriginalFunctionCall();
                    return;
                }
            } catch (...) { shared->report("Could not select the multiplayer title entry."); }
            try {
                if (shared->before_settings_key(receiver, notify, frame)) {
                    hook.PreventOriginalFunctionCall();
                    return;
                }
            } catch (...) { shared->report("Could not switch the Multiplayer Options tab."); }
            if (shared->handle_stock_player_death(receiver, notify)) {
                hook.PreventOriginalFunctionCall();
                return;
            }
            if (shared->active.load() && shared->game_thread.load() == GetCurrentThreadId()) {
                if (auto* strike = OzenGuestStrike::current) {
                    try { strike->observe(receiver, notify, frame); }
                    catch (...) { /* Leave native damage handling intact. */ }
                }
                if (shared->ozen_party.skip_catch(receiver, notify, frame)) {
                    hook.PreventOriginalFunctionCall();
                    return;
                }
                if (shared->emotes.defer_fidget(receiver, notify, shared->pawn_hint)) {
                    hook.PreventOriginalFunctionCall();
                    return;
                }
                const auto& authority = shared->applied_enemy_authority;
                if (notify && notify == shared->combo_tick && authority.remote && !authority.capture &&
                    authority.map == shared->map && shared->session_running.load()) {
                    try { shared->face_guest_combo(receiver); }
                    catch (...) { /* Allow the original native turn to proceed. */ }
                }
                if (authority.capture && !authority.remote && !authority.generation && authority.map == shared->map &&
                    shared->session_running.load() && shared->enemy_capture.load() &&
                    (PlayerZeroEnemyTargets::keep_wall_occupant(receiver, notify, frame, shared->pawn_hint,
                         shared->world_hint, shared->map, shared->guest_targets) ||
                     shared->guest_spawn_authority.defer_end(receiver, notify, shared->pawn_hint, shared->world_hint,
                                                             shared->map, [&] { return shared->spawn_visitors(); }) ||
                     (!shared->pvp_rule.load() &&
                      shared->live_support.before_event(receiver, notify, frame, shared->pawn_hint, shared->world_hint,
                                                        shared->map, shared->guest_targets, shared->enemy_mirror)))) {
                    hook.PreventOriginalFunctionCall();
                    return;
                }
                try {
                    if (shared->session_running.load() && shared->bamboo_traps.intercept(receiver, notify, frame,
                            shared->pawn_hint, shared->world_hint, shared->guest_targets)) {
                        hook.PreventOriginalFunctionCall();
                        return;
                    }
                } catch (...) { /* Preserve local stock handling on an unavailable binding. */ }
                if (shared->guest_targets.owns_local_overlap(notify, frame)) {
                    hook.PreventOriginalFunctionCall();
                    return;
                }
                try { shared->before_server_save_event(receiver, notify, frame); }
                catch (...) { shared->report("The stock save event could not be handled safely."); }
                if (shared->session_running.load()) {
                    shared->player_throws.before_stop(receiver, notify);
                    try {
                        if (authority.remote && !authority.capture && authority.map == shared->map &&
                            SharedLootNative::decline_local_ore(receiver, notify, frame, shared->pawn_identity, shared->world_hint)) {
                            hook.PreventOriginalFunctionCall();
                            return;
                        }
                        shared->loot_native.on_mining_hit(receiver, notify, shared->pawn_identity, shared->world_hint);
                    }
                    catch (...) { /* The normal mining census can still observe the animation. */ }
                }
                try { shared->observe_challenge_victory(receiver, notify, frame); } catch (...) { /* Preserve the stock event. */ }
                shared->loot_prompt.stock_event(receiver, notify);
                if (const auto source = shared->loot_prompt.activation(receiver, notify)) {
                    shared->stock_loot_request = source;
                }
            }
            shared->on_footstep(notify, frame, false);
            shared->on_stock_hit(receiver, notify, frame);
            try { shared->on_bird_shot(receiver, notify, frame); } catch (...) { /* Continue native bullet handling. */ }
            shared->on_stock_damage(receiver, notify, frame);
            try { shared->watch_guest_target_damage(receiver, notify, frame, false); }
            catch (...) { shared->native_enemy_receipts.clear(); }
        }, options(L"Observe stock events before dispatch"));
        if (event_pre != Hook::ERROR_ID) {
            event_post = Hook::RegisterProcessEventPostCallback([shared](auto&, UObject* receiver, UFunction* notify, void* frame) {
                try { shared->after_title_event(receiver, notify, frame); }
                catch (...) { shared->report("Could not update the multiplayer title entry."); }
                try { shared->after_settings_event(receiver, notify); }
                catch (...) { shared->report("Could not update the Multiplayer Options tab."); }
                const auto thread = shared->game_thread.load();
                if (shared->active.load() && (!thread || thread == GetCurrentThreadId())) {
                    try {
                        if (thread && native_server_save.active())
                            native_server_save.after_slot_list(receiver, notify, shared->log);
                        shared->stock_load.after_event(receiver, notify, shared->session_running.load());
                        if (shared->session_running.load()) shared->player_throws.threw(receiver, notify, frame);
                        if (shared->pause_multiplayer.after_event(receiver, notify, frame, shared->log))
                            shared->open_pause_multiplayer();
                    } catch (...) { shared->report("Could not update the pause Multiplayer row."); }
                }
                if (shared->active.load() && shared->menu_surface.load() != Impl::MenuSurface::closed &&
                    (!thread || thread == GetCurrentThreadId())) {
                    try { shared->multiplayer_menu.button_event(receiver, notify); }
                    catch (...) { shared->report("A multiplayer menu action could not be completed."); }
                }
                shared->on_footstep(notify, frame, true);
                shared->on_projectile_end(receiver, notify, frame);
                shared->on_enemy_death_fade(receiver, notify);
                try { shared->watch_guest_target_damage(receiver, notify, frame, true); }
                catch (...) { shared->native_enemy_receipts.clear(); }
                shared->after_stock_menu(receiver, notify);
                shared->after_stock_hud(receiver, notify);
            }, options(L"Observe stock events after dispatch"));
            if (event_post == Hook::ERROR_ID) Hook::UnregisterCallback(std::exchange(event_pre, Hook::ERROR_ID));
        }
        shared->footstep_hook = event_post != Hook::ERROR_ID;
        shared->proxy_death_guard = event_pre != Hook::ERROR_ID;
    }
    if (event_post != Hook::ERROR_ID && UEngine::TickInternal.is_ready()) {
        engine_tick = Hook::RegisterEngineTickPostCallback([shared](auto& hook, UEngine*, float, bool) {
            if (!shared->active.load()) return shared->shutdown_tick(hook);
            if (!shared->bind_game_thread(GetCurrentThreadId())) return;
            Impl::sync_challenge_aim(shared, shared->session_running.load() && shared->ozen_party.redirecting());
            // The stock service bypasses ProcessEvent and can clear TargetActor after pawn tick.
            if (std::exchange(shared->check_support_after_ai, false) &&
                shared->session_running.load() && shared->enemy_capture.load() && !shared->pvp_rule.load()) {
                try {
                    auto* pawn = static_cast<AActor*>(shared->pawn_identity.Get());
                    if (pawn && pawn == shared->pawn_hint && guest_combat_world(pawn, shared->world_hint))
                        shared->live_support.refresh_targets(pawn, shared->world_hint, shared->map,
                                                            shared->guest_targets, shared->enemy_mirror, false);
                } catch (...) { shared->report("Could not recheck the guest companion's combat target."); }
            }
            try { shared->pump_server_save(); shared->update_guest_cover(); }
            catch (...) { shared->report("A dedicated multiplayer save could not be serviced."); }
            try { shared->tick_title_menu(); }
            catch (const std::exception& error) { shared->report(error.what()); }
            catch (...) { shared->report("Could not refresh the title multiplayer menu."); }
            try { shared->tick_social(); }
            catch (...) {
                shared->chat.detach(true);
                shared->emotes.clear(true);
                shared->social.store(SocialInput::none);
                shared->report("Closed party chat after a widget failure.");
            }
            if (!shared->settings_tab.selected()) return;
            try {
                if (auto* owner = shared->settings_owner.Get(); owner && shared->settings_tab.accepts_input()) {
                    shared->tick_multiplayer_menu(owner);
                    shared->sync_stock_menu_pause(static_cast<AActor*>(shared->pawn_identity.Get()));
                } else {
                    shared->select_settings_tab(false, false); // Keep focus on the stock dialog or key capture.
                }
            } catch (...) { shared->report("Multiplayer Options could not refresh."); }
        }, options(L"Refresh the Settings page during stock pause"));
    }
    // The common Kismet spawn calls also cover projectiles and hazards
    // that have no particle on the attack montage. Never run their graph on a viewer.
    for (const bool attached : {false, true}) {
        auto* call = function(attached ? L"/Script/Engine.GameplayStatics:SpawnEmitterAttached" :
                                        L"/Script/Engine.GameplayStatics:SpawnEmitterAtLocation", attached ? 11 : 9, 96, true);
        if (!call || call->GetOuterPrivate() != find(L"/Script/Engine.GameplayStatics")) continue;
        auto* parent = scalar(call, attached ? L"AttachToComponent" : L"WorldContextObject",
                              L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        if (!parent || !scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize())) continue;
        auto& observer = shared->emitter_hooks[attached ? 1 : 0];
        observer.call = call;
        observer.id = call->RegisterPostHook([shared, call, parent](UnrealScriptFunctionCallableContext& event, void*) {
            if (!shared->enemy_capture.load() || !shared->active.load() ||
                shared->game_thread.load() != GetCurrentThreadId() || !event.RESULT_DECL ||
                event.TheStack.Node() != call || !event.TheStack.Locals()) return;
            try {
                auto* context = *parent->ContainerPtrToValuePtr<UObject*>(event.TheStack.Locals());
                shared->encounter_effects.emitted(context, *static_cast<UObject**>(event.RESULT_DECL),
                    shared->world_hint, shared->map, shared->enemy_mirror);
            } catch (...) { /* Do not interfere with stock particle dispatch. */ }
        }, nullptr);
    }
    auto* significance = function(L"/Script/MadeInAbyss.MIASignificanceManagerComponent:UpdateSignificance", 1, sizeof(FScriptArray));
    if (significance) {
        auto* views = scalar(significance, L"Viewpoints", L"ArrayProperty", sizeof(FScriptArray), significance->GetParmsSize());
        auto* inner = views ? static_cast<FArrayProperty*>(views)->GetInner() : nullptr;
        if (inner && inner->GetElementSize() == sizeof(ItemTransform) &&
            inner->GetClass().GetFName().ToString() == L"StructProperty" &&
            static_cast<FStructProperty*>(inner)->GetStruct().Get() == find(L"/Script/CoreUObject.Transform")) {
            shared->significance_query = significance;
            shared->significance_hook = significance->RegisterPreHook([shared, views](UnrealScriptFunctionCallableContext& call, void*) {
                shared->include_party_views(call, views);
            }, nullptr);
        }
    }
    if (shared->significance_hook == InvalidCallbackId && shared->log)
        shared->log("Stock character visibility hook unavailable. Keeping local viewpoint only.");
    // Sleeping calls this native predicate directly from Kismet, bypassing ProcessEvent.
    auto* query = function(L"/Script/MadeInAbyss.MIAEnemyAIController:PlayerIsInsideTerritory", 1, 8);
    if (query && scalar(query, L"ReturnValue", L"BoolProperty", sizeof(bool), query->GetParmsSize())) {
        shared->territory_query = query;
        shared->territory_hook = query->RegisterPostHook([shared](UnrealScriptFunctionCallableContext& call, void*) {
            if (!call.RESULT_DECL || *static_cast<bool*>(call.RESULT_DECL) || !shared->active.load() ||
                !shared->session_running.load() || shared->game_thread.load() != GetCurrentThreadId() ||
                !shared->applied_enemy_authority.capture || shared->applied_enemy_authority.map != shared->map) return;
            // UE4SS can provide a separate parameter frame for the native call.
            auto* caller = call.TheStack.Object() == call.Context ? call.TheStack.PreviousFrame() : &call.TheStack;
            if (caller && guest_combat_world(shared->pawn_hint, shared->world_hint) &&
                PlayerZeroEnemyTargets::can_wake(caller->Object(), call.Context, shared->world_hint, shared->pawn_hint,
                    shared->map, shared->guest_targets, shared->enemy_mirror)) call.SetReturnValue(true);
        }, nullptr);
    }
    auto* nearby = function(L"/Script/MadeInAbyss.MIASpawnManager:FindNearbyEnemy", 2, 24);
    if (nearby && nearby->GetOuterPrivate() == find(L"/Script/MadeInAbyss.MIASpawnManager")) {
        const auto size = nearby->GetParmsSize();
        auto* source = scalar(nearby, L"Actor", L"ObjectProperty", sizeof(AActor*), size);
        if (source && scalar(nearby, L"ReturnValue", L"ObjectProperty", sizeof(AActor*), size)) {
            shared->nearby_query = nearby;
            shared->nearby_hook = shared->nearby_query->RegisterPostHook([shared, source](UnrealScriptFunctionCallableContext& call, void*) {
                if (!shared->active.load() || !shared->session_running.load() || shared->game_thread.load() != GetCurrentThreadId() ||
                    !call.RESULT_DECL || !call.TheStack.Locals() || call.TheStack.Node() != shared->nearby_query) return;
                const auto& owner = shared->applied_enemy_authority;
                if (!owner.map || owner.map != shared->map) return;
                auto* ally = *source->ContainerPtrToValuePtr<AActor*>(call.TheStack.Locals());
                auto* target = *static_cast<AActor**>(call.RESULT_DECL);
                if (owner.capture) {
                    if (owner.remote || owner.generation || !shared->enemy_capture.load() || shared->pvp_rule.load() ||
                        shared->enemy_mirror.roster().map != owner.map) return;
                    auto* leader = shared->live_support.guest_leader(ally, shared->pawn_hint, shared->world_hint,
                                                                    owner.map, shared->guest_targets);
                    if (!leader || !guest_combat_world(shared->pawn_hint, shared->world_hint)) return;
                    const auto choice = PlayerZeroEnemyTargets::supporter_enemy(ally, leader, shared->pawn_hint,
                        shared->world_hint, shared->enemy_mirror, target);
                    if (choice && *choice != target) call.SetReturnValue(*choice);
                } else if (owner.remote && shared->guest_enemy_view.count() &&
                    shared->companion_capture.reject_parked_enemy(ally, target, shared->world_hint, shared->guest_enemy_view))
                    call.SetReturnValue(static_cast<AActor*>(nullptr));
            }, nullptr);
        }
    }
    // Player Is Far is a local Blueprint call. Correct its native distance result
    // before the task locks bIsPlayAction and starts the supporter's leave fade.
    auto* distance = function(L"/Script/MadeInAbyss.LibMovement:GetDistanceToTarget", 6, 32, true);
    if (distance) {
        const auto size = distance->GetParmsSize();
        auto* from = scalar(distance, L"MyActor", L"ObjectProperty", sizeof(AActor*), size);
        auto* to = scalar(distance, L"TargetActor", L"ObjectProperty", sizeof(AActor*), size);
        auto* radii = static_cast<FBoolProperty*>(scalar(distance, L"bIncludeCapsuleRadius", L"BoolProperty", 1, size));
        auto* planar = static_cast<FBoolProperty*>(scalar(distance, L"bDistance2D", L"BoolProperty", 1, size));
        auto* offset = scalar(distance, L"ForwardOffset", L"FloatProperty", sizeof(float), size);
        if (from && to && radii && planar && offset && scalar(distance, L"ReturnValue", L"FloatProperty", sizeof(float), size)) {
            shared->crouch_distance_query = distance;
            shared->crouch_distance_hook = distance->RegisterPostHook(
                [shared, from, to, radii, planar, offset](UnrealScriptFunctionCallableContext& call, void*) {
                    auto& frame = call.TheStack;
                    if (!shared->active.load() || !shared->session_running.load() || !shared->enemy_capture.load() ||
                        shared->pvp_rule.load() || shared->game_thread.load() != GetCurrentThreadId() ||
                        !call.RESULT_DECL || frame.Node() != shared->crouch_distance_query || frame.Code() || !frame.Locals()) return;
                    const auto& owner = shared->applied_enemy_authority;
                    if (!owner.capture || owner.remote || owner.generation || !owner.map || owner.map != shared->map) return;
                    auto* caller = frame.PreviousFrame();
                    static const FName check_distance(L"Player Is Far", FNAME_Add);
                    if (!caller || !usable(caller->Node()) || caller->Node()->GetNamePrivate() != check_distance ||
                        caller->Node()->GetPathName() != L"/Game/MadeInAbyss/Characters/Supporter/AI/BTTask_SupporterCrouching.BTTask_SupporterCrouching_C:Player Is Far") return;
                    auto* args = frame.Locals();
                    auto* ally = *from->ContainerPtrToValuePtr<AActor*>(args);
                    auto* task = caller->Object();
                    if (!ally || object_field(task, L"RefAIChara") != ally ||
                        object_field(task, L"AIOwner") != object_field(ally, L"Controller") ||
                        *to->ContainerPtrToValuePtr<AActor*>(args) != shared->pawn_hint ||
                        radii->GetPropertyValueInContainer(args) || planar->GetPropertyValueInContainer(args) ||
                        *offset->ContainerPtrToValuePtr<float>(args) != 0.f) return;
                    auto* leader = shared->live_support.guest_leader(ally, shared->pawn_hint, shared->world_hint,
                                                                    owner.map, shared->guest_targets);
                    if (!leader || !guest_combat_world(shared->pawn_hint, shared->world_hint)) return;
                    const auto gap = std::sqrt(loot_distance_squared(actor_pose(ally), actor_pose(leader)));
                    if (std::isfinite(gap)) call.SetReturnValue(gap);
                }, nullptr);
        }
    }
    // Stock balloon UI can call MakeSaveData directly from Kismet.
    auto* make = function(L"/Script/MadeInAbyss.MIAGameInstance:MakeSaveData",1,8);
    if (make && make->GetOuterPrivate()==find(L"/Script/MadeInAbyss.MIAGameInstance")) {
        shared->rope_save_query=make;
        shared->rope_save_hook=make->RegisterPreHook([shared](UnrealScriptFunctionCallableContext& call,void*) {
            if (shared->active.load() && shared->game_thread.load()==GetCurrentThreadId() &&
                call.Context==native_server_save.instance()) shared->loot_native.clear_ropes(true);
        }, nullptr);
        if (shared->rope_save_hook!=InvalidCallbackId) shared->loot_native.allow_borrowed_ropes();
    }
    shared->registered = true;
    shared->active.store(true);
    if (shared->log) {
        shared->log("Game bridge ready. Enter a playable map.");
    }
}

void GameBridge::stop() {
    if (!impl_->active.exchange(false)) return; // Explicit stop and the destructor share a single retirement.
    impl_->ozen_party.stop_guard();
    impl_->session_running.store(false);
    impl_->enemy_capture.store(false);
    // Engine tick continues through the stock pause menu. Keep exactly one
    // callback (and its shared bridge) until the game thread releases the seats.
    auto& engine = impl_->callbacks.back();
    const auto tick = std::exchange(engine != Hook::ERROR_ID ? engine : impl_->callbacks.front(), Hook::ERROR_ID);
    for (auto& callback : impl_->callbacks) {
        if (callback != Hook::ERROR_ID) Hook::UnregisterCallback(std::exchange(callback, Hook::ERROR_ID));
    }
    const auto thread = impl_->game_thread.load();
    if (!thread) impl_->release_script_hooks();
    if (thread && (thread != GetCurrentThreadId() || !impl_->try_finish_shutdown())) {
        impl_->cleanup_queued.store(true);
    } else if (tick != Hook::ERROR_ID) {
        Hook::UnregisterCallback(tick);
    }
    std::lock_guard<std::mutex> lock(impl_->mailbox);
    impl_->spawn_role = Impl::SpawnRole::idle;
    impl_->heal_map_.store(0);
    impl_->apply_spawn_role_locked();
    impl_->desired.clear();
    impl_->desired_health.clear();
    impl_->menu_view.reset();
    impl_->menu_commands.clear();
    impl_->menu_surface.store(Impl::MenuSurface::closed);
    impl_->desired_enemies = {};
    impl_->clear_authority_mailbox_locked();
    impl_->incoming_loot_grants.clear();
    impl_->local_loot_request = 0;
    impl_->loot_button.store(false);
    impl_->local.reset();
    impl_->restore_request.reset();
    impl_->restore_result.reset();
}

std::optional<LocalPlayer> GameBridge::local_player(RetryHold* retry) const {
    if (retry) *retry = {};
    if (!impl_->active.load()) {
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(impl_->mailbox);
    if (const auto& death = impl_->player_death) {
        if (retry) *retry = {death->host_loot, death->owner_enemies ? death->map : 0, true};
        return std::nullopt;
    }
    auto player = impl_->local;
    if (player && game_time_ms() - impl_->local_at >= PawnTickGap) {
        settle_locomotion(*player);
    }
    return player;
}

void GameBridge::request_restore(PlayerCheckpoint checkpoint, bool same_map_only, bool joining, bool reload_world,
                                 bool guest_character) {
    const std::lock_guard<std::mutex> lock(impl_->mailbox);
    if (guest_character && native_server_save.active()) native_server_save.protect_guest(true);
    impl_->heal_map_.store(0);
    impl_->restore_request.reset();
    impl_->restore_result.reset();
    if (!impl_->active.load() || !checkpoint.map || !supported_level(checkpoint.level) ||
        (checkpoint.campaign != Campaign::hello && checkpoint.campaign != Campaign::deep) ||
        !finite(checkpoint.pose) || !valid_player_details(checkpoint)) {
        impl_->restore_result = false;
        return;
    }
    // A local warp should keep this map's party, enemies and loot active while the pawn is moving.
    // A hosted save can open before the first pawn tick. restore_player rechecks world and campaign.
    if (same_map_only && (impl_->local || !checkpoint.live || !joining)) {
        if (!impl_->local || impl_->local->map != checkpoint.map || impl_->local->level != checkpoint.level ||
            impl_->local->campaign != checkpoint.campaign) {
            impl_->restore_result = false;
            return;
        }
        settle_locomotion(*impl_->local);
    } else {
        impl_->local.reset();
    }
    impl_->restore_request = Impl::RestoreRequest{checkpoint, game_time_ms() + RestoreTimeout,
                                                  ++impl_->restore_generation, false, same_map_only, joining};
    impl_->restore_request->reload_world = reload_world && !same_map_only && !joining;
    impl_->restore_request->guest_character = guest_character;
}

void GameBridge::request_heal(MapId map, bool self) {
    const std::lock_guard<std::mutex> lock(impl_->mailbox);
    const auto role = self ? Impl::SpawnRole::host : Impl::SpawnRole::guest;
    if (map && impl_->active.load() && impl_->spawn_role == role && !impl_->restore_request &&
        impl_->local && impl_->local->map == map) impl_->heal_map_.store(map);
}

void GameBridge::request_menu(bool toggle, bool close, bool escape) {
    if (toggle) impl_->menu_toggle_until.store(game_time_ms() + PawnTickGap);
    if (close) impl_->menu_close.store(true);
    if (escape && impl_->menu_surface.load() != Impl::MenuSurface::closed) impl_->menu_escape.store(true);
}

void GameBridge::publish_menu(MenuView view) {
    // The session pump is the only publisher. Compare without holding up the game thread.
    std::shared_ptr<const MenuView> previous;
    {
        const std::lock_guard lock(impl_->mailbox);
        previous = impl_->menu_view;
    }
    if (!previous || *previous == view) return;
    auto snapshot = std::make_shared<const MenuView>(std::move(view));
    const std::lock_guard lock(impl_->mailbox);
    if (impl_->active.load()) impl_->menu_view = std::move(snapshot);
}

void GameBridge::publish_title_version(std::wstring text) {
    const std::lock_guard lock(impl_->mailbox);
    impl_->title_version = std::move(text);
    impl_->title_version_changed.store(true);
}

SocialInput GameBridge::social_input() const { return impl_->social.load(); }

void GameBridge::request_chat(ChatKey key) { impl_->chat_key.store(key); }

void GameBridge::publish_chat(ChatLine line) {
    const std::lock_guard lock(impl_->mailbox);
    if (impl_->incoming_chat.size() >= 2 * MaxPlayers) return;
    impl_->incoming_chat.push_back(std::move(line));
    impl_->chat_pending.store(true);
}

std::wstring GameBridge::take_chat_entry() { return impl_->take(impl_->outgoing_chat); }

void GameBridge::reset_chat() {
    const std::lock_guard lock(impl_->mailbox);
    impl_->incoming_chat.clear();
    impl_->outgoing_chat.clear();
    impl_->chat_key.store(ChatKey::none);
    ++impl_->chat_epoch;
}

bool GameBridge::menu_open() const {
    return impl_->menu_surface.load() != Impl::MenuSurface::closed;
}

bool GameBridge::public_browser_visible() const {
    return impl_->menu_surface.load() == Impl::MenuSurface::browser;
}

bool GameBridge::title_menu_ready() const {
    return impl_->title_multiplayer_ready.load();
}

std::vector<MenuCommand> GameBridge::take_menu_commands() {
    return impl_->take(impl_->menu_commands);
}

void GameBridge::cover_guest_join(bool waiting) {
    const std::lock_guard lock(impl_->mailbox);
    waiting = waiting && impl_->spawn_role == Impl::SpawnRole::guest;
    // Allow one native save load and one checkpoint travel. A lost reply cannot trap the viewer.
    impl_->guest_cover_until.store(waiting ? game_time_ms() + 2 * RestoreTimeout + 5000 : 0);
}

void GameBridge::request_checkpoint_retry() {
    const std::lock_guard lock(impl_->mailbox);
    if (impl_->spawn_role == Impl::SpawnRole::guest)
        impl_->checkpoint_retry_until.store(game_time_ms() + 90000);
}

bool GameBridge::request_server_save(ServerSaveCommand command) {
    const bool starting = command.operation == ServerSaveOperation::launch;
    const bool cloning = command.operation == ServerSaveOperation::duplicate;
    if ((starting || cloning) && !valid_server_save_slot(command.slot)) return false;
    if (cloning && (!valid_server_save_slot(command.destination) || command.destination == command.slot)) return false;
    if (!impl_->active.load()) return false;
    const std::lock_guard lock(impl_->mailbox);
    if (impl_->server_save_commands.size() >= 8) return false;
    impl_->server_save_commands.push_back(std::move(command));
    return true;
}

void GameBridge::cancel_server_launch(std::uint64_t request) {
    const std::lock_guard lock(impl_->mailbox);
    std::erase_if(impl_->server_save_commands, [request](const ServerSaveCommand& command) {
        return command.operation == ServerSaveOperation::launch && command.request == request;
    });
}

std::optional<ServerSaveResult> GameBridge::take_server_save_result() {
    const std::lock_guard lock(impl_->mailbox);
    if (impl_->server_save_results.empty()) return std::nullopt;
    const auto result = impl_->server_save_results.front();
    impl_->server_save_results.erase(impl_->server_save_results.begin());
    return result;
}

bool GameBridge::server_save_active() const {
    return native_server_save.active();
}

void GameBridge::cancel_restore() {
    const std::lock_guard<std::mutex> lock(impl_->mailbox);
    impl_->heal_map_.store(0);
    impl_->restore_request.reset();
    impl_->restore_result.reset();
}

std::optional<bool> GameBridge::take_restore_result() {
    const std::lock_guard<std::mutex> lock(impl_->mailbox);
    if (impl_->restore_request && game_time_ms() >= impl_->restore_request->deadline) {
        impl_->restore_request.reset();
        impl_->restore_result = false;
    }
    return std::exchange(impl_->restore_result, std::nullopt);
}

void GameBridge::exchange_party(Session& session) {
    impl_->fight_offer.store(session.fight_offer());
    std::vector<RemotePlayer> updates;
    std::vector<SceneCue> outgoing;
    std::vector<SupportMessage> support;
    auto received = session.take_support();
    auto incoming = session.take_scene_cues();
    {
        const std::lock_guard lock(impl_->mailbox);
        outgoing.swap(impl_->outgoing_cues);
        support.swap(impl_->outgoing_support);
        for (auto& message : received) {
            if (impl_->incoming_support.size() >= MaxGuests * MaxStockCompanions * 2) break;
            impl_->incoming_support.push_back(std::move(message));
        }
        if (!incoming.empty()) {
            const auto deadline = game_time_ms() + 300; // Do not play a backlog of stale impacts after a loading screen.
            for (const auto& cue : incoming) {
                if (impl_->incoming_cues.size() >= MaxSceneCues) break;
                impl_->incoming_cues.push_back({cue, deadline});
            }
        }
        updates.swap(impl_->guardian_updates);
    }
    for (const auto& message : support) session.send_support(message);
    for (const auto& cue : outgoing) session.publish_scene_cue(cue);
    if (!updates.empty()) session.update_guards(updates);
    auto parties = session.orphaned_parties();
    const std::lock_guard lock(impl_->mailbox);
    impl_->guardian_parties = std::move(parties);
}

void GameBridge::publish_remotes(std::vector<RemotePlayer> players, std::vector<PeerHealth> health,
                                 std::vector<StockProjectileEvent> projectiles, std::vector<SharedHitEffect> hits,
                                 std::vector<SilkfangTrap> traps) {
    if (!impl_->active.load()) {
        return;
    }
    if (players.size() > MaxGuests) {
        players.resize(MaxGuests);
    }
    std::lock_guard<std::mutex> lock(impl_->mailbox);
    const auto host = std::find_if(players.begin(), players.end(), [&](const RemotePlayer& peer) {
        return impl_->enemy_host && peer.peer == impl_->enemy_host && peer.map == impl_->enemy_authority_map;
    });
    const auto appearance = host != players.end() ? host->appearance : 0;
    if (appearance != impl_->incoming_projectile_appearance) {
        impl_->incoming_projectiles.clear();
        impl_->incoming_silkfang_traps.clear();
        impl_->observed_hits.clear();
        impl_->incoming_projectile_appearance = appearance;
    }
    if (appearance) {
        for (auto& event : projectiles) {
            if (impl_->incoming_projectiles.size() >= MaxStockProjectiles * 2) break;
            if (event.map == host->map) impl_->incoming_projectiles.push_back(std::move(event));
        }
        for (const auto& effect : hits) {
            if (impl_->observed_hits.size() >= MaxPendingEnemyHits) break;
            if (effect.map == host->map) impl_->observed_hits.push_back(effect);
        }
        for (const auto& trap : traps) {
            if (impl_->incoming_silkfang_traps.size() >= MaxPendingEnemyHits) break;
            if (trap.map == host->map) impl_->incoming_silkfang_traps.push_back(trap);
        }
    }
    const bool occupancy_changed = players.empty() != impl_->desired.empty();
    impl_->desired = std::move(players);
    if (occupancy_changed) impl_->apply_spawn_role_locked();
    impl_->desired_health = std::move(health);
}

std::shared_ptr<const EnemyView> GameBridge::local_enemies(std::uint32_t generation) const {
    static const auto empty = std::make_shared<const EnemyView>(); // A clear remains distinct from a stalled sample.
    const std::lock_guard<std::mutex> lock(impl_->mailbox);
    if (impl_->player_death && impl_->player_death->owner_enemies) return {};
    if (impl_->desired_enemy_authority.generation != generation) return {}; // Do not publish a prior lease's native sample.
    if (!impl_->desired_enemy_authority.capture || !impl_->local || !impl_->local_enemy_view ||
        impl_->local->map != impl_->local_enemy_view->map) {
        return empty;
    }
    if (game_time_ms() - impl_->local_at > PawnTickGap) {
        return {};
    }
    return impl_->local_enemy_view;
}

void GameBridge::set_spawn_role(SessionRole role) {
    const std::lock_guard<std::mutex> lock(impl_->mailbox);
    if (role != SessionRole::guest) impl_->guest_cover_until.store(0);
    if (role != SessionRole::guest) impl_->checkpoint_retry_until.store(0);
    if (!impl_->active.load()) return;
    // A full bag can defer a grant across travel or authority handoff, never across lobbies.
    if (impl_->spawn_role != role || role == SessionRole::idle) {
        impl_->stamp_reset = true;
        impl_->stamp_seed.reset();
        impl_->stamp_board.reset();
        impl_->stamp_edits.clear();
        impl_->incoming_loot_grants.clear();
        impl_->host_loot_grants.clear();
        impl_->loot_receipts.clear();
        impl_->reset_loot_inventory = true;
    }
    if (impl_->spawn_role != role) {
        impl_->clear_authority_mailbox_locked();
        impl_->guardian_parties.clear();
        impl_->guardian_updates.clear();
        impl_->carry_fallen_enabled.store(false);
        impl_->desired_bodies.clear();
        impl_->reported_bodies.clear();
        impl_->heal_map_.store(0);
        impl_->desired_enemy_authority = {};
        impl_->desired_enemies = {};
        impl_->player_death.reset();
    }
    impl_->spawn_role = role;
    impl_->apply_spawn_role_locked();
}

void GameBridge::publish_enemies(bool connected, EnemyAuthority authority, PeerId host, MapId host_map,
                                const EnemyView& view, const EnemyView& restore_seed, RopeSeed ropes, float raid_seconds) {
    if (!impl_->active.load()) {
        return;
    }
    impl_->session_running.store(connected);
    if (!connected || !authority.map) authority = {};
    std::shared_ptr<const EnemyView> snapshot;
    if (authority.remote && view.map == authority.map) {
        {
            const std::lock_guard lock(impl_->mailbox);
            snapshot = impl_->desired_enemies;
        }
        // Motion and immutable cosmetic details can change independently of the roster revision.
        const auto same_row = [](const EnemyVisual& a, const EnemyVisual& b) {
            return a.id == b.id && a.pose == b.pose && a.health == b.health && a.animation == b.animation &&
                   a.vine_aim == b.vine_aim && a.moth_variant == b.moth_variant && a.presentation == b.presentation &&
                   a.carry == b.carry && a.carry_visit == b.carry_visit && a.flight_angles == b.flight_angles &&
                   a.settling == b.settling && a.landed == b.landed && a.fade == b.fade &&
                   a.spawn_anchor == b.spawn_anchor && a.mesh == b.mesh && a.swim_scale == b.swim_scale;
        };
        if (!snapshot || snapshot->map != view.map || !std::ranges::equal(snapshot->enemies, view.enemies, same_row)) {
            snapshot = std::make_shared<const EnemyView>(view);
        }
    }
    const std::lock_guard lock(impl_->mailbox);
    if (auto& death = impl_->player_death; death && death->owner_enemies &&
        (!connected || (authority.map && (authority.map != death->map || !authority.capture ||
                                          authority.generation != death->generation)))) {
        death->owner_enemies = false;
        if (!connected) death.reset();
    }
    if (impl_->desired_enemy_authority != authority) {
        // The owner assignment and its roster can arrive in different pumps.
        // Keep the last same-map viewer snapshot until publish_loot replaces it.
        const auto& prior = impl_->desired_enemy_authority;
        auto held = prior.remote && authority.remote && prior.map == authority.map
            ? std::move(impl_->desired_loot) : nullptr;
        impl_->clear_authority_mailbox_locked();
        impl_->desired_loot = std::move(held);
        impl_->desired_enemy_authority = authority;
        impl_->apply_spawn_role_locked();
    }
    impl_->local_raid_time = raid_seconds;
    if (authority.capture && ropes.map && ropes.map == authority.map) {
        impl_->pending_rope_seed = std::move(ropes);
        impl_->solo_ropes.reset();
        impl_->host_loot.reset();
    }
    if (authority.capture && restore_seed.map == authority.map && authority.map && !impl_->accepted_enemy_restore) {
        impl_->pending_enemy_restore = restore_seed;
        impl_->accepted_enemy_restore = true;
    }
    impl_->desired_enemies.swap(snapshot); // Release the old strings after unlocking.
    if (!connected || !host || impl_->enemy_host != host || impl_->enemy_authority_map != host_map) {
        impl_->local_spawn_notices.clear();
        impl_->incoming_projectiles.clear();
        impl_->incoming_silkfang_traps.clear();
        impl_->observed_hits.clear();
        impl_->incoming_projectile_appearance = 0;
    }
    impl_->enemy_host = connected ? host : 0;
    impl_->enemy_authority_map = connected ? host_map : 0;
    if (!impl_->enemy_authority_map) {
        impl_->local_hits.clear();
        impl_->incoming_enemy_damage.clear();
        impl_->incoming_hit_confirmations.clear();
        impl_->incoming_hit_confirmation_map = 0;
        impl_->incoming_damage_map = 0;
    }
    if (!impl_->enemy_capture.load()) {
        impl_->accepted_hits.clear();
        impl_->pending_spawn_requests.clear();
        impl_->outgoing_projectiles.clear();
        impl_->outgoing_silkfang_traps.clear();
        impl_->witnessed_hits.clear();
    }
    if (!connected) {
        impl_->host_enemy_damage.clear();
        impl_->host_hit_confirmations.clear();
    }
}

std::vector<BirdBody> GameBridge::take_bird_bodies() {
    return impl_->take(impl_->reported_bodies);
}

void GameBridge::publish_festive_hats(bool active) {
    impl_->festive_enabled.store(active);
}

void GameBridge::publish_bird_bodies(bool enabled, std::vector<BirdBody> bodies) {
    const std::lock_guard<std::mutex> lock(impl_->mailbox);
    impl_->carry_fallen_enabled.store(enabled);
    impl_->desired_bodies = std::move(bodies);
    if (!enabled) impl_->reported_bodies.clear();
}

std::optional<BirdShot> GameBridge::exchange_bird_shots(MapId map, std::uint32_t generation,
                                                        std::vector<BirdShot> accepted) {
    const std::lock_guard<std::mutex> lock(impl_->mailbox);
    if (!map || map != impl_->desired_enemy_authority.map || generation != impl_->desired_enemy_authority.generation) return {};
    if (!accepted.empty()) impl_->accepted_bird_shot = accepted.back();
    return std::exchange(impl_->outgoing_bird_shot, std::nullopt);
}

void GameBridge::exchange_encounters(Session& session, MapId map) {
    for (const auto& row : impl_->take(impl_->outgoing_projectiles)) {
        if (const auto* launch = std::get_if<StockProjectileSpawn>(&row.event)) {
            session.publish_projectile_spawn(row.map, *launch);
        } else if (const auto* stop = std::get_if<StockProjectileStop>(&row.event)) {
            session.publish_projectile_stop(row.map, *stop);
        }
    }
    for (auto notice : impl_->take(impl_->local_spawn_notices)) {
        const auto now = game_time_ms();
        if (!map || map != notice.map || now >= notice.expires || !impl_->guest_reports_stock_spawns.load()) continue;
        if (now >= notice.retry_at) {
            if (session.submit_spawn_request(notice.placement)) {
                if (impl_->log) impl_->log("Guest requested a stock encounter spawn on the map owner.");
                continue;
            }
            notice.retry_at = now + 250;
        }
        const std::lock_guard lock(impl_->mailbox);
        if (impl_->local_spawn_notices.size() < MaxPendingSpawnRequests && impl_->enemy_spawn_map == notice.map)
            impl_->local_spawn_notices.push_back(notice);
    }
    impl_->enqueue_limited(impl_->pending_spawn_requests, session.take_spawn_requests(), MaxPendingSpawnRequests);
}

std::vector<EnemyHit> GameBridge::take_local_enemy_hits(EnemyAuthority* source) {
    const std::lock_guard lock(impl_->mailbox);
    if (source) *source = impl_->desired_enemy_authority;
    return std::exchange(impl_->local_hits, {});
}

void GameBridge::publish_pvp(std::uint32_t rule, PeerId local_id, bool hosting, std::vector<PvpStrike> strikes) {
    const std::lock_guard lock(impl_->mailbox);
    if (impl_->pvp_rule.load() != rule || impl_->pvp_local_id != local_id || impl_->pvp_host != hosting) {
        impl_->last_pvp_attack = 0;
        impl_->pvp_contact.reset();
        impl_->pvp_incoming.clear();
        impl_->pvp_approved.clear();
        impl_->pvp_local_id = local_id;
        impl_->pvp_host = hosting;
        impl_->pvp_rule.store(rule);
    }
    if (!rule || strikes.empty()) return;
    const auto now = game_time_ms();
    std::erase_if(impl_->pvp_incoming, [now](const auto& entry) { return now >= entry.expires; });
    for (const auto& strike : strikes) {
        if (impl_->pvp_incoming.size() >= MaxPendingPartyHits) break;
        if (strike.contact.rule == rule) impl_->pvp_incoming.push_back({strike, now + Impl::PvpLifetime});
    }
}

std::optional<PvpContact> GameBridge::take_pvp_contact() {
    const std::lock_guard lock(impl_->mailbox);
    auto contact = std::exchange(impl_->pvp_contact, std::nullopt);
    return game_time_ms() < impl_->pvp_contact_until ? contact : std::nullopt;
}

void GameBridge::accept_pvp_contact(const PvpContact& contact) {
    const std::lock_guard lock(impl_->mailbox);
    if (contact.rule != impl_->pvp_rule.load()) return;
    impl_->last_pvp_attack = contact.attack;
    if (impl_->pvp_contact && impl_->pvp_contact->attack == contact.attack) impl_->pvp_contact.reset();
}

std::vector<PvpStrike> GameBridge::take_approved_pvp_strikes() {
    const std::lock_guard lock(impl_->mailbox);
    const auto now = game_time_ms();
    std::vector<PvpStrike> strikes;
    strikes.reserve(impl_->pvp_approved.size());
    for (const auto& entry : impl_->pvp_approved) {
        if (now < entry.expires) strikes.push_back(entry.strike);
    }
    impl_->pvp_approved.clear();
    return strikes;
}

void GameBridge::exchange_combat(Session& session) {
    if (auto hits = session.take_enemy_hits(); !hits.empty()) {
        if (impl_->log) impl_->log("Host accepted a guest melee contact.");
        const std::lock_guard lock(impl_->mailbox);
        const auto expires = game_time_ms() + GuestStrikeLifetime;
        for (const auto& hit : hits) {
            if (impl_->accepted_hits.size() >= MaxPendingPartyHits) break;
            impl_->accepted_hits.push_back({hit, expires});
        }
    }
    for (const auto& impact : impl_->take(impl_->host_hit_confirmations)) session.confirm_enemy_hit(impact);
    for (const auto& hit : impl_->take(impl_->witnessed_hits)) session.send_shared_hit_effect(hit.effect, hit.exclude);
    impl_->queue_impacts(session.enemy_authority_map(), impl_->incoming_hit_confirmation_map,
                         impl_->incoming_hit_confirmations, session.take_confirmed_enemy_hits());
    for (const auto& hit : impl_->take(impl_->host_enemy_damage)) {
        if (session.send_enemy_damage(hit) && impl_->log)
            impl_->log("Host sent confirmed native enemy damage to the guest.");
    }
    impl_->queue_impacts(session.enemy_authority_map(), impl_->incoming_damage_map,
                         impl_->incoming_enemy_damage, session.take_enemy_damage());
    for (const auto& trap : impl_->take(impl_->outgoing_silkfang_traps)) session.send_silkfang_trap(trap);
}

std::vector<PlayerThrowEvent> GameBridge::exchange_throws(std::vector<PlayerThrowEvent> incoming) {
    return impl_->player_throws.exchange(std::move(incoming));
}

void GameBridge::publish_loot(const LootView& view) {
    std::shared_ptr<const LootView> previous;
    {
        const std::lock_guard lock(impl_->mailbox);
        if (!view.map) {
            previous.swap(impl_->desired_loot);
            return;
        }
        previous = impl_->desired_loot;
    }
    // Keep string comparisons and allocation for the full pickup window outside the shared lock.
    if (previous && previous->map == view.map && previous->items == view.items &&
        previous->depleted_mines == view.depleted_mines && previous->depleted_gathers == view.depleted_gathers &&
        previous->harvested_plants == view.harvested_plants && previous->routes == view.routes) return;
    auto snapshot = std::make_shared<const LootView>(view);
    const std::lock_guard lock(impl_->mailbox);
    if (impl_->active.load()) impl_->desired_loot = std::move(snapshot);
}

void GameBridge::request_loot(bool interaction_key) {
    impl_->loot_button.fetch_or(interaction_key ? 2u : 1u);
}

void GameBridge::send_loot_grants(Session& session) {
    for (const auto& grant : impl_->take(impl_->loot_receipts)) session.confirm_loot_grant(grant);
    for (const auto& grant : impl_->take(impl_->host_loot_grants)) {
        if (session.send_loot_grant(grant) && !grant.items.empty() && impl_->log)
            impl_->log("Host sent shared loot to its claimant.");
    }
}

void GameBridge::exchange_loot(Session& session) {
    if (auto seed = impl_->take(impl_->stamp_seed)) session.seed_stamps(*seed);
    bool reconcile = false;
    for (const auto& edit : impl_->take(impl_->stamp_edits))
        if (!session.edit_stamp(edit)) reconcile = true;
    {
        const std::lock_guard lock(impl_->mailbox);
        impl_->stamp_board = session.stamps();
        if (reconcile) impl_->stamp_reset = true;
    }
    if (const auto stock = impl_->take(impl_->host_loot)) session.update_loot(*stock);
    if (const auto ropes = impl_->take(impl_->solo_ropes)) session.observe_installations(*ropes);
    if (const auto claim = impl_->take(impl_->local_loot_request)) {
        const bool submitted = session.submit_loot_claim(claim);
        if (impl_->log) impl_->log(submitted ? "Guest asked the host to pick up shared loot." :
                                               "Guest shared pickup is already pending or no longer available.");
    }
    if (auto claims = session.take_loot_claims(); !claims.empty()) {
        const std::lock_guard lock(impl_->mailbox);
        for (const auto& claim : claims) {
            if (impl_->accepted_loot_claims.size() < MaxPendingLootPerPeer * MaxGuests)
                impl_->accepted_loot_claims.push_back(claim);
            else impl_->host_loot_grants.push_back({claim.peer, claim.map, claim.id, {}}); // Release rejected claims.
        }
    }
    for (const auto& mine : impl_->take(impl_->local_mining)) session.submit_mining_completion(mine);
    impl_->enqueue_limited(impl_->accepted_mining, session.take_mining_completions(), MaxPendingMining);
    for (const auto& route : impl_->take(impl_->local_routes)) session.submit_route(route);
    impl_->enqueue_limited(impl_->accepted_routes, session.take_routes(), MaxGuests);
    send_loot_grants(session);
    if (auto grants = session.take_loot_grants(); !grants.empty()) {
        const std::lock_guard lock(impl_->mailbox);
        for (auto& grant : grants) impl_->incoming_loot_grants.push_back(std::move(grant));
    }
}

} // namespace abyss
