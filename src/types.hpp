#pragma once

#include "companion_locomotion.hpp"
#include "head_rotation.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace abyss {

/// Authenticated Steam user identity.
using PeerId = std::uint64_t;

inline constexpr std::size_t MaxPlayers = 16; ///< One host and up to fifteen Steam guests.
inline constexpr std::size_t MaxGuests = MaxPlayers - 1; ///< Maximum remote peers at any endpoint.

/// Stable identity of a loaded map. Zero denotes travel or a non-playable world.
using MapId = std::uint64_t;

/// The transport, session and game thread each track their own stage of admission.
enum class SessionRole { idle, host, guest };

/// The game's two campaigns use separate host checkpoint files.
enum class Campaign : std::uint8_t { unknown, hello, deep };

/// Linear velocity along the Unreal world axes in centimeters per second.
struct Velocity {
    float x{}; ///< Speed along the world X axis.
    float y{}; ///< Speed along the world Y axis.
    float z{}; ///< Speed along the world Z axis.
    bool operator==(const Velocity& other) const { return x == other.x && y == other.y && z == other.z; }
};

/// Normalized inputs of the active player or supporter BlendSpace.
struct Stride {
    float speed{}; ///< Native Speed axis, from standing to full stride.
    float rate{1.0f}; ///< Native AnimPlayRate multiplier.
};

/// Unreal world coordinates in centimeters, with facing in degrees.
struct Pose {
    float x{}; ///< Position along the world X axis.
    float y{}; ///< Position along the world Y axis.
    float z{}; ///< Height along the world Z axis.
    float yaw{}; ///< Heading around the world Z axis.
    Velocity velocity{}; ///< Velocity at the time of this authoritative sample.
    Stride stride{}; ///< Presentation only, only player and companion messages carry it.
    /// Physical pose equality is independent of visual playback.
    bool operator==(const Pose& other) const {
        return x == other.x && y == other.y && z == other.z && yaw == other.yaw && velocity == other.velocity;
    }
};

/// Stock mesh slots replicated only when entering view or changing equipment.
enum class MeshSlot : std::size_t {
    body, face, hair, hat, tops, bottoms, gloves, boots, backpack, glasses, whistle, headlamp, count
};

/// Stock creator palette indices. Mesh IDs already identify the face, hairstyle and outfit.
struct SeekerColors {
    std::uint8_t skin{}, hair{}, left_eye{}, right_eye{}, inner{};
    bool operator==(const SeekerColors& other) const {
        return skin == other.skin && hair == other.hair && left_eye == other.left_eye &&
               right_eye == other.right_eye && inner == other.inner;
    }

    /// Only choices exposed by the Deep character editor are valid.
    bool valid() const {
        return skin >= 1 && skin <= 6 && hair >= 1 && hair <= 10 && left_eye >= 1 && left_eye <= 8 &&
               right_eye >= 1 && right_eye <= 8 && inner >= 1 && inner <= 6;
    }
};

/// Unreal asset paths resolved on the receiving machine.
struct CharacterAppearance {
    std::array<std::string, static_cast<std::size_t>(MeshSlot::count)> meshes; ///< Empty entries are unused slots.
    std::optional<SeekerColors> colors; ///< Named characters retain their authored materials.
    /// Compares outfit contents so equivalent captures do not resend.
    bool operator==(const CharacterAppearance& other) const {
        return meshes == other.meshes && colors == other.colors;
    }
};

/// Bounds the relative key for stock Seeker locomotion blend spaces.
inline constexpr std::size_t MaxHeldStanceLength = 96;

/// Validates the optional folder and stock Seeker locomotion asset name.
inline bool valid_held_stance(std::string_view key, bool allow_dash = false) {
    if (key.empty()) {
        return true;
    }
    if (key.size() > MaxHeldStanceLength ||
        key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/") !=
            std::string_view::npos) {
        return false;
    }
    const auto slash = key.find('/');
    if (slash == 0 || slash == std::string_view::npos || key.find('/', slash + 1) != std::string_view::npos) {
        return false;
    }
    const auto name = key.substr(slash + 1);
    constexpr std::string_view Prefix = "BS_Seeker_";
    const auto ends_with = [name](std::string_view suffix) {
        return name.size() >= suffix.size() && name.substr(name.size() - suffix.size()) == suffix;
    };
    return name.substr(0, Prefix.size()) == Prefix &&
           (ends_with("_IdleWalk") || ends_with("_IdleWalkRun") || ends_with("_IdleWalkRun_Bkpk") ||
            (allow_dash && ends_with("_IdleRun")));
}

/// Only stock Seeker locomotion keys can name a player BlendSpace.
inline bool player_blend_key(std::string_view key) {
    return !key.empty() && valid_held_stance(key, true);
}

/// The nine BS_Seeker_C_Crouch samples use exactly these seven sequences.
inline bool stock_crawl_loop(std::string_view path) {
    constexpr std::string_view folder = "/Game/MadeInAbyss/Characters/Seeker/Animations/Default/";
    constexpr std::string_view prefix = "A_Seeker_C_Crouch_";
    if (path.substr(0, folder.size()) != folder) return false;
    path.remove_prefix(folder.size());
    const auto dot = path.find('.');
    if (dot == std::string_view::npos || path.substr(0, dot) != path.substr(dot + 1) ||
        path.substr(0, prefix.size()) != prefix) return false;
    const auto name = path.substr(prefix.size(), dot - prefix.size());
    return name == "Idle" || name == "Fwd_Crawl" || name == "Bwd_Crawl" ||
           name == "Fwd_Crawl_TurnLt" || name == "Fwd_Crawl_TurnRt" ||
           name == "Bwd_Crawl_TurnLt" || name == "Bwd_Crawl_TurnRt";
}

/// A stock item mesh, hand-relative transform, and optional locomotion stance.
struct HeldItemAppearance {
    std::string mesh; ///< Object path resolved on the receiver.
    std::string socket; ///< Attachment point on the human skeleton.
    std::array<float, 3> location{}; ///< Relative X, Y, Z in centimeters.
    std::array<float, 3> rotation{}; ///< Relative pitch, yaw, roll in degrees.
    std::array<float, 3> scale{1, 1, 1};
    bool skeletal{}; ///< Selects the receiver's visual-only component class.
    std::string stance; ///< Stock blend space key, or empty for regular locomotion.
    bool is_monocular() const {
        return mesh == "/Game/MadeInAbyss/Items/4317Monocle/S_4317Monocle.S_4317Monocle" ||
               mesh == "/Game/MadeInAbyss/Items/4318Monocle/S_4318Monocle.S_4318Monocle";
    }
    /// Compares stable equipment state rather than a component pointer.
    bool operator==(const HeldItemAppearance& other) const {
        return mesh == other.mesh && socket == other.socket && location == other.location &&
               rotation == other.rotation && scale == other.scale && skeletal == other.skeletal &&
               stance == other.stance;
    }
};

/// A stock visual sequence captured when an action starts or changes.
struct ActionAnimation {
    std::string asset; ///< Sequence path, with no gameplay behavior attached.
    std::uint32_t instance{}; ///< Distinguishes repeated uses of the same sequence.
    float position{}; ///< Seconds into the sequence at capture.
    float play_rate{1.0f};
    float clip_start{}; ///< Start of the authored montage segment in sequence seconds.
    float clip_end{}; ///< Last pose in the segment, which can be shorter than the asset.
    float blend_out{}; ///< Authored duration for fading from this action into locomotion.
    bool looping{};
    /// A fresh descriptor is sent only when playback state changes.
    bool operator==(const ActionAnimation& other) const {
        return asset == other.asset && instance == other.instance && position == other.position &&
               play_rate == other.play_rate && clip_start == other.clip_start && clip_end == other.clip_end &&
               blend_out == other.blend_out && looping == other.looping;
    }
};

/// Stock character particle systems can follow the body or its held-item visual.
enum class EffectAnchor : std::uint8_t { body, held_item };

/// One cosmetic emitter captured on activation, with optional animation-trail sockets.
struct CharacterEffect {
    std::string asset; ///< Stock ParticleSystem object path.
    std::string socket; ///< Empty attaches to the component origin.
    std::string trail_start; ///< Both trail sockets are empty for an ordinary emitter.
    std::string trail_end;
    std::array<float, 3> location{}; ///< Attachment-relative XYZ in centimeters.
    std::array<float, 3> rotation{}; ///< Attachment-relative pitch, yaw, and roll in degrees.
    std::array<float, 3> scale{1, 1, 1};
    std::uint32_t instance{}; ///< Changes only for a new activation.
    EffectAnchor anchor{};
    std::uint8_t trail_width_mode{};
    float trail_width{1};
    /// A retained active effect does not need another message.
    bool operator==(const CharacterEffect& other) const {
        return asset == other.asset && socket == other.socket && trail_start == other.trail_start &&
               trail_end == other.trail_end && location == other.location && rotation == other.rotation &&
               scale == other.scale && instance == other.instance && anchor == other.anchor &&
               trail_width_mode == other.trail_width_mode && trail_width == other.trail_width;
    }
};

inline constexpr std::string_view StockItemEffects = "/Game/MadeInAbyss/Effects/Item/"; ///< Shipped item particle packages.
inline constexpr std::string_view StockAssaultParticle =
    "/Game/MadeInAbyss/Effects/Character/0001/PS_Chr0001_Assault_01.PS_Chr0001_Assault_01"; ///< Authored pickaxe and machete movement burst.
inline constexpr std::string_view StockMiningDebris =
    "/Game/MadeInAbyss/Effects/Map/Gimmick/GM_Mining/PS_Rock_Debris_01.PS_Rock_Debris_01"; ///< Seeker digging impact.
inline constexpr std::string_view StockCurseVomit =
    "/Game/MadeInAbyss/Effects/Common/Abnormal_State/PS_AbyssCurse_Vomiting.PS_AbyssCurse_Vomiting";
inline constexpr std::string_view StockCurseVomitDeep =
    "/Game/MadeInAbyss/Effects/Common/Abnormal_State/PS_AbyssCurse_Vomiting_Level5.PS_AbyssCurse_Vomiting_Level5";

/// Swing and digging notifies own these bursts. Do not send a second emitter event.
inline bool authored_swing_burst(std::string_view path) {
    if (path == StockAssaultParticle || path == StockMiningDebris) return true;
    constexpr std::array<std::string_view, 11> assets{
        "Machete/PS_QTE_Slash", "Machete/PS_Slash", "Stick/PS_Pickel_Combo_Charge_05_Smoke",
        "Stick/PS_QTE_Stick_Trail", "Stick/PS_QTE_Stick_Wind_01", "Stick/PS_QTE_Stick_Wind_02",
        "Stick/PS_Stick_Combo_01", "Stick/PS_Stick_Combo_02", "Stick/PS_Stick_Combo_02_Wind",
        "Stick/PS_Stick_Combo_03", "Stick/PS_Stick_Combo_Charge_05"
    };
    if (path.substr(0, StockItemEffects.size()) != StockItemEffects) {
        return false;
    }
    path.remove_prefix(StockItemEffects.size());
    const auto dot = path.find('.');
    const auto slash = path.rfind('/', dot);
    if (dot == std::string_view::npos || slash == std::string_view::npos ||
        path.substr(slash + 1, dot - slash - 1) != path.substr(dot + 1)) {
        return false;
    }
    for (const auto asset : assets) {
        if (path.substr(0, dot) == asset) {
            return true;
        }
    }
    return false;
}

/// Stock item bursts and audited hit particles can use the human @00 root bone.
inline bool uses_stock_root_socket(const CharacterEffect& effect) {
    constexpr std::string_view Root = "/Game/MadeInAbyss/Effects/Common/Blood/";
    const std::string_view path = effect.asset;
    if (effect.anchor != EffectAnchor::body || effect.socket != "@00" || !effect.trail_start.empty() ||
        !effect.trail_end.empty()) {
        return false;
    }
    if (path.substr(0, StockItemEffects.size()) == StockItemEffects || path == StockAssaultParticle) {
        return true;
    }
    if (path.substr(0, Root.size()) != Root) return false;
    const auto asset = path.substr(Root.size());
    return asset == "PS_Blood_S.PS_Blood_S" || asset == "PS_Blood_M.PS_Blood_M" || asset == "PS_Blood_L.PS_Blood_L";
}

/// Only the two stock Curse bursts can be attached to the companion's named neck bone.
inline bool uses_stock_curse_socket(const CharacterEffect& effect) {
    return effect.anchor == EffectAnchor::body && effect.socket == "base-Neck" &&
           effect.trail_start.empty() && effect.trail_end.empty() &&
           (effect.asset == StockCurseVomit || effect.asset == StockCurseVomitDeep);
}

/// The native poison ability can attach its stock particle to a human root or head bone.
inline bool uses_stock_poison_socket(const CharacterEffect& effect) {
    constexpr std::array<std::string_view, 4> StockPoison{
        "/Game/MadeInAbyss/Effects/Common/Abnormal_State/PS_Blue_Poison.PS_Blue_Poison",
        "/Game/MadeInAbyss/Effects/Common/Abnormal_State/PS_Red_Poison.PS_Red_Poison",
        "/Game/MadeInAbyss/Effects/Common/Abnormal_State/PS_Tamaugachi_Poison.PS_Tamaugachi_Poison",
        "/Game/MadeInAbyss/Effects/Common/Abnormal_State/PS_Numbing_Poison.PS_Numbing_Poison",
    };
    if (effect.anchor != EffectAnchor::body || !effect.trail_start.empty() || !effect.trail_end.empty() ||
        (effect.socket != "@00" && effect.socket != "base-Head" && effect.socket != "base-Neck")) {
        return false;
    }
    return std::find(StockPoison.begin(), StockPoison.end(), effect.asset) != StockPoison.end();
}

/// The current small set of active cosmetic emitters for a player.
struct CharacterEffects {
    std::vector<CharacterEffect> active;
    bool operator==(const CharacterEffects& other) const { return active == other.active; }
};

/// Health displayed for one session participant.
struct PlayerHealth {
    float current{}; ///< Latest reported health, including zero.
    float maximum{}; ///< Active maximum health.

    /// A repeated sample does not require another message.
    bool operator==(const PlayerHealth& other) const {
        return current == other.current && maximum == other.maximum;
    }
};

/// The living player's native stats carried with a position checkpoint.
struct PlayerVitals {
    float health{}; ///< A zero value represents a death and is not persisted.
    float satiety{}; ///< Current food level.
    float stamina{}; ///< Current stamina.

    /// Compares the three independently saved values.
    bool operator==(const PlayerVitals& other) const {
        return health == other.health && satiety == other.satiety && stamina == other.stamina;
    }
};

inline constexpr float PlayerVitalsLimit = 10'000.0f; ///< Bounds saved values above stock ranges.

/// Rejects out-of-range and nonfinite values before any persistence or restore.
inline bool valid_player_vitals(PlayerVitals value) {
    return value.health > 0.0f && value.health <= PlayerVitalsLimit &&
           value.satiety >= 0.0f && value.satiety <= PlayerVitalsLimit &&
           value.stamina >= 0.0f && value.stamina <= PlayerVitalsLimit;
}

/// An authenticated remote participant's latest health.
struct PeerHealth {
    PeerId peer{}; ///< Stable Steam identity, independent of map.
    PlayerHealth health{}; ///< Read-only health for display.
    std::shared_ptr<const std::wstring> display_name{}; ///< Resolved locally through Steam for the HUD.
};

inline constexpr std::size_t MaxSharedEnemies = 32; ///< One bit per resident in the sparse pose and HP masks.
inline constexpr std::size_t MaxEnemyMeshPath = 128; ///< Stock enemy mesh packages fit in one roster row.
inline constexpr std::size_t MaxSessionPayload = 5504; ///< Fits the largest reliable roster. Movement remains sparse.
inline constexpr std::uint8_t MaxEnemyContactCue = 5; ///< Stock impact fields in Pickel, Machete, Gun, Bow, Reg order.
inline constexpr std::uint8_t MaxEnemyContactBlood = 1; ///< Selects the native enemy's configured particle.
inline constexpr float MaxEnemyDrawDistance = 10'000'000.0f; ///< Upper bound for a stock mesh draw distance in centimeters.

enum class EnemyPoisonColor : std::uint8_t { blue = 1, red = 2 };
inline constexpr std::size_t MaxEnemyPoisonSocket = 64;
inline constexpr float MaxEnemyPoisonScale = 10.0f;
inline constexpr float MaxEnemyPoisonParam = 1000.0f;

/// One of the two clouds used by the stock enemy poison particles.
struct EnemyPoisonCloud {
    std::array<float, 3> size{}, velocity{}, acceleration{};
    float radius{};
    bool operator==(const EnemyPoisonCloud& other) const {
        return size == other.size && velocity == other.velocity && acceleration == other.acceleration &&
               radius == other.radius;
    }
};

/// Active stock poison visuals only. The host alone applies the actual poison condition.
struct EnemyPoisonEffect {
    EnemyPoisonColor color{};
    std::string socket;
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
    std::array<EnemyPoisonCloud, 2> clouds; ///< Smoke, then bubbles, in native parameter order.
    std::array<float, 3> ring_size{};
    bool operator==(const EnemyPoisonEffect& other) const {
        return color == other.color && socket == other.socket && scale == other.scale &&
               clouds == other.clouds && ring_size == other.ring_size;
    }
};

/// Bounds both observed emitters and received cosmetic detail without trusting an asset or parameter name.
inline bool valid_enemy_poison_effect(const EnemyPoisonEffect& poison) {
    const auto vector_in = [](const std::array<float, 3>& values, float minimum, float maximum) {
        return std::all_of(values.begin(), values.end(), [&](float value) { return value >= minimum && value <= maximum; });
    };
    if ((poison.color != EnemyPoisonColor::blue && poison.color != EnemyPoisonColor::red) ||
        poison.socket.size() > MaxEnemyPoisonSocket ||
        poison.socket.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_@-") !=
            std::string::npos || !vector_in(poison.scale, 0.01f, MaxEnemyPoisonScale) ||
        !vector_in(poison.ring_size, 0.0f, MaxEnemyPoisonParam)) return false;
    return std::all_of(poison.clouds.begin(), poison.clouds.end(), [&](const EnemyPoisonCloud& cloud) {
        return cloud.radius >= 0.0f && cloud.radius <= MaxEnemyPoisonParam &&
               vector_in(cloud.size, 0.0f, MaxEnemyPoisonParam) &&
               vector_in(cloud.velocity, -MaxEnemyPoisonParam, MaxEnemyPoisonParam) &&
               vector_in(cloud.acceleration, -MaxEnemyPoisonParam, MaxEnemyPoisonParam);
    });
}

/// Rendering and cosmetic state read from one stock enemy, sent separately from roster and motion.
// The stock movement capsule is independent of attack triggers, the damage
// mesh and weak points. Its origin is expressed relative to the visible mesh.
struct EnemyMovement {
    std::uint16_t radius{}, half{};
    std::array<std::int16_t,3> offset{};
    bool mesh_blocks{};
    bool operator==(const EnemyMovement&) const = default;
    bool valid() const {
        if (!radius) return !half && offset == decltype(offset){};
        return radius >= 5 && radius <= 500 && half >= radius && half <= 650 &&
            std::hypot(float(offset[0]), float(offset[1]), float(offset[2])) <= 1200.f;
    }
};

struct EnemyPresentation {
    std::string sound_bank; ///< EnemySoundAsset used by stock sound notifies.
    std::array<std::string, MaxEnemyContactCue> impacts; ///< Stock weapon impact cues.
    std::string blood; ///< BloodyEffectParticle configured on this actor.
    std::string death; ///< Last compatible sequence authored by the native death montage.
    float death_position{}; ///< Sequence-local time at the end of the stock montage segment.
    float max_draw_distance{}; ///< Effective maximum on the host mesh. Zero disables distance culling.
    std::optional<EnemyPoisonEffect> poison; ///< Observed native particle active on the live actor.
    std::uint8_t scale_percent{100}; ///< Uniform world-space mesh scale, sent only on appearance changes.
    std::uint16_t material_id{}; ///< Local stock material lookup when two species share a body.
    std::uint16_t gauge_id{}; ///< Native EnemyId on actors that support a stock nameplate.
    std::int16_t gauge_z{}; ///< Height in centimeters above the replicated mesh origin.
    std::uint64_t gauge_site{}; ///< Stock placement key, never a remote object path.
    bool splitjaw_battle{}; ///< Map owner's stock encounter state. Audio stays local.
    std::optional<EnemyMovement> movement;
    bool operator==(const EnemyPresentation& other) const {
        return sound_bank == other.sound_bank && impacts == other.impacts && blood == other.blood &&
            death == other.death && death_position == other.death_position && max_draw_distance == other.max_draw_distance &&
            poison == other.poison && scale_percent == other.scale_percent && material_id == other.material_id &&
            gauge_id == other.gauge_id && gauge_z == other.gauge_z && gauge_site == other.gauge_site &&
            splitjaw_battle == other.splitjaw_battle && movement == other.movement;
    }
};

/// Accepts a canonical stock asset path. The game bridge also checks its Unreal type before playback.
inline bool stock_enemy_cosmetic_path(std::string_view path, std::string_view root) {
    if (path.size() > 192 || path.substr(0, root.size()) != root || path.find("//") != std::string_view::npos ||
        path.find("..") != std::string_view::npos ||
        path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.") != std::string_view::npos) return false;
    const auto slash = path.rfind('/'), dot = path.find('.');
    return dot != std::string_view::npos && slash != std::string_view::npos && dot > slash + 1 &&
           path.substr(slash + 1, dot - slash - 1) == path.substr(dot + 1);
}

inline constexpr std::string_view EnemySoundRoot = "/Game/MadeInAbyss/Sounds/";
inline constexpr std::string_view EnemyParticleRoot = "/Game/MadeInAbyss/Effects/";

/// Only used for a notify read from a local stock enemy animation. Never used to admit network strings.
inline bool stock_enemy_notify_socket(std::string_view name) {
    return name == "@00" || (name.size() <= 64 &&
        name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == name.npos);
}

inline constexpr std::size_t MaxEnemyClipCues = 32;
inline constexpr std::string_view StockCorpseWeeperMesh = "/Game/MadeInAbyss/Enemies/1100Nakikabane/Meshes/SK_1100_Body.SK_1100_Body";
inline constexpr std::string_view StockSplitjawMesh =
    "/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Meshes/SK_1110_Body.SK_1110_Body";

/// Only a broad-phase bound. The map owner checks actual reach on the animated physics asset.
inline constexpr float SplitjawBroadPhaseCm = 1550.0f; // Imported sphere 1214 + pivot offset 22 + 275 cm reach.

/// Large animated bodies can extend past the standard 375 cm pivot check. These are
/// broad-phase ceilings from (imported sphere + origin offset) * stock scale + 275 cm.
/// The owner still measures the closest animated body and checks facing and visibility.
inline float stock_body_melee_limit(std::string_view mesh) {
    constexpr std::pair<std::string_view, float> limits[]{
        {"/Game/MadeInAbyss/Enemies/1020Zarigani/Meshes/SK_1020_Body.SK_1020_Body", 1400.f},
        {"/Game/MadeInAbyss/Enemies/1070Gokouge/Meshes/SK_1070_Body.SK_1070_Body", 750.f},
        {"/Game/MadeInAbyss/Enemies/1090Ottobus/Meshes/SK_1090_Body.SK_1090_Body", 1525.f},
        {StockCorpseWeeperMesh, 1000.f},
        {StockSplitjawMesh, SplitjawBroadPhaseCm},
        {"/Game/MadeInAbyss/Enemies/1120Madokajaku/Meshes/SK_1120_Body.SK_1120_Body", 1225.f},
        {"/Game/MadeInAbyss/Enemies/1140Tamaugachi/Meshes/SK_1140_Body.SK_1140_Body", 850.f},
        {"/Game/MadeInAbyss/Enemies/1150KasshoGashira/Meshes/1150_Body.1150_Body", 1625.f},
        {"/Game/MadeInAbyss/Enemies/1170BlueBird/Meshes/SK_1170_Body.SK_1170_Body", 4200.f},
        {"/Game/MadeInAbyss/Enemies/1290Kujaku/Meshes/SK_1290_Body.SK_1290_Body", 1500.f},
        {"/Game/MadeInAbyss/Enemies/1300Takaashigani/Meshes/SK_1300_Body.SK_1300_Body", 2175.f},
        {"/Game/MadeInAbyss/Enemies/1310LeafySeadragon/Meshes/SK_1310_Body.SK_1310_Body", 1575.f},
        {"/Game/MadeInAbyss/Enemies/1320Ryugunotsukai/Meshes/SK_1320_body.SK_1320_body", 3200.f},
    };
    for (const auto& [asset, limit] : limits) if (mesh == asset) return limit;
    return 0.f;
}

/// The stock 1200 family shares one mesh and uses a different body material for each variant.
enum class MothVariant : std::uint8_t { stock_1200, stock_1201, strength_sucker };
inline constexpr std::string_view StockMothMesh = "/Game/MadeInAbyss/Enemies/1200Chou/Meshes/SK_1200_Body.SK_1200_Body";

/// Forest bird placements notify stock story logic and can only supply existing residents.
enum class StockSpawnerPlacement { unsupported, ambient, forest_bird };

/// Matches the native event flags for the placement. Missing SDK fields leave the encounter local.
inline bool stock_spawner_event_flags(StockSpawnerPlacement kind, std::optional<bool> invoke_event,
                                      std::optional<bool> event_battle) {
    return kind != StockSpawnerPlacement::unsupported && event_battle == false &&
           invoke_event == (kind == StockSpawnerPlacement::forest_bird);
}

inline constexpr std::wstring_view Map13Hummingbird = L"13/Map13.Map13:PersistentLevel.Spawn_Hachidori_A9";

/// Classifies an authored enemy spawner path relative to the stock Maps directory.
inline StockSpawnerPlacement stock_spawner_placement(std::wstring_view name) {
    if (name == Map13Hummingbird) return StockSpawnerPlacement::ambient;
    const auto digits = name.substr(0, 2);
    if (digits.size() != 2 || digits == L"00" || digits.find_first_not_of(L"0123456789") != name.npos)
        return StockSpawnerPlacement::unsupported;
    name.remove_prefix(digits.size());
    const auto consume = [&name](std::wstring_view prefix) {
        if (name.substr(0, prefix.size()) != prefix) return false;
        name.remove_prefix(prefix.size());
        return true;
    };
    if (!consume(L"/Enemies/M") || !consume(digits) || !consume(L"_Enemies")) return StockSpawnerPlacement::unsupported;
    const auto suffix = name.substr(0, name.find(L'.'));
    const bool deep = suffix == L"_D" && (digits == L"10" || digits == L"11" || digits == L"37");
    const bool shared = suffix == L"_HD" && (digits == L"02" || digits == L"09");
    const bool split = suffix.size() == 2 && suffix[0] == L'_' && suffix[1] >= L'A' &&
        ((digits == L"30" && suffix[1] <= L'D') || ((digits == L"42" || digits == L"43") && suffix[1] <= L'C'));
    if (!suffix.empty() && !deep && !shared && !split) return StockSpawnerPlacement::unsupported;
    if (!consume(suffix) || !consume(L".M") || !consume(digits) || !consume(L"_Enemies") || !consume(suffix) ||
        !consume(L":PersistentLevel.") || name.empty() || name.find_first_of(L"./:") != name.npos) return StockSpawnerPlacement::unsupported;
    // The Forest of Temptation's Deep supplement contains two stock Corpse-Weeper spawners.
    if (deep && digits == L"10") {
        return name == L"Spawn_Nakikabane_A" || name == L"Spawn_Nakikabane_B" ?
            StockSpawnerPlacement::forest_bird : StockSpawnerPlacement::unsupported;
    }
    return StockSpawnerPlacement::ambient;
}

/// Custom spawners keep their own timers, selection and event callbacks. Only share an existing resident.
enum class ResidentSpawner { none, simple, blueprint, kassho, reinforcement, qte };

/// Authored noncombat Splitjaw turns and watch animation. Never interrupt a strike or feeding.
inline bool splitjaw_patrol(std::wstring_view clip) {
    return clip == L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Montages/AM_1110_Wait_Turn_Lt.AM_1110_Wait_Turn_Lt" ||
           clip == L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Montages/AM_1110_Wait_Turn_Rt.AM_1110_Wait_Turn_Rt" ||
           clip == L"/Game/MadeInAbyss/Enemies/1110Benikuchinawa/Montages/AM_1110_Watch.AM_1110_Watch";
}

/// For these roaming actors the stock tree and the live notify owner must also match.
struct StockHandoffClip {
    std::wstring_view tree;
    bool attack{};
};

inline StockHandoffClip stock_handoff_clip(std::wstring_view path) {
    constexpr std::wstring_view root = L"/Game/MadeInAbyss/Enemies/";
    if (path.substr(0, root.size()) != root) return {};
    path.remove_prefix(root.size());
    const auto dot = path.find(L'.');
    const auto asset = path.substr(0, dot);
    if (dot == path.npos || path.substr(dot + 1) != asset.substr(asset.rfind(L'/') + 1)) return {};
    // The stock flight tree has three passive movement montages and one bite.
    // accepts_handoff still vetoes active hit windows and scripted sequences.
    if (asset == L"1120Madokajaku/Montages/AM_1120_Attack_Bite_Attack" ||
        asset == L"1120Madokajaku/Montages/AM_1120_Move_Flap" ||
        asset == L"1120Madokajaku/Montages/AM_1120_Move_Glide" ||
        asset == L"1120Madokajaku/Montages/AM_1120_Move_Glide_End")
        return {L"/Game/MadeInAbyss/Enemies/1120Madokajaku/AI/BT_1120Madokajaku.BT_1120Madokajaku",
                asset == L"1120Madokajaku/Montages/AM_1120_Attack_Bite_Attack"};
    if (asset == L"1080Inbyou/Montages/AM_1080_Attack1")
        return {L"/Game/MadeInAbyss/Enemies/1080Inbyou/AI/BT_1080Inbyou.BT_1080Inbyou", true};
    if (asset == L"1180Fuchiitachi/Montages/AM_1180_Idle2_Start" ||
        asset == L"1180Fuchiitachi/Montages/AM_1180_Idle2_End")
        return {L"/Game/MadeInAbyss/Enemies/1180Fuchiitachi/AI/BT_1180Fuchiitachi.BT_1180Fuchiitachi", false};
    if (asset == L"1220Suzumushi/Montages/AM_1220_Attack5" || asset == L"1220Suzumushi/Montages/AM_1220_Attack6")
        return {L"/Game/MadeInAbyss/Enemies/1220Suzumushi/AI/BT_1220Suzumushi.BT_1220Suzumushi", true};
    // All three Attack5 variants reference the same clips under the 1280 Kame tree.
    constexpr std::wstring_view kame = L"1280Kame/Montages/AM_128";
    if (asset.size() > kame.size() && asset.substr(0, kame.size()) == kame &&
        asset[kame.size()] >= L'0' && asset[kame.size()] <= L'2') {
        const auto phase = asset.substr(kame.size() + 1);
        if (phase == L"_Attack5_Start" || phase == L"_Attack5_Loop" || phase == L"_Attack5_End")
            return {L"/Game/MadeInAbyss/Enemies/1280Kame/AI/BT_1280Kame.BT_1280Kame", true};
    }
    constexpr std::wstring_view verified[] = {
        // All three Horncriers use the 1040 tree's dash phases and four additional attacks.
        L"1040Oryx/Montages/AM_1040_Attack1_Start", L"1040Oryx/Montages/AM_1040_Attack1_Loop",
        L"1040Oryx/Montages/AM_1040_Attack1_Attack", L"1040Oryx/Montages/AM_1040_Attack5",
        L"1040Oryx/Montages/AM_1040_Attack6", L"1040Oryx/Montages/AM_1040_Attack7",
        L"1040Oryx/Montages/AM_1040_Attack8", L"1130Kuongatari/Montages/AM_1130_Attack1_Start",
        L"1180Fuchiitachi/Montages/AM_1180_Attack", L"1210Hachidori/Montages/AM_1210_Attack1",
        L"1210Hachidori/Montages/AM_1210_Attack2", L"1270Wolf/Montages/AM_1270_Attack5",
        L"1240Kuwagata/Montages/AM_1240_Attack5_Attack",
        L"1240Kuwagata/Montages/AM_1240_Attack6", L"1240Kuwagata/Montages/AM_1240_Attack7",
        L"1400Tsurufurisou/Montages/AM_1400_Attack", L"1410Tsurufurisou/Montages/AM_1410_Attack"
    };
    for (const auto name : verified) if (asset == name) return {{}, true};
    return {};
}

inline bool pausable_enemy_attack(std::wstring_view path) {
    return stock_handoff_clip(path).attack;
}

/// The exit is already retiring. Suspending its local duplicate must not request another spawn.
inline constexpr std::wstring_view CroakerExit =
    L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Exit.AM_1190_Exit";
inline constexpr std::wstring_view CroakerEnter =
    L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Enter.AM_1190_Enter";

/// These locomotion and attack clips can be paused on a suspended, non-scripted Croaker.
inline bool pausable_croaker_action(std::wstring_view path) {
    constexpr std::wstring_view prefix = L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/";
    if (path.substr(0, prefix.size()) != prefix) return false;
    path.remove_prefix(prefix.size());
    const auto dot = path.find(L'.');
    if (dot == path.npos || path.substr(0, dot) != path.substr(dot + 1)) return false;
    const auto name = path.substr(0, dot);
    return name == L"AM_1190_Move_Fwd" || name == L"AM_1190_Move_Bwd" ||
           name == L"AM_1190_Move_Lt" || name == L"AM_1190_Move_Rt" ||
           name == L"AM_1190_Shot" || name == L"AM_1190_Shot_Up" ||
           name == L"AM_1190_A_1190_BiteAttack" || name == L"AM_1190_A_1190_RocketJump" ||
           name == L"AM_1190_JumpPress";
}

/// Stock noncombat poses, including the entry and retreat of a roaming Croaker.
inline bool passive_enemy_montage(std::wstring_view path) {
    if (const auto rule = stock_handoff_clip(path); !rule.tree.empty()) return !rule.attack;
    if (path == CroakerExit || path == CroakerEnter ||
        path == L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_Rotate.AM_1190_Rotate") return true;
    constexpr std::wstring_view root = L"/Game/MadeInAbyss/Enemies/";
    if (path.substr(0, root.size()) != root) return false;
    path.remove_prefix(root.size());
    const auto slash = path.find(L'/');
    if (slash < 4 || slash == path.npos || path.substr(slash, 13) != L"/Montages/AM_") return false;
    const auto id = path.substr(0, 4);
    const auto name = path.substr(slash + 10);
    const auto dot = name.find(L'.');
    if (dot == name.npos || dot < 9 || name.substr(0, dot) != name.substr(dot + 1) ||
        name.substr(3, 4) != id || name[7] != L'_') return false;
    const auto clip = name.substr(8, dot - 8);
    const auto family = path.substr(0, slash);
    if (family == L"1040Oryx")
        return clip == L"Observe" || clip == L"Turn" || clip == L"Idle2_Start" || clip == L"Idle2_End" ||
               clip == L"Idle_To_Sit" || clip == L"Sit" || clip == L"Sit_To_Idle";
    if (family == L"1090Ottobus")
        return clip == L"Idle2" || clip == L"Turn_L_Lt" || clip == L"Turn_L_Rt" ||
               clip == L"Turn_S_Lt" || clip == L"Turn_S_Rt";
    if (family == L"1140Tamaugachi") return clip == L"Idle_Turn_Lt" || clip == L"Idle_Turn_Rt";
    if (family == L"1260Morokutokage") return clip == L"Idle2_Start" || clip == L"Idle2_End";
    if (id == L"1300") return clip == L"Sleep" || clip == L"Sleep_Ac1" || clip == L"Sleep_Ac2" || clip == L"Sleep_Shake";
    if (clip == L"Sleep") return id == L"1020" || id == L"1220" || id == L"1280";
    if (clip == L"Idle_B") return id == L"1190" || id == L"1220" || id == L"1230" || id == L"1240";
    if (clip == L"Idle_Seek") return id == L"1330";
    if (clip == L"Idle" || clip == L"Idle_Turn_Lt" || clip == L"Idle_Turn_Rt")
        return id == L"1070" || id == L"1080" || id == L"1150";
    if (clip == L"Idle_A" || clip == L"Idle_C") return id == L"1190";
    if (id != L"1330" && id != L"1070" && id != L"1100" && id != L"1160" && id != L"1170") return false;
    return clip == L"Move_Fwd" || clip == L"Move_Bwd" || clip == L"Move_Lt" || clip == L"Move_Rt" ||
           clip == L"Move_Glide" || clip == L"Move_GoUp" || clip == L"Move_Idle" ||
           (id == L"1330" && (clip == L"Move_BwdLt" || clip == L"Move_BwdRt" ||
                              clip == L"Move_FwdLt" || clip == L"Move_FwdRt"));
}

inline ResidentSpawner stock_resident_spawner(std::wstring_view placement, std::wstring_view type,
                                               std::wstring_view enemy, bool invoke) {
    using Kind = ResidentSpawner;
    if (stock_spawner_placement(placement) != StockSpawnerPlacement::ambient) return Kind::none;
    const auto map = placement.substr(0, 2);
    const auto name = placement.substr(placement.rfind(L'.') + 1);
    // Stock finishers have authored cameras even during ordinary patrol. Never start these spawners.
    if (!invoke && type == L"BP_SpawnMorokutokage" && name == L"Spawn_Morokutokage_A" &&
        ((map == L"32" && enemy == L"1260Morokutokage/AI/BP_1260Morokutokage") ||
         ((map == L"39" || map == L"40") && enemy == L"1260Morokutokage/AI/BP_1261Morokutokage")))
        return Kind::qte;
    if (type == L"BP_SpawnSimple" && invoke && name.substr(0, 6) == L"Spawn_") {
        if (map == L"18" && enemy == L"1090Ottobus/AI/BP_1090Ottobus" &&
            (name == L"Spawn_Ottobus_A" || name == L"Spawn_Ottobus_B")) return Kind::qte;
        if (map == L"38" && enemy == L"1140Tamaugachi/AI/BP_1140TamaugachiRock" &&
            name == L"Spawn_Tamaugachi_A_0") return Kind::qte;
        if (enemy == L"1140Tamaugachi/AI/BP_1140Tamaugachi") {
            if (map == L"33" && (name == L"Spawn_Tamaugachi_A1" || name == L"Spawn_Tamaugachi_B1" ||
                                name == L"Spawn_Tamaugachi_C1")) return Kind::qte;
            constexpr std::wstring_view prefix = L"Spawn_Tamaugachi_";
            if (map == L"30" && name.size() == prefix.size() + 1 && name.substr(0, prefix.size()) == prefix &&
                name.back() >= L'A' && name.back() <= L'D' &&
                placement.substr(0, placement.find(L'.')).back() == name.back()) return Kind::qte;
        }
        constexpr std::wstring_view residents[] = {
            L"1020Zarigani/AI/BP_1020Zarigani", L"1020Zarigani/AI/BP_1021Zarigani", L"1020Zarigani/AI/BP_1022Zarigani",
            L"1080Inbyou/AI/BP_1080Inbyou", L"1100Nakikabane/AI/BP_1100Nakikabane", L"1220Suzumushi/AI/BP_1221Suzumushi",
            L"1290Kujaku/AI/BP_1290Kujaku", L"1300Takaashigani/AI/BP_1300Takaashigani",
            L"1310LeafySeadragon/AI/BP_1310LeafySeadragon", L"1320Ryugunotsukai/AI/BP_1320Ryugunotsukai"};
        for (const auto expected : residents) if (enemy == expected) return Kind::simple;
    }
    if (type == L"BP_SpawnReinforce" && !invoke && map == L"08" && enemy == L"1180Fuchiitachi/AI/BP_1180Fuchiitachi" &&
        (name == L"Spawn_Fuchiitachi_E" || name == L"Spawn_Fuchiitachi_F_1" || name == L"Spawn_Fuchiitachi_L"))
        return Kind::reinforcement;
    if (type == L"BP_SpawnBenikuchinawa" && invoke && (map == L"08" || map == L"20") &&
        enemy == L"1110Benikuchinawa/AI/BP_1110Benikuchinawa" &&
        (name == L"Spawn_Benikuchinawa_A" || name == L"Spawn_Benikuchinawa_B" || name == L"Spawn_Benikuchinawa_C"))
        return Kind::simple;
    if (type == L"BP_SpawnMadokajaku" && invoke && enemy == L"1120Madokajaku/AI/BP_1120Madokajaku")
        return Kind::simple;
    if (type == L"BP_SpawnKassho" && invoke && enemy == L"1150KasshoGashira/AI/BP_1150Kassho")
        return Kind::kassho;
    if (type == L"BP_SpawnPlayerIsInside" && invoke && enemy == L"1130Kuongatari/AI/BP_1130Kuongatari")
        return Kind::blueprint;
    if (type == L"BP_SpawnWallCrawler" && (enemy == L"1230Yamori/AI/BP_1230Yamori" ||
        (!invoke && (enemy == L"1330Musasabi/AI/BP_1330Musasabi" || enemy == L"1340Tako/AI/BP_1340Tako"))))
        return Kind::blueprint;
    if (type == L"BP_SpawnBakuhaShokubutu" && !invoke &&
        (enemy == L"1370HoudaiShokubutsu/AI/BP_1370Houdai" || enemy == L"1420BakuhaShokubutu/AI/BP_1420BakuhaShokubutu" ||
         enemy == L"1420BakuhaShokubutu/AI/BP_1421BakuhaShokubutu" || enemy == L"1420BakuhaShokubutu/AI/BP_1422BakuhaShokubutu"))
        return Kind::blueprint;
    return Kind::none;
}

/// Squared distance in cm from a talon to the center segment of the vertical player capsule.
inline float bird_talon_gap_squared(const Pose& talon, const Pose& center, float radius, float half_height) {
    const float dx = talon.x - center.x, dy = talon.y - center.y;
    const float dz = std::max(0.0f, std::abs(talon.z - center.z) - (half_height - radius));
    return dx * dx + dy * dy + dz * dz;
}

/// Identifies a captive in one player's current stock party and a particular grab by the map owner.
struct BirdCarry {
    PeerId victim{}; ///< Player whose game controls the captive.
    std::uint32_t serial{}; ///< Advances for each grab.
    std::uint8_t companion_slot{}; ///< Zero selects the player. Stock companion slots start at one.
    std::uint32_t companion_instance{}; ///< Exact companion occupying the slot when caught.
    std::uint32_t death_serial{}; ///< A nonzero serial selects the recorded body from that death.
    bool operator==(const BirdCarry& other) const {
        return victim == other.victim && serial == other.serial && companion_slot == other.companion_slot &&
               companion_instance == other.companion_instance && death_serial == other.death_serial;
    }
};

/// A short-lived cosmetic player or companion body, independent of its owner's next playable pawn.
struct BirdBody {
    PeerId owner{};
    std::uint32_t death_serial{};
    std::uint8_t companion_slot{};
    std::uint32_t companion_instance{};
    MapId map{};
    Campaign campaign{};
    std::uint32_t visit{}; ///< Host-issued appearance that reported the death.
    Pose pose{};
    std::shared_ptr<const CharacterAppearance> assets;
    bool spent{}; ///< A dropped body can finish its local physics without starting a second grab.
};

/// A confirmed local firearm projectile touched this particular carry on a viewer.
struct BirdShot {
    std::uint32_t enemy{};
    BirdCarry carry;
    std::uint32_t attack{}; ///< Per-shooter projectile serial, independent of animation playback.
    PeerId shooter{};
};

/// Identifies the native actor and its mesh offset for restoring a living enemy after a map-owner change.
struct EnemySpawnAnchor {
    std::string placement; ///< Exact cooked placement of the native spawner.
    std::string enemy_class; ///< Exact cooked Blueprint class, including its variant.
    Pose actor_pose; ///< Native pawn origin at the anchor sample.
    Pose mesh_pose; ///< Visible mesh at the same sample.
    PeerId raid_rider{}; ///< A managed raid slot follows its climber across simulator changes.
    std::uint8_t raid_slot{}; ///< One-based index into this placement's SpawnStartTimes.
    std::int32_t status_id{}; ///< Expected spawner override. Zero uses the enemy class's own monster row.
    bool operator==(const EnemySpawnAnchor& other) const {
        return placement == other.placement && enemy_class == other.enemy_class &&
               raid_rider == other.raid_rider && raid_slot == other.raid_slot && status_id == other.status_id &&
               actor_pose == other.actor_pose && mesh_pose == other.mesh_pose;
    }
};

/// A display snapshot of an enemy simulated by its map owner.
struct EnemyVisual {
    std::uint32_t id{}; ///< Lifetime identity allocated by the host.
    std::string mesh; ///< Exact cooked SkeletalMesh object path.
    Pose pose{}; ///< World transform of the visible mesh.
    PlayerHealth health{}; ///< Stock health read on the host's game thread.
    std::shared_ptr<const ActionAnimation> animation{}; ///< Current host playback segment, shared only on change.
    std::array<std::int8_t, 2> vine_aim{}; ///< Vine-stopper aim yaw and pitch in whole degrees.
    MothVariant moth_variant{}; ///< Stock material selector, carried only in this family's reliable roster rows.
    std::shared_ptr<const EnemyPresentation> presentation{}; ///< Cached native cosmetic assets.
    BirdCarry carry{}; ///< Only a living Corpse-Weeper can hold a player.
    std::uint32_t carry_visit{}; ///< Session-supplied lifetime of the captive's map presence.
    std::array<std::uint8_t, 2> flight_angles{}; ///< Mesh pitch and roll, in 1/256 turns.
    std::shared_ptr<const EnemySpawnAnchor> spawn_anchor{}; ///< Reliable restore data sent when the native source changes.
    bool settling{}; ///< A terminal montage section is active but the body is still moving.
    bool landed{}; ///< The simulator observed and froze the final mesh transform.
    std::int8_t fade{}; ///< Living timeline, in 10 ms remaining. Positive enters, negative leaves.
    std::uint8_t swim_scale{100}; ///< Percent of the stock swimming mesh, independent of catch size.
};

/// A roster applies only to one playable map. Zero clears the roster.
struct EnemyView {
    MapId map{};
    std::vector<EnemyVisual> enemies;
};

/// The stock climbing and rope notifies swing left, right or behind a fixed-facing
/// rider. Only these exact clips can use a non-forward contact on a traversal.
inline bool traversal_melee_clip(std::string_view path, bool pickax) {
    constexpr std::string_view root = "/Game/MadeInAbyss/Characters/Seeker/Animations/";
    if (!path.starts_with(root)) return false;
    path.remove_prefix(root.size());
    const auto dot = path.find('.');
    if (dot == path.npos || path.substr(0, dot).substr(path.rfind('/', dot) + 1) != path.substr(dot + 1)) return false;
    path = path.substr(0, dot);
    constexpr std::string_view wall = "WallClimb/A_Seeker_C_WallClimb_";
    constexpr std::string_view rope = "RopeAccess/A_Seeker_C_RopeAccess_";
    const bool climb = path.starts_with(wall);
    if (!climb && !path.starts_with(rope)) return false;
    path.remove_prefix(climb ? wall.size() : rope.size());
    const bool air = !climb && path.starts_with("Air_");
    if (air) path.remove_prefix(4);
    const std::string_view swing = climb ? (pickax ? "Pickel_Atk" : "Machete_Atk") :
                                          (pickax ? "Pickel_Attack" : "Machete_Attack");
    if (!path.starts_with(swing)) return false;
    path.remove_prefix(swing.size());
    return (air && path.empty()) || path == "_Ct" || path == "_Lt" || path == "_Rt";
}

/// Manual atlas stamps only. Event markers and discovery flags stay local.
struct MapStamp {
    std::int32_t level{};
    std::array<float, 3> point{};
    std::uint8_t type{}; // EMappingStampType, None / Treasure / Risk / Safety
    bool operator==(const MapStamp&) const = default;
};
using StampBoard = std::array<MapStamp, 99>; // MIAFlagManagerSubsystem::InitFlagManager

inline bool valid_stamp(const MapStamp& s) {
    return s.type >= 1 && s.type <= 3 &&
           ((s.level >= 1 && s.level <= 50) || s.level == 60 || s.level == 80) &&
           std::ranges::all_of(s.point, [](float x) { return std::abs(x) <= 10'000'000.f; });
}

struct StampEdit {
    std::uint8_t slot{};
    MapStamp stamp;
    bool remove{};
};

// A visual enemy has no native AI target. For an otherwise unaimed ground
// swing, use the combo's unlocked 150 cm / 90 degree limits once, for yaw
// only. This never supplies a damage claim or extends the weapon sweep.
inline std::optional<float> guest_swing_yaw(Pose pawn, const std::array<float,3>& point) {
    const float dx = point[0] - pawn.x, dy = point[1] - pawn.y, dz = point[2] - pawn.z;
    if (!(dx*dx + dy*dy >= 25.f && dx*dx + dy*dy + dz*dz <= 150.f*150.f && dz <= 100.f)) return {};
    const float yaw = std::atan2(dy, dx) * 57.29577951f;
    if (!(std::abs(std::remainder(yaw - pawn.yaw, 360.f)) <= 45.f)) return {};
    return yaw;
}

/// A guest reports contact from one stock melee action against one host enemy.
inline constexpr std::size_t MaxSwingEnemies = 8;
// MeleeAttackMontageInfo_Player uses these two exact sequences for the
// normal charged release. A cinematic alone cannot report a contact.
inline constexpr std::string_view PickChargeRelease =
    "/Game/MadeInAbyss/Characters/Seeker/Animations/Pickel/A_Seeker_C_Pickel_QTE_Attack_Swing";
inline constexpr std::string_view BladeChargeRelease =
    "/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_C_Machete_QTE_Atk_Swing";
inline std::uint8_t melee_group_mask(std::string_view path) {
    constexpr std::string_view blade = "/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_C_Machete_";
    if (!path.starts_with(blade)) return 1;
    if (path.substr(0,path.find('.'))==BladeChargeRelease) return 2;
    path.remove_prefix(blade.size());
    if (path.starts_with("Charge_Atk")) return 2;
    return path.starts_with("Atk5_") ? 3 : 1;
}

struct EnemyHit {
    std::uint32_t enemy{}; ///< Identity from the current host roster.
    std::uint32_t attack{}; ///< Identity of the guest's active reliable action.
    std::optional<std::array<std::int16_t, 3>> sample{}; ///< Swing offset in cm. Only the host can resolve a collision.
    std::optional<std::array<std::int16_t, 3>> prior{}; ///< Optional preceding center relative to the same authenticated pose.
    std::uint8_t weapon_group{}; ///< Index into the stock notify mask, never a client-supplied radius.
    // Another part of the same pick can touch on the same frame. Send
    // only its center delta. Zero means the first sweep was the only one.
    std::array<std::int8_t,3> pick_section{};
    bool follow_through{}; ///< Only after the owner reported an empty scene sweep.
    // A second measured section can touch mid-swing and miss at its end.
    // Its previous offset is relative to the first section's previous center.
    std::optional<std::array<std::int8_t,3>> pick_prior{};

    bool has_section() const { return pick_section != decltype(pick_section){}; }
    std::array<std::int16_t,3> section_center() const {
        auto center = *sample;
        for (int i=0; i<3; ++i) center[i] += pick_section[i];
        return center;
    }
    std::array<std::int16_t,3> section_start() const {
        if (!pick_prior || !prior) return section_center();
        auto center = *prior;
        for (int i=0; i<3; ++i) center[i] += (*pick_prior)[i];
        return center;
    }

    // Retain the widest pair that actually contacted this enemy. Two
    // sections can have different motion, so don't infer one from the other.
    void include_section(const EnemyHit& other) {
        if (!sample || !other.sample || weapon_group || other.weapon_group ||
            enemy != other.enemy || attack != other.attack) return;
        const auto offset = [](auto a, auto b) {
            return std::array{int(b[0])-a[0],int(b[1])-a[1],int(b[2])-a[2]};
        };
        const auto squared = [](auto a) { return a[0]*a[0]+a[1]*a[1]+a[2]*a[2]; };
        const auto delta = offset(*sample,*other.sample);
        if (squared(delta) <= squared(pick_section) || squared(delta) > 42*42) return;
        for (int i=0; i<3; ++i) pick_section[i]=static_cast<std::int8_t>(delta[i]);
        pick_prior.reset();
        if (prior && other.prior) {
            const auto start = offset(*prior,*other.prior);
            if (squared(start) <= 42*42) {
                auto& values=pick_prior.emplace();
                for (int i=0; i<3; ++i) values[i]=static_cast<std::int8_t>(start[i]);
            }
        }
    }
};

inline float melee_forward_distance(const Pose& pose, float dx, float dy) {
    const float yaw = pose.yaw * 0.01745329251994329577f;
    return dx * std::cos(yaw) + dy * std::sin(yaw);
}

inline bool forward_melee_sample(const Pose& pose, const std::array<std::int16_t, 3>& d) {
    return melee_forward_distance(pose,d[0],d[1]) >= 0.f;
}

// Permit the leading edge of the pick's 40 cm sphere on the first sample.
// The simulator still requires its own hit point strictly in front.
inline bool possible_pick_edge(const Pose& pose, const EnemyHit& hit) {
    return hit.sample && !hit.weapon_group &&
        melee_forward_distance(pose, (*hit.sample)[0], (*hit.sample)[1]) > -40.f;
}

inline bool valid_enemy_sweep(const EnemyHit& hit) {
    if (hit.weapon_group > 1 || (hit.weapon_group && !hit.sample)) return false;
    if (hit.pick_prior && (!hit.prior || !hit.has_section())) return false;
    if (!hit.sample) return !hit.prior && !hit.has_section() && !hit.follow_through;
    const auto& b = *hit.sample;
    const auto length = [](const auto& v) { return std::hypot(float(v[0]),float(v[1]),float(v[2])); };
    const auto bounded = [&](const auto& start, const auto& end) {
        return start!=end && length(start)<=275.f &&
               std::hypot(float(end[0]-start[0]),float(end[1]-start[1]),float(end[2]-start[2]))<=120.f;
    };
    if (length(b)>275.f || (hit.prior && !bounded(*hit.prior,b))) return false;
    if (hit.has_section()) {
        // 40 cm between the pick capsule end centers, plus rounding of both endpoints.
        if (hit.weapon_group || length(hit.pick_section)>42.f) return false;
        const auto end = hit.section_center();
        if (length(end)>275.f || (hit.pick_prior &&
            (length(*hit.pick_prior)>42.f || !bounded(hit.section_start(),end)))) return false;
    }
    return true;
}

// The last center can already be past the target or behind the player
// when a slow frame ends. Preserve the measured part containing contact,
// within the same reach, facing and packet length limits.
inline bool sample_enemy_sweep(EnemyHit& hit, const Pose& player, std::array<float,3> a,
                               std::array<float,3> b, float time, bool traversal,
                               const std::array<float,3>& impact = {}, float radius = 0.f) {
    if (!(time>=0.f && time<=1.f)) return false;
    const auto encode = [&](const auto& point, auto& target) {
        const std::array delta{point[0]-player.x,point[1]-player.y,point[2]-player.z};
        if (!(std::hypot(delta[0],delta[1],delta[2])<=275.f)) return false;
        auto& value = target.emplace();
        for (int i=0; i<3; ++i) value[i]=static_cast<std::int16_t>(std::lround(delta[i]));
        return true;
    };
    const float span=std::hypot(b[0]-a[0],b[1]-a[1],b[2]-a[2]);
    if (!(span<=236.f)) return false;
    if (span>118.f) {
        // Reserve two centimetres for rounding both endpoints to the wire.
        const float width=118.f/span;
        const float first=std::clamp(time-width*.5f,0.f,1.f-width);
        for (int i=0;i<3;++i) {
            const float start=a[i];
            a[i]=std::lerp(start,b[i],first);
            b[i]=std::lerp(start,b[i],first+width);
        }
        time=(time-first)/width;
    }
    if (!encode(b,hit.sample) || (!traversal && !forward_melee_sample(player,*hit.sample))) {
        for (int i=0;i<3;++i) b[i]=std::lerp(a[i],b[i],std::clamp(time,0.f,1.f));
        if (!encode(b,hit.sample)) return false;
        if (!traversal && !forward_melee_sample(player,*hit.sample)) {
            // The edge of the weapon may still be in front of the player.
            // The host must independently find a forward impact as well.
            if (!(radius>0.f && radius<=110.f &&
                  melee_forward_distance(player,impact[0]-player.x,impact[1]-player.y)>0.f &&
                  std::hypot(impact[0]-b[0],impact[1]-b[1],impact[2]-b[2])<=radius+.5f)) return false;
        }
    }
    if (a!=b && !encode(a,hit.prior) && time<1.f) return false;
    if (hit.prior == hit.sample) hit.prior.reset();
    if (!traversal && !hit.prior && !forward_melee_sample(player,*hit.sample) &&
        !possible_pick_edge(player,hit)) return false;
    return valid_enemy_sweep(hit);
}

// Keep the clear end of a weapon path that emerged from terrain.
// Never extrapolate beyond either measured point.
template<class Clear>
std::array<float,3> visible_sweep_start(std::array<float,3> start, const std::array<float,3>& end, Clear clear) {
    if (start==end || clear(start)) return start;
    if (!clear(end)) return end;
    auto first=end;
    for (int step=0; step<4; ++step) {
        std::array<float,3> mid{};
        for (int i=0; i<3; ++i) mid[i]=(first[i]+start[i])*.5f;
        if (clear(mid)) first=mid;
        else start=mid;
    }
    return first;
}

// A wing, horn or tail can move even when the enemy root stays still.
// These are local samples of one component, never data from a peer.
struct ContactPose {
    using Point = std::array<float,3>;
    Point center{};
    HeadRotation rotation{};
    Point scale{};
    std::uint64_t time{};

    // A small rotation moves an extended horn or tail much further than
    // its pivot. Bound that correction by the six-degree display lag.
    static float angular_limit(float lever) {
        return std::clamp(lever * 0.104672f, 35.f, 90.f); // 2 * sin(3 degrees)
    }
    bool matches(const ContactPose& current, float limit = 35.f) const {
        if (!time || current.time <= time || current.time - time > 150 ||
            std::abs(rotation.dot(rotation) - 1.f) > .001f ||
            std::abs(current.rotation.dot(current.rotation) - 1.f) > .001f ||
            !(std::abs(rotation.dot(current.rotation)) >= .8660254f)) return false;
        for (int i=0; i<3; ++i)
            if (!(scale[i] > 0 && std::isfinite(scale[i]) && scale[i] == current.scale[i])) return false;
        return distance(center, current.center) <= limit;
    }

    static float distance(const Point& a, const Point& b) {
        return std::hypot(b[0]-a[0], b[1]-a[1], b[2]-a[2]);
    }

    Point in_frame(const ContactPose& current, const Point& point) const {
        const auto delta = (current.rotation * rotation.inverse()).unit();
        const auto v = delta * HeadRotation{point[0]-center[0],point[1]-center[1],point[2]-center[2],0} * delta.inverse();
        return {current.center[0]+v.x, current.center[1]+v.y, current.center[2]+v.z};
    }
};

// Keep just one later native contact while waiting for the first sweep's
// result. It can leave the guest only if the map owner found no surface.
struct SwingContact {
    std::uint32_t enemy{};
    std::uint64_t sent{};
    EnemyHit next{};
    std::array<float,3> origin{};

    bool sample_next(std::uint64_t now) const {
        return sent && !next.sample && now > sent && now-sent <= 90;
    }

    std::optional<EnemyHit> resolve(std::uint32_t attack, Pose current, std::uint64_t now) const {
        if (!sent || now-sent>150 || next.enemy!=enemy || next.attack!=attack ||
            !next.sample || !valid_enemy_sweep(next)) return {};
        const std::array shift{origin[0]-current.x,origin[1]-current.y,origin[2]-current.z};
        if (!(std::hypot(shift[0],shift[1],shift[2])<=35.f)) return {};
        // Retain the world-space path even if the player has taken another
        // step. The server still checks current reach, terrain and geometry.
        auto hit=next;
        for (int i=0;i<3;++i) {
            const auto cm=static_cast<std::int16_t>(std::lround(shift[i]));
            (*hit.sample)[i]+=cm;
            if (hit.prior) (*hit.prior)[i]+=cm;
        }
        return valid_enemy_sweep(hit) ? std::optional{hit} : std::nullopt;
    }
};

/// The host reconstructs these inputs after accepting a hit from the authenticated peer.
struct GuestEnemyHit {
    PeerId peer{};
    MapId map{};
    EnemyHit hit;
    Pose attacker; ///< Authenticated guest presence used for the world-space check.
    float damage{}; ///< Base offense selected on the host from the supported stock weapon.
    std::uint32_t appearance{}; ///< Host-issued lifetime of this guest's current appearance.
    bool machete{}; ///< Weapon family validated against the active stock swing.
    std::uint16_t item{}; ///< Reconstructed on the owner from the previously admitted grip.
    bool traversal{}; ///< Validated on the map owner, never supplied by a contact packet.
    bool charged{};
};

/// A stock hit against another player or one specific member of their party.
struct PvpContact {
    MapId map{};
    PeerId target{}; ///< The defending Steam account.
    std::uint32_t appearance{}, attack{}, rule{};
    std::uint8_t target_slot{}; ///< Zero means the player. Stock supporter slots begin at one.
    std::uint32_t target_instance{}; ///< Reject a hit after the target companion changes.
    std::uint8_t source_slot{}; ///< Only the host can authorize a retaliating supporter.
    std::uint32_t source_instance{}; ///< The attacker's current supporter identity.
};

/// The host supplies both identities, the attack origin and stock weapon offense.
struct PvpStrike {
    PvpContact contact;
    PeerId attacker{};
    std::uint32_t attacker_appearance{};
    Pose origin;
    float damage{};
};

/// Describes one stock impact presented to the player who landed the strike.
struct StockContact {
    std::array<float, 3> point{}, rotation{};
    bool survived{};
};

struct EnemyHitConfirmation {
    EnemyHit hit; ///< Attack ID also deduplicates the reliable receipt.
    std::uint8_t cue{}; ///< Index into the stock enemy's configured impact cues.
    std::uint8_t blood{}; ///< Zero if the native enemy has no configured blood particle.
    std::uint8_t spark{1}; ///< Confirmed hits can only be normal (1) or critical (2).
    std::optional<StockContact> contact{};
    bool scene_miss{}; ///< Request a fresh, still-active sweep. Never play feedback for this.
};

/// Retains the session identity while a confirmed native hit leaves the game thread.
struct HostEnemyHitConfirmation {
    GuestEnemyHit strike;
    std::uint8_t cue{};
    std::uint8_t blood{};
    std::uint8_t spark{1};
    std::optional<StockContact> contact{};
    bool scene_miss{};
};

/// Presents one confirmed host impact without applying damage to any replica.
struct SharedHitEffect {
    MapId map{};
    std::uint32_t enemy{}; ///< Stock enemy identity used for optional spatial sound.
    std::array<float, 3> point{}, rotation{}; ///< Host-verified world point and blood rotation.
    std::uint8_t cue{}, blood{}; ///< Indices into the stock sound and blood tables.
    std::uint8_t spark{}; ///< Zero for none, or a normal, critical, or blocked stock spark.
};

/// One of the allowed stock damage classes and a signed unit vector from EventSendDamage.
struct EnemyImpact {
    static constexpr unsigned KindCount = 15;
    std::uint8_t kind{};
    std::array<std::int8_t, 3> direction{};
    // Direct EventSendDamage against a proxy bypasses the stock player-only roll.
    // Only this mutually exclusive form needs to resolve a class on the recipient.
    std::uint8_t attack{};
    std::uint16_t monster{};

    bool empty() const { return !kind && !attack && direction == decltype(direction){}; }
    bool selector_only() const { return attack && !kind && direction == decltype(direction){}; }
    bool matches_attack(std::uint16_t species) const {
        if (!attack) return monster == 0;
        // Two player-only grabs have their own scripted lifecycle. Only the known
        // animal status overrides may substitute a different monster table row.
        if ((species == 1650 && attack == 6) || (species == 1651 && attack == 5)) return false;
        return species == monster || (species == 1070 && monster == 1071) ||
               (species == 1090 && monster == 1091) || (species == 1270 && monster == 1274) ||
               (species == 1350 && monster == 1351);
    }
    bool valid() const {
        if (attack ? kind || attack > 8 || monster < 1000 || monster > 1999 : monster != 0) return false;
        int squared{};
        for (int component : direction) {
            if (component == -128) return false;
            squared += component * component;
        }
        // Rounding each axis to the nearest signed byte changes the length by less than one.
        return kind < KindCount && (!squared || (squared >= 126 * 126 && squared <= 128 * 128));
    }
};

// Fallback for a host-confirmed stock attack without a local actor. Roll in
// GetDamageType order. EMonsAbnormalState lists Tama before Numbness, while
// EAccEffectKind lists them in the reverse order. Only ailments have a 1% floor.
inline std::uint8_t stock_attack_kind(std::uint8_t site, float injury, std::uint8_t state, float effect,
                                      const std::array<float, 7>& resistance, const auto& roll) {
    if (site > 2 || state > 4 || !std::isfinite(injury) || !std::isfinite(effect)) return 0;
    constexpr int guards[]{0,1,2,4,3};
    const auto fracture = site && static_cast<float>(roll() + 1) <= std::trunc(injury - resistance[4 + site]) ? site : 0;
    const auto ailment = state && effect >= 0.f &&
        static_cast<float>(roll()) < std::max(1.f, std::trunc(effect - resistance[guards[state]])) ? state : 0;
    return static_cast<std::uint8_t>(ailment * 3 + fracture);
}

/// One confirmed stock enemy hit, routed only to its target by the host.
struct EnemyDamage {
    std::uint32_t serial{}; ///< Reliable per-guest receipt identity.
    std::uint32_t enemy{}; ///< Host roster actor that caused the hit.
    float amount{}; ///< Observed health loss on the native host target.
    std::uint16_t stock_enemy_id{}; ///< Native enemy species for the stock death sequence. Zero keeps ordinary damage.
    EnemyImpact impact{};
};

/// A confirmed receipt moving from the host's game thread to its session.
struct HostEnemyDamage {
    PeerId peer{}; ///< Authenticated guest represented by the stock pawn.
    MapId map{}; ///< Host map that produced the damage.
    std::uint32_t enemy{}; ///< Host roster actor that caused the damage.
    float amount{}; ///< Measured loss of native health.
    std::uint32_t appearance{}; ///< Identifies the guest's exact map visit.
    std::uint16_t stock_enemy_id{}; ///< Validated species of the authoritative attacker.
    EnemyImpact impact{};
};

inline constexpr std::uint16_t MaxSilkfangBindMs = 30000; ///< Bounded by the stock web lifetime.

/// One native web bind for its victim, or the release of that exact bind.
struct SilkfangTrap {
    MapId map{};
    std::uint32_t id{}; ///< Host sequence rejects duplicate and stale binds.
    std::uint16_t duration_ms{}; ///< Zero releases an existing bind.
};

/// Routes the native trap only to the leased companion's authenticated player.
struct HostSilkfangTrap {
    PeerId peer{};
    std::uint32_t appearance{}; ///< The exact party lease handling the stock contact.
    SilkfangTrap trap;
};

inline constexpr std::size_t MaxStockProjectiles = 24; ///< A Light-eater wing fires 20 shots in one frame.
inline constexpr std::uint16_t MaxStockProjectileLifetimeMs = 3000; ///< Native Vine-stopper seed lifetime.
inline constexpr std::uint16_t MaxStockStrandLifetimeMs = 30000; ///< Native Silkfang ground strand lifetime.

/// Identifies an approved stock visual without a network-provided asset or class path.
enum class StockProjectileKind : std::uint8_t {
    vine_seed = 1, silkfang_strand = 2, croaker_bubble = 3, akatsutsuso_seed = 4, aotsutsuso_seed = 5, inbyo_throw = 6,
    tidal_ice = 7, light_eater_spread = 8, light_eater_homing = 9, light_eater_ring = 10,
    light_eater_guidance = 11 ///< Pose correction for an existing homing shot only.
};
inline constexpr bool stock_projectile_arc(StockProjectileKind kind) {
    return kind == StockProjectileKind::inbyo_throw || kind == StockProjectileKind::light_eater_spread;
}

/// Native flight deadlines, including the final one-second delay after the last ring timeline.
inline constexpr std::uint16_t stock_flight_limit(StockProjectileKind kind) {
    if (kind == StockProjectileKind::croaker_bubble) return 1000;
    if (kind == StockProjectileKind::tidal_ice) return 3330;
    if (kind == StockProjectileKind::silkfang_strand) return MaxStockStrandLifetimeMs;
    if (kind == StockProjectileKind::light_eater_ring) return 6000;
    if (kind == StockProjectileKind::light_eater_homing || kind == StockProjectileKind::light_eater_guidance) return 12000;
    return MaxStockProjectileLifetimeMs;
}
enum class StockProjectileEnd : std::uint8_t { remove = 0, impact = 1, vanish = 2 }; ///< Native end visual, when known.

/// Starts a stock visual from the host's measured motion; gameplay stays on the host.
struct StockProjectileSpawn {
    std::uint32_t id{}; ///< Monotone host ID in this world appearance.
    StockProjectileKind kind{}; ///< Approved stock effect.
    Pose pose; ///< World-space launch point, heading and velocity.
    std::uint16_t lifetime_ms{}; ///< Bounded remaining display lifetime.
    float strand_pitch{}; ///< Stock strand slant in degrees, sent only for the strand kind.
    float gravity_z{}; ///< Signed acceleration from the map owner's projectile movement component for an arc.
};

inline constexpr float InbyoMaxSpeed = 1000.f; // Inherited from BP_ProjectileBase.

/// Match UE4.25 projectile movement without creating a second damage actor.
/// Gravity changes velocity before the speed cap. Displacement uses the mean velocity.
inline void advance_inbyo_throw(Pose& pose, float gravity_z, float seconds) {
    if (!(seconds > 0.f && seconds <= MaxStockProjectileLifetimeMs * 0.001f)) return;
    const int steps = static_cast<int>(std::ceil(seconds / 0.05f));
    const float dt = seconds / steps;
    for (int i = 0; i < steps; ++i) {
        auto next = pose.velocity;
        next.z += gravity_z * dt;
        const auto speed = std::hypot(next.x, next.y, next.z);
        if (speed > InbyoMaxSpeed) {
            const float scale = InbyoMaxSpeed / speed;
            next = {next.x * scale, next.y * scale, next.z * scale};
        }
        pose.x += (pose.velocity.x + next.x) * 0.5f * dt;
        pose.y += (pose.velocity.y + next.y) * 0.5f * dt;
        pose.z += (pose.velocity.z + next.z) * 0.5f * dt;
        pose.velocity = next;
    }
}

/// Ends an earlier launch at the host's last known world point.
struct StockProjectileStop {
    std::uint32_t id{}; ///< Exact ID sent at launch.
    StockProjectileEnd kind{}; ///< Quiet removal when neither stock end effect was observed.
    std::array<float, 3> position{}; ///< Final X, Y and Z in centimeters.
};

/// Delivers start and stop in the order received in this map visit.
struct StockProjectileEvent {
    MapId map{}; ///< Authenticated host encounter map.
    std::variant<StockProjectileSpawn, StockProjectileStop> event;
};

/// Cosmetic evidence from a stock actor or a verified mining interaction.
enum class SceneCueKind : std::uint8_t { roar = 1, blast, mine, enemy_burst, pollen, bamboo };
// BP_ExplosionBase uses EmitterTemlate, Scale and EffectOffsetZ. Other
// stock attacks spawn an emitter directly. The wire carries no asset paths,
// scale, projectile class or damage instructions.
enum class BurstSource { explosion, rotation, emitter };
struct EnemyBurst {
    std::string_view mesh, particle;
    std::array<float, 3> scale{1, 1, 1};
    float offset_z{};
    BurstSource source{BurstSource::explosion};
};
inline constexpr std::string_view KameBody = "/Game/MadeInAbyss/Enemies/1280Kame/Meshes/SK_1280_Body.SK_1280_Body";
inline constexpr std::string_view ZariganiBody = "/Game/MadeInAbyss/Enemies/1020Zarigani/Meshes/SK_1020_Body.SK_1020_Body";
inline constexpr std::string_view KujakuBody = "/Game/MadeInAbyss/Enemies/1290Kujaku/Meshes/SK_1290_Body.SK_1290_Body";
/// A challenge reuses a character body. This is never a general enemy or corpse mesh.
inline constexpr std::string_view DeepOzenMesh =
    "/Game/MadeInAbyss/Characters/0041Ozen/Meshes/SK_0041_Body.SK_0041_Body";
inline constexpr EnemyBurst StockBursts[]{
    {KameBody, "/Game/MadeInAbyss/Effects/Enemy/1280/PS_Ene1280_Rotation_Attack.PS_Ene1280_Rotation_Attack"},
    {KameBody, "/Game/MadeInAbyss/Effects/Enemy/1280/PS_Ene1281_Rotation_Attack.PS_Ene1281_Rotation_Attack", {1,1,1}, 0, BurstSource::rotation},
    {KameBody, "/Game/MadeInAbyss/Effects/Enemy/1280/PS_Ene1282_Rotation_Attack.PS_Ene1282_Rotation_Attack", {1,1,1}, 0, BurstSource::rotation},
    {ZariganiBody, "/Game/MadeInAbyss/Effects/Enemy/1020/PS_Ene1020_Shock_Wave.PS_Ene1020_Shock_Wave", {1.5f,1.5f,1}},
    {ZariganiBody, "/Game/MadeInAbyss/Effects/Enemy/1020/PS_Ene1020_Shock_Wave_Ring.PS_Ene1020_Shock_Wave_Ring", {1.5f,1.5f,2}},
    {ZariganiBody, "/Game/MadeInAbyss/Effects/Enemy/1020/PS_Ene1020_Wave.PS_Ene1020_Wave", {1,1,1}, -200},
    {KujakuBody, "/Game/MadeInAbyss/Effects/Enemy/1290/PS_Ene1290_Attack7.PS_Ene1290_Attack7"},
    {StockMothMesh, "/Game/MadeInAbyss/Effects/Enemy/1200/PS_Ene1200_Scales.PS_Ene1200_Scales", {1,1,1}, 0, BurstSource::emitter},
    {"/Game/MadeInAbyss/Enemies/1260Morokutokage/Meshes/SK_1260_Body.SK_1260_Body",
        "/Game/MadeInAbyss/Effects/Enemy/1260/PS_Ene1260_Attack1_Hit.PS_Ene1260_Attack1_Hit", {1,1,1}, 0, BurstSource::emitter},
    {KujakuBody, "/Game/MadeInAbyss/Effects/Map/Gimmick/Gm032/PS_Gm032_MirrorHit.PS_Gm032_MirrorHit", {1,1,1}, 0, BurstSource::emitter},
    {KujakuBody, "/Game/MadeInAbyss/Effects/Enemy/1290/PS_Ene1290_Explosion_On_Fire.PS_Ene1290_Explosion_On_Fire", {1,1,1}, 0, BurstSource::emitter},
    {KujakuBody, "/Game/MadeInAbyss/Effects/Enemy/1290/PS_Ene1290_Explosion.PS_Ene1290_Explosion", {1,1,1}, 0, BurstSource::emitter},
    {"/Game/MadeInAbyss/Enemies/1310LeafySeadragon/Meshes/SK_1310_Body.SK_1310_Body",
        "/Game/MadeInAbyss/Effects/Enemy/1310/PS_Ene1310_Attack5.PS_Ene1310_Attack5", {1,1,1}, 0, BurstSource::emitter},
    {"/Game/MadeInAbyss/Enemies/1320Ryugunotsukai/Meshes/SK_1320_body.SK_1320_body",
        "/Game/MadeInAbyss/Effects/Enemy/1320/PS_1320_Attack_Head.PS_1320_Attack_Head", {1,1,1}, 0, BurstSource::emitter},
    {"/Game/MadeInAbyss/Enemies/1600Interferer1/Meshes/SK_1600_Body.SK_1600_Body",
        "/Game/MadeInAbyss/Effects/Enemy/1600/PS_Ene1600_Attack3_Crater.PS_Ene1600_Attack3_Crater", {1,1,1}, 0, BurstSource::emitter},
    {DeepOzenMesh, "/Game/MadeInAbyss/Effects/Enemy/1650/PS_Stone_Hit.PS_Stone_HIt", {1,1,1}, 0, BurstSource::emitter}
};
inline constexpr std::size_t MaxSceneCues = 32;
struct SceneCue {
    SceneCueKind kind{};
    MapId map{};
    Pose position{}; // Detached rings also carry the stock world-space yaw.
    std::uint16_t node{};
    std::uint8_t stage{}; // Pollen 0..2 warn, 3..5 explode. No gameplay asset is sent.
    PeerId peer{}; // The host binds the following values to the sender's current visit.
    std::uint32_t appearance{}, generation{}, serial{};
    std::uint32_t enemy{}; // Map owner's roster identity. Stage indexes StockBursts.
    std::uint64_t placement{}; // Cooked spike bed identity, resolved against this map only.
    float pitch{}, roll{};
};

// Ranged flights share the bounded item relay. They never create a pickup or consume inventory.
inline constexpr bool stock_round(std::uint32_t id) { return id >= 3101 && id <= 3106; }
inline constexpr bool stock_arrow(std::uint32_t id) { return (id >= 3201 && id <= 3206) || id == 4803; }
inline constexpr bool stock_ammo(std::uint32_t id) { return stock_round(id) || stock_arrow(id); }

inline constexpr std::uint32_t ShotgunAmmo = 3102;
inline constexpr std::size_t MaxShotgunPellets = 9;
inline constexpr float PelletSpeed = 5000.f; // BP_3102Bullet projectile movement MaxSpeed, cm/s.
inline constexpr std::uint64_t PelletLifetimeMs = 250;

/// One native throw or shot. Only its launch carries the observed mesh and motion.
struct PlayerThrowEvent {
    MapId map{};
    PeerId peer{}; // Supplied by the host from the authenticated connection.
    std::uint32_t appearance{};
    std::uint32_t id{}; // Per thrower, monotonically increasing within this visit.
    std::string mesh;
    bool skeletal{};
    Pose pose;
    float gravity{}; // Signed vertical acceleration in cm/s².
    float scale{1};
    float pitch{}, roll{};
    std::array<float, 3> spin{}; // Native RotatingMovement pitch, yaw and roll per second.
    std::uint8_t bounce{}; // An empty mesh with no bounce means the flight has stopped.
    std::uint32_t item{}; // Native item identity, or zero for an unverified cosmetic flight.
    bool landed{}; // True only when the original projectile created its registered stock item.
    float remaining{}; // Seconds on a live native device at landing. Zero never starts a new timer.
    float duration{}; // The donor's full duration, independent of the elapsed time.
    std::vector<Velocity> spread; // Additional native pellets. The first travels along pose.velocity.
    std::uint16_t flying{}; // Partial stop only. Bit zero is the first pellet, zero ends the entire flight.
    std::uint16_t pellet_mask() const {
        return item == ShotgunAmmo && spread.size() < MaxShotgunPellets ?
            static_cast<std::uint16_t>((2u << spread.size()) - 1u) : 0;
    }
    bool active_device() const {
        return landed && remaining > 0.f && remaining < duration && duration <= 750.f;
    }
};
inline constexpr std::uint8_t MaxThrowBounces = 12; // Bound repeated contacts on slopes.
inline constexpr std::size_t MaxPlayerThrows = 4; // Per player, including overlapping flights.
inline constexpr std::uint64_t ThrowLifetimeMs = 8000; // Safety expiry for a missing terminal event.
inline constexpr std::size_t MaxThrowEvents = MaxPlayers * MaxPlayerThrows * 2;

/// A reliable guest detection event, authenticated before reaching the host game thread.
struct GuestSpawnRequest {
    PeerId peer{};
    MapId map{};
    std::uint64_t placement{}; ///< Canonical stock placement hash; the host resolves the real actor.
    std::uint32_t appearance{}; ///< Current host-issued appearance of the requesting guest.
    Pose claimant; ///< Reconstructed from the authenticated reliable movement stream.
};

/// Shared loot uses a compact reliable roster separate from movement.
inline constexpr std::size_t MaxSharedLoot = 128; // Maximum loot sources in one guest's view.
inline constexpr float LootViewRangeCm = 6000.f; ///< Stock collecting mesh distance, shared by discovery and display.
inline constexpr float LootKeepRangeCm = LootViewRangeCm + 600.f; ///< Retain shared items across small changes in distance.
inline constexpr std::size_t MaxHostLootSources = MaxPlayers * MaxSharedLoot; // Leaves room for players in different areas.
inline constexpr std::size_t MaxHostLootPayload = 64 * 1024; // Only reliable host loot snapshots and deltas.
inline constexpr std::size_t MaxPendingLootPerPeer = 16; // A larger display window does not enlarge claim queues.
inline constexpr std::uint8_t LootRosterOpcode = 19; // Shared by the session codec and transport size check.
inline constexpr std::uint8_t MapEventOpcode = 0xD7;
inline constexpr std::size_t MapEventHeader = 1 + sizeof(std::uint32_t) + sizeof(PeerId);

/// Only a reliable stock loot roster can exceed the small message limit on a delegated map.
inline bool routed_loot(const std::uint8_t* data, std::size_t size) {
    return size > MapEventHeader && data[0] == MapEventOpcode && data[MapEventHeader] == LootRosterOpcode;
}
inline constexpr std::size_t MaxLootStacks = 8;
inline constexpr std::size_t MaxLootMeshPath = 160;
inline constexpr std::uint16_t MaxCorpseFadeMs = 1000; ///< Stock TimeLineDeadFadeOut duration.
inline constexpr std::uint16_t MaxFishFadeMs = 467; ///< Remaining stock fillet clip after contact.
inline constexpr std::size_t MaxDepletedMines = 240; ///< Fits large stock maps and the one-byte reliable roster count.
inline constexpr std::size_t MaxDepletedGathers = 240; ///< Map 40 has 230 collection sites including bait.
inline constexpr std::size_t MaxHarvestedPlants = 64; ///< Nearby stock after-mesh fallbacks per viewer.
inline constexpr std::size_t MaxHarvestMaterialLeaf = 64; ///< Compact before-material name within the after mesh's directory.
inline constexpr std::uint16_t MaxHarvestFadeMs = 5000; ///< Upper bound for each authored opacity track.
inline constexpr std::uint16_t GlassRockIndexBit = 0x8000; ///< Keeps glass obstructions separate from mining indices.
inline constexpr std::size_t MaxPendingMining = MaxGuests * 2; ///< Bounds one-shot native mining reports.
/// Stock presentation and interaction family.
enum class LootKind : std::uint8_t {
    ground = 1, corpse = 2, gather = 3, fish = 4, ground_skeletal = 5, gather_marker = 6,
    ground_lure = 7, fruit = 8, gather_pluck = 9, gather_take_out = 10, gather_bait = 11, ground_take_out = 12,
    explorer_pack = 13, ore = 14
};

/// Identifies stock skeletal pickup sources cut before their items are awarded.
inline bool carve_loot(LootKind kind) {
    return kind == LootKind::corpse || kind == LootKind::fish;
}

/// All stock gathering presentations retain the Gather interaction.
inline bool gather_loot(LootKind kind) {
    return kind == LootKind::gather || kind == LootKind::gather_marker || kind == LootKind::gather_pluck ||
           kind == LootKind::gather_take_out || kind == LootKind::gather_bait;
}

/// A gathering mesh can also carry the stock collection emitter at its own relative transform.
inline bool mesh_gather_loot(LootKind kind) {
    return gather_loot(kind) && kind != LootKind::gather_marker;
}

/// Mesh-backed gathers and ores carry authored collection emitter transforms.
inline bool has_collection_sparkle(LootKind kind) {
    return mesh_gather_loot(kind) || kind == LootKind::ore;
}

/// Both attached and detached stock apples use a skeletal mesh.
inline bool skeletal_loot(LootKind kind) {
    return carve_loot(kind) || kind == LootKind::ground_skeletal || kind == LootKind::fruit;
}

/// These sources place their model or marker independently from the action prompt.
inline bool separate_loot_pose(LootKind kind) {
    return skeletal_loot(kind) || gather_loot(kind) || kind == LootKind::explorer_pack || kind == LootKind::ore;
}

/// Cooked mesh for the stock Ottobus pickup that uses Hold M TakeOut.
inline constexpr std::string_view StockFecalMesh =
    "/Game/MadeInAbyss/Items/4316OttobusFecal/S_4316_OttobusFecal.S_4316_OttobusFecal";

/// Cooked floor and tree apple model.
inline constexpr std::string_view StockAppleMesh = "/Game/MadeInAbyss/Items/3901Apple/SK_3901Apple.SK_3901Apple";
/// Cooked mesh used by the placed explorer backpack.
inline constexpr std::string_view StockExplorerPackMesh =
    "/Game/MadeInAbyss/Items/5024Backpack/S_5024Backpack.S_5024Backpack";
/// Cooked gathering marker shared by the regular bait subclasses.
inline constexpr std::string_view StockBaitMarker =
    "/Game/MadeInAbyss/Effects/Map/Gimmick/CollectionPoint/PS_Collection_Point_Bait.PS_Collection_Point_Bait";
/// Gas Spore overrides the bait emitter's seven instance parameters without changing its particle asset.
inline constexpr std::string_view StockSporeMarker =
    "/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_ItemCollecting047.BP_GM_ItemCollecting047_C";

inline bool stock_bait_marker(std::string_view path) {
    return path == StockBaitMarker || path == StockSporeMarker;
}

/// Matches the skeletal assets referenced by the stock catch and fillet Blueprints.
inline bool stock_fish_mesh(std::string_view path) {
    constexpr std::string_view root = "/Game/MadeInAbyss/Fishes/";
    if (path.substr(0, root.size()) != root) return false;
    constexpr std::string_view meshes[] = {
        "/Game/MadeInAbyss/Fishes/2010Gankimasu/Meshes/SK_2010Gankimasu.SK_2010Gankimasu",
        "/Game/MadeInAbyss/Fishes/2040Iwana/Meshes/SK_2040_Body.SK_2040_Body",
        "/Game/MadeInAbyss/Fishes/2070Ankou/Meshes/SK_2070_Body.SK_2070_Body",
        "/Game/MadeInAbyss/Fishes/2100Hamashirama/Meshes/SK_2100_Body.SK_2100_Body",
        "/Game/MadeInAbyss/Fishes/2110Piranha/Meshes/SK_2110_Body.SK_2110_Body",
        "/Game/MadeInAbyss/Fishes/2120Zarigani/Meshes/SK_2120_Body.SK_2120_Body",
        "/Game/MadeInAbyss/Fishes/2140Takaashigani/Meshes/SK_2140_Body.SK_2140_Body",
        "/Game/MadeInAbyss/Fishes/2150Ryugunotsukai/Meshes/SK_2150_Body.SK_2150_Body",
    };
    for (const auto stock : meshes) if (stock == path) return true;
    return false;
}

/// Carries a skeletal mesh's pose independently of its stock interaction actor.
struct LootBodyTransform {
    std::array<float, 3> position{};
    std::array<float, 3> rotation{}; ///< Pitch, yaw and roll in the stock component's world space.
    bool operator==(const LootBodyTransform& other) const {
        return position == other.position && rotation == other.rotation;
    }
};

/// Stock overlap volume in world centimetres. Carcasses use an enclosing sphere before the mesh query.
struct LootReach {
    std::array<float, 3> offset{}; ///< The collision center relative to the authoritative anchor, in world axes.
    float radius{}; ///< A zero radius marks a display-only source.
    float half_height{}; ///< Equal to radius for a sphere.
    bool operator==(const LootReach& other) const {
        return offset == other.offset && radius == other.radius && half_height == other.half_height;
    }
};

inline constexpr float MaxLootReachOffsetCm = 2000.0f; ///< Bounds stock offsets in one reliable row.
inline constexpr float MaxLootReachSizeCm = 1000.0f; ///< Bounds each upright stock interaction primitive.

/// Validates stock shape dimensions before using them for either prompt or claim.
inline bool valid_loot_reach(const LootReach& reach) {
    return reach.radius > 0.0f && reach.half_height >= reach.radius && reach.half_height <= MaxLootReachSizeCm &&
           std::all_of(reach.offset.begin(), reach.offset.end(), [](float value) {
               return std::isfinite(value) && std::abs(value) <= MaxLootReachOffsetCm;
           });
}

/// Authored collection emitter on a visible stock gather or ore mesh.
struct GatherSparkle {
    std::uint16_t blueprint{}; ///< Stock gather class suffix, or selector 1 (ordinary) / 2 (rare) for an ore.
    std::array<float, 3> location{}; ///< Emitter offset in centimeters relative to the shared mesh.
    std::array<float, 3> rotation{}; ///< Emitter pitch, yaw and roll in degrees.
    std::array<float, 3> scale{1, 1, 1}; ///< Authored emitter scale relative to that mesh.
    bool operator==(const GatherSparkle& other) const {
        return blueprint == other.blueprint && location == other.location && rotation == other.rotation && scale == other.scale;
    }
};

/// Checks the stock Blueprint key and prevents unbounded emitter transforms.
inline bool valid_gather_sparkle(const GatherSparkle& sparkle) {
    return sparkle.blueprint > 0 && sparkle.blueprint <= 999 &&
           std::all_of(sparkle.location.begin(), sparkle.location.end(), [](float value) { return std::abs(value) <= 2500.0f; }) &&
           std::all_of(sparkle.rotation.begin(), sparkle.rotation.end(), [](float value) { return std::abs(value) <= 360.0f; }) &&
           std::all_of(sparkle.scale.begin(), sparkle.scale.end(), [](float value) { return value > 0.0f && value <= 10.0f; });
}

// The dead creature keeps its own physics asset. These are the two
// movement responses after BP_GM_DeadEnemy initializes that mesh.
struct CorpseSurface {
    bool players{}, companions{};
    std::uint8_t scale{100};
    bool operator==(const CorpseSurface&) const = default;
};

/// A display-only copy of a stock loot source on the host's map.
struct LootVisual {
    std::uint32_t id{}; ///< Never reused within the host instance.
    LootKind kind{};
    std::uint32_t enemy{}; ///< Links a corpse to an existing death visual when available.
    std::string mesh; ///< Canonical stock static or skeletal mesh.
    Pose pose{}; ///< Authoritative stock interaction anchor.
    std::optional<LootBodyTransform> body{}; ///< Separate pose for a skeletal pickup or bait marker.
    std::uint16_t fade_ms{}; ///< Remaining native fade, or zero while the source can be claimed.
    LootReach reach{}; ///< The native source overlap volume, sent with its reliable description.
    std::optional<GatherSparkle> sparkle{}; ///< Optional authored emitter on a mesh-backed gather or ore.
    std::uint16_t corpse_skin{}; ///< Local stock variant when a new arrival missed the living enemy.
    CorpseSurface surface{};
    bool operator==(const LootVisual& other) const {
        return id == other.id && kind == other.kind && enemy == other.enemy && mesh == other.mesh && body == other.body &&
               corpse_skin == other.corpse_skin && surface == other.surface && fade_ms == other.fade_ms &&
               reach == other.reach && sparkle == other.sparkle &&
               pose.x == other.pose.x && pose.y == other.pose.y && pose.z == other.pose.z && pose.yaw == other.pose.yaw;
    }
};

/// Combines an authored gathering placement with its stock reward ID.
inline std::uint64_t gather_placement_key(std::int32_t index, std::int32_t item) {
    return index > 0 && item > 0 ? (std::uint64_t(static_cast<std::uint32_t>(index)) << 32) |
        static_cast<std::uint32_t>(item) : 0;
}

/// Rejects missing and out-of-range native fields before using a placement key.
inline bool valid_gather_placement_key(std::uint64_t key) {
    const auto index = key >> 32;
    const auto item = static_cast<std::uint32_t>(key);
    return index && index <= 0x7fffffffu && item && item <= 0x7fffffffu;
}

/// An inert copy of the real stock mesh shown after the host harvests one plant.
struct HarvestedPlant {
    std::uint64_t placement{}; ///< Same stock key as the authoritative depleted gather record.
    std::string mesh; ///< The host plant's actual cooked MeshAfter asset.
    std::string material; ///< Optional authored slot-zero material in the same stock directory.
    LootBodyTransform body{}; ///< Host component placement, separate from collectible loot.
    std::uint32_t source_id{}; ///< Previously available host loot ID. Zero means a settled visual only.
    std::string before_material{}; ///< Optional cooked before-material leaf in the same directory.
    std::uint16_t before_ms{}, after_ms{}; ///< Stock before-fade and after-fade durations, in milliseconds.
    bool operator==(const HarvestedPlant& other) const {
        return placement == other.placement && mesh == other.mesh && material == other.material && body == other.body &&
               source_id == other.source_id && before_material == other.before_material &&
               before_ms == other.before_ms && after_ms == other.after_ms;
    }
};

/// Bounds the two stock after-mesh assets to one canonical cooked gimmick directory.
inline bool valid_harvested_plant_assets(std::string_view mesh, std::string_view material) {
    const auto stock_asset = [](std::string_view path) {
        constexpr std::string_view Root = "/Game/MadeInAbyss/Maps/Gimmicks/";
        const auto slash = path.rfind('/');
        const auto dot = path.rfind('.');
        return path.size() <= MaxLootMeshPath && path.substr(0, Root.size()) == Root &&
               path.find("..") == std::string_view::npos && path.find("//") == std::string_view::npos &&
               path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.") == std::string_view::npos &&
               dot != std::string_view::npos && dot > slash + 1 &&
               path.substr(slash + 1, dot - slash - 1) == path.substr(dot + 1);
    };
    return stock_asset(mesh) && (material.empty() || (stock_asset(material) &&
           mesh.substr(0, mesh.rfind('/')) == material.substr(0, material.rfind('/'))));
}

/// Accepts a leaf or an empty override, without allowing a supplied directory or object suffix.
inline bool valid_harvest_material_leaf(std::string_view leaf) {
    return leaf.size() <= MaxHarvestMaterialLeaf &&
           leaf.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == std::string_view::npos;
}

/// Reconstructs the stock before-material object path inside the validated after mesh's directory.
inline std::string harvest_material_path(std::string_view mesh, std::string_view leaf) {
    if (leaf.empty() || !valid_harvest_material_leaf(leaf) || !valid_harvested_plant_assets(mesh, {})) return {};
    std::string path(mesh.substr(0, mesh.rfind('/') + 1));
    return path.append(leaf).append(".").append(leaf);
}

/// Authored, map-local mechanisms. Rope ownership uses the stock setup manager.
enum class RouteKind : std::uint8_t { door = 1, domino, block, seesaw, mirror, rope };
inline constexpr std::size_t MaxRouteStates = 24; // Map 30 has 19 rope anchors across its streamed sectors.
struct RopeSpan { Pose top{}, bottom{}; };
// UE 4.25 registers a CableActor's native root before the deferred
// spawn callback. Its default end is 100 cm along local X. Orient that
// span at creation so both Verlet positions start on the actual line.
struct RopeStart {
    HeadRotation rotation;
    float scale{};
};
inline std::optional<RopeStart> rope_start(Pose from, Pose to) {
    const float x=to.x-from.x, y=to.y-from.y, z=to.z-from.z;
    const float length=std::hypot(x,y,z);
    if (!std::isfinite(length) || length>6000.f) return {};
    // Keep distinct particles even when the two hand sockets coincide.
    if (length<1.f) return RopeStart{{},.01f};
    const float yaw=.5f*std::atan2(y,x);
    const float pitch=-.5f*std::atan2(z,std::hypot(x,y));
    return RopeStart{HeadRotation{0,0,std::sin(yaw),std::cos(yaw)} *
                     HeadRotation{0,std::sin(pitch),0,std::cos(pitch)},length/100.f};
}
struct RopeInstallation { std::uint16_t index{}; PeerId installer{}; };
using RopeRegistry = std::map<std::pair<Campaign, MapId>, std::map<std::uint16_t, PeerId>>;

// These belong to the whole server. The stock save alone cannot recover
// a remote rider's installation or the lobby's shared stamp revision.
struct CheckpointWorld {
    std::uint64_t revision{};
    RopeRegistry ropes{};
    std::shared_ptr<const StampBoard> stamps{};
};

struct RopeSeed {
    MapId map{}; ///< Zero means no pending assignment. Only stock map-local indices cross a handoff.
    std::vector<RopeInstallation> installed;
};
struct RouteState {
    std::uint16_t index{}; ///< Map-local GimmickIndex.
    RouteKind kind{};
    std::uint8_t value{}; ///< PickelCount, direction, or a one-based MovableLocations cell.
    std::uint8_t phase{}; ///< Movable rock physics phase.
    std::array<std::int16_t, 6> mesh{}; ///< Relative centimeters and tenths of a degree, only for physics.
    std::optional<RopeSpan> rope_span{}; ///< Authority-only stock endpoints, never serialized or compared for wire changes.
    PeerId rope_installer{}; ///< Local observation of a borrowed rope's original payer. Zero denotes a local installation.

    bool operator==(const RouteState& other) const {
        return index == other.index && kind == other.kind && value == other.value &&
               phase == other.phase && mesh == other.mesh;
    }
};

inline bool valid_route(const RouteState& row) {
    if (!row.index || row.index > 1024 || row.phase > 2 || (row.phase && row.kind != RouteKind::block)) return false;
    const bool physics = row.kind == RouteKind::seesaw || row.phase;
    for (std::size_t i = 0; i < row.mesh.size(); ++i) {
        const auto bound = i >= 3 ? 1800 : row.phase ? 2048 : 300;
        if (std::abs(static_cast<int>(row.mesh[i])) > (physics ? bound : 0)) return false;
    }
    switch (row.kind) {
    case RouteKind::door: return row.value <= 4; // PickelCount on the four-hit rock.
    case RouteKind::domino: return row.value <= 2;
    case RouteKind::seesaw: return !row.value;
    case RouteKind::rope: return row.value <= 1;
    case RouteKind::block: case RouteKind::mirror: return row.value && row.value <= 64;
    default: return false;
    }
}

/// A viewer can request one change to a witnessed slot. Only its owner samples physics.
struct RouteRequest {
    MapId map{};
    std::uint16_t index{};
    std::uint8_t from{}, to{};
};
struct GuestRouteRequest {
    RouteRequest request;
    PeerId peer{};
    std::uint32_t appearance{};
    Pose claimant{};
    RouteKind kind{}; ///< Chosen from the owner's witnessed row, never supplied by the viewer.
    std::uint64_t expires{};
};

/// Snapshot of shared loot and depleted stock gathering and mining points for one map.
struct LootView {
    MapId map{};
    std::vector<LootVisual> items; ///< Current display-only loot roster.

    std::vector<std::uint16_t> depleted_mines{}; ///< Stock rock indices whose host interaction is finished.
    std::vector<std::uint64_t> depleted_gathers{}; ///< Authored plant placements with a collected stock appearance.
    std::vector<HarvestedPlant> harvested_plants{}; ///< Display-only gray meshes for guests missing the native after component.
    std::vector<RouteState> routes{}; ///< Separate reliable messages share the loot authority's map lifetime.
};

/// A successor can retain the previous owner's harvested plants during this
/// visit without changing its private collecting records or copying loot IDs.
struct HarvestHistory {
    MapId map{};
    std::vector<std::uint64_t> placements; // Sorted by the validated loot snapshot.

    bool contains(std::uint64_t placement) const {
        return placement && std::binary_search(placements.begin(), placements.end(), placement);
    }

    void include_in(LootView& view) const {
        if (!map || view.map != map) return;
        auto& rows = view.depleted_gathers;
        const auto local = rows.size();
        for (const auto key : placements) {
            if (rows.size() >= MaxDepletedGathers) break;
            if (!std::binary_search(rows.begin(), rows.begin() + local, key)) rows.push_back(key);
        }
        if (rows.size() > local) std::inplace_merge(rows.begin(), rows.begin() + local, rows.end());
    }
};

/// Mining completions retain a separate bound around the authored rock.
inline constexpr float MiningClaimReachCm = 250.0f;

/// Stock pick IDs accepted by both the guest's hand swap and the host's ore check.
inline constexpr bool mining_pick(std::int32_t id) { return id >= 4396 && id <= 4402; }

/// Measures distance from a pickup's interaction anchor.
inline float loot_distance_squared(const Pose& player, const Pose& anchor) {
    const auto x = player.x - anchor.x, y = player.y - anchor.y, z = player.z - anchor.z;
    return x * x + y * y + z * z;
}

/// Checks the dedicated native mining completion boundary.
inline bool close_to_mining(const Pose& player, const Pose& anchor) {
    return loot_distance_squared(player, anchor) <= MiningClaimReachCm * MiningClaimReachCm;
}

/// Stock seeker interaction capsule dimensions, distinct from the movement collision capsule.
inline constexpr float LootPlayerRadiusCm = 30.0f;
inline constexpr float LootPlayerHalfHeightCm = 80.0f;

/// Resolves the horizontal forward axis used by both stock interaction components.
inline std::array<float, 2> loot_forward(const Pose& player) {
    constexpr float radians_per_degree = 0.01745329252f;
    const auto heading = player.yaw * radians_per_degree;
    return {std::cos(heading), std::sin(heading)};
}

/// Tests the source capsule against the appropriate stock player interaction component.
inline bool overlaps_loot(const Pose& player, const std::array<float, 2>& forward, const LootVisual& item) {
    const auto& reach = item.reach;
    if (item.fade_ms || !valid_loot_reach(reach)) return false;
    const auto x = item.pose.x + reach.offset[0] - player.x;
    const auto y = item.pose.y + reach.offset[1] - player.y;
    const auto z = item.pose.z + reach.offset[2] - player.z;
    const auto segment = reach.half_height - reach.radius; // A sphere has no axial segment.
    if (item.kind == LootKind::corpse) {
        /// The forward DemolitionCollision box tests dead skeletal bodies.
        const auto longitudinal = std::max(0.0f, std::abs(x * forward[0] + y * forward[1] - 60.0f) - 30.0f);
        const auto lateral = std::max(0.0f, std::abs(y * forward[0] - x * forward[1]) - 40.0f);
        const auto vertical = std::max(0.0f, std::abs(z + 35.0f) - 50.0f - segment);
        return longitudinal * longitudinal + lateral * lateral + vertical * vertical <= reach.radius * reach.radius;
    }
    /// GimmickInteractionCollision is the usual offset upright capsule.
    const auto dx = x - 15.0f * forward[0];
    const auto dy = y - 15.0f * forward[1];
    const auto dz = std::max(0.0f, std::abs(z - 20.0f) - (LootPlayerHalfHeightCm - LootPlayerRadiusCm) - segment);
    const auto radius = LootPlayerRadiusCm + reach.radius;
    return dx * dx + dy * dy + dz * dz <= radius * radius;
}

/// Applies stock pickup overlap to the player's current authenticated pose.
inline bool close_to_loot(const Pose& player, const LootVisual& item) {
    return overlaps_loot(player, loot_forward(player), item);
}

/// Only nearby carcasses need an exact physics query. A missed body cannot mask another pickup.
template<class TouchesCarcass>
inline std::uint32_t nearest_loot(const LootView& view, MapId map, const Pose& player, TouchesCarcass touches) {
    if (view.map != map) return 0;
    const auto forward = loot_forward(player);
    float closest{};
    std::uint32_t id{};
    for (const auto& item : view.items) {
        if (!overlaps_loot(player, forward, item)) continue;
        const auto distance = loot_distance_squared(player, item.pose);
        if (id && distance > closest) continue;
        if (item.kind == LootKind::corpse && !touches(item)) continue;
        closest = distance;
        id = item.id;
    }
    return id;
}

/// Native inventory data determined on the host.
struct LootStack {
    std::uint32_t item{};
    std::uint32_t amount{};
    std::int32_t work{}; ///< Stock durability or other work value.
};

/// A same-map claim reconstructed from an authenticated guest's last pose.
struct GuestLootClaim {
    PeerId peer{};
    MapId map{};
    std::uint32_t id{};
    std::uint32_t appearance{};
    Pose claimant{};
};

/// Reports a locally observed stock excavation completion without any inventory data.
struct MiningCompletion {
    MapId map{}; ///< World where the native rock reached its terminal state.
    std::uint16_t index{}; ///< Stock mining point index within that map.
    std::uint8_t hits{}; ///< Stock terminal rock stage.
};

/// The session adds the reporter's authenticated appearance and most recent pose.
struct GuestMiningCompletion {
    MiningCompletion node;
    PeerId peer{};
    std::uint32_t appearance{};
    Pose claimant{};
};

/// A committed result. Only the claiming player receives its inventory grant.
struct LootGrant {
    PeerId peer{};
    MapId map{};
    std::uint32_t id{};
    std::vector<LootStack> items;
    bool survey{}; ///< One ordinary stock gathering completion for the claimant's survey.
    Campaign campaign{}; ///< Recipient's local campaign at acceptance. Never read from the wire.
    std::uint32_t claimant{}; ///< Original appearance on native completion, even after departure.
};

/// Compares ASCII stock names using Unreal's case-insensitive name lookup.
inline bool same_stock_name(std::string_view left, std::string_view right) {
    const auto lower = [](char value) { return value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value; };
    return std::equal(left.begin(), left.end(), right.begin(), right.end(),
                      [&](char a, char b) { return lower(a) == lower(b); });
}

/// The shipped Interference Unit uses this spelling only for its own mesh folder.
inline constexpr std::string_view StockInterferer2Mesh =
    "/Game/MadeInAbyss/Enemies/1610Interferer2/Mashes/SK_1610_Body.SK_1610_Body";

/// Allows only canonical stock enemy mesh names. The bridge also verifies the Unreal asset class.
inline bool stock_enemy_mesh(std::string_view path) {
    if (path == StockInterferer2Mesh) return true;
    constexpr std::string_view Root = "/Game/MadeInAbyss/Enemies/";
    const auto slash = path.rfind('/');
    const auto dot = path.find('.');
    return path.size() <= MaxEnemyMeshPath && path.substr(0, Root.size()) == Root &&
           path.find("/Meshes/", Root.size() - 1) != std::string_view::npos &&
           path.find("//") == std::string_view::npos && path.find("..") == std::string_view::npos &&
           path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.") ==
               std::string_view::npos &&
           slash != std::string_view::npos && dot != std::string_view::npos && dot > slash + 1 &&
           same_stock_name(path.substr(slash + 1, dot - slash - 1), path.substr(dot + 1));
}

/// Single-resident story fights. The actor, placement and native victory tag
/// have to agree in both loaded Deep worlds. Never infer one from a skin.
struct StoryFight {
    std::uint16_t id, level, radius;
    std::string_view mesh;
    const wchar_t *type, *placement, *tag;
    std::string_view face{};
};

inline constexpr StoryFight StoryFights[] = {
    {1600, 9, 800, "/Game/MadeInAbyss/Enemies/1600Interferer1/Meshes/SK_1600_Body.SK_1600_Body",
     L"/Game/MadeInAbyss/Enemies/1600Interferer1/AI/BP_1600Interferer1.BP_1600Interferer1_C",
     L"/Game/MadeInAbyss/Maps/09/Enemies/M09_Enemies_S3019.M09_Enemies_S3019:PersistentLevel.Spawn_Interferer", L"Sub3019"},
    {1610, 19, 1200, StockInterferer2Mesh,
     L"/Game/MadeInAbyss/Enemies/1610Interferer2/AI/BP_1610Interferer2.BP_1610Interferer2_C",
     L"/Game/MadeInAbyss/Maps/19/Enemies/M19_Enemies_S3019.M19_Enemies_S3019:PersistentLevel.Spawn_Interferer2", L"Sub3019"},
    {1620, 29, 600, "/Game/MadeInAbyss/Enemies/1620Interferer3/Meshes/SK_1620_Body.SK_1620_Body",
     L"/Game/MadeInAbyss/Enemies/1620Interferer3/AI/BP_1620Interferer3.BP_1620Interferer3_C",
     L"/Game/MadeInAbyss/Maps/29/Enemies/M29_Enemies_S3019.M29_Enemies_S3019:PersistentLevel.BP_Spawn_Interferer3", L"Sub3019"},
    {1630, 38, 2300, "/Game/MadeInAbyss/Enemies/1630Interferer4/Meshes/SK_1630_Body.SK_1630_Body",
     L"/Game/MadeInAbyss/Enemies/1630Interferer4/AI/BP_1630Interferer4.BP_1630Interferer4_C",
     L"/Game/MadeInAbyss/Maps/38/Enemies/M38_Enemies_S3019.M38_Enemies_S3019:PersistentLevel.BP_Spawn_Interferer4", L"Sub3019"},
    {1640, 41, 800, "/Game/MadeInAbyss/Enemies/1640Interferer5/Meshes/SK_1640_Body.SK_1640_Body",
     L"/Game/MadeInAbyss/Enemies/1640Interferer5/AI/BP_1640Interferer5.BP_1640Interferer5_C",
     L"/Game/MadeInAbyss/Maps/41/Enemies/M41_Enemies_S3019.M41_Enemies_S3019:PersistentLevel.BP_Spawn_Interferer5", L"Sub3019"},
    {1650, 19, 1200, DeepOzenMesh,
     L"/Game/MadeInAbyss/Enemies/1650Ozen/AI/BP_1650Ozen.BP_1650Ozen_C",
     L"/Game/MadeInAbyss/Maps/19/Enemies/M19_Enemies_S4024.M19_Enemies_S4024:PersistentLevel.BP_Spawn_Ozen", L"Chr402410",
     "/Game/MadeInAbyss/Characters/0041Ozen/Meshes/SK_0041_Face.SK_0041_Face"},
    {1660, 49, 1400, "/Game/MadeInAbyss/Characters/0051Bondrewd/Meshes/SK_0051_Body.SK_0051_Body",
     L"/Game/MadeInAbyss/Enemies/1660Bondrewd/AI/BP_1660Bondrewd.BP_1660Bondrewd_C",
     L"/Game/MadeInAbyss/Maps/49/Enemies/M49_Enemies_C402610.M49_Enemies_C402610:PersistentLevel.BP_SpawnSimple_2", L"Chr402610",
     "/Game/MadeInAbyss/Characters/0051Bondrewd/Meshes/SK_0051_Face.SK_0051_Face"},
    {1670, 46, 1500, "/Game/MadeInAbyss/Enemies/1670Dechuanga/Meshes/SK_1670_Body.SK_1670_Body",
     L"/Game/MadeInAbyss/Enemies/1670Dechuanga/AI/BP_1670Dechuanga.BP_1670Dechuanga_C",
     L"/Game/MadeInAbyss/Maps/46/Enemies/M46_Enemies_S300450.M46_Enemies_S300450:PersistentLevel.BP_Spawn_Dechuanga", L"Sub300450",
     "/Game/MadeInAbyss/Enemies/1670Dechuanga/Meshes/SK_1670_Face.SK_1670_Face"},
    {1680, 50, 1450, "/Game/MadeInAbyss/Characters/0382Tiare/Meshes/SK_0382_Body.SK_0382_Body",
     L"/Game/MadeInAbyss/Enemies/1680Tiare/AI/BP_1680Tiare.BP_1680Tiare_C",
     L"/Game/MadeInAbyss/Maps/50/Enemies/M50_Enemies_D2009.M50_Enemies_D2009:PersistentLevel.BP_Spawn_Tiare", L"Deep2009",
     "/Game/MadeInAbyss/Characters/0382Tiare/Meshes/SK_0382_Face.SK_0382_Face"},
};
inline constexpr const auto& DeepOzen = StoryFights[5];
inline constexpr auto DeepOzenClass = DeepOzen.type;
// The M19 S4024 arena is attached 10 cm above BP_Spawn_Ozen. Its
// radius is fixed. Never center party membership on the moving boss.
inline constexpr Pose OzenArena{-373.48828f, -6533.0674f, 3372.4043f, -90.000824f};
inline bool in_ozen_arena(const Pose& p) {
    // Cover the sloped arena floor and an airborne throw, excluding the
    // lower level of the same map.
    return p.z >= OzenArena.z - 350.f && p.z <= OzenArena.z + 2500.f &&
        std::hypot(p.x-OzenArena.x, p.y-OzenArena.y) <= DeepOzen.radius;
}

// BP_1620Interferer3 schedules five more shots through five consecutive
// Delay(.4) nodes. A long frame cannot run them all at once. Count distinct
// intervals on the actor's game clock, never wall time or skipped frames.
struct InterfererVolley {
    float last_age{}, last_timer{}, interval_start{};
    unsigned intervals{};

    bool clear(float age, float timer) {
        if (!std::isfinite(age) || !(age >= 1.f && timer > 0.f && timer <= 8.f)) {
            *this = {};
            return false;
        }
        if (!last_age || age < last_age || age - last_age > .5f || timer > last_timer) {
            interval_start = age;
            intervals = 0;
        }
        last_age = age;
        last_timer = timer;
        if (intervals == 5) return age > interval_start;
        if (age - interval_start >= .4f) {
            interval_start = age;
            ++intervals;
        }
        return false; // Observe the next tick for the last projectile.
    }
};

inline bool starts_ozen_fight(std::span<const std::int32_t> flags) {
    // DeepEventBase.Chr4024_IsActive(1) and DeepEvent19.OnLevelLoaded.
    return flags.size() > 42 && flags[35] == -1 && flags[36] == 1 && flags[42] <= 0;
}

// Only a lethal hit while a second human is fighting can start the
// co-op down state. The actor must remain alive for the native Ozen tree.
inline bool hold_arena_defeat(float next_life, bool down, bool has_ally, std::uint64_t age_ms) {
    return next_life <= 0.f && std::isfinite(next_life) && (down || (has_ally && age_ms < 750));
}
inline constexpr auto DeepBondrewdMesh = StoryFights[6].mesh;
inline constexpr auto DeepTiareMesh = StoryFights[8].mesh;
inline constexpr std::string_view DeepTiareIdle =
    "/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_C_Machete_Idle.A_Seeker_C_Machete_Idle";

inline constexpr const StoryFight* story_fight(std::string_view mesh) {
    if (mesh == DeepOzenMesh) return &DeepOzen;
    if (mesh == DeepBondrewdMesh) return &StoryFights[6];
    if (mesh == DeepTiareMesh) return &StoryFights[8];
    if (!mesh.starts_with("/Game/MadeInAbyss/Enemies/16")) return nullptr;
    for (auto& fight : StoryFights) if (mesh == fight.mesh) return &fight;
    return nullptr;
}

inline constexpr const StoryFight* story_fight(std::uint16_t id) {
    if (id < 1600 || id > 1680 || id % 10 != 0) return nullptr;
    return &StoryFights[(id - 1600) / 10];
}

inline constexpr std::string_view StockAotsutsusoMesh =
    "/Game/MadeInAbyss/Enemies/1390HoudaiShokubutsu/Meshes/SK_1390_Body.SK_1390_Body";

/// Resolves the authored animation family for the stock enemy mesh.
inline std::string_view stock_enemy_animation_family(std::string_view mesh) {
    if (mesh == DeepOzenMesh) return "/Game/MadeInAbyss/Enemies/1650Ozen";
    if (mesh == DeepBondrewdMesh) return "/Game/MadeInAbyss/Enemies/1660Bondrewd";
    if (mesh == DeepTiareMesh) return "/Game/MadeInAbyss/Enemies/1680Tiare";
    if (mesh == StockInterferer2Mesh) return "/Game/MadeInAbyss/Enemies/1610Interferer2";
    if (mesh == StockAotsutsusoMesh) return "/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu";
    constexpr std::string_view Hammerbeak =
        "/Game/MadeInAbyss/Enemies/1050Tuchibashi/Meshes/SK_1050_Body.SK_1050_Body";
    constexpr std::string_view RareManToyer =
        "/Game/MadeInAbyss/Enemies/1250Fuchiitachi/Meshes/SK_1250_body.SK_1250_Body";
    if (!stock_enemy_mesh(mesh)) return {};
    // These stock child Blueprints replace the body and inherit their parent's animation assets.
    if (mesh == Hammerbeak) return "/Game/MadeInAbyss/Enemies/1160Onituchibashi";
    if (same_stock_name(mesh, RareManToyer)) {
        return "/Game/MadeInAbyss/Enemies/1180Fuchiitachi";
    }
    return mesh.substr(0, mesh.find("/Meshes/"));
}

/// Both stock Vine-stopper variants use this same cooked skeletal mesh.
inline constexpr std::string_view StockVineStopperMesh =
    "/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/Meshes/SK_1370_Body.SK_1370_Body";

/// Both stock bodies use the same plant skeleton and additive aim graph.
inline bool stock_vine_stopper_mesh(std::string_view mesh) {
    return mesh == StockVineStopperMesh || mesh == StockAotsutsusoMesh;
}

/// Enemy playback stays within the audited stock animation family.
inline bool stock_enemy_animation(std::string_view mesh, std::string_view clip) {
    constexpr std::string_view Animations = "/Animations/";
    constexpr std::string_view BlueSwarmShocker =
        "/Game/MadeInAbyss/Enemies/1430Kurage/Meshes/SK_1430_Body.SK_1430_Body";
    constexpr std::string_view PurpleSwarmShocker =
        "/Game/MadeInAbyss/Enemies/1440Kurage/Meshes/SK_1440_Body.SK_1440_Body";
    constexpr std::string_view SharedSwarmAnimations = "/Game/MadeInAbyss/Enemies/1450Kurage";
    const auto root = stock_enemy_animation_family(mesh);
    if (root.empty() || clip.size() > 192) {
        return false;
    }
    const auto in_family = [&](std::string_view family) {
        return clip.substr(0, family.size()) == family && clip.substr(family.size(), Animations.size()) == Animations;
    };
    // Both smaller Swarm-shocker variants have their own clips and inherit stock Orange clips.
    const bool machete = mesh == DeepTiareMesh &&
        (clip.starts_with("/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_C_Machete_") ||
         clip.starts_with("/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_M_Machete_"));
    if (!machete && !in_family(root) && !((mesh == BlueSwarmShocker || mesh == PurpleSwarmShocker) &&
        in_family(SharedSwarmAnimations))) return false;
    const auto slash = clip.rfind('/');
    const auto dot = clip.find('.');
    return clip.find("//") == std::string_view::npos && clip.find("..") == std::string_view::npos &&
           clip.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.-") ==
               std::string_view::npos &&
           slash != std::string_view::npos && dot != std::string_view::npos && dot > slash + 1 &&
           same_stock_name(clip.substr(slash + 1, dot - slash - 1), clip.substr(dot + 1));
}

/// Terminal clip for a corpse received without its live enemy's death montage.
inline std::string stock_corpse_animation(std::string_view mesh) {
    if (mesh == DeepTiareMesh)
        return "/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_C_Machete_Die_Stand.A_Seeker_C_Machete_Die_Stand";
    constexpr std::string_view Root = "/Game/MadeInAbyss/Enemies/";
    const auto family = stock_enemy_animation_family(mesh);
    if (family.size() < Root.size() + 4) return {};
    const auto id = family.substr(Root.size(), 4);
    // Stock DeadAsset montages can finish on a separate still, landing or fall.
    const char* suffix = "_Die";
    if (id == "1020" || id == "1220") suffix = "_Corpse";
    else if (id == "1100" || id == "1120" || id == "1130" || id == "1160" ||
             id == "1200" || id == "1210" || id == "1320") suffix = "_Die_End";
    else if (id == "1230" || id == "1330" || id == "1340") suffix = "_FallToDie";
    const auto name = "A_" + std::string(id) + suffix;
    return std::string(family) + "/Animations/" + name + "." + name;
}

/// Stock airborne deaths use either start / fall / landing sections or a loop and a landing.
/// Only accept audited names from the mesh's own animation family, including inherited bodies.
enum class FallPhase { none, start, loop, end };

inline FallPhase stock_fall_phase(std::string_view mesh, std::string_view asset) {
    constexpr std::string_view root = "/Game/MadeInAbyss/Enemies/";
    const auto family = stock_enemy_animation_family(mesh);
    if (family.size() < root.size() + 4 || !stock_enemy_animation(mesh, asset)) return FallPhase::none;
    const auto folder = family.substr(root.size());
    const auto id = folder.substr(0, 4);
    const auto name = asset.substr(asset.rfind('.') + 1);
    if (name.size() <= 7 || name.substr(0, 2) != "A_" || name.substr(2, 4) != id || name[6] != '_')
        return FallPhase::none;
    const auto suffix = name.substr(7);
    if (folder == "1100Nakikabane" || folder == "1120Madokajaku" || folder == "1130Kuongatari" ||
        folder == "1160Onituchibashi" || folder == "1200Chou" || folder == "1210Hachidori" ||
        folder == "1320Ryugunotsukai" || folder == "1620Interferer3") {
        const bool numb = folder == "1160Onituchibashi";
        if (suffix == "Die_Start" || (numb && suffix == "Paralyze_Start")) return FallPhase::start;
        if (suffix == "Die_Loop" || (numb && suffix == "Paralyze_Loop")) return FallPhase::loop;
        if (suffix == "Die_End" || (numb && suffix == "Paralyze_End")) return FallPhase::end;
    } else if (folder == "1080Inbyou" || folder == "1230Yamori") {
        if (suffix == "Fall") return FallPhase::loop;
        if (suffix == (folder == "1080Inbyou" ? "Die_Fall" : "FallToDie")) return FallPhase::end;
    } else if (folder == "1330Musasabi" || folder == "1340Tako") {
        if (suffix == "FallToDie_loop") return FallPhase::loop;
        if (suffix == "FallToDie") return FallPhase::end;
    } else if (folder == "1350Harinezumi") {
        if (suffix == "Die_Fall_Loop") return FallPhase::loop;
        if (suffix == "Die_Fall_End" || suffix == "Die") return FallPhase::end;
    }
    return FallPhase::none;
}

inline bool stock_landing_clip(const EnemyVisual& enemy) {
    return enemy.health.current == 0 && enemy.animation && !enemy.animation->looping &&
           stock_fall_phase(enemy.mesh, enemy.animation->asset) == FallPhase::end;
}

/// A landing clip can begin above the floor. The authoritative mesh decides when to stop motion.
inline bool stock_airborne_enemy_death(const EnemyVisual& enemy) {
    if (enemy.health.current != 0 || !enemy.animation || enemy.landed) return false;
    const auto phase = stock_fall_phase(enemy.mesh, enemy.animation->asset);
    return enemy.animation->looping ? phase == FallPhase::loop :
           phase == FallPhase::start || (phase == FallPhase::end && enemy.settling);
}

inline constexpr std::size_t MaxStockCompanions = 4; ///< Native Party slots other than the locally possessed player.

/// Recognizes stock supporter rows and the audited named story-only Party actors.
inline bool stock_companion_id(std::uint16_t id) {
    return id > 0 && id <= 999; // Game-thread SDK lookup confirms the actual retail row and actor.
}

/// Upright stock movement capsule, measured relative to the companion's displayed mesh.
struct CompanionCapsule {
    float radius{};
    float half_height{};
    std::array<float, 3> offset{}; ///< Center offset in centimeters, relative to the mesh's yaw.
    bool operator==(const CompanionCapsule& other) const {
        return radius == other.radius && half_height == other.half_height && offset == other.offset;
    }
};

/// Accepts only finite stock-scale capsules and bounded center offsets.
inline bool valid_companion_capsule(const CompanionCapsule& capsule) {
    return capsule.radius >= 5.0f && capsule.radius <= 100.0f && capsule.half_height >= capsule.radius &&
           capsule.half_height <= 200.0f &&
           std::all_of(capsule.offset.begin(), capsule.offset.end(), [](float value) { return std::abs(value) <= 200.0f; });
}

/// One stock Party slot's presentation, owned by the enclosing authenticated player.
struct CompanionSample {
    std::uint16_t stock_id{}; ///< Native SupporterID, or the audited CharaID for a named story-only supporter. Zero is vacant.
    std::uint32_t instance{}; ///< Changes if the local stock actor occupying this slot is replaced.
    Pose pose{}; ///< World position, yaw and velocity of the stock actor.
    std::uint16_t sequence{}; ///< Latest accepted motion within this slot appearance.
    std::shared_ptr<const CharacterAppearance> assets{}; ///< Reliable stock model and clothing paths.
    std::shared_ptr<const ActionAnimation> action_animation{}; ///< Active stock action, separate from pose traffic.
    std::shared_ptr<const CharacterEffects> effects{}; ///< Active stock cosmetic components.
    std::shared_ptr<const HeldItemAppearance> held_item{}; ///< Stock held tool, changed independently of the pose.
    std::optional<CompanionCapsule> capsule{}; ///< Stable stock collision dimensions, when witnessed by the owner.
    std::shared_ptr<const std::string> locomotion{}; ///< Current stock idle/walk blend, separate from movement.
    std::shared_ptr<const HeldItemAppearance> attachment{}; ///< Visible secondary mesh on the equipped item.
};

/// Index zero corresponds to native Party slot one.
using CompanionRoster = std::array<CompanionSample, MaxStockCompanions>;

/// Stock headlamp in pawn space. Normal spot, climbing spot, then the softer point fill.
struct LampLight {
    std::array<std::int8_t, 3> offset{}; // 2 cm steps for spots, 8 cm for the projected fill.
    std::int16_t pitch{}, yaw{}; // Hundredths of a degree.
    std::uint8_t intensity{}, radius{}, inner{}, outer{}; // Radius in 50 cm steps.
    bool operator==(const LampLight&) const = default;

    bool valid(std::size_t slot) const {
        if (!intensity) return *this == LampLight{};
        const auto [x, y, z] = offset;
        if (!radius || x*x + y*y + z*z > 100*100) return false;
        if (slot == 2) return intensity <= 15 && radius <= 9 && !pitch && !yaw && !inner && !outer;
        return intensity <= (slot ? 200 : 250) && radius <= (slot ? 12 : 80) &&
               std::abs(pitch) <= 9000 && std::abs(yaw) <= 18000 && inner < outer && outer <= 85;
    }
};
using Headlamp = std::array<LampLight, 3>;

/// Snapshot of the local controlled pawn.
inline constexpr std::size_t MaxSavedItemsPerBag = 1024; ///< Bounds each native inventory snapshot independently.
inline constexpr std::size_t MaxSavedEquipment = 64; ///< Bounds native costume and held-item slot arrays.
inline constexpr std::size_t MaxSavedCompanions = 16; ///< Bounds the native saved supporter roster.
inline constexpr std::size_t MaxPlayerDetailBytes = 48 * 1024; ///< Only reliable player checkpoint records use this limit.
inline constexpr auto MaxPlayerCheckpointPacket = MaxPlayerDetailBytes + 64;
inline constexpr std::uint8_t PlayerDetailsOpcode = 42;
inline constexpr std::uint8_t PlayerJoinOpcode = 6;
inline constexpr std::uint8_t PlayerRestoreOpcode = 36;
inline constexpr std::uint8_t PlayerSaveOpcode = 0xEF;

/// One stock FMIAItem stack, including the native durability or work field.
struct PlayerSavedItem {
    std::int32_t id{}, count{}, work{};
    bool operator==(const PlayerSavedItem& other) const {
        return id == other.id && count == other.count && work == other.work;
    }
};

/// The ring sorts and merges stacks. Zero means explicitly unselected and maps to INDEX_NONE.
inline std::optional<std::int32_t> setting_row(const std::vector<PlayerSavedItem>& items, std::int32_t id) {
    if (!id) return -1;
    if (id < 0 || items.size() > MaxSavedItemsPerBag) return std::nullopt;
    const auto row = std::find_if(items.begin(), items.end(), [id](const PlayerSavedItem& item) {
        return item.id == id && item.count > 0;
    });
    if (row == items.end()) return std::nullopt;
    return static_cast<std::int32_t>(row - items.begin());
}

/// Player-owned values from the native inventory and equipment schemas.
struct PlayerStockCheckpoint {
    std::int32_t money{}, backpack_id{}, selected_item{};
    std::array<std::vector<PlayerSavedItem>, 3> bags; ///< Backpack, storage box, and important/quest items.
    std::vector<std::int32_t> companions, equipped_items, costume;
    using Settings = std::array<std::int32_t, 3>; ///< Bullet, arrow and bait IDs, independent of the held item.
    std::optional<Settings> setting_items{}; ///< Older checkpoints did not record ring choices.
    struct Accessory {
        std::int32_t part{}, id{}, index{};
        bool operator==(const Accessory&) const = default;
    };
    struct Equipment {
        std::vector<Accessory> accessories;
        // One native EquipWork marker per stack. Identical IDs can have different reservations.
        std::array<std::vector<std::uint8_t>, 3> reservations;
        bool operator==(const Equipment&) const = default;
    };
    std::optional<Equipment> equipment{}; ///< Absent on pre-v3 saves, distinct from no equipped accessories.

    bool matches_saved(const PlayerStockCheckpoint& other) const {
        return money == other.money && backpack_id == other.backpack_id && selected_item == other.selected_item &&
               bags == other.bags && companions == other.companions &&
               equipped_items == other.equipped_items && costume == other.costume &&
               (!other.setting_items || setting_items == other.setting_items) &&
               (!other.equipment || equipment == other.equipment);
    }
    bool operator==(const PlayerStockCheckpoint& other) const {
        return setting_items.has_value() == other.setting_items.has_value() &&
               equipment.has_value() == other.equipment.has_value() && matches_saved(other);
    }
};

/// Stock condition state and observations of transient gameplay abilities.
struct PlayerLiveCheckpoint {
    static constexpr std::uint8_t Climbing = 1; ///< Suspended. Older checkpoints may not specify the mode.
    static constexpr std::uint8_t AbyssCurse = 2;
    static constexpr std::uint8_t Wall = 4, Rope = 8, Assisted = 16;
    static constexpr std::uint8_t Modes = Wall | Rope | Assisted;
    std::uint8_t flags{}, conditions{};
    std::array<float, 6> timers{};
    std::uint32_t rope_anchor{}; // Map-local anchor. The checkpoint pose supplies height and swing.
    bool riding() const { return rope_anchor || (flags & Rope); }
    bool wall() const { return (flags & Wall) != 0; }
    bool valid_traversal() const {
        const unsigned mode = flags & Modes;
        return !(flags & ~(Climbing | AbyssCurse | Modes)) && !(mode & (mode - 1)) &&
               (!(mode || rope_anchor) || (flags & Climbing)) &&
               (!rope_anchor || (rope_anchor <= 1024 && (!mode || mode == Rope)));
    }
    void clear_blue_poison() {
        conditions = static_cast<std::uint8_t>(conditions & ~1u);
        timers[0] = 0.f;
    }
    bool operator==(const PlayerLiveCheckpoint& other) const { return flags == other.flags && conditions == other.conditions && rope_anchor == other.rope_anchor && timers == other.timers; }
    bool operator!=(const PlayerLiveCheckpoint& other) const { return !(*this == other); }
};

/// Compares cached engine snapshots by content so stationary checkpoints need no network or disk writes.
inline bool same_stock_checkpoint(const std::shared_ptr<const PlayerStockCheckpoint>& left,
                                  const std::shared_ptr<const PlayerStockCheckpoint>& right) {
    return left == right || (left && right && *left == *right);
}

/// Only authenticated checkpoint messages use the larger reliable payload limit.
inline constexpr bool large_player_checkpoint_packet(std::uint8_t opcode, bool from_host) {
    return from_host ? opcode == PlayerJoinOpcode || opcode == PlayerRestoreOpcode
                     : opcode == PlayerDetailsOpcode || opcode == PlayerSaveOpcode;
}

/// Snapshot of the local controlled pawn.
struct LocalPlayer {
    MapId map{}; ///< Current playable map.
    Pose pose{}; ///< Local pawn transform to publish.
    std::uint32_t level{}; ///< Native travel destination, or zero for an unsupported map.
    Campaign campaign{}; ///< Active game mode, used to scope checkpoint files.
    std::shared_ptr<const CharacterAppearance> appearance_assets{}; ///< Cached local outfit.
    std::shared_ptr<const HeldItemAppearance> held_item{}; ///< Current visual equipment.
    std::shared_ptr<const ActionAnimation> action_animation{}; ///< Current action, if any.
    std::shared_ptr<const CharacterEffects> effects{}; ///< Cached visual emitters.
    std::optional<PlayerHealth> health{}; ///< Unknown until the game provides a valid sample.
    std::shared_ptr<const std::string> locomotion_animation{}; ///< Stock ground BlendSpace key or directional clip.
    std::optional<PlayerVitals> vitals{}; ///< Current native stats when all three are available.
    CompanionRoster companions{}; ///< Stock supporters owned by this player's current map visit.
    std::shared_ptr<const PlayerStockCheckpoint> stock{}; ///< Latest native persistent player data.
    std::optional<PlayerLiveCheckpoint> live{}; ///< Live conditions and movement observations.
    bool crawl_at_middle_waist{}; ///< The stock crawl retained the low-walk capsule.
    std::uint16_t rope_anchor{}; ///< GimmickIndex of the gripped stock rope, or zero when released.
    float raid_clock{-1.f}; ///< Stock SpawnManager.MapStayTime, negative when unavailable.
    bool raid_traversal{}; ///< Stock climbing/roping state, separate from an installed cable.
    std::optional<std::array<std::int8_t, 3>> camera_offset{}; ///< Camera relative to the pawn in 5 cm units.
    HeadSample head{}; ///< Cosmetic, independent of pawn facing and movement.
    std::uint16_t host_fight{}; ///< Local observation only. Never decoded from another player.
    Headlamp lamp{};
};

/// Durable player location and optional native stats. Resuming clears velocity.
struct PlayerCheckpoint {
    MapId map{}; ///< Map identity expected after travel.
    std::uint32_t level{}; ///< Native game destination.
    Campaign campaign{}; ///< Mode that must be active before applying the location.
    Pose pose{}; ///< Saved position and facing.
    std::optional<PlayerVitals> vitals{}; ///< Last valid living sample, when available.
    std::shared_ptr<const PlayerStockCheckpoint> stock{}; ///< Latest native persistent player data.
    std::optional<PlayerLiveCheckpoint> live{}; ///< Conditions from this map visit.
};

/// Last presentation pose of a peer authorized for this map.
struct RemotePlayer {
    PeerId peer{}; ///< Stable identity used to retain the visual across snapshots.
    MapId map{}; ///< Map authorized by the host for this visual.
    Pose pose{}; ///< Target for the in-game visual.
    std::uint32_t appearance{}; ///< Host-assigned generation for this map presence.
    std::uint16_t sequence{}; ///< Latest accepted motion sample within that generation.
    std::shared_ptr<const CharacterAppearance> appearance_assets{}; ///< The peer's stock outfit.
    std::shared_ptr<const HeldItemAppearance> held_item{};
    std::shared_ptr<const ActionAnimation> action_animation{};
    std::shared_ptr<const CharacterEffects> effects{};
    std::shared_ptr<const std::string> locomotion_animation{}; ///< Peer-selected stock BlendSpace key or directional clip.
    bool combat_alive{true}; ///< Derived from authenticated health already sent for this peer.
    CompanionRoster companions{}; ///< Stock supporters from this exact authenticated appearance.
    bool crawl_at_middle_waist{}; ///< The stock crawl retained the low-walk capsule.
    float combat_maximum{}; ///< Latest authenticated health cap. Zero means unavailable.
    std::uint16_t rope_anchor{}; ///< Map-authorized grip for this appearance, or zero when released.
    float raid_seconds{}; ///< This player's living time in the current occupied map.
    bool raid_traversal{}; ///< Rider state of this map appearance. Never grants a rope grip.
    std::array<std::int8_t, 3> camera_offset{}; ///< Only used for stock character distance scoring.
    HeadSample head{};
    Headlamp lamp{};
    // Derived on the map owner from an authenticated action and weapon.
    // Never sent, and never a damage request.
    bool preparing_melee{};
};

inline bool fighting_in_arena(const RemotePlayer& peer, MapId map) {
    return peer.peer && peer.appearance && map && peer.map == map && peer.combat_alive &&
           peer.combat_maximum > 0 && in_ozen_arena(peer.pose);
}

} // namespace abyss
