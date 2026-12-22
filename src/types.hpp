#pragma once

#include "companion_locomotion.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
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

/// Normalized inputs of the player's active ground BlendSpace.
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
    Stride stride{}; ///< Presentation only, omitted from checkpoints and non-player messages.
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
    bool operator==(const EnemyPresentation& other) const {
        return sound_bank == other.sound_bank && impacts == other.impacts && blood == other.blood &&
            death == other.death && death_position == other.death_position && max_draw_distance == other.max_draw_distance &&
            poison == other.poison && scale_percent == other.scale_percent && material_id == other.material_id &&
            gauge_id == other.gauge_id && gauge_z == other.gauge_z && gauge_site == other.gauge_site &&
            splitjaw_battle == other.splitjaw_battle;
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

/// A body following a wall or banking through the air cannot be positioned by yaw alone.
inline bool stock_pitch_and_roll(std::string_view mesh) {
    return mesh == StockCorpseWeeperMesh || mesh == StockSplitjawMesh ||
        mesh == "/Game/MadeInAbyss/Enemies/1230Yamori/Meshes/SK_1230_Body.SK_1230_Body" ||
        mesh == "/Game/MadeInAbyss/Enemies/1330Musasabi/Meshes/SK_1330_Body.SK_1330_Body" ||
        mesh == "/Game/MadeInAbyss/Enemies/1340Tako/Meshes/SK_1340_Body.SK_1340_Body";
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
    bool operator==(const EnemySpawnAnchor& other) const {
        return placement == other.placement && enemy_class == other.enemy_class &&
               raid_rider == other.raid_rider && raid_slot == other.raid_slot &&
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
};

/// A roster applies only to one playable map. Zero clears the roster.
struct EnemyView {
    MapId map{};
    std::vector<EnemyVisual> enemies;
};

/// A guest reports contact from one stock melee action against one host enemy.
struct EnemyHit {
    std::uint32_t enemy{}; ///< Identity from the current host roster.
    std::uint32_t attack{}; ///< Identity of the guest's active reliable action.
    std::optional<std::array<std::int16_t, 3>> sample{}; ///< Swing offset in cm. Only the host can resolve a collision.
    std::optional<std::array<std::int16_t, 3>> prior{}; ///< Optional preceding center relative to the same authenticated pose.
};

inline bool valid_enemy_sweep(const EnemyHit& hit) {
    if (!hit.sample) return !hit.prior;
    const auto& b = *hit.sample;
    if (std::hypot(float(b[0]), float(b[1]), float(b[2])) > 275.f) return false;
    if (!hit.prior) return true;
    const auto& a = *hit.prior;
    return a != b && std::hypot(float(a[0]), float(a[1]), float(a[2])) <= 275.f &&
           std::hypot(float(b[0]-a[0]), float(b[1]-a[1]), float(b[2]-a[2])) <= 120.f;
}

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
struct EnemyHitConfirmation {
    EnemyHit hit; ///< Attack ID also deduplicates the reliable receipt.
    std::uint8_t cue{}; ///< Index into the stock enemy's configured impact cues.
    std::uint8_t blood{}; ///< Zero if the native enemy has no configured blood particle.
};

/// Retains the session identity while a confirmed native hit leaves the game thread.
struct HostEnemyHitConfirmation {
    GuestEnemyHit strike;
    std::uint8_t cue{};
    std::uint8_t blood{};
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

    bool empty() const { return !kind && direction == decltype(direction){}; }
    bool valid() const {
        int squared{};
        for (int component : direction) {
            if (component == -128) return false;
            squared += component * component;
        }
        // Rounding each axis to the nearest signed byte changes the length by less than one.
        return kind < KindCount && (!squared || (squared >= 126 * 126 && squared <= 128 * 128));
    }
};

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
enum class SceneCueKind : std::uint8_t { roar = 1, blast, mine, spinner, pollen, bamboo };
inline constexpr std::size_t MaxSceneCues = 32;
struct SceneCue {
    SceneCueKind kind{};
    MapId map{};
    Pose position{}; // Detached rings also carry the stock world-space yaw.
    std::uint16_t node{};
    std::uint8_t stage{}; // Pollen 0..2 warn, 3..5 explode. No gameplay asset is sent.
    PeerId peer{}; // The host binds the following values to the sender's current visit.
    std::uint32_t appearance{}, generation{}, serial{};
    std::uint32_t enemy{}; // Spinner roster ID. Stage selects regular, ice or fire (0..2).
    std::uint64_t placement{}; // Cooked spike bed identity, resolved against this map only.
};

/// One native throw. Only its launch carries the observed mesh and motion. Bounces carry only a corrected pose.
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
inline constexpr std::size_t MaxDepletedGathers = 224; ///< Bounded stock plant states within the loot envelope.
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
    bool operator==(const LootVisual& other) const {
        return id == other.id && kind == other.kind && enemy == other.enemy && mesh == other.mesh && body == other.body &&
               corpse_skin == other.corpse_skin && fade_ms == other.fade_ms && reach == other.reach && sparkle == other.sparkle &&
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
struct RopeInstallation { std::uint16_t index{}; PeerId installer{}; };
using RopeRegistry = std::map<std::pair<Campaign, MapId>, std::map<std::uint16_t, PeerId>>;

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
    case RouteKind::door: return !row.value || row.value == 4; // The stock loader treats every positive count as open.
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

/// The Deep challenge reuses a character body. This is never a general enemy or corpse mesh.
inline constexpr std::string_view DeepOzenMesh =
    "/Game/MadeInAbyss/Characters/0041Ozen/Meshes/SK_0041_Body.SK_0041_Body";

inline constexpr std::string_view StockAotsutsusoMesh =
    "/Game/MadeInAbyss/Enemies/1390HoudaiShokubutsu/Meshes/SK_1390_Body.SK_1390_Body";

/// Resolves the authored animation family for the stock enemy mesh.
inline std::string_view stock_enemy_animation_family(std::string_view mesh) {
    if (mesh == DeepOzenMesh) return "/Game/MadeInAbyss/Enemies/1650Ozen";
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
    if (!in_family(root) && !((mesh == BlueSwarmShocker || mesh == PurpleSwarmShocker) &&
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

/// Snapshot of the local controlled pawn.
inline constexpr std::size_t MaxSavedItemsPerBag = 1024; ///< Bounds each native inventory snapshot independently.
inline constexpr std::size_t MaxSavedEquipment = 64; ///< Bounds native costume and held-item slot arrays.
inline constexpr std::size_t MaxSavedCompanions = 16; ///< Bounds the native saved supporter roster.
inline constexpr std::size_t MaxPlayerDetailBytes = 48 * 1024; ///< Only reliable player checkpoint records use this limit.
inline constexpr auto MaxPlayerCheckpointPacket = MaxPlayerDetailBytes + 64;
inline constexpr std::uint8_t PlayerDetailsOpcode = 42;
inline constexpr std::uint8_t PlayerJoinOpcode = 6;
inline constexpr std::uint8_t PlayerRestoreOpcode = 36;

/// One stock FMIAItem stack, including the native durability or work field.
struct PlayerSavedItem {
    std::int32_t id{}, count{}, work{};
    bool operator==(const PlayerSavedItem& other) const {
        return id == other.id && count == other.count && work == other.work;
    }
};

/// Player-owned values from the native inventory and equipment schemas.
struct PlayerStockCheckpoint {
    std::int32_t money{}, backpack_id{}, selected_item{};
    std::array<std::vector<PlayerSavedItem>, 3> bags; ///< Backpack, storage box, and important/quest items.
    std::vector<std::int32_t> companions, equipped_items, costume;
    bool operator==(const PlayerStockCheckpoint& other) const {
        return money == other.money && backpack_id == other.backpack_id && selected_item == other.selected_item &&
               bags == other.bags && companions == other.companions &&
               equipped_items == other.equipped_items && costume == other.costume;
    }
};

/// Stock condition state and observations of transient gameplay abilities.
struct PlayerLiveCheckpoint {
    static constexpr std::uint8_t Climbing = 1; ///< Suspended on a wall or rope. Keep the stock spawn on restore.
    static constexpr std::uint8_t AbyssCurse = 2; ///< Last observed active Abyss Curse ability.
    std::uint8_t flags{}, conditions{};
    std::array<float, 6> timers{};
    std::uint32_t rope_anchor{}; // Map-local anchor. The checkpoint pose supplies height and swing.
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
    return from_host ? opcode == PlayerJoinOpcode || opcode == PlayerRestoreOpcode : opcode == PlayerDetailsOpcode;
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
};

} // namespace abyss
