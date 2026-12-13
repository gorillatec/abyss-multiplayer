// Compile the production timed-state reader against a small reflected clip and emitter fixture.
#include "action_timing.hpp"
#include <any>
#include <map>
#include <stdexcept>

using namespace abyss;
namespace {
void check(bool ok) { if (!ok) throw std::runtime_error("enemy timed effect regression"); }

struct FName {
    std::string name;
    std::string ToString() const { return name; }
    bool operator==(const FName& rhs) const { return name == rhs.name; }
};
struct UObject {
    std::wstring path;
    UObject* type{};
    std::map<std::wstring, std::any> fields;
    std::wstring GetPathName() const { return path; }
    UObject* GetClassPrivate() { return type; }
};
using AActor = UObject;
struct AnimRow { UObject* type; UObject* data; };
struct AnimRows {
    std::vector<AnimRow> rows;
    int count{};
    AnimRow row(int i) const { return rows.at(i); }
} fixture;
const AnimRows& animation_rows(AnimRow, const wchar_t*, const wchar_t*, int limit) {
    check(limit == 128);
    fixture.count = static_cast<int>(fixture.rows.size());
    return fixture;
}
template <class T>
std::optional<T> animation_field(AnimRow row, const wchar_t* name, const wchar_t*) {
    auto it = row.data->fields.find(name);
    if (it == row.data->fields.end()) return {};
    return std::any_cast<T>(it->second);
}
UObject* object_field(UObject* obj, const wchar_t* name) {
    return animation_field<UObject*>({nullptr, obj}, name, L"").value_or(nullptr);
}
std::optional<float> action_notify_time(AnimRow row, float, float) {
    return animation_field<float>(row, L"LinkValue", L"");
}
std::string item_name(const std::wstring& path) {
    std::string result;
    for (auto ch : path) result.push_back(static_cast<char>(ch));
    return result;
}
std::string item_name(const std::string& path) { return path; }
bool usable(UObject* obj) { return obj != nullptr; }
bool enemy_notify_visible(AnimRow, int map) { return map != 38 && map >= 0; }
bool valid_remote_effect(const CharacterEffect& effect, bool local) {
    return local && effect.instance && (effect.trail_start.empty() ? stock_enemy_notify_socket(effect.socket) :
        stock_enemy_notify_socket(effect.trail_start) && stock_enemy_notify_socket(effect.trail_end));
}

struct RemoteEffectSlot {
    struct Owner { UObject* Get() const { return nullptr; } } owner;
    UObject* component{};
};
int spawned{}, stopped{};
int trails_stopped{};
std::vector<float> offsets;
UObject* owned_effect_component(const RemoteEffectSlot& slot) { return slot.component; }
bool destroy_visual_emitter(UObject*, UObject*) { ++stopped; return true; }
void stop_remote_effect(RemoteEffectSlot& slot) {
    if (slot.component) ++trails_stopped;
    slot = {};
}
bool spawn_remote_effect(RemoteEffectSlot& slot, AActor* actor, const CharacterEffect& effect) {
    check(!slot.component);
    offsets.push_back(effect.location[1]);
    ++spawned;
    slot.component = actor;
    return true;
}

#include "enemy_timed_effects.inc"
}

int main() {
    UObject actor, clip, particle, type, state, event;
    clip.path = L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Animations/A_1110_Walk.A_1110_Walk";
    particle.path = L"/Game/MadeInAbyss/Effects/Enemy/1110/PS_Ene1110_Walk_L.PS_Ene1110_Walk_L";
    type.path = L"/Script/Engine.AnimNotifyState_TimedParticleEffect";
    state.type = &type;
    state.fields = {{L"PSTemplate", &particle}, {L"SocketName", FName{"@00"}},
                    {L"LocationOffset", std::array<float, 3>{0, -200, 0}}};
    event.fields = {{L"NotifyStateClass", &state}, {L"Notify", static_cast<UObject*>(nullptr)},
                    {L"LinkedSequence", &clip}, {L"Duration", 2.6667f}, {L"LinkValue", 0.f},
                    {L"EndTriggerTimeOffset", 0.f}};
    auto second = state, second_event = event;
    second.fields[L"LocationOffset"] = std::array<float, 3>{0, 300, 0};
    second_event.fields[L"NotifyStateClass"] = &second;
    fixture.rows = {{nullptr, &event}, {nullptr, &second_event}};
    ActionAnimation action{item_name(clip.path), 1};
    action.clip_start = .5f;
    action.clip_end = 2.f;
    EnemyTimedEffects effects;
    effects.read(&clip, action, 2.6667f, 8);
    effects.show(&actor, .4f, false);
    check(spawned == 0);
    effects.show(&actor, 1.2f, false); // Arriving mid-state starts both authored offsets once.
    effects.show(&actor, 1.7f, false);
    check(spawned == 2 && stopped == 0 && offsets[0] == -200 && offsets[1] == 300);
    effects.show(&actor, .5f, true);
    check(spawned == 4 && stopped == 2);
    effects.show(&actor, 2.f, false);
    check(stopped == 4);
    effects.clear();

    fixture.rows.resize(1);
    type.path = L"/Script/MadeInAbyss.MIAANS_TimedParticleEffect";
    state.fields[L"HideByDistance"] = 0.f;
    const auto play = [&](int map) {
        effects.read(&clip, action, 2.6667f, map);
        effects.show(&actor, 1.f, false);
        effects.clear();
        effects.clear();
    };
    play(38);
    play(-1);
    check(spawned == 4);
    play(8);
    check(spawned == 5 && stopped == 5);
    event.fields[L"Notify"] = &state;
    play(8); // A one-shot cannot also own a timed emitter.
    event.fields[L"Notify"] = static_cast<UObject*>(nullptr);
    type.path = L"/Script/Engine.AnimNotifyState_Trail";
    play(8);
    type.path = L"/Script/Engine.AnimNotifyState_TimedParticleEffect";
    particle.path = L"/Game/MadeInAbyss/Effects/Sequence/Hellow/2_Help_The_Nut/PS_Bini_Smoke_Black.PS_Bini_Smoke_Black";
    play(8); // Wrong sequence for this story-only effect.
    check(spawned == 5);
    clip.path = L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Animations/Evnet/1_002_10/A_1110_1_002_10_Sprint_C26.A_1110_1_002_10_Sprint_C26";
    play(8); // Local clip path and descriptor disagree.
    check(spawned == 5);
    action.asset = item_name(clip.path);
    state.fields[L"SocketName"] = FName{"Beard_R01"};
    play(8);
    check(spawned == 6 && stopped == 6);
    event.fields[L"Duration"] = -1.f;
    play(8);
    check(spawned == 6);

    event.fields[L"Duration"] = 1.5f;
    type.path = L"/Script/Engine.AnimNotifyState_Trail";
    clip.path = L"/Game/MadeInAbyss/Enemies/1070Gokouge/Animations/A_1070_Attack2.A_1070_Attack2";
    action.asset = item_name(clip.path);
    particle.path = L"/Game/MadeInAbyss/Effects/Enemy/1070/PS_Ene1070_Trail_01.PS_Ene1070_Trail_01";
    state.fields[L"FirstSocketName"] = FName{"base-L-Front"};
    state.fields[L"SecondSocketName"] = FName{"base-L-End"};
    state.fields[L"WidthScaleMode"] = std::uint8_t{1};
    state.fields[L"WidthScaleCurve"] = FName{"UnhandledCurve"};
    play(8);
    check(spawned == 6);
    state.fields[L"WidthScaleCurve"] = FName{};
    play(8);
    check(spawned == 7 && trails_stopped == 1 && stopped == 6);
}
