#include <Windows.h>
#include <Mod/CppUserModBase.hpp>
#include <Unreal/AActor.hpp>
#include <Unreal/FProperty.hpp>
#include <Unreal/Hooks.hpp>
#include <Unreal/Property/FBoolProperty.hpp>
#include <Unreal/UClass.hpp>
#include <Unreal/UFunction.hpp>
#include <Unreal/UObjectGlobals.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string_view>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {
using namespace RC::Unreal;
constexpr float TestCap = 60.0f;

// Resolves the reflected engine objects already loaded in this game process.
UObject* find(const wchar_t* path) {
    return UObjectGlobals::StaticFindObject(nullptr, nullptr, path);
}

// Checks the known SDK parameter layout before calling a native method.
UFunction* method(const wchar_t* path, unsigned count, unsigned bytes) {
    auto* object = find(path);
    if (!object || !object->IsA<UFunction>()) return nullptr;
    auto* fn = static_cast<UFunction*>(object);
    return fn->HasAnyFunctionFlags(FUNC_Native) && fn->GetNumParms() == count && fn->GetParmsSize() == bytes ? fn : nullptr;
}

// Tests the current player controller rather than counting every actor tick.
bool local_player(AActor* actor) {
    auto* field = actor->GetPropertyByNameInChain(L"Controller");
    auto* controller = field ? *field->ContainerPtrToValuePtr<UObject*>(actor) : nullptr;
    auto* query = controller ? method(L"/Script/Engine.Controller:IsLocalPlayerController", 1, 1) : nullptr;
    if (!query) return false;
    auto* result = query->GetPropertyByNameInChain(L"ReturnValue");
    if (!result) return false;
    std::uint8_t frame{};
    controller->ProcessEvent(query, &frame);
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(&frame);
}

// Uses the game's settings instance after boot, so defaults cannot overwrite our test file on load.
float apply_cap() {
    auto* defaults = find(L"/Script/Engine.Default__GameUserSettings");
    auto* get_settings = method(L"/Script/Engine.GameUserSettings:GetGameUserSettings", 1, sizeof(UObject*));
    auto* get_limit = method(L"/Script/Engine.GameUserSettings:GetFrameRateLimit", 1, sizeof(float));
    auto* set_limit = method(L"/Script/Engine.GameUserSettings:SetFrameRateLimit", 1, sizeof(float));
    auto* apply = method(L"/Script/Engine.GameUserSettings:ApplyNonResolutionSettings", 0, 0);
    auto* save = method(L"/Script/Engine.GameUserSettings:SaveSettings", 0, 0);
    if (!defaults || !get_settings || !get_limit || !set_limit || !apply || !save) return 0.0f;
    UObject* settings{};
    defaults->ProcessEvent(get_settings, &settings);
    if (!settings) return 0.0f;
    float actual{};
    settings->ProcessEvent(get_limit, &actual);
    if (actual != TestCap) {
        float limit = TestCap;
        settings->ProcessEvent(set_limit, &limit);
        settings->ProcessEvent(apply, nullptr);
        settings->ProcessEvent(save, nullptr);
        settings->ProcessEvent(get_limit, &actual);
    }
    return actual;
}

// Holds only local test measurements. Hooks keep it alive until process exit.
struct PacingState {
    std::atomic<bool> active{true};
    std::filesystem::path log;
    ULONGLONG next_cap{};
    ULONGLONG started{};
    unsigned ticks{};
    bool focused{};
    float limit{};

    void write(const char* message) const {
        if (auto* output = _wfopen(log.c_str(), L"a")) {
            std::fputs(message, output);
            std::fclose(output);
        }
    }

    void tick(AActor* actor) {
        if (!active.load()) return;
        static auto* player = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAPlayerBase"));
        if (!player || !actor || !actor->IsA(player) || !local_player(actor)) return;
        const auto now = GetTickCount64();
        if (now >= next_cap) {
            next_cap = now + 2000;
            const float updated = apply_cap();
            if (updated != limit) {
                limit = updated;
                char line[96];
                std::snprintf(line, sizeof(line), "Game settings frame limit %.0f FPS\n", limit);
                write(line);
            }
        }
        DWORD pid{};
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        const bool now_focused = pid == GetCurrentProcessId();
        if (!started || now_focused != focused) {
            ticks = 0;
            started = now;
            focused = now_focused;
        }
        ++ticks;
        if (now - started >= 2000) {
            char line[128];
            std::snprintf(line, sizeof(line), "%s game ticks %.1f/s, configured cap %.0f\n",
                          focused ? "Focused" : "Unfocused", ticks * 1000.0 / (now - started), limit);
            write(line);
            ticks = 0;
            started = now;
        }
    }
};

class PacingProbe final : public RC::CppUserModBase {
public:
    PacingProbe() { ModName = STR("AbyssTestFramePacing"); }
    ~PacingProbe() override { state_->active.store(false); }

    void on_unreal_init() override {
        const std::wstring_view command(GetCommandLineW());
        if (command.find(L"-AbyssTestFramePacing") == std::wstring_view::npos ||
            command.find(L"-SaveToUserDir") == std::wstring_view::npos) return;
        HMODULE module{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(&__ImageBase), &module)) return;
        wchar_t filename[32768];
        const auto length = GetModuleFileNameW(module, filename, _countof(filename));
        if (!length || length == _countof(filename)) return;
        state_->log = std::filesystem::path(filename).parent_path().parent_path() / L"frame-pacing.log";
        if (!AActor::TickInternal.is_ready()) return;
        if (!Hook::StaticStorage::AActorTickDetour) HookAActorTick();
        if (!Hook::StaticStorage::AActorTickDetour) return;
        Hook::RegisterAActorTickPostCallback([state = state_](AActor* actor, float) { state->tick(actor); });
        state_->write("Test frame pacing hook ready.\n");
    }

private:
    std::shared_ptr<PacingState> state_ = std::make_shared<PacingState>();
};
} // namespace

extern "C" __declspec(dllexport) RC::CppUserModBase* start_mod() { return new PacingProbe(); }
extern "C" __declspec(dllexport) void uninstall_mod(RC::CppUserModBase* mod) { delete mod; }
