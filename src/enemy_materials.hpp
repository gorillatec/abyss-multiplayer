#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace abyss {
namespace enemy_materials {

/// Both retail appearance timelines are linear and last one second. A repeated
/// sample is a clock correction, never a new animation or an indication of death.
struct LivingFade {
    std::uint64_t until{};
    std::int8_t sample{};

    float alpha(std::int8_t phase, std::uint64_t now) {
        if (!phase) { *this = {}; return 1.f; }
        if (phase != sample) {
            const auto deadline = now + 10u * static_cast<unsigned>(phase < 0 ? -phase : phase);
            if (!sample || (phase < 0) != (sample < 0) || deadline < until) until = deadline;
            sample = phase;
        }
        const float left = now < until ? float(until - now) * 0.001f : 0.f;
        return phase < 0 ? left : 1.f - left;
    }
    bool leaving(std::uint64_t now) const { return sample < 0 && now < until; }
};

/// Cooked CharacterMesh0 overrides which differ from the mesh defaults.
struct Skin {
    std::uint16_t id;
    std::string_view mesh;
    std::wstring_view actor;
    std::array<const char*, 4> slots; // MI_UCel_ names in component index order.
    std::string_view folder{}; // Empty when the materials live alongside the mesh's family.

    std::string path(std::size_t slot) const {
        if (slot >= slots.size() || !slots[slot]) return {};
        const auto root = folder.empty() ? mesh.substr(0, mesh.find("/Meshes/")) : folder;
        const auto name = std::string("MI_UCel_") + slots[slot];
        return std::string(root) + "/Materials/" + name + "." + name;
    }
};

inline constexpr std::string_view Mesh1020 = "/Game/MadeInAbyss/Enemies/1020Zarigani/Meshes/SK_1020_Body.SK_1020_Body";
inline constexpr std::string_view Mesh1040 = "/Game/MadeInAbyss/Enemies/1040Oryx/Meshes/SK_1040_Body.SK_1040_Body";
inline constexpr std::string_view Mesh1150 = "/Game/MadeInAbyss/Enemies/1150KasshoGashira/Meshes/1150_Body.1150_Body";
inline constexpr std::string_view Mesh1190 = "/Game/MadeInAbyss/Enemies/1190Frog/Meshes/SK_1190_Body.SK_1190_Body";
inline constexpr std::string_view Mesh1200 = "/Game/MadeInAbyss/Enemies/1200Chou/Meshes/SK_1200_Body.SK_1200_Body";
inline constexpr std::string_view Mesh1210 = "/Game/MadeInAbyss/Enemies/1210Hachidori/Meshes/SK_1210_Body.SK_1210_Body";
inline constexpr std::string_view Mesh1220 = "/Game/MadeInAbyss/Enemies/1220Suzumushi/Meshes/SK_1220_Body.SK_1220_Body";
inline constexpr std::string_view Mesh1260 = "/Game/MadeInAbyss/Enemies/1260Morokutokage/Meshes/SK_1260_Body.SK_1260_Body";
inline constexpr std::string_view Mesh1270 = "/Game/MadeInAbyss/Enemies/1270Wolf/Meshes/SK_1270_Body.SK_1270_Body";
inline constexpr std::string_view Mesh1280 = "/Game/MadeInAbyss/Enemies/1280Kame/Meshes/SK_1280_Body.SK_1280_Body";
inline constexpr std::string_view Mesh1370 = "/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/Meshes/SK_1370_Body.SK_1370_Body";
inline constexpr std::string_view Mesh1420 = "/Game/MadeInAbyss/Enemies/1420BakuhaShokubutu/Meshes/SK_1420_Body.SK_1420_Body";

inline constexpr Skin Skins[] = {
    {1021, Mesh1020, L"/Game/MadeInAbyss/Enemies/1020Zarigani/AI/BP_1021Zarigani.BP_1021Zarigani_C",
     {"1021_Body"}},
    {1022, Mesh1020, L"/Game/MadeInAbyss/Enemies/1020Zarigani/AI/BP_1022Zarigani.BP_1022Zarigani_C",
     {"1022_Body"}},
    {1041, Mesh1040, L"/Game/MadeInAbyss/Enemies/1040Oryx/AI/BP_1041Oryx.BP_1041Oryx_C",
     {"1041_Fur", "1041_Horn", "1041_Mouth"}},
    {1042, Mesh1040, L"/Game/MadeInAbyss/Enemies/1040Oryx/AI/BP_1042Oryx.BP_1042Oryx_C",
     {"1042_Fur", "1042_Horn", "1042_Mouth"}},
    {1150, Mesh1150, L"/Game/MadeInAbyss/Enemies/1150KasshoGashira/AI/BP_1150Kassho.BP_1150Kassho_C",
     {"1150_Body01", "1150_Body02"}},
    {1191, Mesh1190, L"/Game/MadeInAbyss/Enemies/1190Frog/AI/BP_1191GreenFrog.BP_1191GreenFrog_C",
     {"1191", "1191_Mouth", "1191_Eye"}},
    {1192, Mesh1190, L"/Game/MadeInAbyss/Enemies/1190Frog/AI/BP_1192YellowFrog.BP_1192YellowFrog_C",
     {"1192", "1192_Mouth", "1192_Eye"}},
    {1201, Mesh1200, L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BP_1201Chou.BP_1201Chou_C", {"1201_Body"}},
    {1202, Mesh1200, L"/Game/MadeInAbyss/Enemies/1200Chou/AI/BP_1202Chou.BP_1202Chou_C", {"1202_Body"}},
    {1211, Mesh1210, L"/Game/MadeInAbyss/Enemies/1210Hachidori/AI/BP_1211Hachidori.BP_1211Hachidori_C",
     {"1211_Body", "1211_Beak", "1211_Eyes", "1211_Wings"}},
    {1212, Mesh1210, L"/Game/MadeInAbyss/Enemies/1210Hachidori/AI/BP_1212Hachidori.BP_1212Hachidori_C",
     {"1212_Body", "1212_Beak", "1212_Eyes", "1212_Wings"}},
    {1221, Mesh1220, L"/Game/MadeInAbyss/Enemies/1220Suzumushi/AI/BP_1221Suzumushi.BP_1221Suzumushi_C",
     {"1221_Body", "1221_Wing"}},
    {1222, Mesh1220, L"/Game/MadeInAbyss/Enemies/1220Suzumushi/AI/BP_1222Suzumushi.BP_1222Suzumushi_C",
     {"1222_Body", "1222_Wing"}},
    {1261, Mesh1260, L"/Game/MadeInAbyss/Enemies/1260Morokutokage/AI/BP_1261Morokutokage.BP_1261Morokutokage_C",
     {"1261_Body", "1261_Mouth"}},
    {1271, Mesh1270, L"/Game/MadeInAbyss/Enemies/1270Wolf/AI/BP_1271Wolf.BP_1271Wolf_C",
     {"1271_Body", "1271_Face", "1271_Tail", "1271_Eye"}},
    {1272, Mesh1270, L"/Game/MadeInAbyss/Enemies/1270Wolf/AI/BP_1272Wolf.BP_1272Wolf_C",
     {"1272_Body", "1272_Face", "1272_Tail", "1272_Eye"}},
    {1273, Mesh1270, L"/Game/MadeInAbyss/Enemies/1270Wolf/AI/BP_1273Wolf.BP_1273Wolf_C",
     {"1273_Body", "1273_Face", "1273_Tail", "1273_Eye"}},
    {1281, Mesh1280, L"/Game/MadeInAbyss/Enemies/1280Kame/AI/BP_1281Kame.BP_1281Kame_C",
     {"1281_Body", "1281_Body"}, "/Game/MadeInAbyss/Enemies/1281Kame"},
    {1282, Mesh1280, L"/Game/MadeInAbyss/Enemies/1280Kame/AI/BP_1282Kame.BP_1282Kame_C",
     {"1282_Body", "1282_Body"}, "/Game/MadeInAbyss/Enemies/1282Kame"},
    {1380, Mesh1370, L"/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/AI/BP_1380Houdai.BP_1380Houdai_C",
     {"1380_Body", "1380_Flower"}, "/Game/MadeInAbyss/Enemies/1380HoudaiShokubutsu"},
    {1420, Mesh1420, L"/Game/MadeInAbyss/Enemies/1420BakuhaShokubutu/AI/BP_1420BakuhaShokubutu.BP_1420BakuhaShokubutu_C",
     {"1420_Body"}},
    {1421, Mesh1420, L"/Game/MadeInAbyss/Enemies/1420BakuhaShokubutu/AI/BP_1421BakuhaShokubutu.BP_1421BakuhaShokubutu_C",
     {"1421_Body"}},
};

inline const Skin* lookup(std::string_view mesh, std::uint16_t id) {
    for (const auto& skin : Skins) if (skin.id == id && skin.mesh == mesh) return &skin;
    return nullptr;
}

} // namespace enemy_materials

inline bool valid_enemy_material(std::string_view mesh, std::uint16_t id) {
    return !id || enemy_materials::lookup(mesh, id);
}
} // namespace abyss
