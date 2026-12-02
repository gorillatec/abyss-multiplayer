#include <Windows.h>
#include <shellapi.h>
#include <Mod/CppUserModBase.hpp>
#include <Unreal/AActor.hpp>
#include <Unreal/CoreUObject/UObject/Class.hpp>
#include <Unreal/CoreUObject/UObject/UnrealType.hpp>
#include <Unreal/FWeakObjectPtr.hpp>
#include <Unreal/Hooks/Hooks.hpp>
#include <Unreal/UObjectArray.hpp>
#include <Unreal/UObjectGlobals.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace {
using namespace RC::Unreal;

constexpr auto PlayerClass = L"/Script/MadeInAbyss.MIAPlayerBase";
constexpr auto GimmickClass = L"/Script/MadeInAbyss.MIAGimmickBase";
constexpr auto SpawnerClass = L"/Script/MadeInAbyss.MIASpawnBase";
constexpr auto RaidClass = L"/Script/MadeInAbyss.MIASpawnRaidEnemy";
constexpr auto EnemyClass = L"/Script/MadeInAbyss.MIAEnemyBase";
constexpr auto SupporterClass = L"/Script/MadeInAbyss.MIAAISupporterBase";
constexpr auto GameModeClass = L"/Script/MadeInAbyss.MIAGameModeBase";
constexpr auto GameInstanceClass = L"/Script/MadeInAbyss.MIAGameInstance";
constexpr int SourceLimit = 8192; // Never inspect more than this many indices from one source.
constexpr unsigned CaptureLimit = 8; // A manual session has finite output even if the key is pressed repeatedly.
constexpr unsigned RowLimit = 128; // Includes individual parity records and BeginPlay witnesses.
constexpr unsigned BeginRowReserve = 32; // Retains rows for late actors if the initial census is large.
constexpr ULONGLONG BeginWindowMs = 5000;

/// Requires an explicitly selected copied profile and writes only beneath it.
std::filesystem::path report_path() {
    int count{};
    auto* argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv) return {};
    bool opted_in{}, copied_save{};
    std::filesystem::path profile;
    constexpr std::wstring_view UserDir = L"-UserDir=";
    for (int i = 1; i < count; ++i) {
        const std::wstring_view arg(argv[i]);
        opted_in |= arg == L"-AbyssTestDiscovery";
        copied_save |= arg == L"-SaveToUserDir";
        if (arg.starts_with(UserDir)) profile = arg.substr(UserDir.size());
    }
    LocalFree(argv);
    std::error_code error;
    return opted_in && copied_save && profile.is_absolute() && std::filesystem::is_directory(profile, error)
        ? profile / L"stock-discovery.log" : std::filesystem::path{};
}

/// Keeps one bounded UTF-8 field on one line without emitting addresses or user data.
std::string log_text(std::wstring_view value) {
    if (value.empty()) return "-";
    value = value.substr(0, 384);
    std::array<char, 1536> buffer{};
    const auto length = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                                            buffer.data(), static_cast<int>(buffer.size()), nullptr, nullptr);
    if (!length) return "-";
    std::string result(buffer.data(), static_cast<std::size_t>(length));
    for (auto& byte : result) if (static_cast<unsigned char>(byte) < 32 || byte == '|') byte = '_';
    return result;
}

/// Resolves only already loaded objects and rejects pending-destruction objects.
bool usable(UObject* object) {
    const auto* item = object ? object->GetObjectItem() : nullptr;
    constexpr auto invalid = static_cast<EObjectFlags>(RF_BeginDestroyed | RF_FinishDestroyed | RF_NeedLoad | RF_NeedPostLoad);
    return item && item->GetUObject() == object && item->IsValid(false) && !object->HasAnyFlags(invalid);
}

/// Identifies a named loaded object without loading the package or invoking any gameplay action.
UObject* find(const wchar_t* name) {
    auto* object = UObjectGlobals::StaticFindObject(nullptr, nullptr, name);
    return usable(object) ? object : nullptr;
}

/// Returns only a valid reflected field of the expected kind and size.
FProperty* field(UObject* object, const wchar_t* name, std::wstring_view kind, std::size_t width, std::size_t extent) {
    if (!usable(object)) return nullptr;
    auto* value = object->GetPropertyByNameInChain(name);
    if (!value || value->GetClass().GetFName().ToString() != kind || value->GetArrayDim() != 1 ||
        static_cast<std::size_t>(value->GetElementSize()) != width) return nullptr;
    const auto offset = value->GetOffset_Internal();
    return offset >= 0 && static_cast<std::size_t>(offset) <= extent &&
           width <= extent - static_cast<std::size_t>(offset) ? value : nullptr;
}

/// Uses the current class's reflected extent for instance properties.
FProperty* property(UObject* object, const wchar_t* name, std::wstring_view kind, std::size_t width) {
    return usable(object) ? field(object, name, kind, width, object->GetClassPrivate()->GetPropertiesSize()) : nullptr;
}

/// Reads only a strong UObject reference of the verified reflected type.
UObject* object_field(UObject* object, const wchar_t* name) {
    const auto* prop = property(object, name, L"ObjectProperty", sizeof(UObject*));
    auto* result = prop ? *prop->ContainerPtrToValuePtr<UObject*>(object) : nullptr;
    return usable(result) ? result : nullptr;
}

/// Optional numeric or boolean fields separate missing metadata from an actual zero.
std::optional<std::int32_t> number(UObject* object, const wchar_t* name) {
    const auto* prop = property(object, name, L"IntProperty", sizeof(std::int32_t));
    return prop ? std::optional{*prop->ContainerPtrToValuePtr<std::int32_t>(object)} : std::nullopt;
}

/// Interprets a reflected bool using its bitmask instead of treating its byte as a C++ bool.
std::optional<bool> flag(UObject* object, const wchar_t* name) {
    auto* prop = static_cast<FBoolProperty*>(property(object, name, L"BoolProperty", 1));
    return prop ? std::optional{prop->GetPropertyValueInContainer(object)} : std::nullopt;
}

/// Confirms a genuine locally possessed pawn before consuming the manual key.
bool controlled(AActor* actor) {
    auto* controller = object_field(actor, L"Controller");
    auto* object = find(L"/Script/Engine.Controller:IsLocalPlayerController");
    if (!controller || !object || !object->IsA<UFunction>()) return false;
    auto* call = static_cast<UFunction*>(object);
    auto* owner = call->GetOuterPrivate();
    if (!owner || !owner->IsA<UClass>() || !controller->IsA(static_cast<UClass*>(owner)) ||
        !call->HasAnyFunctionFlags(FUNC_Native) || call->GetNumParms() != 1 || call->GetParmsSize() != 1) return false;
    auto* out = static_cast<FBoolProperty*>(field(call, L"ReturnValue", L"BoolProperty", 1, 1));
    std::uint8_t frame{};
    if (out) controller->ProcessEvent(call, &frame);
    return out && out->GetPropertyValueInContainer(&frame);
}

/// Loaded sublevel actors share the persistent OwningWorld even when their package differs.
UObject* actor_world(AActor* actor) {
    return object_field(actor->GetLevel(), L"OwningWorld");
}

/// Validates the stock native library and function before interpreting an argument frame.
UFunction* static_call(UObject* library, const wchar_t* name, unsigned count, std::size_t capacity) {
    auto* object = find(name);
    if (!library || !library->HasAnyFlags(RF_ClassDefaultObject) || !object || !object->IsA<UFunction>()) return nullptr;
    auto* call = static_cast<UFunction*>(object);
    return call->GetOuterPrivate() == library->GetClassPrivate() && call->HasAnyFunctionFlags(FUNC_Native) &&
           call->HasAnyFunctionFlags(FUNC_Static) && call->GetNumParms() == count && call->GetParmsSize() <= capacity ? call : nullptr;
}

/// Reads a stock world-context getter using the exact property type and fixed bounded frame.
template<class Result>
std::optional<Result> world_query(AActor* local, const wchar_t* library_path, const wchar_t* name, const wchar_t* argument,
                                  const wchar_t* result_kind) {
    alignas(16) std::array<std::byte, 32> frame{};
    auto* library = find(library_path);
    auto* call = static_call(library, name, 2, frame.size());
    if (!call) return std::nullopt;
    const auto size = call->GetParmsSize();
    const auto* context = field(call, argument, L"ObjectProperty", sizeof(UObject*), size);
    const auto* output = field(call, L"ReturnValue", result_kind, sizeof(Result), size);
    if (!context || !output) return std::nullopt;
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = local;
    library->ProcessEvent(call, frame.data());
    return *output->ContainerPtrToValuePtr<Result>(frame.data());
}

/// Keeps census errors and truncated sources distinguishable from a real empty list.
struct Count {
    const char* status = "unavailable";
    int raw{};
    unsigned live{}, excluded{};
};

/// Traverses a checked reflected array up to a fixed budget without modifying it.
template<class Item, class Add>
Count visit_array(const FScriptArray* array, Add add) {
    if (!array || array->Num() < 0 || array->Max() < array->Num() || (array->Num() && !array->GetData())) return {};
    const auto raw = array->Num();
    const auto* data = static_cast<const Item*>(array->GetData());
    Count result{raw > SourceLimit ? "truncated" : "complete", raw};
    for (int i = 0; i < std::min(raw, SourceLimit); ++i) {
        if (add(data[i])) ++result.live;
        else ++result.excluded;
    }
    return result;
}

/// Validates the array's reflected element before interpreting its native storage.
FArrayProperty* object_array(FProperty* prop, const wchar_t* inner_kind, std::size_t bytes) {
    auto* array = static_cast<FArrayProperty*>(prop);
    auto* inner = array ? array->GetInner() : nullptr;
    return inner && inner->GetClass().GetFName().ToString() == inner_kind &&
           static_cast<std::size_t>(inner->GetElementSize()) == bytes ? array : nullptr;
}

/// Mirrors the existing class-scoped GetAllActorsOfClass path for a one-shot census.
template<class Add>
Count census(AActor* local, UClass* type, Add add) {
    alignas(16) std::array<std::byte, 48> frame{};
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    auto* call = static_call(library, L"/Script/Engine.GameplayStatics:GetAllActorsOfClass", 3, frame.size());
    if (!type || !call) return {};
    const auto size = call->GetParmsSize();
    const auto* context = field(call, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
    const auto* actor = field(call, L"ActorClass", L"ClassProperty", sizeof(UClass*), size);
    const auto* out = object_array(field(call, L"OutActors", L"ArrayProperty", sizeof(FScriptArray), size),
                                   L"ObjectProperty", sizeof(UObject*));
    if (!context || !actor || !out) return {};
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = local;
    *actor->ContainerPtrToValuePtr<UClass*>(frame.data()) = type;
    library->ProcessEvent(call, frame.data());
    const auto free_array = [](FScriptArray* array) { array->Empty(0, sizeof(UObject*), alignof(UObject*)); };
    const std::unique_ptr<FScriptArray, decltype(free_array)> array(out->ContainerPtrToValuePtr<FScriptArray>(frame.data()), free_array);
    return visit_array<UObject*>(array.get(), add);
}

/// Reads the SDK SpawnerList's UInt32 key and weak actor reference with UE4SS's property layout.
template<class Add>
Count spawner_registry(UObject* manager, Add add) {
    auto* map = static_cast<FMapProperty*>(property(manager, L"SpawnerList", L"MapProperty", sizeof(FScriptMap)));
    if (!map) return {};
    FProperty* key{};
    FProperty* value{};
    FScriptMapLayout layout{};
    try {
        key = map->GetKeyProp();
        value = map->GetValueProp();
        layout = map->GetMapLayout();
    } catch (const std::runtime_error&) {
        return {"layout-unavailable"};
    }
    if (!key || !value || key->GetClass().GetFName().ToString() != L"UInt32Property" ||
        key->GetElementSize() != 4 || value->GetClass().GetFName().ToString() != L"WeakObjectProperty" ||
        static_cast<std::size_t>(value->GetElementSize()) != sizeof(FWeakObjectPtr)) return {};
    const auto expected = FScriptMap::GetScriptLayout(sizeof(std::uint32_t), alignof(std::uint32_t),
                                                       sizeof(FWeakObjectPtr), alignof(FWeakObjectPtr));
    if (layout.ValueOffset != expected.ValueOffset || layout.SetLayout.HashNextIdOffset != expected.SetLayout.HashNextIdOffset ||
        layout.SetLayout.HashIndexOffset != expected.SetLayout.HashIndexOffset || layout.SetLayout.Size != expected.SetLayout.Size ||
        layout.SetLayout.SparseArrayLayout.Size != expected.SetLayout.SparseArrayLayout.Size ||
        layout.SetLayout.SparseArrayLayout.Alignment != expected.SetLayout.SparseArrayLayout.Alignment) return {"layout-mismatch"};
    const auto* entries = map->ContainerPtrToValuePtr<FScriptMap>(manager);
    const auto raw = entries->Num();
    const auto indices = entries->GetMaxIndex();
    if (raw < 0 || indices < raw) return {};
    Count result{indices > SourceLimit ? "truncated" : "complete", raw};
    for (int i = 0; i < std::min(indices, SourceLimit); ++i) {
        if (!entries->IsValidIndex(i)) continue;
        const auto* pair = static_cast<const std::byte*>(entries->GetData(i, layout));
        const auto* ref = reinterpret_cast<const FWeakObjectPtr*>(pair + layout.ValueOffset);
        if (add(ref->Get(), *reinterpret_cast<const std::uint32_t*>(pair))) ++result.live;
        else ++result.excluded;
    }
    return result;
}

/// Labels broad native families and known assets without deciding production eligibility.
const char* disposition(std::wstring_view name, std::wstring_view parent) {
    if (parent.ends_with(L".BP_GimmickCollecting_C") || parent.ends_with(L".BP_GM_ItemCollectingBaitBase_C")) return "gather-family";
    if (name.ends_with(L".BP_GM_MiningPoint_C") || name.ends_with(L".BP_GM_MiningPoint_Crystal_C") ||
        name.ends_with(L".BP_GM_NewMiningPoint_C")) return "mining-family";
    if (name.ends_with(L".BP_GM_DeadEnemy_C")) return "corpse-family";
    if (name.ends_with(L".BP_GM_FishOnGround_C")) return "fish-family";
    if (name.ends_with(L".BP_GM_BackpackOfExplorer_C")) return "explorer-pack-family";
    return "inspect";
}

/// Records known loaded component references without scanning arbitrary actor fields.
UObject* mesh_asset(AActor* actor) {
    for (const auto* name : {L"Mesh", L"SkeletalMesh", L"MeshBefore", L"RockStaticMeshLogic", L"StaticMesh", L"RootComponent"}) {
        if (auto* component = object_field(actor, name)) {
            if (auto* mesh = object_field(component, L"SkeletalMesh")) return mesh;
            if (auto* mesh = object_field(component, L"StaticMesh")) return mesh;
        }
    }
    return nullptr;
}

/// Reflects fields only when they exist on this actor and logs object paths rather than pointers.
void describe(std::ostream& log, AActor* actor, const char* family) {
    const auto type = actor->GetClassPrivate();
    const auto parent = type->GetSuperClass();
    const auto name = type->GetPathName();
    const auto parent_path = parent ? parent->GetPathName() : std::wstring{};
    log << " | family=" << family << " | probe_disposition=" << disposition(name, parent_path)
        << " | class=" << log_text(name) << " | parent=" << log_text(parent_path)
        << " | actor=" << log_text(actor->GetPathName());
    if (const auto* level = actor->GetLevel()) log << " | level=" << log_text(level->GetPathName());
    for (const auto* field_name : {L"GimmickId", L"GimmickIndex", L"ItemId", L"LureItemID", L"EnemyId", L"CharaID", L"SupporterID", L"InteractionPhase"}) {
        if (const auto value = number(actor, field_name)) log << " | " << log_text(field_name) << '=' << *value;
    }
    if (const auto value = flag(actor, L"bInteractable")) log << " | interactable=" << *value;
    if (auto* owner = object_field(actor, L"OwnerSpawner")) log << " | spawner=" << log_text(owner->GetPathName());
    if (auto* mesh = mesh_asset(actor)) log << " | mesh=" << log_text(mesh->GetPathName());
    log << '\n';
}

/// Holds current-world evidence with stable identities only for the short observation window.
struct DiscoveryState {
    enum Source : unsigned { Census = 1, Registry = 2, Raid = 4 };
    struct Entry {
        unsigned membership{};
        std::optional<std::uint32_t> registry_key;
    };
    std::ofstream log;
    std::atomic_bool active{};
    std::atomic<DWORD> game_thread{};
    FWeakObjectPtr window_world;
    UClass* player_type{};
    UClass* gimmick_type{};
    UClass* spawner_type{};
    UClass* enemy_type{};
    UClass* supporter_type{};
    bool held{};
    ULONGLONG next_player_lookup{};
    ULONGLONG closes_at{};
    unsigned capture{}, rows{}, late{}, omitted{};
    std::unordered_set<std::wstring> seen_late;

    /// Refreshes exact native classes only for an armed manual capture.
    static UClass* native_class(const wchar_t* name) {
        auto* object = find(name);
        return object && object->IsA<UClass>() ? static_cast<UClass*>(object) : nullptr;
    }

    /// Logs membership by actor identity, with parity counts independent of the row limit.
    void compare(AActor* local, UObject* world, UClass* type, UObject* manager, bool spawners) {
        const char* family = spawners ? "spawner" : "gimmick";
        std::unordered_map<AActor*, Entry> members;
        const auto add = [&](UObject* object, Source source, std::optional<std::uint32_t> key = {}) {
            if (!usable(object) || !type || !object->IsA(type)) return false;
            auto* actor = static_cast<AActor*>(object);
            if (actor_world(actor) != world) return false;
            auto& record = members[actor];
            record.membership |= source;
            if (key) record.registry_key = key;
            return true;
        };
        const auto actors = census(local, type, [&](UObject* object) { return add(object, Census); });
        Count registry{}, raid{};
        if (spawners) {
            registry = spawner_registry(manager, [&](UObject* object, std::uint32_t key) { return add(object, Registry, key); });
            const auto* list = object_array(property(manager, L"RaidSpawnerList", L"ArrayProperty", sizeof(FScriptArray)),
                                            L"WeakObjectProperty", sizeof(FWeakObjectPtr));
            const auto* raid_type = native_class(RaidClass);
            if (list && raid_type) raid = visit_array<FWeakObjectPtr>(list->ContainerPtrToValuePtr<FScriptArray>(manager),
                [&](const FWeakObjectPtr& ref) {
                    auto* actor = ref.Get();
                    return usable(actor) && actor->IsA(raid_type) && add(actor, Raid);
                });
        } else {
            const auto* list = object_array(property(manager, L"Gimmicks", L"ArrayProperty", sizeof(FScriptArray)),
                                            L"ObjectProperty", sizeof(UObject*));
            if (list) registry = visit_array<UObject*>(list->ContainerPtrToValuePtr<FScriptArray>(manager),
                [&](UObject* object) { return add(object, Registry); });
        }
        std::array<unsigned, 8> counts{};
        for (const auto& [actor, record] : members) ++counts[record.membership];
        const auto source = [&](const char* name, Count count) {
            log << " | " << name << '=' << count.status << ',' << count.raw << ',' << count.live << ',' << count.excluded;
        };
        log << "parity | family=" << family;
        source("census", actors);
        source("registry", registry);
        if (spawners) source("raid_registry", raid);
        for (unsigned mask = 1; mask < counts.size(); ++mask) if (counts[mask]) log << " | mask" << mask << '=' << counts[mask];
        log << '\n';
        // Keep both families represented. Differences are more informative than matches.
        const auto budget = std::min(RowLimit - BeginRowReserve, rows + (RowLimit - BeginRowReserve) / 2);
        for (const bool differences : {true, false}) {
            for (const auto& [actor, record] : members) {
                const auto mask = record.membership;
                if (((mask == Census) || !(mask & Census)) != differences) continue;
                if (rows == budget) { ++omitted; continue; }
                ++rows;
                log << "actor | mask=" << mask;
                if (record.registry_key) log << " | registry_key=" << *record.registry_key;
                describe(log, actor, family);
            }
        }
    }

    /// Ends a capture without retaining raw actor or map pointers through travel.
    void close(const char* reason) {
        if (!closes_at) return;
        log << "end | capture=" << capture << " | reason=" << reason << " | rows=" << rows
            << " | late_unique=" << late << " | omitted=" << omitted << '\n' << std::flush;
        closes_at = 0;
        seen_late.clear();
    }

    /// Arms a one-shot census and watches a five-second window for late stock actors.
    void tick(AActor* actor) {
        if (!active.load() || !actor) return;
        if (!player_type) {
            const auto now = GetTickCount64();
            if (now < next_player_lookup) return;
            next_player_lookup = now + 1000;
            player_type = native_class(PlayerClass);
        }
        if (!player_type || !actor->IsA(player_type)) return;
        const auto now = GetTickCount64();
        if (closes_at && (now >= closes_at || !window_world.Get())) close("window-complete");
        const bool pressed = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 && (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
        if (!pressed) { held = false; return; }
        if (held || capture == CaptureLimit || closes_at) return;
        DWORD foreground{};
        GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
        if (foreground != GetCurrentProcessId() || !controlled(actor)) return;
        held = true;
        auto* world = actor_world(actor);
        auto* game = object_field(world, L"OwningGameInstance");
        auto* game_type = native_class(GameInstanceClass);
        if (!world || !game || !game_type || !game->IsA(game_type)) return;
        const auto world_path = world->GetPathName();
        if (!world_path.starts_with(L"/Game/MadeInAbyss/Maps/") || world_path.starts_with(L"/Game/MadeInAbyss/Maps/Title/")) return;
        const auto map = world_query<std::int32_t>(actor, L"/Script/MadeInAbyss.Default__LibLevel",
            L"/Script/MadeInAbyss.LibLevel:GetMapIdByName", L"WorldContext", L"IntProperty");
        const auto profile_map = number(game, L"PlayMapNo");
        if (map.value_or(0) <= 0 && profile_map.value_or(0) <= 0) return;
        gimmick_type = native_class(GimmickClass);
        spawner_type = native_class(SpawnerClass);
        enemy_type = native_class(EnemyClass);
        supporter_type = native_class(SupporterClass);
        const auto campaign = flag(game, L"bIsHelloMode");
        log << "snapshot | capture=" << ++capture << " | stock_map=" << map.value_or(0)
            << " | profile_map=" << profile_map.value_or(0) << " | campaign="
            << (campaign ? (*campaign ? "hello" : "deep") : "unknown") << " | world=" << log_text(world_path) << '\n';
        rows = late = omitted = 0;
        auto* mode = world_query<UObject*>(actor, L"/Script/Engine.Default__GameplayStatics",
            L"/Script/Engine.GameplayStatics:GetGameMode", L"WorldContextObject", L"ObjectProperty").value_or(nullptr);
        auto* mode_type = native_class(GameModeClass);
        auto* gimmick_manager = usable(mode) && mode_type && mode->IsA(mode_type) && actor_world(static_cast<AActor*>(mode)) == world
            ? object_field(mode, L"GimmickManager") : nullptr;
        compare(actor, world, gimmick_type, gimmick_manager, false);
        compare(actor, world, spawner_type, object_field(game, L"SpawnManager"), true);
        window_world = FWeakObjectPtr(world);
        closes_at = GetTickCount64() + BeginWindowMs;
        game_thread.store(GetCurrentThreadId());
        log << std::flush;
    }

    /// Observes only selected stock families after original BeginPlay completed.
    void begin(AActor* actor) {
        if (!active.load() || GetCurrentThreadId() != game_thread.load() || !closes_at ||
            GetTickCount64() >= closes_at || !usable(actor)) return;
        const char* family = nullptr;
        if (gimmick_type && actor->IsA(gimmick_type)) family = "gimmick";
        else if (spawner_type && actor->IsA(spawner_type)) family = "spawner";
        else if (enemy_type && actor->IsA(enemy_type)) family = "enemy";
        else if (supporter_type && actor->IsA(supporter_type)) family = "supporter";
        auto* world = window_world.Get();
        if (!family || !world || actor_world(actor) != world) return;
        if (rows == RowLimit) { ++omitted; return; }
        if (!seen_late.insert(actor->GetPathName()).second) return;
        ++rows;
        ++late;
        log << "begin";
        describe(log, actor, family);
    }
};

/// Registers only observation callbacks and removes them on unload.
class StockDiscoveryProbe final : public RC::CppUserModBase {
public:
    StockDiscoveryProbe() {
        ModName = STR("AbyssTestDiscovery");
        ModIntendedSDKVersion = STR("4.0.0");
    }

    ~StockDiscoveryProbe() override {
        state_->active.store(false);
        if (tick_ != Hook::ERROR_ID) Hook::UnregisterCallback(tick_);
        if (begin_ != Hook::ERROR_ID) Hook::UnregisterCallback(begin_);
    }

    void on_unreal_init() override {
        const auto path = report_path();
        if (path.empty()) return;
        state_->log.open(path, std::ios::out | std::ios::trunc);
        if (!state_->log) return;
        state_->player_type = DiscoveryState::native_class(PlayerClass);
        tick_ = Hook::RegisterAActorTickPostCallback([state = state_](auto&, AActor* actor, float) {
            state->tick(actor);
        }, {false, true, STR("AbyssTestDiscovery"), STR("LocalSnapshotKey")});
        begin_ = Hook::RegisterBeginPlayPostCallback([state = state_](auto&, AActor* actor) {
            state->begin(actor);
        }, {false, true, STR("AbyssTestDiscovery"), STR("StockBeginPlayObservation")});
        state_->log << "stock-discovery | schema=1 | ue4ss_abi=4.0.0 | pid=" << GetCurrentProcessId()
            << " | snapshot=" << (tick_ == Hook::ERROR_ID ? "unavailable" : "Ctrl+F11")
            << " | begin=" << (begin_ == Hook::ERROR_ID ? "unavailable" : "5s") << '\n' << std::flush;
        state_->active.store(tick_ != Hook::ERROR_ID);
    }

private:
    std::shared_ptr<DiscoveryState> state_ = std::make_shared<DiscoveryState>();
    Hook::GlobalCallbackId tick_ = Hook::ERROR_ID;
    Hook::GlobalCallbackId begin_ = Hook::ERROR_ID;
};
} // namespace

extern "C" __declspec(dllexport) RC::CppUserModBase* start_mod() { return new StockDiscoveryProbe(); }
extern "C" __declspec(dllexport) void uninstall_mod(RC::CppUserModBase* mod) { delete mod; }
