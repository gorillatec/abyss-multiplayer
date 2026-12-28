#include "session.hpp"
#include "enemy_materials.hpp"
#include "emote_assets.hpp"
#include "player_checkpoint_codec.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <string_view>
#include <type_traits>
#include <utility>

namespace abyss {
namespace {

/// The standalone session runner targets C++17, before std::erase_if.
template<class Queue, class Predicate>
void erase_matching(Queue& queue, Predicate matches) {
    queue.erase(std::remove_if(queue.begin(), queue.end(), matches), queue.end());
}

/// Packet opcodes are stable within the lobby protocol version.
enum class Kind : std::uint8_t {
    map = 1, movement, appear, hide, snapshot, join, assets, held_item, action, effects, health, locomotion_animation,
    vitals, enemy_roster, enemy_motion, enemy_hit, enemy_action, enemy_damage, loot_roster = LootRosterOpcode, loot_claim, loot_grant,
    enemy_hit_confirmed, stock_spawn_request, projectile_spawn, projectile_stop, shared_hit_effect, silkfang_trap, mining_complete,
    companion_roster, companion_motion, companion_action, companion_effects, enemy_presentation, companion_held_item,
    peer_teleport, peer_restore, pvp_rule, pvp_contact, pvp_damage, peer_restore_result, peer_heal,
    player_details = PlayerDetailsOpcode, enemy_owner, owned_enemy, bird_shot, bird_body, bird_body_rule,
    enemy_spawn_anchor, enemy_handoff_ready, companion_locomotion,
    motion_batch = 0xD1,
    map_event = MapEventOpcode, map_member, throw_launch, throw_stop, throw_bounce, throw_landed,
    guard_start = 0xE3, guard_stop, guard_pose, guard_action, scene_cue, live_support, rope_grip, rope_installations, raid_time, viewpoint,
    festive_rule, head_turn, player_save = PlayerSaveOpcode,
    chat_request = 0xF0, chat_message, stamp_request, stamp_board, enemy_sweep_miss, fight_offer, join_fight,
    checkpoint_retry,
    loot_recovery = 0xFA, loot_receipt,
    mod_channel = 0xE0, // Optional extension outside the ordinary co-op opcode range.
    route_snapshot = 0xE1, route_request,
    enemy_health = 0xD2, party_roles, party_command, pvp_party_contact, pvp_party_damage
};

constexpr bool throw_packet(Kind kind) {
    return kind == Kind::throw_launch || kind == Kind::throw_stop ||
           kind == Kind::throw_bounce || kind == Kind::throw_landed;
}

/// A separate opcode prevents a truncated companion hit from becoming a player hit.
constexpr bool pvp_intent(Kind kind) {
    return kind == Kind::pvp_contact || kind == Kind::pvp_party_contact;
}

/// Both damage formats share rule, disconnect and map-change cleanup.
constexpr bool pvp_receipt(Kind kind) {
    return kind == Kind::pvp_damage || kind == Kind::pvp_party_damage;
}

static_assert(static_cast<std::uint8_t>(Kind::join) == PlayerJoinOpcode &&
              static_cast<std::uint8_t>(Kind::peer_restore) == PlayerRestoreOpcode &&
              static_cast<std::uint8_t>(Kind::peer_heal) + 1 == PlayerDetailsOpcode,
              "Keep extended checkpoint framing aligned with the Steam transport.");

constexpr std::size_t HostOutboxLimit = 2304; // Allows one full-party visibility and enemy-state burst.
constexpr std::size_t GuestOutboxLimit = 256; // A guest sends only to the host.
constexpr std::uint64_t ReliableStallMs = 2000; // Disconnect only the peer whose reliable queue stopped.
constexpr std::size_t MaxPendingEnemyDamage = 16; // Per recipient, independent of pose and roster state.
constexpr std::size_t MaxQueuedSilkfangTraps = MaxGuests * 2; // One bind and release per viewer in the host queue.
constexpr std::size_t MaxPendingSilkfangTraps = 8; // Each guest has only one active stock web lease.
constexpr std::uint8_t MaxHitEffectsPerSlot = 8; // Stock impacts are cosmetic and may be dropped under load.
constexpr std::size_t MaxQueuedHitEffects = MaxGuests * 4; // Four full-party broadcasts before dropping cosmetic effects.
constexpr std::size_t MaxPendingHitEffects = 32; // Independently bound one viewer's inbox.
constexpr std::size_t MaxPendingProjectileEvents = MaxStockProjectiles * 2; // One launch and one stop per active effect.
constexpr std::size_t MaxQueuedProjectilePackets = MaxGuests * MaxStockProjectiles; // One full-party spread plus headroom.
constexpr std::uint64_t ProjectileStopGraceMs = 1000; // Allows a native end near the lifetime deadline to settle.
constexpr std::size_t MaxPendingLootClaims = MaxGuests * MaxPendingLootPerPeer;
constexpr std::size_t MaxPendingLootGrants = MaxPendingLootPerPeer;
constexpr std::uint64_t LootClaimPoseAgeMs = 500; // Require the companion's recent authenticated position.
constexpr std::uint64_t SpawnFreshnessMs = 500; // Age limit for both the validated position and its queued detection.
constexpr std::uint64_t SpawnWindowMs = 1000; // Groups near-simultaneous detections and filters repeated native notifications.
constexpr float MaxEnemyDamage = 1'000.0f; // Bounds one native hit notification.
/// Retail animal IDs fit this range. Zero leaves the game's generic damage attribution.
constexpr bool valid_damage_enemy_id(std::uint16_t id) {
    return !id || (id >= 1000 && id <= 1999);
}
constexpr float MaxPvpDamage = 330.0f; // Highest validated stock Pickel offense.
constexpr float PvpReach = 250.0f; // Maximum distance between player capsules.
constexpr std::size_t MaxPendingPvp = MaxGuests + 1; // At most one pending swing per party member.
constexpr std::size_t MaxPacket = MaxSessionPayload;
constexpr std::size_t MaxAssetPath = 192;
constexpr std::size_t MaxSocketName = 64;
constexpr std::size_t MaxEffects = 4; // Keeps a complete cosmetic update within one message.
constexpr float MaxTrailWidth = 10; // Maximum scale relative to the trail's stock width.
constexpr std::string_view EffectRoot = "/Game/MadeInAbyss/Effects/"; // Cooked stock particle package root.
/// Allow one motion or stop update in each 60 Hz time slot.
constexpr std::uint64_t MotionRateHz = 60;
constexpr std::size_t MotionHeader = 1 + sizeof(std::uint32_t); // Opcode and viewer map epoch.
constexpr std::size_t PlayerPoseBytes = 6 * sizeof(float) + sizeof(std::uint16_t) + 2; // XYZ, velocity, yaw, speed, rate.
constexpr std::size_t MotionRowBytes = sizeof(std::uint32_t) + sizeof(std::uint16_t) + PlayerPoseBytes;
static_assert(MotionHeader + MaxGuests * MotionRowBytes <= MaxSessionPayload);
constexpr std::uint64_t CompanionMotionHz = 20; // The stock supporters need less frequent samples than player movement.
constexpr std::uint64_t SettleIntervalMs = 200;
constexpr std::uint64_t VitalsIntervalMs = 500; // Native stat changes need no frame-by-frame reports.
constexpr std::uint64_t DetailsIntervalMs = 1000; // Full inventory never rides a movement update.
constexpr std::uint64_t RestoreReplyTimeoutMs = 35000; // Native restore has 30 s, plus delivery time.
constexpr std::uint64_t EnemyHeartbeatMs = 200; // An unchanged roster needs only a header to remain fresh.
constexpr std::uint64_t MapOwnerTimeoutMs = 5000; // 25 missed roster heartbeats before a takeover.
constexpr std::uint32_t BodyLifetimeMs = 60'000; // Cosmetic bodies have no persistent save representation.
constexpr std::size_t MaxBodiesPerMap = 32; // Limits both a join baseline and the host's transient model memory.
constexpr std::size_t EnemyOwnerHeader = 1 + sizeof(std::uint32_t); // Opcode and assignment generation.
constexpr std::uint8_t EnemySettleRepeats = 2; // Repair dropped final movement packets in the next two slots.
constexpr std::uint16_t EnemyReorderWindow = 32; // Late partial batches can fill rows within this many slots.
constexpr std::uint64_t EnemyTimeoutMs = 750; // A stale pose cannot support contact or an old one-shot action.
constexpr std::uint64_t EnemyHitPoseAgeMs = 450; // Keep contact checks near a recent authenticated pose.
constexpr std::uint64_t EnemyHitActionAgeMs = 900; // A request must arrive during the current short swing.
constexpr std::uint64_t EnemyHitCooldownMs = 240; // Bounds damage requests independently of action IDs.
constexpr float CoordinateLimit = 10'000'000.0f;
constexpr float VelocityLimit = 1'000'000.0f;
constexpr float MaxProjectileSpeed = 1000.0f; // Above the stock seed's 600 cm/s launch speed.
constexpr float YawLimit = 1'000'000.0f;
constexpr float HealthLimit = 1'000'000.0f; // Caps HUD input well above stock health.

static_assert(sizeof(float) == sizeof(std::uint32_t) && std::numeric_limits<float>::is_iec559,
              "The motion protocol requires IEEE binary32 floats.");
static_assert(std::max(StockVineStopperMesh.size(), StockAotsutsusoMesh.size()) + 2 <= MaxEnemyMeshPath,
              "A Vine-stopper's mesh and aim must fit within the existing roster row budget.");
static_assert(StockCorpseWeeperMesh.size() + sizeof(PeerId) + sizeof(std::uint8_t) + 4 * sizeof(std::uint32_t) +
              sizeof(EnemyVisual::flight_angles) <= MaxEnemyMeshPath,
              "A Corpse-Weeper's carry belongs in its reliable roster row.");
constexpr std::uint8_t FadeRows = 0x80; // Optional one-byte native phase per transmitted row.
constexpr std::uint8_t AngledRows = 0x40; // Optional bit mask indexed by transmitted row.
static_assert(EnemyOwnerHeader + 24 + MaxSharedEnemies * (6 + MaxEnemyMeshPath + 9 * sizeof(float)) <= MaxPacket,
              "A complete enemy roster must fit in one Steam message.");
static_assert(MaxSharedLoot <= std::numeric_limits<std::uint8_t>::max());
static_assert(MaxDepletedGathers <= std::numeric_limits<std::uint8_t>::max());
static_assert(MaxHarvestedPlants <= std::numeric_limits<std::uint8_t>::max());
static_assert(29 + MaxDepletedMines * sizeof(std::uint16_t) + MaxDepletedGathers * sizeof(std::uint64_t) +
              MaxSharedLoot * (14 + sizeof(std::uint32_t) + MaxLootMeshPath + 24 * sizeof(float)) +
              MaxHarvestedPlants * (4 + 2 * sizeof(std::uint64_t) + 2 * MaxLootMeshPath + 6 * sizeof(float) +
                                    sizeof(std::uint32_t) + 2 * sizeof(std::uint16_t) + MaxHarvestMaterialLeaf) <= MaxHostLootPayload,
              "A gathered row replaces the carcass-only two-byte fade allowance with a sparkle ID and nine floats.");

/// Verifies a scalar before it participates in later game or interpolation math.
bool valid_scalar(float value, float limit) {
    return std::isfinite(value) && std::abs(value) <= limit;
}

/// Health is a display value with a finite, positive maximum.
bool valid_health(PlayerHealth health) {
    return health.maximum > 0.0f && health.maximum <= HealthLimit &&
           health.current >= 0.0f && health.current <= health.maximum;
}

/// Validates only the known stock presentation choices and a finite world transform.
bool valid_shared_hit_effect(const SharedHitEffect& effect) {
    if (!effect.map || !effect.enemy || (!effect.cue && !effect.blood && !effect.spark) ||
        effect.cue > MaxEnemyContactCue || effect.blood > MaxEnemyContactBlood || effect.spark > 3) return false;
    return std::all_of(effect.point.begin(), effect.point.end(), [](float point) { return valid_scalar(point, CoordinateLimit); }) &&
           std::all_of(effect.rotation.begin(), effect.rotation.end(), [](float angle) { return valid_scalar(angle, 360.0f); });
}

/// Matches the stock Vine-stopper's authored aiming limits.
bool valid_vine_aim(const std::array<std::int8_t, 2>& aim) {
    return std::abs(aim[0]) <= 90 && std::abs(aim[1]) <= 45;
}

/// Accept bounded stock object paths, with a type check in the game bridge before use.
bool valid_stock_path(std::string_view path) {
    constexpr std::string_view Root = "/Game/MadeInAbyss/";
    return path.size() <= MaxAssetPath && path.compare(0, Root.size(), Root) == 0 &&
           path.find("..") == std::string_view::npos && path.find('.') != std::string_view::npos &&
           path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.") ==
               std::string_view::npos;
}

/// Keeps harvested plant visuals in the exact stock mesh directory, separate from pickup authority.
bool valid_harvested_plant(const HarvestedPlant& plant) {
    const bool fade = plant.source_id ?
        plant.before_ms && plant.before_ms <= MaxHarvestFadeMs && plant.after_ms && plant.after_ms <= MaxHarvestFadeMs &&
            valid_harvest_material_leaf(plant.before_material) :
        !plant.before_ms && !plant.after_ms && plant.before_material.empty();
    return fade && valid_gather_placement_key(plant.placement) && valid_harvested_plant_assets(plant.mesh, plant.material) &&
           std::all_of(plant.body.position.begin(), plant.body.position.end(), [](float value) { return valid_scalar(value, CoordinateLimit); }) &&
           std::all_of(plant.body.rotation.begin(), plant.body.rotation.end(), [](float value) { return valid_scalar(value, 360.0f); });
}

/// Limits network visuals to canonical stock item and corpse packages.
bool valid_loot_visual(const LootVisual& item) {
    if (item.surface != CorpseSurface{} &&
        (item.kind != LootKind::corpse || item.mesh.empty() || !item.body ||
         item.surface.scale < 10 || item.surface.scale > 250 ||
         (item.fade_ms && (item.surface.players || item.surface.companions)))) return false;
    if (!item.id || item.mesh.size() > MaxLootMeshPath ||
        (item.corpse_skin && (item.kind != LootKind::corpse || !valid_enemy_material(item.mesh, item.corpse_skin))) ||
        (item.sparkle && (!has_collection_sparkle(item.kind) || !valid_gather_sparkle(*item.sparkle) ||
                          (item.kind == LootKind::ore && item.sparkle->blueprint > 2))) ||
        (!(item.reach == LootReach{}) && !valid_loot_reach(item.reach)) ||
        (item.fade_ms && (!carve_loot(item.kind) ||
         item.fade_ms > (item.kind == LootKind::fish ? MaxFishFadeMs : MaxCorpseFadeMs)))) return false;
    if (item.body) {
        if (!separate_loot_pose(item.kind)) return false;
        for (const auto value : item.body->position) if (!valid_scalar(value, CoordinateLimit)) return false;
        for (const auto angle : item.body->rotation) if (!valid_scalar(angle, 360.0f)) return false;
    }
    if (item.kind == LootKind::corpse) return item.mesh.empty() ? item.enemy != 0 : stock_enemy_mesh(item.mesh);
    if (item.kind == LootKind::ground_skeletal || item.kind == LootKind::fruit) {
        return !item.enemy && item.body && item.mesh == StockAppleMesh;
    }
    if (item.kind == LootKind::gather_marker) return !item.enemy && item.body && stock_bait_marker(item.mesh);
    if (item.kind == LootKind::fish) return !item.enemy && item.body && stock_fish_mesh(item.mesh);
    const std::string_view mesh = item.mesh;
    if (item.kind == LootKind::ground_take_out) return !item.enemy && mesh == StockFecalMesh;
    if (item.kind == LootKind::explorer_pack) return !item.enemy && mesh == StockExplorerPackMesh;
    if (item.kind == LootKind::ore) {
        constexpr std::string_view Root = "/Game/MadeInAbyss/Maps/Gimmicks/005/";
        if (item.enemy || !valid_stock_path(mesh) || mesh.substr(0, Root.size()) != Root) return false;
        auto leaf = mesh.substr(Root.size());
        constexpr std::string_view Meshes = "Meshes/";
        if (leaf.substr(0, Meshes.size()) == Meshes) leaf.remove_prefix(Meshes.size());
        const auto dot = leaf.find('.');
        return leaf.find('/') == std::string_view::npos && dot != std::string_view::npos &&
               leaf.substr(0, 8) == "S_Gm005_" && leaf.substr(0, dot) == leaf.substr(dot + 1);
    }
    constexpr std::string_view Items = "/Game/MadeInAbyss/Items/";
    constexpr std::string_view Placeables = "/Game/MadeInAbyss/Placeables/";
    constexpr std::string_view Gimmicks = "/Game/MadeInAbyss/Maps/Gimmicks/";
    const auto slash = mesh.rfind('/');
    const auto dot = mesh.rfind('.');
    const bool gathering = gather_loot(item.kind);
    const bool ground = item.kind == LootKind::ground || item.kind == LootKind::ground_lure || gathering;
    return ground && !item.enemy && valid_stock_path(mesh) &&
           (mesh.substr(0, Items.size()) == Items || mesh.substr(0, Placeables.size()) == Placeables ||
            (gathering && mesh.substr(0, Gimmicks.size()) == Gimmicks)) &&
           mesh.find("//") == std::string_view::npos && dot > slash + 1 &&
           same_stock_name(mesh.substr(slash + 1, dot - slash - 1), mesh.substr(dot + 1));
}

/// A source's asset, link and reach need no repetition when only its pose changes.
bool same_loot_description(const LootVisual& first, const LootVisual& second) {
    return first.id == second.id && first.kind == second.kind && first.enemy == second.enemy &&
           first.mesh == second.mesh && first.corpse_skin == second.corpse_skin &&
           first.reach == second.reach && first.sparkle == second.sparkle;
}

/// A running fade does not require repeated timing updates for existing viewers.
bool same_loot_body_state(const LootVisual& first, const LootVisual& second) {
    return first.body == second.body && first.surface == second.surface &&
           (first.fade_ms != 0) == (second.fade_ms != 0);
}

/// Looks up a source in a validated roster sorted by host ID.
const LootVisual* find_loot_source(const std::vector<LootVisual>& items, std::uint32_t id) {
    const auto found = std::lower_bound(items.begin(), items.end(), id,
        [](const LootVisual& row, std::uint32_t key) { return row.id < key; });
    return found != items.end() && found->id == id ? &*found : nullptr;
}

/// Looks up a harvested-plant baseline by its stable authored key.
const HarvestedPlant* find_harvested_plant(const std::vector<HarvestedPlant>& plants, std::uint64_t placement) {
    const auto found = std::lower_bound(plants.begin(), plants.end(), placement,
        [](const HarvestedPlant& plant, std::uint64_t key) { return plant.placement < key; });
    return found != plants.end() && found->placement == placement ? &*found : nullptr;
}

/// Keeps reflected native IDs, quantities and optional work values within their stock representation.
bool valid_loot_stack(const LootStack& stack) {
    return stack.item > 0 && stack.item <= static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) &&
           stack.amount > 0 && stack.amount <= 1000 && stack.work >= -1;
}

/// A locomotion clip names an exact object in a stock character animation package.
bool valid_locomotion_animation(std::string_view path) {
    constexpr std::string_view Root = "/Game/MadeInAbyss/Characters/";
    const auto slash = path.rfind('/');
    const auto dot = path.find('.');
    return valid_stock_path(path) && path.substr(0, Root.size()) == Root &&
           path.find("/Animations/", Root.size() - 1) != std::string_view::npos &&
           path.find("//") == std::string_view::npos && slash != std::string_view::npos && dot > slash + 1 &&
           path.substr(slash + 1, dot - slash - 1) == path.substr(dot + 1);
}

/// A player can also send a short ground BlendSpace key. Action sequences cannot.
bool valid_player_loop(std::string_view path) {
    return player_blend_key(path) || valid_locomotion_animation(path);
}

/// Outfits use only stock character and item folders.
bool valid_asset(const std::string& path) {
    constexpr std::string_view Characters = "/Game/MadeInAbyss/Characters/";
    constexpr std::string_view Items = "/Game/MadeInAbyss/Items/";
    if (path.empty()) {
        return true;
    }
    return valid_stock_path(path) &&
           (path.compare(0, Characters.size(), Characters) == 0 ||
            path.compare(0, Items.size(), Items) == 0);
}

/// Keeps hand-relative transforms within the range of normal equipment.
bool valid_item(const HeldItemAppearance& item) {
    return valid_stock_path(item.mesh) && !item.socket.empty() && item.socket.size() <= MaxSocketName &&
           item.socket.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") ==
               std::string::npos && valid_held_stance(item.stance) &&
           std::all_of(item.location.begin(), item.location.end(), [](float n) { return valid_scalar(n, 1000); }) &&
           std::all_of(item.rotation.begin(), item.rotation.end(), [](float n) { return valid_scalar(n, 36000); }) &&
           std::all_of(item.scale.begin(), item.scale.end(), [](float n) { return n > 0 && n <= 10; });
}

/// Bounds playback data before queuing an action for a remote client.
bool valid_action(const ActionAnimation& action, std::string_view enemy_mesh = {}) {
    const bool allowed = enemy_mesh.empty() ? valid_stock_path(action.asset) ||
        (is_emote(action.asset) && !action.looping && action.clip_end <= 12) :
        stock_enemy_animation(enemy_mesh, action.asset);
    return action.instance && allowed && action.clip_start >= 0 &&
           action.clip_end > action.clip_start && action.clip_end <= 600 &&
           action.position >= action.clip_start && action.position <= action.clip_end &&
           action.play_rate >= 0 && action.play_rate <= 16 && action.blend_out >= 0 && action.blend_out <= 0.5f;
}

constexpr std::uint8_t EnemyGaugeMarker = 3; // After scale (0), distinct from poison colors (1, 2).
constexpr std::uint8_t SplitjawBattleMarker = 4;
constexpr std::uint8_t MovementMarker = 5;

/// Checks every asset role before accepting the host's optional presentation record.
bool valid_enemy_presentation(const EnemyPresentation& presentation, std::string_view mesh) {
    const auto audio = [](const std::string& path) {
        return path.empty() || stock_enemy_cosmetic_path(path, EnemySoundRoot);
    };
    return valid_enemy_material(mesh, presentation.material_id) &&
        (!presentation.movement || presentation.movement->valid()) &&
        (!presentation.splitjaw_battle || mesh == StockSplitjawMesh) &&
        (presentation.gauge_id ? valid_damage_enemy_id(presentation.gauge_id) &&
            std::abs(presentation.gauge_z) <= 4096 : !presentation.gauge_z &&
            (!presentation.gauge_site || mesh == enemy_materials::Mesh1150)) &&
        presentation.scale_percent >= 10 && presentation.scale_percent <= 250 &&
        (!presentation.poison || valid_enemy_poison_effect(*presentation.poison)) &&
        presentation.max_draw_distance >= 0.0f && valid_scalar(presentation.max_draw_distance, MaxEnemyDrawDistance) &&
        audio(presentation.sound_bank) && std::all_of(presentation.impacts.begin(), presentation.impacts.end(), audio) &&
        (presentation.blood.empty() || stock_enemy_cosmetic_path(presentation.blood, EnemyParticleRoot)) &&
        (presentation.death.empty() ? presentation.death_position == 0.0f :
            stock_enemy_animation(mesh, presentation.death) && presentation.death_position >= 0.0f &&
            valid_scalar(presentation.death_position, 600.0f));
}

/// Match the equipped weapon family without trusting an item ID supplied by a peer.
bool stock_ranged_weapon(const HeldItemAppearance* item, bool bow) {
    if (!item) return false;
    constexpr std::string_view Root = "/Game/MadeInAbyss/Items/";
    const std::string_view path = item->mesh;
    if (path.substr(0, Root.size()) != Root) return false;
    const auto folder_end = path.find('/', Root.size());
    if (folder_end == path.npos) return false;
    const auto folder = path.substr(Root.size(), folder_end - Root.size());
    constexpr std::array<std::string_view, 9> Guns{"3021Handgun", "3022Handgun", "3023Handgun", "4382Handgun",
        "4383Handgun", "4384Handgun", "4804Handgun", "4805Handgun", "4382Rifle"};
    constexpr std::array<std::string_view, 7> Bows{"3024Bow", "3025Bow", "3026Bow", "4389Bow", "4390Bow", "4391Bow", "4806Bow"};
    if (bow ? std::find(Bows.begin(), Bows.end(), folder) == Bows.end()
            : std::find(Guns.begin(), Guns.end(), folder) == Guns.end()) return false;
    if (!item->skeletal && folder != "4382Rifle") return false;
    const auto asset = path.substr(folder_end + 1);
    const auto dot = asset.find('.');
    const std::string_view prefix = item->skeletal ? "SK_" : "S_";
    return dot != asset.npos && asset.substr(0, dot) == asset.substr(dot + 1) &&
           asset.substr(0, prefix.size()) == prefix && asset.substr(prefix.size(), dot - prefix.size()) == folder;
}

bool can_shoot_carrier(const HeldItemAppearance* item) {
    return stock_ranged_weapon(item, false) || stock_ranged_weapon(item, true);
}

/// The same enemy ID can appear in another assignment, so releases also match the exact live grab.
bool has_bird_carry(const EnemyView& view, const BirdShot& shot) {
    return shot.enemy && shot.carry.serial && shot.carry.victim && std::any_of(view.enemies.begin(), view.enemies.end(),
        [&](const EnemyVisual& row) { return row.id == shot.enemy && row.mesh == StockCorpseWeeperMesh &&
            row.health.current > 0 && row.carry == shot.carry; });
}

/// Compare playback controls independently of the continuously changing sequence position.
bool same_action_playback(const std::shared_ptr<const ActionAnimation>& first,
                          const std::shared_ptr<const ActionAnimation>& second) {
    return first == second || (first && second && first->asset == second->asset &&
           first->instance == second->instance && first->play_rate == second->play_rate &&
           first->clip_start == second->clip_start && first->clip_end == second->clip_end &&
           first->blend_out == second->blend_out && first->looping == second->looping);
}

/// Resolves a held stock melee item by its exact authored mesh identity.
unsigned stock_melee_item_id(const HeldItemAppearance* item) {
    if (!item || item->skeletal) return 0;
    constexpr std::string_view Items = "/Game/MadeInAbyss/Items/";
    std::string_view asset = item->mesh;
    if (asset.substr(0, Items.size()) != Items) return 0;
    asset.remove_prefix(Items.size());
    const auto slash = asset.find('/');
    if (slash == std::string_view::npos || slash <= 4) return 0;
    const auto folder = asset.substr(0, slash);
    unsigned item_id = 0;
    for (const char digit : folder.substr(0, 4)) {
        if (digit < '0' || digit > '9') return 0;
        item_id = item_id * 10 + static_cast<unsigned>(digit - '0');
    }
    const bool pickax = item_id < 4403;
    const auto object = asset.substr(slash + 1);
    const auto separator = object.find('.');
    if (item_id < 4396 || item_id > 4409 || folder.substr(4) != (pickax ? "Pickel" : "Machete") ||
        object.substr(0, 2) != "S_" || separator != folder.size() + 2 ||
        object.substr(2, folder.size()) != folder || object.substr(0, separator) != object.substr(separator + 1)) {
        return 0;
    }
    return item_id;
}

/// The two player release cues with QTE in their names require a real
/// enemy weapon sample. They never authorize player-versus-player damage.
bool charged_melee_clip(std::string_view path, bool pickax) {
    constexpr std::string_view pick = "/Game/MadeInAbyss/Characters/Seeker/Animations/Pickel/A_Seeker_C_Pickel_ChargeAttack_";
    constexpr std::string_view blade = "/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_C_Machete_Charge_Atk";
    const auto prefix = pickax ? pick : blade;
    if (path.substr(0, prefix.size()) != prefix) return false;
    const auto suffix = path.substr(prefix.size());
    if (pickax && (suffix == "Swing_Bkpk" || suffix == "1_Move" || suffix == "2_Move" || suffix == "3_Move")) return true;
    if (!pickax && (suffix == "_Swing_Bkpk" || suffix == "_Swing" || suffix == "_Move" || suffix == "4_Move")) return true;
    return suffix.size() == 7 && suffix.front() >= (pickax ? '1' : '2') && suffix.front() <= '7' &&
           suffix.substr(1) == "_Swing";
}

/// Validates a stock Pickel or Machete swing against the authored held mesh and base offense.
float stock_melee_damage(const ActionAnimation* action, const HeldItemAppearance* item, bool pvp = false,
                         bool traversal = false, const EnemyHit* hit = nullptr) {
    if (!action || action->looping || action->play_rate <= 0.0f) return 0.0f;
    const auto item_id = stock_melee_item_id(item);
    if (!item_id) return 0.0f;
    const bool pickax = item_id < 4403;
    /// Effective retail DT_ItemInfomation, Item_4396 through Item_4409.
    constexpr std::array<float, 14> BaseOffense{
        30, 30, 80, 80, 140, 220, 330, // Pickel
        25, 25, 65, 65, 115, 175, 265  // Machete
    };
    const std::string_view path = action->asset;
    const std::string_view prefix = pickax ?
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Pickel/A_Seeker_C_Pickel_Attack_" :
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_C_Machete_Atk";
    const auto dot = path.find('.');
    const auto name = path.rfind('/') + 1;
    if (dot == path.npos || dot <= name || path.substr(name, dot - name) != path.substr(dot + 1)) return 0.0f;
    if (hit && (hit->weapon_group > 1 || (!pickax && hit->has_section()) ||
                !(melee_group_mask(path) & (1u << hit->weapon_group)))) return 0.f;
    if (path.substr(0,dot)==(pickax ? PickChargeRelease : BladeChargeRelease))
        return !pvp && hit && hit->sample && !traversal ? BaseOffense[item_id - 4396] : 0.f;
    if ((pvp || (hit && hit->sample)) && charged_melee_clip(path.substr(0, dot), pickax)) return BaseOffense[item_id - 4396];
    if (!pvp && traversal && traversal_melee_clip(path, pickax)) return BaseOffense[item_id - 4396];
    if (path.substr(0, prefix.size()) != prefix || dot <= prefix.size()) return 0.0f;
    const auto suffix = path.substr(prefix.size(), dot - prefix.size());
    const char combo = suffix.front();
    const auto stage = suffix.substr(1);
    if (combo < '1' || combo > (pickax ? '4' : '6') ||
        (stage != "_Swing" && stage != "_Move" && !(stage == "_Bkpk" && combo <= (pickax ? '3' : '4')))) {
        return 0.0f;
    }
    return BaseOffense[item_id - 4396];
}

/// Accepts a held stock Pickel or a selected backpack Pickel when the game hides its mesh.
bool loot_tool_ready(LootKind kind, const HeldItemAppearance* item, const PlayerStockCheckpoint* stock) {
    if (kind != LootKind::ore) return true;
    if (item) return mining_pick(stock_melee_item_id(item));
    if (!stock || !mining_pick(stock->selected_item)) return false;
    const auto& backpack = stock->bags[0];
    return backpack.size() <= MaxSavedItemsPerBag && std::any_of(backpack.begin(), backpack.end(),
        [id = stock->selected_item](const PlayerSavedItem& entry) { return entry.id == id && entry.count > 0; });
}

/// Coarse host-side admission before the native visibility and contact check.
bool in_melee_reach(const Pose& attacker, const Pose& target, float max_distance) {
    constexpr float DegreesToRadians = 0.01745329252f;
    const auto dx = target.x - attacker.x;
    const auto dy = target.y - attacker.y;
    const auto distance = std::hypot(dx, dy);
    if (std::hypot(distance, target.z - attacker.z) > max_distance) return false;
    const auto yaw = std::remainder(attacker.yaw, 360.0f) * DegreesToRadians;
    return distance < 20.0f || std::cos(yaw) * dx + std::sin(yaw) * dy >= -0.5f * distance; // Wide stock side swings.
}

/// Empty names attach at the component origin rather than at a named socket.
bool valid_effect_socket(const std::string& socket) {
    return socket.size() <= MaxSocketName &&
           socket.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") ==
               std::string::npos;
}

/// Only canonical stock particle template paths and bounded attachment data can be represented.
bool valid_effect(const CharacterEffect& effect) {
    const std::string_view path = effect.asset; // Fully qualified object path from the local bridge.
    const auto slash = path.rfind('/'); // Starts the package's leaf name.
    const auto dot = path.find('.'); // Separates the package and object names.
    return effect.instance && valid_stock_path(path) && path.compare(0, EffectRoot.size(), EffectRoot) == 0 &&
           path.find("//") == std::string_view::npos && dot > slash + 1 &&
           path.substr(slash + 1, dot - slash - 1) == path.substr(dot + 1) &&
           (effect.anchor == EffectAnchor::body || effect.anchor == EffectAnchor::held_item) &&
           (valid_effect_socket(effect.socket) || uses_stock_root_socket(effect) || uses_stock_curse_socket(effect) ||
            uses_stock_poison_socket(effect)) &&
           valid_effect_socket(effect.trail_start) &&
           valid_effect_socket(effect.trail_end) && effect.trail_start.empty() == effect.trail_end.empty() &&
           effect.trail_width_mode <= 2 && effect.trail_width >= 0 && effect.trail_width <= MaxTrailWidth &&
           std::all_of(effect.location.begin(), effect.location.end(), [](float n) { return valid_scalar(n, 1000); }) &&
           std::all_of(effect.rotation.begin(), effect.rotation.end(), [](float n) { return valid_scalar(n, 36000); }) &&
           std::all_of(effect.scale.begin(), effect.scale.end(), [](float n) { return n >= 0 && n <= 10; });
}

/// Each active component has a distinct instance within its character's current map.
bool valid_effects(const CharacterEffects& effects) {
    if (effects.active.size() > MaxEffects) {
        return false;
    }
    for (auto effect = effects.active.begin(); effect != effects.active.end(); ++effect) {
        if (!valid_effect(*effect) || std::any_of(effects.active.begin(), effect, [effect](const auto& prior) {
            return prior.instance == effect->instance;
        })) {
            return false;
        }
    }
    return true;
}

/// A new allocation with the same values does not need another update.
template <class T>
bool changed_detail(const std::shared_ptr<const T>& previous, const std::shared_ptr<const T>& next) {
    return previous != next && (!previous || !next || !(*previous == *next));
}

/// A verified native destination and campaign are required for a durable location.
bool valid_checkpoint(const PlayerCheckpoint& point) {
    return point.map && point.level && point.level <= 1000 &&
           (point.campaign == Campaign::hello || point.campaign == Campaign::deep) &&
           valid_scalar(point.pose.x, CoordinateLimit) && valid_scalar(point.pose.y, CoordinateLimit) &&
           valid_scalar(point.pose.z, CoordinateLimit) && valid_scalar(point.pose.yaw, YawLimit);
}

/// Arms a final-state message even when a moving actor stops just after joining.
bool has_velocity(const Pose& pose) {
    return pose.velocity.x != 0 || pose.velocity.y != 0 || pose.velocity.z != 0;
}

/// Appends an unsigned integer without relying on native layout or alignment.
template <class T>
void append(std::vector<std::uint8_t>& bytes, T value) {
    for (std::size_t index = 0; index < sizeof(value); ++index) {
        bytes.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
    }
}

/// Encodes one IEEE float independently of native struct layout.
void append_scalar(std::vector<std::uint8_t>& bytes, float value) {
    std::uint32_t raw{};
    std::memcpy(&raw, &value, sizeof(raw));
    append(bytes, raw);
}

/// Appends raw position, heading, and velocity as little-endian IEEE floats.
void append_pose(std::vector<std::uint8_t>& bytes, const Pose& pose) {
    for (const float value : {pose.x, pose.y, pose.z, pose.yaw,
                              pose.velocity.x, pose.velocity.y, pose.velocity.z}) {
        append_scalar(bytes, value);
    }
}

/// Keep the 28-byte player and companion pose. A heading in hundredths of a degree leaves two bytes for animation.
void append_player_pose(std::vector<std::uint8_t>& bytes, const Pose& pose) {
    for (const float axis : {pose.x, pose.y, pose.z, pose.velocity.x, pose.velocity.y, pose.velocity.z})
        append_scalar(bytes, axis);
    append(bytes, static_cast<std::uint16_t>(18000 + std::lround(std::remainder(pose.yaw, 360.0f) * 100)));
    append(bytes, static_cast<std::uint8_t>(std::lround(pose.stride.speed * 255)));
    append(bytes, static_cast<std::uint8_t>(std::lround(pose.stride.rate * 64)));
}

/// Validates the stock visual kind and the measured launch point without sanitizing invalid motion.
bool valid_projectile_spawn(const StockProjectileSpawn& spawn) {
    const auto& pose = spawn.pose;
    if (!spawn.id || !spawn.lifetime_ms || !valid_scalar(pose.x, CoordinateLimit) || !valid_scalar(pose.y, CoordinateLimit) ||
        !valid_scalar(pose.z, CoordinateLimit) || !valid_scalar(pose.yaw, YawLimit)) return false;
    if (!stock_projectile_arc(spawn.kind) && spawn.gravity_z != 0.f) return false;
    if (spawn.kind == StockProjectileKind::silkfang_strand) {
        return spawn.lifetime_ms <= MaxStockStrandLifetimeMs && valid_scalar(spawn.strand_pitch, 90.0f) &&
               pose.velocity.x == 0.0f && pose.velocity.y == 0.0f && pose.velocity.z == 0.0f;
    }
    const auto speed = std::hypot(pose.velocity.x, pose.velocity.y, pose.velocity.z);
    if (stock_projectile_arc(spawn.kind)) {
        const auto limit = spawn.kind == StockProjectileKind::inbyo_throw ? InbyoMaxSpeed : 1000.f;
        return spawn.lifetime_ms <= stock_flight_limit(spawn.kind) && spawn.gravity_z < 0.f &&
               valid_scalar(spawn.gravity_z, 10000.f) && speed > 0.f && speed <= limit + 0.01f;
    }
    if (spawn.kind == StockProjectileKind::light_eater_ring)
        return spawn.lifetime_ms == stock_flight_limit(spawn.kind) && speed == 0.f;
    if (spawn.kind == StockProjectileKind::light_eater_homing || spawn.kind == StockProjectileKind::light_eater_guidance)
        return spawn.lifetime_ms <= stock_flight_limit(spawn.kind) && speed > 0.f && speed <= 1200.01f;
    // Ice blocks stop at 2,000 cm. Quantizing the remaining flight to milliseconds can add up to 1 cm.
    if (spawn.kind == StockProjectileKind::croaker_bubble || spawn.kind == StockProjectileKind::tidal_ice)
        return spawn.lifetime_ms <= stock_flight_limit(spawn.kind) && speed > 0 && speed <= 1000.f &&
               (spawn.kind != StockProjectileKind::tidal_ice || speed * spawn.lifetime_ms <= 2001.f * 1000.f);
    const bool seed = spawn.kind == StockProjectileKind::vine_seed ||
                      spawn.kind == StockProjectileKind::akatsutsuso_seed ||
                      spawn.kind == StockProjectileKind::aotsutsuso_seed;
    return seed && spawn.lifetime_ms <= MaxStockProjectileLifetimeMs && speed <= MaxProjectileSpeed;
}

/// Identifies the two reliable host-only stock visual events.
bool projectile_packet(Kind kind) {
    return kind == Kind::projectile_spawn || kind == Kind::projectile_stop;
}

/// Appends the optional checkpoint trailer or a guest's vitals-only update.
void append_vitals(std::vector<std::uint8_t>& bytes, PlayerVitals vitals) {
    append_scalar(bytes, vitals.health);
    append_scalar(bytes, vitals.satiety);
    append_scalar(bytes, vitals.stamina);
}

/// Shares the same validated checkpoint format between admission and menu commands.
void append_checkpoint(std::vector<std::uint8_t>& bytes, PlayerCheckpoint checkpoint) {
    append(bytes, checkpoint.map);
    append(bytes, checkpoint.level);
    append(bytes, static_cast<std::uint8_t>(checkpoint.campaign));
    checkpoint.pose.velocity = {};
    append_pose(bytes, checkpoint.pose);
    auto details = encode_player_details(checkpoint);
    const bool vitals = checkpoint.vitals && valid_player_vitals(*checkpoint.vitals);
    if (!details.empty()) bytes.push_back(vitals ? 1 : 0);
    if (vitals) append_vitals(bytes, *checkpoint.vitals);
    bytes.insert(bytes.end(), details.begin(), details.end());
}

/// All strings use a bounded one-byte length followed by ASCII bytes.
void append_text(std::vector<std::uint8_t>& bytes, const std::string& text) {
    append(bytes, static_cast<std::uint8_t>(text.size()));
    bytes.insert(bytes.end(), text.begin(), text.end());
}

/// Assets are small, length-prefixed stock paths on the reliable channel.
void append_assets(std::vector<std::uint8_t>& bytes, const CharacterAppearance& assets) {
    for (const auto& path : assets.meshes) {
        append_text(bytes, path);
    }
    if (assets.colors) {
        const auto& c = *assets.colors;
        bytes.insert(bytes.end(), {c.skin, c.hair, c.left_eye, c.right_eye, c.inner});
    }
}

/// An absent item or action uses an empty payload, which reliably clears the old value.
void append_item(std::vector<std::uint8_t>& bytes, const std::shared_ptr<const HeldItemAppearance>& item) {
    if (!item) {
        return;
    }
    append_text(bytes, item->mesh);
    append_text(bytes, item->socket);
    append(bytes, static_cast<std::uint8_t>(item->skeletal));
    for (const auto* components : {&item->location, &item->rotation, &item->scale}) {
        for (const auto value : *components) {
            append_scalar(bytes, value);
        }
    }
    append_text(bytes, item->stance);
}

/// The animation phase is part of the action start, not the movement stream.
void append_action(std::vector<std::uint8_t>& bytes, const std::shared_ptr<const ActionAnimation>& action) {
    if (!action) {
        return;
    }
    append_text(bytes, action->asset);
    append(bytes, action->instance);
    append_scalar(bytes, action->position);
    append_scalar(bytes, action->play_rate);
    append_scalar(bytes, action->clip_start);
    append_scalar(bytes, action->clip_end);
    append_scalar(bytes, action->blend_out);
    append(bytes, static_cast<std::uint8_t>(action->looping));
}

/// Encodes the current cosmetic components without any animation or movement samples.
void append_effects(std::vector<std::uint8_t>& bytes, const std::shared_ptr<const CharacterEffects>& effects) {
    if (!effects) {
        return;
    }
    append(bytes, static_cast<std::uint8_t>(effects->active.size()));
    for (const auto& effect : effects->active) {
        append_text(bytes, effect.asset);
        append_text(bytes, effect.socket);
        append_text(bytes, effect.trail_start);
        append_text(bytes, effect.trail_end);
        append(bytes, effect.instance);
        append(bytes, static_cast<std::uint8_t>(effect.anchor));
        append(bytes, effect.trail_width_mode);
        append_scalar(bytes, effect.trail_width);
        for (const auto* components : {&effect.location, &effect.rotation, &effect.scale}) {
            for (const auto value : *components) {
                append_scalar(bytes, value);
            }
        }
    }
}

/// Opens a packet, with a generation prefix for a guest-owned enemy feed.
std::vector<std::uint8_t> packet(Kind kind, std::uint32_t generation = 0) {
    if (!generation) return {static_cast<std::uint8_t>(kind)};
    std::vector<std::uint8_t> bytes{static_cast<std::uint8_t>(Kind::owned_enemy)};
    append(bytes, generation);
    bytes.push_back(static_cast<std::uint8_t>(kind));
    return bytes;
}

/// Identifies the shared enemy roster, motion, and presentation codecs.
bool enemy_packet(Kind kind) {
    return kind == Kind::enemy_roster || kind == Kind::enemy_health || kind == Kind::enemy_motion || kind == Kind::enemy_action ||
           kind == Kind::enemy_presentation || kind == Kind::enemy_spawn_anchor;
}

/// A wolf phantom has a stock visual, but no independent spawner or lifetime across map ownership.
bool temporary_wolf(const EnemyVisual& enemy) {
    return enemy.mesh == enemy_materials::Mesh1270 && enemy.presentation &&
           (enemy.presentation->material_id == 1272 || enemy.presentation->material_id == 1273);
}

/// Restore source names are restricted to cooked map placements and enemy Blueprint classes.
bool valid_enemy_anchor(const EnemySpawnAnchor& anchor) {
    if (anchor.status_id < 0 || bool(anchor.raid_rider) != bool(anchor.raid_slot) || anchor.raid_slot > 3 ||
        (anchor.raid_rider && anchor.placement.find("SpawnRaid_Chou") == std::string::npos)) return false;
    constexpr std::string_view Allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_./:";
    constexpr std::string_view Level = ":PersistentLevel.";
    const auto placement = std::string_view(anchor.placement), type = std::string_view(anchor.enemy_class);
    const auto known_path = [&](std::string_view path) {
        return path.size() <= MaxAssetPath && path.find("..") == path.npos && path.find("//") == path.npos &&
               path.find_first_not_of(Allowed) == path.npos;
    };
    if (!known_path(placement) || !known_path(type)) return false;
    if (same_stock_name(type, "/Game/MadeInAbyss/Enemies/1270Wolf/AI/BP_1272Wolf.BP_1272Wolf_C") ||
        same_stock_name(type, "/Game/MadeInAbyss/Enemies/1270Wolf/AI/BP_1273Wolf.BP_1273Wolf_C")) return false;
    const auto level = placement.find(Level);
    if (level == placement.npos || !stock_enemy_cosmetic_path(placement.substr(0, level), "/Game/MadeInAbyss/Maps/") ||
        level + Level.size() == placement.size() ||
        placement.substr(level + Level.size()).find_first_of("./:") != placement.npos ||
        type.size() < 2 || type.substr(type.size() - 2) != "_C" ||
        !stock_enemy_cosmetic_path(type.substr(0, type.size() - 2), "/Game/MadeInAbyss/Enemies/"))
        return false;
    const auto pose = [](const Pose& p) {
        return valid_scalar(p.x, CoordinateLimit) && valid_scalar(p.y, CoordinateLimit) &&
               valid_scalar(p.z, CoordinateLimit) && valid_scalar(p.yaw, YawLimit) &&
               valid_scalar(p.velocity.x, VelocityLimit) && valid_scalar(p.velocity.y, VelocityLimit) &&
               valid_scalar(p.velocity.z, VelocityLimit);
    };
    return pose(anchor.actor_pose) && pose(anchor.mesh_pose);
}

/// Uses the enclosed enemy opcode when coalescing an owned map's queued packets.
Kind queued_kind(const std::vector<std::uint8_t>& bytes) {
    const auto kind = static_cast<Kind>(bytes.front());
    return kind == Kind::owned_enemy && bytes.size() > EnemyOwnerHeader ?
        static_cast<Kind>(bytes[EnemyOwnerHeader]) : kind;
}

/// Identifies messages scoped by the loot authority and the viewer's current map epoch.
bool loot_packet(Kind kind) {
    return kind == Kind::loot_roster || kind == Kind::loot_claim || kind == Kind::loot_grant ||
           kind == Kind::mining_complete || kind == Kind::route_snapshot || kind == Kind::route_request || kind == Kind::rope_grip;
}

bool map_request(Kind kind) {
    return kind == Kind::enemy_hit || kind == Kind::stock_spawn_request ||
           kind == Kind::loot_claim || kind == Kind::mining_complete || kind == Kind::route_request || kind == Kind::rope_grip;
}

bool map_result(Kind kind) {
    return kind == Kind::enemy_damage || kind == Kind::enemy_hit_confirmed || kind == Kind::enemy_sweep_miss ||
           kind == Kind::shared_hit_effect ||
           kind == Kind::silkfang_trap || projectile_packet(kind) || kind == Kind::loot_roster ||
           kind == Kind::loot_grant || kind == Kind::route_snapshot;
}

/// Apply the same per-viewer queue limits to direct and relayed events.
bool queued_event(const SessionPacket& packet, Kind kind, PeerId viewer = 0) {
    const auto& data = packet.bytes;
    if (data.front() != MapEventOpcode)
        return (!viewer || packet.peer == viewer) && data.front() == static_cast<std::uint8_t>(kind);
    if (data.size() <= MapEventHeader || data[MapEventHeader] != static_cast<std::uint8_t>(kind)) return false;
    if (!viewer) return true;
    PeerId recipient{};
    std::memcpy(&recipient, data.data() + MapEventHeader - sizeof(PeerId), sizeof(PeerId));
    return recipient == viewer;
}

/// Identifies stock companion state for one authenticated player's appearance.
constexpr std::array<Kind, static_cast<std::size_t>(CompanionDetail::count)> CompanionDetailKinds{
    Kind::companion_action, Kind::companion_effects, Kind::companion_held_item, Kind::companion_locomotion
};

/// Associates each cosmetic opcode with only its own per-slot revision channel.
std::optional<CompanionDetail> companion_detail_for(Kind kind) {
    const auto found = std::find(CompanionDetailKinds.begin(), CompanionDetailKinds.end(), kind);
    return found == CompanionDetailKinds.end() ? std::nullopt :
        std::optional(static_cast<CompanionDetail>(found - CompanionDetailKinds.begin()));
}

/// Identifies packets tied to a player's companion slots for travel and queue cleanup.
bool companion_packet(Kind kind) {
    return kind == Kind::companion_roster || kind == Kind::companion_motion || companion_detail_for(kind).has_value();
}

/// Recognizes reliable state that can be superseded before the message is sent.
bool replaceable_state_packet(const std::vector<std::uint8_t>& bytes) {
    const auto kind = queued_kind(bytes);
    return kind == Kind::effects || kind == Kind::health || kind == Kind::locomotion_animation ||
           kind == Kind::vitals || kind == Kind::companion_roster || kind == Kind::enemy_owner || enemy_packet(kind);
}

/// Reads little-endian packet fields with bounds checks before every field.
class Reader {
public:
    /// Borrows one message buffer for the lifetime of its decoding.
    Reader(const std::uint8_t* bytes, std::size_t size) : bytes_(bytes), size_(size) {}

    /// Reads the next unsigned field.
    template <class T>
    bool read(T& value) {
        if (size_ < sizeof(value)) {
            return false;
        }
        std::uint64_t result{};
        for (std::size_t index = 0; index < sizeof(value); ++index) {
            result |= static_cast<std::uint64_t>(bytes_[index]) << (index * 8);
        }
        bytes_ += sizeof(value);
        size_ -= sizeof(value);
        value = static_cast<T>(result);
        return true;
    }

    /// Reads a bounded movement sample.
    bool pose(Pose& value) {
        return scalar(value.x, CoordinateLimit) && scalar(value.y, CoordinateLimit) &&
               scalar(value.z, CoordinateLimit) && scalar(value.yaw, YawLimit) &&
               scalar(value.velocity.x, VelocityLimit) && scalar(value.velocity.y, VelocityLimit) &&
               scalar(value.velocity.z, VelocityLimit);
    }

    /// Decode player and companion movement. Stationary peers cannot keep running after a stop.
    bool player_pose(Pose& value) {
        std::uint16_t heading{}; // Centidegrees offset by 180 degrees.
        std::uint8_t speed{}, rate{}; // Blend axis and playback multiplier.
        if (!scalar(value.x, CoordinateLimit) || !scalar(value.y, CoordinateLimit) ||
            !scalar(value.z, CoordinateLimit) || !scalar(value.velocity.x, VelocityLimit) ||
            !scalar(value.velocity.y, VelocityLimit) || !scalar(value.velocity.z, VelocityLimit) ||
            !read(heading) || heading > 36000 || !read(speed) || !read(rate)) return false;
        value.yaw = (heading - 18000) / 100.0f;
        value.stride = has_velocity(value) ? Stride{speed / 255.0f, rate / 64.0f} : Stride{};
        return true;
    }

    /// Rejects trailing data after a packet is decoded.
    bool empty() const { return size_ == 0; }

    /// The checkpoint codec validates the entire unread section before committing it.
    std::size_t remaining() const { return size_; }
    const std::uint8_t* current() const { return bytes_; }

    /// Copies one bounded string before the caller validates its semantic type.
    bool text(std::string& path, std::size_t maximum = MaxAssetPath) {
        std::uint8_t length{};
        if (!read(length) || length > maximum || length > size_) {
            return false;
        }
        path.assign(reinterpret_cast<const char*>(bytes_), length);
        bytes_ += length;
        size_ -= length;
        return true;
    }

    /// Reads a raw IEEE float and rejects invalid or out-of-range input.
    bool scalar(float& value, float limit) {
        std::uint32_t raw{};
        if (!read(raw)) {
            return false;
        }
        std::memcpy(&value, &raw, sizeof(value));
        return valid_scalar(value, limit);
    }

private:
    /// Cursor and count of the unread portion of the packet.
    const std::uint8_t* bytes_;
    std::size_t size_;
};

/// Only companion events append a slot pair and one lifetime per occupied slot.
void append_pvp_party(std::vector<std::uint8_t>& bytes, const PvpContact& hit) {
    static_assert(MaxStockCompanions < 16, "Each stock Party slot fits one nibble");
    if (!hit.target_slot && !hit.source_slot) return;
    append(bytes, static_cast<std::uint8_t>(hit.target_slot | (hit.source_slot << 4)));
    if (hit.target_slot) append(bytes, hit.target_instance);
    if (hit.source_slot) append(bytes, hit.source_instance);
}

/// Guests can report hitting a supporter but never originate attacks from one.
bool read_pvp_party(Reader& reader, Kind kind, PvpContact& hit) {
    if (kind == Kind::pvp_contact || kind == Kind::pvp_damage) return reader.empty();
    std::uint8_t slots{}; // Low nibble is the defender, high nibble the attacker.
    if (!reader.read(slots) || !slots) return false;
    hit.target_slot = slots & 15;
    hit.source_slot = slots >> 4;
    return hit.target_slot <= MaxStockCompanions && hit.source_slot <= MaxStockCompanions &&
           (!hit.target_slot || (reader.read(hit.target_instance) && hit.target_instance)) &&
           (!hit.source_slot || (kind == Kind::pvp_party_damage && reader.read(hit.source_instance) && hit.source_instance)) &&
           reader.empty();
}

/// A stock supporter's capsule disappears on death or while stock collision is disabled.
bool pvp_participant(const CompanionRoster& party, std::uint8_t slot, std::uint32_t instance) {
    if (!slot) return !instance;
    if (slot > party.size() || !instance) return false;
    const auto& member = party[slot - 1];
    return member.stock_id && member.instance == instance && member.capsule && valid_companion_capsule(*member.capsule);
}

/// Test reach against the actual victim's capsule center rather than their party leader.
bool pvp_reach(const Pose& origin, const Pose& owner, const CompanionRoster& party, const PvpContact& hit) {
    if (!pvp_participant(party, hit.target_slot, hit.target_instance)) return false;
    if (!hit.target_slot) return in_melee_reach(origin, owner, PvpReach);
    const auto& member = party[hit.target_slot - 1];
    const auto& offset = member.capsule->offset;
    const auto angle = member.pose.yaw * 0.01745329252f;
    const Pose center{member.pose.x + offset[0] * std::cos(angle) - offset[1] * std::sin(angle),
                      member.pose.y + offset[0] * std::sin(angle) + offset[1] * std::cos(angle),
                      member.pose.z + offset[2]};
    return in_melee_reach(origin, center, PvpReach);
}

/// A companion adds its instance only to an active, reliable grab or release.
void append_captive(std::vector<std::uint8_t>& bytes, const BirdCarry& carry) {
    append(bytes, carry.victim);
    append(bytes, static_cast<std::uint8_t>(carry.companion_slot | (carry.death_serial ? 0x80 : 0)));
    if (carry.companion_slot) append(bytes, carry.companion_instance);
    if (carry.death_serial) append(bytes, carry.death_serial);
}

/// Checks the target shape before it is resolved against its owner's published party.
bool read_captive(Reader& reader, BirdCarry& carry) {
    std::uint8_t slot{};
    if (!reader.read(carry.victim) || !carry.victim || !reader.read(slot)) return false;
    carry.companion_slot = slot & 0x7f;
    return carry.companion_slot <= MaxStockCompanions &&
           (!carry.companion_slot || (reader.read(carry.companion_instance) && carry.companion_instance)) &&
           (!(slot & 0x80) || (reader.read(carry.death_serial) && carry.death_serial));
}

/// A companion identity belongs to a particular occupied slot of one player's party.
bool has_captive(const CompanionRoster& companions, const BirdCarry& carry) {
    if (!carry.companion_slot) return carry.companion_instance == 0;
    if (carry.companion_slot > companions.size() || !carry.companion_instance) return false;
    const auto& seat = companions[carry.companion_slot - 1];
    return seat.stock_id && seat.instance == carry.companion_instance;
}

bool same_body(const BirdBody& body, const BirdCarry& grip) {
    return body.owner == grip.victim && body.death_serial == grip.death_serial &&
           body.companion_slot == grip.companion_slot && body.companion_instance == grip.companion_instance;
}

/// Only one bird on a map may be carrying a corpse at a time.
const EnemyVisual* corpse_carrier(const EnemyView& view) {
    const auto row = std::find_if(view.enemies.begin(), view.enemies.end(), [](const EnemyVisual& enemy) {
        return enemy.carry.death_serial != 0;
    });
    return row == view.enemies.end() ? nullptr : &*row;
}

/// Reads the two signed degrees only when the known roster mesh uses them.
bool read_vine_aim(Reader& reader, std::string_view mesh, std::array<std::int8_t, 2>& aim) {
    return !stock_vine_stopper_mesh(mesh) ||
           (reader.read(aim[0]) && reader.read(aim[1]) && valid_vine_aim(aim));
}

/// Verifies the two health values within a packet or one roster row.
bool read_health_values(Reader& reader, PlayerHealth& health) {
    return reader.scalar(health.current, HealthLimit) && reader.scalar(health.maximum, HealthLimit) &&
           valid_health(health);
}

/// Decodes a complete player display sample before changing the roster.
bool read_health(Reader& reader, PlayerHealth& health) {
    return read_health_values(reader, health) && reader.empty();
}

/// Decodes exactly three valid native stats before replacing a checkpoint's sample.
bool read_vital_fields(Reader& reader, PlayerVitals& vitals) {
    return reader.scalar(vitals.health, PlayerVitalsLimit) && reader.scalar(vitals.satiety, PlayerVitalsLimit) &&
           reader.scalar(vitals.stamina, PlayerVitalsLimit) && valid_player_vitals(vitals);
}

bool read_vitals(Reader& reader, PlayerVitals& vitals) {
    return read_vital_fields(reader, vitals) && reader.empty();
}

/// Reads a full checkpoint and rejects partial trailers and unsupported destinations.
std::optional<PlayerCheckpoint> read_checkpoint(Reader& reader) {
    PlayerCheckpoint checkpoint{};
    std::uint8_t campaign{};
    if (!reader.read(checkpoint.map) || !reader.read(checkpoint.level) || !reader.read(campaign) ||
        !reader.pose(checkpoint.pose)) return std::nullopt;
    checkpoint.campaign = static_cast<Campaign>(campaign);
    if (!valid_checkpoint(checkpoint)) return std::nullopt;
    checkpoint.pose.velocity = {};
    if (reader.empty()) return checkpoint;
    const bool legacy_vitals = reader.remaining() == 3 * sizeof(float);
    std::uint8_t has_vitals{1};
    if (!legacy_vitals && (!reader.read(has_vitals) || has_vitals > 1)) return std::nullopt;
    if (has_vitals) {
        PlayerVitals vitals{};
        if (!read_vital_fields(reader, vitals)) return std::nullopt;
        checkpoint.vitals = vitals;
    }
    if (!legacy_vitals && !decode_player_details(reader.current(), reader.remaining(), checkpoint)) return std::nullopt;
    return checkpoint;
}

/// Rejects incomplete outfits and messages with extra data.
std::shared_ptr<const CharacterAppearance> read_assets(Reader& reader) {
    auto assets = std::make_shared<CharacterAppearance>();
    for (auto& path : assets->meshes) {
        if (!reader.text(path) || !valid_asset(path)) {
            return {};
        }
    }
    // This description is the final field in the reliable outfit, companion and body messages.
    if (!reader.empty()) {
        auto& c = assets->colors.emplace();
        if (!reader.read(c.skin) || !reader.read(c.hair) || !reader.read(c.left_eye) ||
            !reader.read(c.right_eye) || !reader.read(c.inner) || !c.valid()) return {};
    }
    return reader.empty() && !assets->meshes[0].empty() ? assets : nullptr;
}

/// Keep a companion's optional static prop bound to a checked mount on its current skeletal item.
bool valid_attachment(const std::shared_ptr<const HeldItemAppearance>& parent, const HeldItemAppearance& item) {
    return parent && parent->skeletal && !item.skeletal && item.socket == "MuzzleSocket" &&
           item.stance.empty() && valid_item(item);
}

/// Items and effects encode location, rotation and scale in the same order.
template <typename T>
bool read_transform(Reader& reader, T& target) {
    for (auto* components : {&target.location, &target.rotation, &target.scale}) {
        for (auto& value : *components) {
            if (!reader.scalar(value, 36000)) {
                return false;
            }
        }
    }
    return true;
}

/// Reads item state atomically so a malformed message cannot clear existing equipment.
bool read_item(Reader& reader, std::shared_ptr<const HeldItemAppearance>& output, bool allow_child = false) {
    if (reader.empty()) {
        const bool changed = static_cast<bool>(output);
        output.reset();
        return changed;
    }
    auto item = std::make_shared<HeldItemAppearance>();
    std::uint8_t skeletal{};
    if (!reader.text(item->mesh) || !reader.text(item->socket, MaxSocketName) || !reader.read(skeletal) || skeletal > 1) {
        return false;
    }
    if (!read_transform(reader, *item)) return false;
    item->skeletal = skeletal != 0;
    if (!reader.text(item->stance, MaxHeldStanceLength) || (!allow_child && !reader.empty()) ||
        !valid_item(*item) || (output && *output == *item)) {
        return false;
    }
    output = std::move(item);
    return true;
}

// Remember only the weapon family while a just-spawned projectile finishes setup.
// Empty hands stay empty for gameplay. Duplicate clears cannot extend this interval.
void change_weapon_visual(auto& presence, std::shared_ptr<const HeldItemAppearance> next, std::uint64_t now) {
    auto& flights = presence.flights;
    flights.unequipped_until = 0;
    if (!next) {
        flights.was_bow = stock_ranged_weapon(presence.held_item.get(), true);
        if (flights.was_bow || stock_ranged_weapon(presence.held_item.get(), false))
            flights.unequipped_until = now + 180; // Same limit as deferred flight sampling.
    }
    presence.held_item = std::move(next);
}

bool read_weapon_visual(Reader& reader, auto& presence, std::uint64_t now) {
    auto next = presence.held_item;
    if (!read_item(reader, next)) return false;
    change_weapon_visual(presence, std::move(next), now);
    return true;
}

/// Reads one complete action state, including an explicit clear.
bool read_action(Reader& reader, std::shared_ptr<const ActionAnimation>& output, std::string_view enemy_mesh = {}) {
    if (reader.empty()) {
        const bool changed = static_cast<bool>(output);
        output.reset();
        return changed;
    }
    auto action = std::make_shared<ActionAnimation>();
    std::uint8_t looping{};
    if (!reader.text(action->asset) || !reader.read(action->instance) ||
        !reader.scalar(action->position, 600) || !reader.scalar(action->play_rate, 16) ||
        !reader.scalar(action->clip_start, 600) || !reader.scalar(action->clip_end, 600) ||
        !reader.scalar(action->blend_out, 0.5f) ||
        !reader.read(looping) || looping > 1 || !reader.empty()) {
        return false;
    }
    action->looping = looping != 0;
    if (!valid_action(*action, enemy_mesh)) return false;
    if (output && *output == *action) {
        return false;
    }
    output = std::move(action);
    return true;
}

// The optional marker follows the loop. A zero-length loop can still carry
// a traversal state while a mantle or rope montage owns the player's animation.
constexpr std::uint8_t MiddleWaistCrawl = 1, RaidTraversal = 4;

bool read_locomotion_animation(Reader& reader, auto& presence) {
    std::string path;
    std::uint8_t marker{};
    if (!reader.empty()) {
        if (!reader.text(path) || (!path.empty() && !valid_player_loop(path))) return false;
        if (!reader.empty() && (!reader.read(marker) || !reader.empty() ||
            (marker != RaidTraversal && (marker != MiddleWaistCrawl || !stock_crawl_loop(path))))) return false;
        if (path.empty() && marker != RaidTraversal) return false;
    }
    const bool low = marker == MiddleWaistCrawl;
    const bool traversal = marker == RaidTraversal;
    auto& output = presence.locomotion_animation;
    if ((output ? *output == path : path.empty()) &&
        presence.crawl_at_middle_waist == low && presence.raid_traversal == traversal) return false;
    output = path.empty() ? nullptr : std::make_shared<const std::string>(std::move(path));
    presence.crawl_at_middle_waist = low;
    presence.raid_traversal = traversal;
    return true;
}

/// Builds the full next cosmetic state before replacing the validated current state.
bool read_effects(Reader& reader, std::shared_ptr<const CharacterEffects>& output) {
    if (reader.empty()) {
        const bool changed = static_cast<bool>(output); // An empty payload is a clear.
        output.reset();
        return changed;
    }
    std::uint8_t count{}; // A nonempty message always carries at least one component.
    if (!reader.read(count) || !count || count > MaxEffects) {
        return false;
    }
    auto effects = std::make_shared<CharacterEffects>();
    effects->active.resize(count);
    for (auto& effect : effects->active) {
        std::uint8_t anchor{}; // The only supported targets are stock visuals on the replica.
        if (!reader.text(effect.asset) || !reader.text(effect.socket, MaxSocketName) ||
            !reader.text(effect.trail_start, MaxSocketName) || !reader.text(effect.trail_end, MaxSocketName) ||
            !reader.read(effect.instance) || !reader.read(anchor) || !reader.read(effect.trail_width_mode) ||
            !reader.scalar(effect.trail_width, MaxTrailWidth)) {
            return false;
        }
        effect.anchor = static_cast<EffectAnchor>(anchor);
        if (!read_transform(reader, effect)) return false;
    }
    if (!reader.empty() || !valid_effects(*effects) || (output && *output == *effects)) {
        return false;
    }
    output = std::move(effects);
    return true;
}

/// Compares a wrapping motion sequence within one map generation.
bool newer(std::uint16_t incoming, std::uint16_t last) {
    const auto difference = static_cast<std::uint16_t>(incoming - last);
    return difference != 0 && difference < 0x8000u;
}

/// Orders nonzero map and appearance generations across wraparound.
bool newer_epoch(std::uint32_t incoming, std::uint32_t last) {
    const auto difference = incoming - last;
    return incoming && (!last || (difference != 0 && difference < 0x80000000u));
}

/// Advances a generation while reserving zero for an uninitialized state.
std::uint32_t advance(std::uint32_t& generation) {
    ++generation;
    if (!generation) {
        ++generation;
    }
    return generation;
}

/// Supports the exact stock asset roots and requires a real character body.
bool valid_companion_assets(const std::shared_ptr<const CharacterAppearance>& assets) {
    constexpr std::string_view Characters = "/Game/MadeInAbyss/Characters/";
    return assets && !assets->colors && std::string_view(assets->meshes[0]).substr(0, Characters.size()) == Characters &&
           std::all_of(assets->meshes.begin(), assets->meshes.end(), valid_asset);
}

/// Produces the canonical bitmask ordered by native Party slot.
std::uint8_t companion_mask(const CompanionRoster& companions) {
    std::uint8_t mask{};
    for (std::size_t slot = 0; slot < companions.size(); ++slot) {
        if (companions[slot].stock_id) mask |= static_cast<std::uint8_t>(1u << slot);
    }
    return mask;
}

/// Decodes a whole reliable description or vacant slot before replacing its previous occupant.
bool read_companion_slot(Reader& reader, CompanionRoster& companions,
                         std::array<std::uint32_t, MaxStockCompanions>& revisions, std::uint8_t& slot) {
    std::uint32_t revision{};
    CompanionSample sample;
    if (!reader.read(slot) || slot >= companions.size() || !reader.read(revision) ||
        !newer_epoch(revision, revisions[slot]) || !reader.read(sample.stock_id)) return false;
    if (sample.stock_id) {
        std::uint8_t collision{};
        if (!stock_companion_id(sample.stock_id) || !reader.read(sample.instance) || !sample.instance ||
            !reader.read(sample.sequence) || !reader.player_pose(sample.pose) || !reader.read(collision) || collision > 1) return false;
        if (collision) {
            auto& capsule = sample.capsule.emplace();
            if (!reader.scalar(capsule.radius, 100.0f) || !reader.scalar(capsule.half_height, 200.0f)) return false;
            for (auto& axis : capsule.offset) if (!reader.scalar(axis, 200.0f)) return false;
            if (!valid_companion_capsule(capsule)) return false;
        }
        sample.assets = read_assets(reader);
        if (!valid_companion_assets(sample.assets)) return false;
    }
    if (!reader.empty()) return false;
    companions[slot] = std::move(sample);
    revisions[slot] = revision;
    return true;
}

/// Applies only complete, newer details for the exact occupant baseline.
bool read_companion_detail(Reader& reader, CompanionDetail detail, CompanionRoster& companions,
                           const std::array<std::uint32_t, MaxStockCompanions>& revisions,
                           CompanionDetailRevisions& details, std::uint8_t& slot) {
    std::uint32_t baseline{}, revision{};
    const auto channel = static_cast<std::size_t>(detail);
    if (!reader.read(slot) || slot >= companions.size() || !companions[slot].stock_id ||
        !reader.read(baseline) || baseline != revisions[slot] ||
        !reader.read(revision) || !newer_epoch(revision, details[slot][channel])) return false;
    auto& sample = companions[slot];
    if (detail == CompanionDetail::action) {
        std::shared_ptr<const ActionAnimation> next;
        if (!reader.empty() && (!read_action(reader, next) || !valid_locomotion_animation(next->asset))) return false;
        sample.action_animation = std::move(next);
    } else if (detail == CompanionDetail::effects) {
        std::shared_ptr<const CharacterEffects> next;
        if (!reader.empty() && !read_effects(reader, next)) return false;
        sample.effects = std::move(next);
    } else if (detail == CompanionDetail::locomotion) {
        std::string key;
        if (!reader.empty() && (!reader.text(key, MaxCompanionLocomotion) || !reader.empty() ||
                                !valid_companion_locomotion(key))) return false;
        sample.locomotion = key.empty() ? nullptr : std::make_shared<const std::string>(std::move(key));
    } else {
        std::shared_ptr<const HeldItemAppearance> next, child;
        if (!reader.empty() && !read_item(reader, next, true)) return false;
        if (!reader.empty() && (!read_item(reader, child) || !child || !valid_attachment(next, *child))) return false;
        sample.held_item = std::move(next);
        sample.attachment = std::move(child);
    }
    details[slot][channel] = revision;
    return true;
}

/// Validates the whole batch before applying its newer rows. Other slots may have advanced independently.
std::uint8_t read_companion_motion(Reader& reader, CompanionRoster& companions,
                                   const std::array<std::uint32_t, MaxStockCompanions>& revisions) {
    std::uint8_t mask{};
    constexpr unsigned valid_slots = (1u << MaxStockCompanions) - 1;
    if (!reader.read(mask) || !mask || (mask & ~valid_slots)) return 0;
    std::array<Pose, MaxStockCompanions> poses{};
    std::array<std::uint16_t, MaxStockCompanions> sequences{};
    std::uint8_t accepted{};
    for (std::size_t slot = 0; slot < companions.size(); ++slot) {
        if (!(mask & (1u << slot))) continue;
        std::uint32_t revision{};
        if (!reader.read(revision) || !revision || !reader.read(sequences[slot]) || !reader.player_pose(poses[slot])) return 0;
        if (companions[slot].stock_id && revision == revisions[slot] && newer(sequences[slot], companions[slot].sequence))
            accepted |= static_cast<std::uint8_t>(1u << slot);
    }
    if (!reader.empty()) return 0;
    for (std::size_t slot = 0; slot < companions.size(); ++slot) {
        if (!(accepted & (1u << slot))) continue;
        companions[slot].pose = poses[slot];
        companions[slot].sequence = sequences[slot];
    }
    return accepted;
}

} // namespace

#include "mod_channel_session.inc"
#include "stamp_session.inc"

namespace {
std::vector<std::uint8_t> chat_packet(std::uint32_t serial, std::wstring_view text, PeerId sender = 0) {
    auto bytes = packet(sender ? Kind::chat_message : Kind::chat_request);
    bytes.reserve(14 + text.size() * 2);
    append(bytes, serial);
    if (sender) append(bytes, sender);
    append(bytes, static_cast<std::uint8_t>(text.size()));
    for (wchar_t c : text) append(bytes, static_cast<std::uint16_t>(c));
    return bytes;
}
} // namespace

bool Session::send_chat(std::wstring_view text) {
    if (overflowed_ || now_ms_ < next_chat_ || !valid_chat_text(text)) return false;
    if (role_ == SessionRole::host) {
        if (!relay_chat(local_id_, text)) return false;
    } else if (role_ != SessionRole::guest || !host_peer_ || !admitted_ ||
               outbox_.size() >= GuestOutboxLimit / 2 ||
               !enqueue(host_peer_, true, chat_packet(advance(chat_serial_), text))) return false;
    next_chat_ = now_ms_ + 600;
    return true;
}

bool Session::relay_chat(PeerId sender, std::wstring_view text) {
    // Leave room for reliable world and checkpoint traffic even if all 16 players type at once.
    if (overflowed_ || chat_.size() >= 2 * MaxPlayers || outbox_.size() >= HostOutboxLimit / 2) return false;
    const auto bytes = chat_packet(advance(chat_serial_), text, sender);
    for (const auto& guest : guests_) enqueue(guest.first, true, bytes);
    chat_.push_back({sender, std::wstring(text)});
    return true;
}

void Session::receive_chat(PeerId peer, const std::uint8_t* bytes, std::size_t size) {
    const bool hosting = role_ == SessionRole::host;
    auto guest = guests_.find(peer);
    const auto kind = static_cast<Kind>(bytes[0]);
    if (hosting) {
        if (kind != Kind::chat_request || guest == guests_.end() || now_ms_ < guest->second.next_chat) return;
    } else if (role_ != SessionRole::guest || kind != Kind::chat_message || peer != host_peer_ ||
               !received_join_ || chat_.size() >= 2 * MaxPlayers) return;
    Reader reader(bytes + 1, size - 1);
    auto& last = hosting ? guest->second.last_chat : received_chat_;
    PeerId sender = peer;
    std::uint32_t serial{};
    std::uint8_t units{};
    if (!reader.read(serial) || !newer_epoch(serial, last) ||
        (!hosting && (!reader.read(sender) || !sender)) || !reader.read(units) ||
        !units || units > MaxChatUnits || reader.remaining() != 2u * units) return;
    std::wstring text(units, L'\0');
    for (auto& c : text) {
        std::uint16_t unit{};
        if (!reader.read(unit)) return;
        c = static_cast<wchar_t>(unit);
    }
    if (!valid_chat_text(text)) return;
    last = serial;
    if (hosting) {
        guest->second.next_chat = now_ms_ + 350;
        relay_chat(peer, text);
    } else chat_.push_back({sender, std::move(text)});
}

void Session::reset(SessionRole role, PeerId local_id) {
    *this = Session{};
    role_ = local_id ? role : SessionRole::idle;
    local_id_ = local_id;
}

void Session::on_peer_joined(PeerId peer, std::optional<PlayerCheckpoint> checkpoint) {
    if (!peer || peer == local_id_) {
        return;
    }
    if (role_ == SessionRole::host && guests_.size() < MaxGuests) {
        const auto [guest, inserted] = guests_.try_emplace(peer);
        if (!inserted) {
            return;
        }
        auto bytes = packet(Kind::join);
        if (checkpoint && valid_checkpoint(*checkpoint)) {
            append_checkpoint(bytes, *checkpoint);
            reconcile_awards(peer, checkpoint->campaign, checkpoint->stock);
            guest->second.checkpoint_state = CheckpointState::admitting;
            if (checkpoint->vitals && valid_player_vitals(*checkpoint->vitals)) {
                guest->second.vitals = checkpoint->vitals;
            }
        }
        enqueue(peer, true, std::move(bytes));
        if (pvp_revision_) send_pvp_rule(peer);
        if (body_rule_revision_) send_body_rule(peer);
        if (festive_hats_) send_festive_rule(peer);
        if (local_health_) {
            send_health(peer, local_id_, local_health_);
        }
        for (const auto& [subject, health] : peer_health_) {
            send_health(peer, subject, health);
        }
        party_roles_.emplace(peer, false);
        publish_party_roles();
    } else if (role_ == SessionRole::guest && !host_peer_) {
        host_peer_ = peer;
        local_.sequence = 0;
        pending_settlement_ = has_velocity(local_.pose);
        received_join_ = false;
        admitted_ = false;
        checkpoint_writable_ = true;
    }
}

void Session::on_peer_left(PeerId peer) {
    support_seen_.erase(peer);
    erase_matching(support_inbox_, [peer](const auto& message) { return message.peer == peer; });
    if (role_ == SessionRole::host) {
        end_guard(peer);
        for (auto& award : awards_) if (award.grant.peer == peer) award.sent = false;
    }
    if (peer == host_peer_) guards_.clear();
    clear_peer_effects(peer);
    blocked_since_.erase(peer);
    overloaded_.erase(peer);
    for (auto& [key, channel] : mod_channels_) leave_mod_channel(key, channel, peer);
    clear_peer_actions(peer);
    erase_matching(outbox_, [peer](const Pending& pending) {
        return pending.packet.peer == peer || (pending.subject == peer &&
               (!pending.packet.reliable || replaceable_state_packet(pending.packet.bytes) ||
                companion_packet(static_cast<Kind>(pending.packet.bytes.front())) ||
                pvp_receipt(static_cast<Kind>(pending.packet.bytes.front()))));
    });
    if (role_ == SessionRole::host) {
        peer_restore_results_.erase(peer);
        const auto found = guests_.find(peer);
        if (found != guests_.end()) {
            player_body(peer, found->second.presence, found->second.appearance, false);
            const Guest departed = found->second;
            // Abrupt loss uses the last trusted living sample. Clean exits supply a final capture.
            if (departed.checkpoint && departed.checkpoint_state == CheckpointState::writable &&
                !departed.pending_restore_serial && valid_checkpoint(*departed.checkpoint) &&
                valid_player_details(*departed.checkpoint))
                saved_players_.insert_or_assign(peer, *departed.checkpoint);
            guests_.erase(found);
            handoff_departing_owner(peer, departed.presence, departed.enemy_owner_generation);
            const bool was_admin = is_admin(peer);
            party_roles_.erase(peer);
            erase_matching(moderation_, [peer](const Moderation& m) {
                return m.issuer == peer || m.target == peer;
            });
            publish_party_roles(was_admin);
            erase_matching(bodies_, [&](const BodyRecord& record) {
                if (record.body.owner != peer) return false;
                for (const auto& [viewer, guest] : guests_) {
                    if (guest.presence.map == record.body.map && guest.presence.campaign == record.body.campaign)
                        send_bird_body(viewer, guest.presence.epoch, record.body, 0);
                }
                return true;
            });
            clear_missing_body_grips();
            refresh_visibility(peer, departed.presence.map, departed.appearance, {}, 0);
            for (auto& [key, map] : enemy_maps_) {
                if (map.retry_origin == peer) map.retry_origin = 0;
            }
            reconcile_enemy_maps();
            if (peer_health_.erase(peer)) {
                forward_health(peer, std::nullopt);
            }
        }
    } else if (peer == host_peer_) {
        // A reconnect can advertise the same loaded world. Retire the old socket's visit first.
        chat_.clear();
        chat_serial_ = received_chat_ = 0;
        stamps_.reset();
        stamp_revision_ = stamp_request_ = 0;
        next_chat_ = 0;
        if (local_.map) advance(local_.epoch);
        party_roles_.clear();
        party_revision_ = party_command_ = 0;
        carry_dead_ = false;
        body_rule_revision_ = 0;
        festive_hats_ = false;
        festive_revision_ = 0;
        bodies_.clear();
        pvp_enabled_ = false;
        pvp_revision_ = pvp_damage_serial_ = 0;
        pvp_strikes_.clear();
        clear_spawn_requests();
        replicas_.clear();
        throw_events_.clear();
        local_.flights = {};
        clear_enemies();
        assigned_enemy_owner_ = assigned_enemy_generation_ = 0;
        last_projectile_spawn_ = 0;
        clear_loot();
        received_damage_serial_ = 0;
        received_shared_hit_serial_ = 0;
        last_silkfang_bind_ = 0;
        peer_health_.clear();
        local_health_.reset();
        reported_vitals_.reset();
        next_vitals_ms_ = 0;
        host_peer_ = 0;
        restore_.reset();
        peer_restore_.reset();
        heal_map_.reset();
        heal_serial_ = 0;
        peer_restore_serial_ = 0;
        active_peer_restore_ = 0;
        received_join_ = admitted_ = false;
    }
}

std::optional<PlayerCheckpoint> Session::take_restore() {
    return std::exchange(restore_, std::nullopt);
}

void Session::complete_restore(bool restored) {
    if (role_ != SessionRole::guest || !host_peer_ || !received_join_ || admitted_) {
        return;
    }
    /// Force the next actual gameplay observation to announce a new map generation.
    local_.map = 0;
    local_.appearance_assets.reset();
    replicas_.clear();
    clear_enemies();
    assigned_enemy_owner_ = assigned_enemy_generation_ = 0;
    clear_loot();
    admitted_ = true;
    checkpoint_writable_ = restored;
    // Serial zero is reserved for the initial join. Report it before announcing the new map.
    auto result = packet(Kind::peer_restore_result);
    append(result, std::uint32_t{});
    append(result, static_cast<std::uint8_t>(restored));
    enqueue(host_peer_, true, std::move(result));
    if (local_health_) {
        send_health(host_peer_, local_id_, local_health_);
    }
}

bool Session::queue_peer_restore(PeerId peer, const PlayerCheckpoint& checkpoint, bool teleport, bool reload_world) {
    if (role_ != SessionRole::host || overflowed_ || (teleport && outbox_.size() >= HostOutboxLimit) ||
        !valid_checkpoint(checkpoint) || !valid_player_details(checkpoint) ||
        (checkpoint.vitals && !valid_player_vitals(*checkpoint.vitals))) return false;
    const auto found = guests_.find(peer); // The authenticated connection supplies the recipient's map visit.
    if (found == guests_.end()) return false;
    auto& guest = found->second;
    const auto& viewer = guest.presence;
    const auto campaign = viewer.map ? viewer.campaign : guest.last_campaign;
    // A connected guest can still be loading the initial save. Validate the campaign
    // on their first visit before sending a named restore. Teleports require a live visit.
    if ((viewer.epoch && campaign != checkpoint.campaign) ||
        (teleport && (!viewer.epoch || !viewer.map || guest.named_restore))) return false;
    if (!teleport) {
        // A second selection supersedes a deferred or in-flight restore.
        // Timeout starts only after there is a live visit to address.
        const auto health = peer_health_.find(peer);
        const bool defer = !viewer.map || (health != peer_health_.end() && health->second.current <= 0);
        guest.named_restore = PeerRestore{checkpoint, false, false, reload_world};
        if (guest.pending_restore_serial) {
            erase_matching(outbox_, [peer](const Pending& row) {
                return row.packet.peer == peer && queued_kind(row.packet.bytes) == Kind::peer_restore;
            });
            guest.pending_restore_serial = 0;
        }
        guest.checkpoint_state = CheckpointState::restoring;
        guest.checkpoint.reset();
        guest.vitals.reset();
        peer_restore_results_.erase(peer);
        if (defer || outbox_.size() >= HostOutboxLimit) {
            resume_checkpoint(peer, guest);
            return true;
        }
    }

    auto bytes = packet(teleport ? Kind::peer_teleport : Kind::peer_restore);
    const auto serial = advance(peer_restore_serial_);
    append(bytes, viewer.epoch);
    append(bytes, serial);
    if (!teleport) append(bytes,static_cast<std::uint8_t>(reload_world));
    append_checkpoint(bytes, checkpoint);
    if (!enqueue(peer, true, std::move(bytes))) return false;
    if (!teleport) {
        guest.pending_restore_serial = serial;
        guest.restore_deadline = now_ms_ + RestoreReplyTimeoutMs;
    }
    return true;
}

void Session::resume_checkpoint(PeerId peer, Guest& guest) {
    if (!guest.named_restore || guest.pending_restore_serial || !guest.presence.epoch || outbox_.size() >= HostOutboxLimit) return;
    const auto health = peer_health_.find(peer);
    if (health != peer_health_.end() && health->second.current <= 0) {
        if (guest.retry_visit != guest.presence.epoch) {
            auto bytes = packet(Kind::checkpoint_retry);
            append(bytes, guest.presence.epoch);
            if (enqueue(peer, true, std::move(bytes))) guest.retry_visit = guest.presence.epoch;
        }
        return;
    }
    if (!guest.presence.map) return;
    if (guest.named_restore->checkpoint.campaign != guest.presence.campaign) {
        guest.named_restore.reset();
        guest.checkpoint_state = CheckpointState::failed;
        peer_restore_results_.insert_or_assign(peer, PeerRestoreResult{peer, false});
        return;
    }
    const auto saved = *guest.named_restore;
    queue_peer_restore(peer, saved.checkpoint, false, saved.reload_world);
}

bool Session::is_admin(PeerId peer) const {
    const auto member = party_roles_.find(peer);
    return member != party_roles_.end() && member->second;
}

void Session::publish_party_roles(bool changed) {
    if (!changed && std::none_of(party_roles_.begin(), party_roles_.end(), [](const auto& row) { return row.second; }))
        return; // No roster messages in parties that never delegate.
    auto bytes = packet(Kind::party_roles);
    append(bytes, advance(party_revision_));
    append(bytes, static_cast<std::uint8_t>(party_roles_.size()));
    for (const auto& [peer, admin] : party_roles_) {
        append(bytes, peer);
        append(bytes, static_cast<std::uint8_t>(admin));
    }
    for (const auto& member : guests_) enqueue(member.first, true, bytes);
}

bool Session::set_admin(PeerId peer, bool enabled) {
    if (role_ != SessionRole::host || overflowed_) return false;
    const auto member = party_roles_.find(peer);
    if (member == party_roles_.end() || member->second == enabled) return false;
    member->second = enabled;
    publish_party_roles(true);
    return true;
}

bool Session::permitted(PeerId issuer, PartyAction action, PeerId target) const {
    const auto host = role_ == SessionRole::host ? local_id_ : host_peer_;
    if (!host || (issuer != host && !is_admin(issuer))) return false;
    if (action == PartyAction::bring_all) return !target;
    if (!target || (target != host && !party_guest(target))) return false;
    if (action == PartyAction::heal) return true;
    if (target == issuer) return false;
    if (action == PartyAction::visit) return true;
    return (action == PartyAction::bring || action == PartyAction::kick || action == PartyAction::ban) &&
           target != host && (issuer == host || !is_admin(target));
}

bool Session::request_party_action(PartyAction action, PeerId target) {
    if (!permitted(local_id_, action, target)) return false;
    if (role_ == SessionRole::host) return execute_party_action(local_id_, action, target);
    if (!admitted_ || !local_.map || active_peer_restore_ || !party_revision_) return false;
    auto bytes = packet(Kind::party_command);
    append(bytes, local_.epoch);
    append(bytes, party_revision_);
    append(bytes, advance(party_command_));
    append(bytes, static_cast<std::uint8_t>(action));
    append(bytes, target);
    return enqueue(host_peer_, true, std::move(bytes));
}

std::optional<PlayerCheckpoint> Session::party_destination(PeerId player) const {
    const auto guest = guests_.find(player);
    if (player == local_id_) {
        if (!latest_local_pose_ || (local_health_ && local_health_->current <= 0)) return std::nullopt;
    } else {
        const auto health = peer_health_.find(player);
        if (guest == guests_.end() || guest->second.pending_restore_serial ||
            (health != peer_health_.end() && health->second.current <= 0)) return std::nullopt;
    }
    const auto& presence = player == local_id_ ? local_ : guest->second.presence;
    auto pose = player == local_id_ ? *latest_local_pose_ : presence.pose;
    pose.velocity = {};
    pose.stride = {};
    PlayerCheckpoint destination{presence.map, presence.level, presence.campaign, pose};
    if (!valid_checkpoint(destination)) return std::nullopt;
    return destination;
}

bool Session::bring_guests(PeerId issuer, std::optional<PeerId> target) {
    if (role_ != SessionRole::host) return false;
    const auto destination = party_destination(issuer);
    if (!destination) return false;
    bool sent{}; // Skip guests in other campaigns or loading a saved checkpoint.
    for (const auto& member : guests_) {
        const auto peer = member.first;
        if ((!target || *target == peer) && permitted(issuer, PartyAction::bring, peer) &&
            queue_peer_restore(peer, *destination, true)) sent = true;
    }
    return sent;
}

bool Session::execute_party_action(PeerId issuer, PartyAction action, PeerId target) {
    switch (action) {
    case PartyAction::bring: return bring_guests(issuer, target);
    case PartyAction::bring_all: return bring_guests(issuer, std::nullopt);
    case PartyAction::visit: {
        const auto destination = party_destination(target);
        if (!destination) return false;
        if (issuer != local_id_) return queue_peer_restore(issuer, *destination, true);
        if (!local_.map || local_.campaign != destination->campaign || peer_restore_) return false;
        const bool same_map = local_.map == destination->map && local_.level == destination->level;
        peer_restore_ = PeerRestore{*destination, same_map, true};
        return true;
    }
    case PartyAction::heal:
        if (target != local_id_) return heal_peer(target);
        if (!local_.map || (local_health_ && local_health_->current <= 0)) return false;
        heal_map_ = local_.map;
        return true;
    case PartyAction::kick:
    case PartyAction::ban:
        if (std::any_of(moderation_.begin(), moderation_.end(), [target](const Moderation& m) { return m.target == target; }))
            return false;
        moderation_.push_back({action, target, issuer});
        return true;
    }
    return false;
}

std::optional<Moderation> Session::take_moderation() {
    while (!moderation_.empty()) {
        const auto request = moderation_.front();
        moderation_.pop_front();
        if (permitted(request.issuer, request.action, request.target)) return request;
    }
    return std::nullopt;
}

bool Session::restore_peer(PeerId peer, const PlayerCheckpoint& checkpoint, bool reload_world) {
    return queue_peer_restore(peer, checkpoint, false, reload_world);
}

// A completed native load must never import survivors, death holds or
// pickups from the world that was just replaced. Keep the lobby intact.
void Session::replace_world(const PlayerCheckpoint& host, const CheckpointWorld& world) {
    if (role_!=SessionRole::host || !valid_checkpoint(host)) return;
    loading_world_=EnemyMapKey{host.campaign,host.map};
    awards_.clear();
    enemy_maps_.clear();
    clear_enemies();
    clear_loot();
    clear_spawn_requests();
    saved_players_.clear();
    local_checkpoint_ = host;
    stored_ropes_ = world.ropes;
    stamps_.reset();
    if (world.stamps) seed_stamps(*world.stamps);
    observed_ropes_.clear();
    rope_seed_={};
    guards_.clear();
    bodies_.clear();
    fight_actor_=0;
    fight_ticket_=0;
    next_fight_check_=0;
    if (local_.map) change_map(0,{});
    else reconcile_enemy_maps();
}

const EnemyVisual* Session::live_fight() const {
    if (role_!=SessionRole::host || !local_.map || local_.campaign!=Campaign::deep ||
        !local_enemy_owner() || enemy_feed_.view.map!=local_.map || retry_enemy_map_ ||
        awaiting_enemy_census_ || (local_health_ && local_health_->current<=0)) return nullptr;
    for (const auto& row : enemy_feed_.view.enemies) {
        const auto* fight=story_fight(row.mesh);
        if (fight && row.id && row.health.current>0 && fight->level==local_.level) return &row;
    }
    return nullptr;
}

void Session::update_fight_offer() {
    if (role_!=SessionRole::host || guests_.empty() || now_ms_<next_fight_check_) return;
    next_fight_check_=now_ms_+150;
    const auto* row=live_fight();
    if (row && (row->id!=fight_actor_ || fight_epoch_!=local_.epoch)) {
        fight_actor_=row->id;
        fight_epoch_=local_.epoch;
        fight_ticket_=(std::uint64_t(advance(fight_revision_))<<16) | story_fight(row->mesh)->id;
    } else if (!row) {
        fight_ticket_=fight_actor_=0;
    }
    for (auto& [peer,guest] : guests_) {
        const auto& p=guest.presence;
        if (!p.map || !p.epoch || p.campaign!=Campaign::deep || guest.pending_restore_serial ||
            guest.offered_fight==fight_ticket_) continue;
        auto bytes=packet(Kind::fight_offer);
        append(bytes,p.epoch);
        append(bytes,fight_ticket_);
        if (enqueue(peer,true,std::move(bytes))) guest.offered_fight=fight_ticket_;
    }
}

std::uint64_t Session::fight_offer() const {
    if (!guest_admitted() || !local_.map || local_.campaign!=Campaign::deep ||
        !fight_ticket_ || active_peer_restore_ || peer_restore_ || local_.raid_traversal ||
        (local_health_ && local_health_->current<=0)) return 0;
    const auto* battle=story_fight(static_cast<std::uint16_t>(fight_ticket_));
    if (!battle) return 0;
    if (local_.level==battle->level && latest_local_pose_) {
        if (battle == &DeepOzen && in_ozen_arena(*latest_local_pose_)) return 0;
        for (const auto& enemy : visible_enemies().enemies) if (enemy.mesh==battle->mesh &&
            enemy.health.current>0 && loot_distance_squared(*latest_local_pose_,enemy.pose)<=battle->radius*battle->radius)
            return 0; // Already in the arena, including after a host teleport.
    }
    return fight_ticket_;
}

bool Session::join_fight(std::uint64_t offer) {
    if (!offer || offer!=fight_offer() || !host_peer_) return false;
    auto bytes=packet(Kind::join_fight);
    append(bytes,local_.epoch);
    append(bytes,advance(party_command_));
    append(bytes,offer);
    return enqueue(host_peer_,true,std::move(bytes));
}

bool Session::heal_peer(PeerId peer) {
    if (role_ != SessionRole::host || overflowed_ || outbox_.size() >= HostOutboxLimit) return false;
    const auto found = guests_.find(peer);
    if (found == guests_.end()) return false;
    const auto& guest = found->second;
    if (!guest.presence.map || !guest.presence.epoch || guest.pending_restore_serial) return false;
    const auto reported = peer_health_.find(peer);
    if (reported != peer_health_.end() && reported->second.current <= 0.0f) return false;

    auto bytes = packet(Kind::peer_heal);
    append(bytes, guest.presence.epoch);
    append(bytes, advance(heal_serial_));
    return enqueue(peer, true, std::move(bytes));
}

std::optional<MapId> Session::take_heal() {
    return std::exchange(heal_map_, std::nullopt);
}

std::optional<PeerRestore> Session::take_peer_restore() {
    if (active_peer_restore_) return std::nullopt;
    if (peer_restore_ && queued_named_restore_) active_peer_restore_ = peer_restore_serial_;
    return std::exchange(peer_restore_, std::nullopt);
}

void Session::complete_peer_restore(bool restored) {
    const auto serial = std::exchange(active_peer_restore_, 0);
    if (!serial || role_ != SessionRole::guest || !host_peer_ || !admitted_) return;
    auto bytes = packet(Kind::peer_restore_result);
    append(bytes, serial);
    append(bytes, static_cast<std::uint8_t>(restored));
    enqueue(host_peer_, true, std::move(bytes));
    checkpoint_writable_ = restored;
    if (restored) {
        // Publish a fresh reliable visit and gauges after the acknowledgement, even for same-map loads.
        if (local_.map) change_map(0, {});
        reported_vitals_.reset();
        next_vitals_ms_ = 0;
    }
}

std::vector<PeerRestoreResult> Session::take_peer_restore_results() {
    std::vector<PeerRestoreResult> results; // Bounded by the current party size.
    results.reserve(peer_restore_results_.size());
    for (const auto& entry : peer_restore_results_) results.push_back(entry.second);
    peer_restore_results_.clear();
    return results;
}

void Session::sample_guest_checkpoint(PeerId peer, Guest& guest) {
    const auto health = peer_health_.find(peer);
    if (health != peer_health_.end() && health->second.current <= 0) return;
    if (guest.checkpoint_state == CheckpointState::failed || guest.checkpoint_state == CheckpointState::admitting ||
        guest.named_restore) return;
    const auto& presence = guest.presence;
    PlayerCheckpoint point{presence.map, presence.level, presence.campaign, presence.pose, guest.vitals};
    if (!valid_checkpoint(point)) return;
    point.pose.velocity = {};
    if (guest.checkpoint && guest.checkpoint->campaign == point.campaign) point.stock = guest.checkpoint->stock;
    guest.checkpoint = point;
    if (guest.checkpoint_state == CheckpointState::awaiting_sample) {
        guest.checkpoint_state = CheckpointState::writable;
        peer_restore_results_.insert_or_assign(peer, PeerRestoreResult{peer, false, true});
    }
}

std::vector<std::pair<PeerId, PlayerCheckpoint>> Session::checkpoints() const {
    std::vector<std::pair<PeerId, PlayerCheckpoint>> players;
    if (role_ != SessionRole::host) {
        return players;
    }
    if (local_checkpoint_) {
        players.emplace_back(local_id_, *local_checkpoint_);
    }
    for (const auto& [peer, guest] : guests_) {
        if (guest.checkpoint) {
            players.emplace_back(peer, *guest.checkpoint);
        }
    }
    return players;
}

// Freeze a checkpoint only at an authorized game event. Live samples remain available for shutdown.
std::map<PeerId, PlayerCheckpoint> Session::take_saved_players(bool closing, bool restoring) {
    if (closing && role_ == SessionRole::host) {
        for (auto& [peer, point] : checkpoints())
            if (!restoring || peer != local_id_) saved_players_.insert_or_assign(peer, std::move(point));
    }
    return std::exchange(saved_players_, {});
}

std::optional<PartySaveRequest> Session::take_party_save() {
    return std::exchange(party_save_, std::nullopt);
}

void Session::save_for_party(PeerId source, Campaign campaign) {
    const auto serial = advance(party_save_serial_);
    if (source != local_id_ && local_.map && local_.campaign == campaign &&
        (!local_health_ || local_health_->current > 0)) party_save_ = PartySaveRequest{local_.map, serial};
    for (auto& [id, guest] : guests_) {
        const auto health = peer_health_.find(id);
        if (id == source || !guest.presence.map || guest.presence.campaign != campaign || guest.pending_restore_serial ||
            guest.checkpoint_state != CheckpointState::writable || (health != peer_health_.end() && health->second.current <= 0)) continue;
        auto bytes = packet(Kind::player_save);
        append(bytes, guest.presence.epoch);
        append(bytes, serial);
        if (enqueue(id, true, std::move(bytes))) guest.requested_save = serial;
    }
}

bool Session::publish_save(PlayerSave save) {
    auto& point = save.point;
    if (save.reason == SaveReason::none || save.reason > SaveReason::departure ||
        !valid_checkpoint(point) || !point.stock || !point.live || !point.vitals || !valid_player_vitals(*point.vitals) ||
        !valid_player_details(point) || point.map != local_.map || point.campaign != local_.campaign ||
        point.level != local_.level || (local_health_ && local_health_->current <= 0)) return false;
    const bool reply = save.reason == SaveReason::party;
    if (reply != (save.serial != 0) || (reply && save.serial != party_save_serial_)) return false;
    if (role_ == SessionRole::host) {
        if (save.reason == SaveReason::balloon) save_for_party(local_id_, point.campaign);
        local_checkpoint_ = point;
        saved_players_.insert_or_assign(local_id_, std::move(point));
        return true;
    }
    if (role_ != SessionRole::guest || !admitted_ || !checkpoint_writable_ || !host_peer_ || active_peer_restore_) return false;
    auto bytes = packet(Kind::player_save);
    append(bytes, local_.epoch);
    const auto serial = reply ? save.serial : advance(save_serial_);
    append(bytes, serial);
    append(bytes, static_cast<std::uint8_t>(save.reason));
    append_checkpoint(bytes, point);
    if (bytes.size() > MaxPlayerCheckpointPacket || !enqueue(host_peer_, true, std::move(bytes))) return false;
    if (save.reason == SaveReason::departure) departure_serial_ = serial;
    return true;
}

void Session::on_message(PeerId peer, const std::uint8_t* bytes, std::size_t size, bool reliable) {
    if (!bytes || size == 0 || !peer) {
        return;
    }
    const bool host_loot = role_ == SessionRole::guest && peer == host_peer_ && reliable && bytes[0] == LootRosterOpcode;
    const bool details = reliable && large_player_checkpoint_packet(bytes[0], role_ == SessionRole::guest);
    if (bytes[0] == MapEventOpcode) {
        if (reliable && size <= (routed_loot(bytes, size) ? MaxHostLootPayload + MapEventHeader : MaxPacket))
            receive_map_event(peer, bytes, size);
        return;
    }
    if (size > (host_loot ? MaxHostLootPayload : details ? MaxPlayerCheckpointPacket : MaxPacket)) {
        return;
    }
    if (bytes[0] >= static_cast<std::uint8_t>(Kind::guard_start) && bytes[0] <= static_cast<std::uint8_t>(Kind::guard_action)) {
        receive_guard(peer, bytes, size, reliable);
        return;
    }
    if (bytes[0] == static_cast<std::uint8_t>(Kind::live_support)) {
        if (reliable) receive_support(peer, bytes, size);
        return;
    }
    if (bytes[0] == static_cast<std::uint8_t>(Kind::scene_cue)) {
        if (reliable) receive_scene_cue(peer, bytes, size);
        return;
    }
    if (throw_packet(static_cast<Kind>(bytes[0]))) {
        if (reliable) receive_throw(peer, bytes, size);
        return;
    }
    if (bytes[0] == static_cast<std::uint8_t>(Kind::mod_channel)) {
        receive_mod_channel(peer, bytes, size, reliable);
        return;
    }
    if (bytes[0] == static_cast<std::uint8_t>(Kind::stamp_board) ||
        bytes[0] == static_cast<std::uint8_t>(Kind::stamp_request)) {
        if (reliable) receive_stamps(peer, bytes, size);
        return;
    }
    if (bytes[0] == static_cast<std::uint8_t>(Kind::chat_request) ||
        bytes[0] == static_cast<std::uint8_t>(Kind::chat_message)) {
        if (reliable) receive_chat(peer, bytes, size);
        return;
    }
    if (role_ == SessionRole::host) {
        receive_guest(peer, bytes, size, reliable);
    } else if (role_ == SessionRole::guest && peer == host_peer_) {
        if (assigned_enemy_generation_ && map_result(static_cast<Kind>(bytes[0]))) return;
        receive_host(bytes, size, reliable);
    }
}

std::optional<Pose> Session::valid_sample(Pose pose) {
    if (!valid_scalar(pose.x, CoordinateLimit) || !valid_scalar(pose.y, CoordinateLimit) ||
        !valid_scalar(pose.z, CoordinateLimit) || !valid_scalar(pose.yaw, YawLimit)) {
        return std::nullopt;
    }
    if (!valid_scalar(pose.velocity.x, VelocityLimit) || !valid_scalar(pose.velocity.y, VelocityLimit) ||
        !valid_scalar(pose.velocity.z, VelocityLimit)) {
        pose.velocity = {};
    }
    if (!has_velocity(pose) || !std::isfinite(pose.stride.speed) || !std::isfinite(pose.stride.rate)) {
        pose.stride = {};
    } else {
        pose.stride.speed = std::clamp(pose.stride.speed, 0.0f, 1.0f);
        pose.stride.rate = std::clamp(pose.stride.rate, 0.0f, 255.0f / 64);
    }
    return pose;
}

bool Session::changed(const Pose& old_pose, const Pose& new_pose) {
    constexpr float MovementThresholdCm = 4;
    constexpr float FacingThresholdDegrees = 1.5f;
    const auto dx = old_pose.x - new_pose.x;
    const auto dy = old_pose.y - new_pose.y;
    const auto dz = old_pose.z - new_pose.z;
    return std::abs(std::remainder(new_pose.yaw - old_pose.yaw, 360.0f)) >= FacingThresholdDegrees ||
           dx * dx + dy * dy + dz * dz >= MovementThresholdCm * MovementThresholdCm;
}

void Session::update(std::optional<LocalPlayer> player, std::uint64_t now_ms, bool retain_host_loot, bool retain_owner_enemies, bool dead) {
    now_ms_ = now_ms;
    // Unexecuted callbacks can disappear during travel. Never time out an earned award.
    erase_matching(awards_, [now_ms](const Award& a) {
        return a.grant.items.empty() && now_ms >= a.reserved_until;
    });
    update_fight_offer();
    bool restore_expired = false;
    for (auto& [peer, guest] : guests_) {
        resume_checkpoint(peer, guest);
        if (!awards_.empty()) recover_awards(peer, guest);
        if (stamps_ && guest.presence.map && !guest.pending_restore_serial && guest.stamp_sent != stamp_revision_)
            send_stamps(peer, guest);
        for (std::size_t i = 0; i < MaxStockCompanions; ++i) {
            const auto& display = guest.presence.support_display[i];
            if (display.hidden_token && (now_ms >= display.expires || display.host_visit != local_.epoch ||
                guest.pending_restore_serial || pvp_enabled_ || !local_enemy_owner()))
                show_support_to_viewers(peer, guest, i, 0);
        }
        if (!guest.pending_restore_serial || now_ms < guest.restore_deadline) continue;
        guest.pending_restore_serial = 0;
        guest.named_restore.reset();
        restore_expired = true;
        guest.checkpoint_state = CheckpointState::awaiting_sample;
        erase_matching(outbox_, [peer](const Pending& pending) {
            return pending.packet.peer == peer && queued_kind(pending.packet.bytes) == Kind::peer_restore;
        });
    }
    if (restore_expired) reconcile_enemy_maps();
    // A native cross-map restore may report loading, but sends its result before any playable visit.
    if (active_peer_restore_) player.reset();
    const auto expired = std::remove_if(bodies_.begin(), bodies_.end(), [now_ms](const BodyRecord& row) {
        return row.expired(now_ms);
    });
    if (expired != bodies_.end()) {
        bodies_.erase(expired, bodies_.end());
        clear_missing_body_grips();
    }
    for (auto shot = projectiles_.begin(); shot != projectiles_.end();) {
        if (shot->second.expires <= now_ms) shot = projectiles_.erase(shot);
        else ++shot;
    }
    latest_local_pose_.reset();
    interaction_pose_sent_ = false;
    latest_local_stock_.reset();
    if (enemy_authority_map() && !enemy_motion_fresh()) {
        // A returning lobby host watches the survivor's feed, not its old local publisher.
        auto& feed = role_ == SessionRole::host
            ? enemy_maps_.at({local_.campaign, local_.map}).feed : enemy_feed_;
        for (auto& enemy : feed.view.enemies) {
            /// A resumed pose heartbeat must not restart an old one-shot attack.
            if (enemy.health.current > 0.0f && enemy.animation && !enemy.animation->looping) {
                enemy.animation.reset();
            }
        }
    }
    if (role_ == SessionRole::idle) {
        return;
    }
    const bool same_visit = player && local_.map && player->map == local_.map &&
                            player->campaign == local_.campaign && player->level == local_.level;
    if (dead || (player && player->health && player->health->current <= 0)) send_raid_time();
    if (dead) {
        // A dying pawn can vanish between health samples. Publish zero before withdrawing the visit.
        publish_health(PlayerHealth{0.f, local_health_ ? local_health_->maximum : 1.f});
        if (local_.map && role_ == SessionRole::host) {
            begin_guard(local_id_, local_, local_appearance_);
        } else if (local_.map && admitted_ && host_peer_ && companion_mask(local_.companions)) {
            // Only a confirmed death leaves companions behind. Loading and travel also withdraw a visit.
            auto bytes = packet(Kind::guard_start);
            append(bytes, local_.epoch);
            enqueue(host_peer_, true, std::move(bytes));
        }
        player.reset();
    } else if (player) {
        const bool down = same_visit && role_ == SessionRole::host && local_health_ && local_health_->current <= 0.f;
        publish_health(player->health);
        // Arrival at zero HP skipped the guest owner's viewer handshake. A same-map
        // revival has no change_map callback to perform it on the host's behalf.
        if (down && local_health_ && local_health_->current > 0.f) {
            host_raid_joined_at_ = now_ms_;
            reconcile_enemy_maps();
        }
    }
    const auto retry_world = retry_enemy_map_.value_or(EnemyMapKey{local_.campaign, local_.map});
    const bool dying_owner = retain_owner_enemies && local_enemy_owner() && player &&
        retry_world == EnemyMapKey{player->campaign, player->map};
    if (!player || !player->map || dying_owner) {
        if (local_.map) {
            change_map(0, {}, 0, Campaign::unknown, retain_host_loot, retain_owner_enemies);
        } else if (retry_enemy_map_ && !retain_owner_enemies) {
            change_map(0, {}); // Retry was abandoned without entering another playable world.
        } else if (!retain_host_loot && host_loot_suspended()) {
            clear_loot();
        }
        return;
    }
    const auto pose = valid_sample(player->pose);
    if (!pose) {
        if (local_.map && local_.map != player->map) {
            change_map(0, {});
        }
        return;
    }
    latest_local_pose_ = *pose;
    const bool can_checkpoint = !local_health_ || local_health_->current > 0;
    if (can_checkpoint) latest_local_stock_ = player->stock;
    if (role_ == SessionRole::host && can_checkpoint) {
        PlayerCheckpoint point{player->map, player->level, player->campaign, *pose};
        if (valid_checkpoint(point)) {
            point.pose.velocity = {};
            if (player->vitals && valid_player_vitals(*player->vitals)) {
                point.vitals = player->vitals;
            } else if (local_checkpoint_ && local_checkpoint_->campaign == point.campaign) {
                point.vitals = local_checkpoint_->vitals;
            }
            point.stock = player->stock;
            point.live = player->live;
            if (local_checkpoint_ && local_checkpoint_->campaign == point.campaign) {
                if (!point.stock) point.stock = local_checkpoint_->stock;
                if (!point.live && local_checkpoint_->map == point.map) point.live = local_checkpoint_->live;
            }
            local_checkpoint_ = point;
        }
    }
    if (!same_visit) {
        change_map(player->map, *pose, player->level, player->campaign);
        update_raid_clock(player->raid_clock);
        publish_local_assets(player->appearance_assets);
        publish_local_details(*player);
        publish_local_companions(player->companions);
        publish_vitals(player->vitals, now_ms);
        publish_checkpoint_details(*player, now_ms);
        last_motion_ms_ = now_ms;
        return;
    }
    if (const auto* map = visiting_map()) {
        const auto* fight = player->host_fight ? story_fight(player->host_fight) : nullptr;
        const bool active = fight && local_.campaign == Campaign::deep && fight->level == local_.level;
        if (active || (map->host_claim_at && now_ms >= map->host_claim_at)) reconcile_enemy_maps(active);
    }
    publish_local_assets(player->appearance_assets);
    publish_local_details(*player);
    publish_local_companions(player->companions);
    publish_vitals(player->vitals, now_ms);
    publish_checkpoint_details(*player, now_ms);
    update_raid_clock(player->raid_clock);
    update_rope_grips(can_checkpoint ? player->rope_anchor : 0);
    // A standing player can look around without moving. Keep this out of pose prediction and saves.
    const auto head = can_checkpoint ? player->head : HeadSample{};
    const auto lamp = can_checkpoint ? player->lamp : Headlamp{};
    const bool head_changed = head != local_.head || lamp != local_.lamp;
    if (valid_head(head) && (head_changed || head != HeadSample{} || lamp != Headlamp{}) &&
        (!local_.head_at || now_ms >= *local_.head_at + (head_changed ? 50 : 750))) {
        local_.head = head;
        local_.lamp = lamp;
        local_.head_at = now_ms;
        ++local_.head_sequence;
        route_head(local_id_, local_, local_appearance_);
    }
    if (can_checkpoint && player->camera_offset && remote_enemy_owner() &&
        (!local_.camera_at || now_ms >= *local_.camera_at + (*player->camera_offset == local_.camera_offset ? 1000 : 200))) {
        local_.camera_at = now_ms;
        local_.camera_offset = *player->camera_offset;
        route_camera(local_id_, local_, local_appearance_);
    }
    /// Compare slots so rounding an interval to whole milliseconds cannot accumulate drift.
    const auto motion_slot = now_ms * MotionRateHz / 1000;
    const auto last_motion_slot = last_motion_ms_ * MotionRateHz / 1000;
    if (motion_slot == last_motion_slot) {
        return;
    }
    const auto elapsed = now_ms - last_motion_ms_;
    const bool moving = changed(local_.pose, *pose);
    /// A zero-velocity sample ends prediction at the next send opportunity.
    const bool stopped = has_velocity(local_.pose) && !has_velocity(*pose);
    if (pending_settlement_ && (stopped || (!moving && elapsed >= SettleIntervalMs))) {
        auto settled = *pose;
        settled.velocity = {};
        settled.stride = {};
        send_local_pose(settled, true);
        last_motion_ms_ = now_ms;
        pending_settlement_ = false;
    } else if (moving) {
        send_local_pose(*pose, false);
        last_motion_ms_ = now_ms;
        pending_settlement_ = true;
    }
}

void Session::change_map(MapId map, const Pose& pose, std::uint32_t level, Campaign campaign, bool retain_host_loot,
                         bool retain_owner_enemies) {
    if (role_==SessionRole::guest) fight_ticket_=0;
    const MapId prior_map = local_.map;
    send_raid_time();
    last_raid_clock_ = -1.f;
    raid_pending_ = 0;
    delegated_raid_.clear();
    clear_grips();
    observed_ropes_.clear();
    rope_seed_ = {};
    if (role_ == SessionRole::guest) guards_.clear();
    else if (map) end_guard(local_id_);
    clear_peer_effects(local_id_);
    scene_cues_.clear();
    local_.last_cue = local_.cue_count = 0;
    local_.next_mine_cue = local_.cue_window = 0;
    local_.flights = {};
    throw_events_.clear();
    clear_mod_channel_scope();
    const bool holding = !map && prior_map && retain_owner_enemies && local_enemy_owner();
    const bool returning = retry_enemy_map_ && *retry_enemy_map_ == EnemyMapKey{campaign, map};
    const bool holding_loot = role_ == SessionRole::host && retain_host_loot && !map && prior_map &&
                              !remote_enemy_owner() && loot_.map == prior_map;
    const bool departing = prior_map && (prior_map != map || local_.campaign != campaign) &&
        !holding && !retry_enemy_map_ && !awaiting_enemy_census_ && local_enemy_owner();
    if (departing && role_ == SessionRole::host && !holding_loot)
        handoff_departing_owner(local_id_, local_, 0);
    peer_restore_.reset();
    heal_map_.reset();
    pvp_strikes_.clear();
    clear_spawn_requests();
    clear_enemies(holding || returning);
    if (holding) {
        retry_enemy_map_ = EnemyMapKey{local_.campaign, prior_map};
        if (role_ == SessionRole::guest) freeze_survivors(enemy_feed_, prior_map);
    } else {
        retry_enemy_map_.reset();
    }
    awaiting_enemy_census_ = returning;
    if (!holding) assigned_enemy_owner_ = assigned_enemy_generation_ = 0;
    last_projectile_spawn_ = 0;
    if (holding_loot) {
        suspended_loot_campaign_ = local_.campaign;
        loot_claims_.clear();
        mining_completions_.clear();
        route_requests_.clear();
    } else if (suspended_loot_campaign_ && map && map == loot_.map && campaign == *suspended_loot_campaign_) {
        suspended_loot_campaign_.reset();
        erase_matching(awards_, [&](const Award& a) {
            return a.owner == local_id_ && a.grant.map == map && a.grant.campaign == campaign && a.grant.items.empty();
        });
        for (auto& [peer, guest] : guests_) guest.loot_requests.clear();
    } else {
        clear_loot();
    }
    local_.map = map;
    advance(local_.epoch);
    local_.sequence = 0;
    local_.pose = pose;
    local_.level = level;
    local_.campaign = campaign;
    local_.appearance_assets.reset();
    local_.held_item.reset();
    local_.action_animation.reset();
    local_.effects.reset();
    local_.locomotion_animation.reset();
    local_.crawl_at_middle_waist = false;
    local_.raid_traversal = false;
    party_save_.reset();
    local_.head = {};
    local_.lamp = {};
    local_.head_at.reset();
    local_.camera_offset = {};
    local_.camera_at = 0;
    support_inbox_.clear();
    local_.companions = {};
    local_.companion_revisions = {};
    local_.companion_detail_revisions = {};
    companion_motion_ms_ = now_ms_;
    companion_settle_at_.fill(0);
    // On death, the guest's final roster precedes its guard request. The host in turn has
    // already queued a guard baseline for every survivor. Keep both until delivery.
    const bool guarding = !map && (guards_.count(local_id_) ||
        (role_ == SessionRole::guest && local_health_ && local_health_->current <= 0));
    erase_matching(outbox_, [this, holding, departing, guarding](const Pending& pending) {
        const auto kind = static_cast<Kind>(pending.packet.bytes.front());
        if (role_ == SessionRole::guest && kind == Kind::owned_enemy) {
            // Preserve the last reliable placement and variant before withdrawing this lease.
            // Ordinary travel can also have a final health delta waiting behind the roster.
            const auto detail = queued_kind(pending.packet.bytes);
            return (!holding && !departing) || !pending.packet.reliable ||
                   (detail != Kind::enemy_roster && detail != Kind::enemy_presentation && detail != Kind::enemy_spawn_anchor &&
                    !(departing && detail == Kind::enemy_health));
        }
        return kind == Kind::peer_teleport || pvp_intent(kind) || pvp_receipt(kind) ||
               (role_ == SessionRole::guest && kind == Kind::map_event &&
                !(holding && queued_event(pending.packet, Kind::loot_grant))) ||
               (!guarding && pending.subject == local_id_ && companion_packet(kind));
    });
    pending_settlement_ = has_velocity(pose);
    if (role_ == SessionRole::host) {
        const auto prior_appearance = local_appearance_;
        local_appearance_ = map ? advance(appearance_counter_) : 0;
        refresh_visibility(local_id_, prior_map, prior_appearance, local_, local_appearance_);
        update_retry_owner(local_id_, local_, holding);
        reconcile_enemy_maps();
        const auto current = enemy_maps_.find({campaign, map});
        if (map && current != enemy_maps_.end() && current->second.owner == local_id_) stage_ropes(current->second);
    } else {
        replicas_.clear();
        bodies_.clear(); // A returning viewer receives the host's unexpired baseline for the new visit.
        send_map();
    }
}

void Session::send_map() {
    if (!host_peer_ || !admitted_ || !local_.epoch) {
        return;
    }
    auto bytes = packet(Kind::map);
    append(bytes, local_.epoch);
    append(bytes, local_.map);
    if (local_.map) {
        append(bytes, local_.level);
        append(bytes, static_cast<std::uint8_t>(local_.campaign));
        append_player_pose(bytes, local_.pose);
    } else if (retry_enemy_map_) {
        append(bytes, assigned_enemy_generation_); // Only the current delegated owner can reserve this assignment.
    }
    enqueue(host_peer_, true, std::move(bytes), local_id_);
    if (local_.map && local_.appearance_assets) {
        auto assets = packet(Kind::assets);
        append(assets, local_.epoch);
        append_assets(assets, *local_.appearance_assets);
        enqueue(host_peer_, true, std::move(assets));
    }
    if (local_.map && local_.held_item) {
        send_detail(host_peer_, local_.epoch, local_id_, local_, 0, Detail::item);
    }
    if (local_.map && local_.action_animation) {
        send_detail(host_peer_, local_.epoch, local_id_, local_, 0, Detail::action);
    }
    if (local_.map && local_.effects) {
        send_detail(host_peer_, local_.epoch, local_id_, local_, 0, Detail::effects);
    }
    if (local_.map && (local_.locomotion_animation || local_.raid_traversal)) {
        send_detail(host_peer_, local_.epoch, local_id_, local_, 0, Detail::locomotion_animation);
    }
    for (std::size_t slot = 0; local_.map && slot < local_.companions.size(); ++slot) {
        if (local_.companions[slot].stock_id) send_companions(host_peer_, local_.epoch, local_id_, local_, 0, slot, true);
    }
}

void Session::send_interaction_pose() {
    if (interaction_pose_sent_ && !outbox_.empty()) return;
    send_local_pose(*latest_local_pose_, true);
    last_motion_ms_ = now_ms_;
    pending_settlement_ = has_velocity(*latest_local_pose_);
    interaction_pose_sent_ = true;
}

// Only the simulator needs other cameras. The offset cannot change the player's pose,
// targeting or inventory, and is bounded independently of the reported world coordinates.
void Session::route_camera(PeerId subject, const Presence& source, std::uint32_t appearance) {
    auto bytes = packet(Kind::viewpoint);
    auto to = host_peer_;
    if (role_ == SessionRole::host) {
        const auto it = enemy_maps_.find({source.campaign, source.map});
        if (it == enemy_maps_.end() || !it->second.owner || it->second.owner == local_id_ ||
            it->second.owner == subject || !appearance) return;
        to = it->second.owner;
        append(bytes, it->second.owner_epoch);
        append(bytes, subject);
        append(bytes, appearance);
    } else {
        if (!admitted_ || !to) return;
        append(bytes, source.epoch);
    }
    for (auto axis : source.camera_offset) append(bytes, static_cast<std::uint8_t>(axis));
    enqueue(to, false, std::move(bytes));
}

static bool read_camera(Reader& reader, std::array<std::int8_t, 3>& offset) {
    std::array<std::int8_t, 3> delta{};
    if (!reader.read(delta[0]) || !reader.read(delta[1]) || !reader.read(delta[2]) || !reader.empty()) return false;
    const auto [x, y, z] = delta;
    if (x*x + y*y + z*z > 120*120) return false;
    offset = delta;
    return true;
}

// The host supplies the authenticated sender. An unlit helmet adds no bytes.
void Session::route_head(PeerId subject, const Presence& source, std::uint32_t appearance) {
    const auto send = [&](PeerId viewer, std::uint32_t epoch) {
        auto bytes = packet(Kind::head_turn);
        append(bytes, epoch);
        if (role_ == SessionRole::host) {
            append(bytes, subject);
            append(bytes, appearance);
        }
        append(bytes, source.head_sequence);
        for (auto axis : source.head) append(bytes, static_cast<std::uint8_t>(axis));
        if (source.lamp != Headlamp{}) {
            for (std::size_t i = 0; i < source.lamp.size(); ++i) {
                const auto& light = source.lamp[i];
                append(bytes, light.intensity);
                if (!light.intensity) continue;
                append(bytes, light.radius);
                for (auto x : light.offset) append(bytes, static_cast<std::uint8_t>(x));
                if (i == 2) continue;
                append(bytes, static_cast<std::uint16_t>(light.pitch));
                append(bytes, static_cast<std::uint16_t>(light.yaw));
                append(bytes, light.inner);
                append(bytes, light.outer);
            }
        }
        enqueue(viewer, false, std::move(bytes), subject);
    };
    if (role_ == SessionRole::guest) {
        if (admitted_ && host_peer_) send(host_peer_, source.epoch);
        return;
    }
    for (const auto& [id, viewer] : guests_)
        if (id != subject && !viewer.pending_restore_serial && viewer.presence.map == source.map &&
            viewer.presence.campaign == source.campaign) send(id, viewer.presence.epoch);
}

static bool receive_head(Reader& reader, auto& source, std::uint64_t now) {
    std::uint16_t sequence{};
    HeadSample sample{};
    if (!reader.read(sequence) || (source.head_at && !newer(sequence, source.head_sequence))) return false;
    for (auto& axis : sample) if (!reader.read(axis)) return false;
    Headlamp lamp{};
    if (!reader.empty()) {
        for (std::size_t i = 0; i < lamp.size(); ++i) {
            auto& light = lamp[i];
            if (!reader.read(light.intensity)) return false;
            if (!light.intensity) continue;
            if (!reader.read(light.radius)) return false;
            for (auto& x : light.offset) if (!reader.read(x)) return false;
            if (i != 2 && (!reader.read(light.pitch) || !reader.read(light.yaw) ||
                           !reader.read(light.inner) || !reader.read(light.outer))) return false;
            if (!light.valid(i)) return false;
        }
        if (lamp == Headlamp{}) return false;
    }
    if (!reader.empty() || !valid_head(sample)) return false;
    source.head = sample;
    source.lamp = lamp;
    source.head_sequence = sequence;
    source.head_at = now;
    return true;
}

void Session::send_local_pose(const Pose& pose, bool reliable) {
    local_.pose = pose;
    ++local_.sequence;
    if (role_ == SessionRole::host) {
        forward_pose(local_id_, local_, local_appearance_, reliable);
    } else if (host_peer_ && admitted_) {
        auto bytes = packet(Kind::movement);
        append(bytes, local_.epoch);
        append(bytes, local_.sequence);
        append_player_pose(bytes, local_.pose);
        enqueue(host_peer_, reliable, std::move(bytes), local_id_);
    }
}

void Session::send_companions(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject, const Presence& presence,
                              std::uint32_t appearance, std::optional<std::size_t> slot, bool reliable,
                              std::uint8_t motion_mask) {
    auto bytes = packet(slot ? Kind::companion_roster : Kind::companion_motion);
    append(bytes, viewer_epoch);
    if (role_ == SessionRole::host) {
        append(bytes, subject);
        append(bytes, appearance);
    }
    if (slot) {
        const auto& sample = presence.companions[*slot];
        append(bytes, static_cast<std::uint8_t>(*slot));
        append(bytes, presence.display_revision(*slot));
        const auto visible_id = presence.support_display[*slot].hidden_token ? std::uint16_t{} : sample.stock_id;
        append(bytes, visible_id);
        if (visible_id) {
            append(bytes, sample.instance);
            append(bytes, sample.sequence);
            append_player_pose(bytes, sample.pose);
            append(bytes, static_cast<std::uint8_t>(sample.capsule.has_value()));
            if (sample.capsule) {
                append_scalar(bytes, sample.capsule->radius);
                append_scalar(bytes, sample.capsule->half_height);
                for (const auto axis : sample.capsule->offset) append_scalar(bytes, axis);
            }
            append_assets(bytes, *sample.assets);
        }
    } else {
        // Combine pending poses per viewer without sacrificing an earlier reliable stop.
        const auto queued = std::find_if(outbox_.begin(), outbox_.end(), [&](const Pending& prior) {
            return prior.packet.peer == viewer && prior.subject == subject && prior.packet.reliable == reliable &&
                   queued_kind(prior.packet.bytes) == Kind::companion_motion;
        });
        if (queued != outbox_.end()) {
            motion_mask |= static_cast<std::uint8_t>(queued->enemy);
            outbox_.erase(queued);
        }
        motion_mask &= companion_mask(presence.companions);
        for (std::size_t i = 0; i < MaxStockCompanions; ++i)
            if (presence.support_display[i].hidden_token) motion_mask &= static_cast<std::uint8_t>(~(1u << i));
        if (!motion_mask) return;
        append(bytes, motion_mask);
        for (std::size_t index = 0; index < presence.companions.size(); ++index) {
            if (!(motion_mask & (1u << index))) continue;
            append(bytes, presence.display_revision(index));
            append(bytes, presence.companions[index].sequence);
            append_player_pose(bytes, presence.companions[index].pose);
        }
    }
    if (slot) {
        erase_matching(outbox_, [&](const Pending& pending) {
            return pending.packet.peer == viewer && pending.subject == subject && pending.enemy == *slot &&
                   companion_detail_for(static_cast<Kind>(pending.packet.bytes.front())).has_value();
        });
    }
    enqueue(viewer, reliable, std::move(bytes), subject, static_cast<std::uint32_t>(slot.value_or(motion_mask)));
    if (slot) {
        const auto& sample = presence.companions[*slot];
        if (sample.held_item) send_companion_detail(viewer, viewer_epoch, subject, presence, appearance, *slot, CompanionDetail::held_item);
        if (sample.locomotion) send_companion_detail(viewer, viewer_epoch, subject, presence, appearance, *slot, CompanionDetail::locomotion);
        if (sample.action_animation) send_companion_detail(viewer, viewer_epoch, subject, presence, appearance, *slot, CompanionDetail::action);
        if (sample.effects) send_companion_detail(viewer, viewer_epoch, subject, presence, appearance, *slot, CompanionDetail::effects);
    }
}

void Session::forward_companions(PeerId subject, const Presence& presence, std::uint32_t appearance,
                                 std::optional<std::size_t> slot, bool reliable, std::uint8_t motion_mask) {
    for (const auto& [viewer, guest] : guests_) {
        if (viewer != subject && guest.presence.map == presence.map && guest.presence.campaign == presence.campaign) {
            send_companions(viewer, guest.presence.epoch, subject, presence, appearance, slot, reliable, motion_mask);
        }
    }
}

void Session::send_companion_detail(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject, const Presence& presence,
                                    std::uint32_t appearance, std::size_t slot, CompanionDetail detail) {
    if (presence.support_display[slot].hidden_token) return;
    // The largest detail has four bounded particle rows (each 4 lengths, 4 scalar fields and 9 float components).
    static_assert(27 + MaxEffects * (4 + MaxAssetPath + 3 * MaxSocketName + 4 + 1 + 1 + 4 + 36) <= MaxPacket);
    const auto channel = static_cast<std::size_t>(detail);
    auto bytes = packet(CompanionDetailKinds[channel]);
    append(bytes, viewer_epoch);
    if (role_ == SessionRole::host) {
        append(bytes, subject);
        append(bytes, appearance);
    }
    append(bytes, static_cast<std::uint8_t>(slot));
    append(bytes, presence.display_revision(slot));
    append(bytes, presence.companion_detail_revisions[slot][channel]);
    const auto& sample = presence.companions[slot];
    if (detail == CompanionDetail::action) append_action(bytes, sample.action_animation);
    else if (detail == CompanionDetail::effects) append_effects(bytes, sample.effects);
    else if (detail == CompanionDetail::locomotion) {
        if (sample.locomotion) append_text(bytes, *sample.locomotion);
    } else {
        append_item(bytes, sample.held_item);
        if (sample.held_item) append_item(bytes, sample.attachment);
    }
    enqueue(viewer, true, std::move(bytes), subject, static_cast<std::uint32_t>(slot));
}

void Session::forward_companion_detail(PeerId subject, const Presence& presence, std::uint32_t appearance,
                                       std::size_t slot, CompanionDetail detail) {
    if (role_ == SessionRole::guest) {
        if (host_peer_ && admitted_) send_companion_detail(host_peer_, local_.epoch, subject, presence, 0, slot, detail);
        return;
    }
    for (const auto& [viewer, guest] : guests_) {
        if (viewer != subject && guest.presence.map == presence.map && guest.presence.campaign == presence.campaign) {
            send_companion_detail(viewer, guest.presence.epoch, subject, presence, appearance, slot, detail);
        }
    }
}

void Session::publish_local_companions(const CompanionRoster& samples) {
    const auto publish = [&](std::optional<std::size_t> slot, bool reliable, std::uint8_t mask = 0) {
        if (role_ == SessionRole::host) forward_companions(local_id_, local_, local_appearance_, slot, reliable, mask);
        else if (host_peer_ && admitted_) send_companions(host_peer_, local_.epoch, local_id_, local_, 0, slot, reliable, mask);
    };
    const bool motion_due = now_ms_ * CompanionMotionHz / 1000 != companion_motion_ms_ * CompanionMotionHz / 1000;
    std::uint8_t moving{}, settled{}; // Each bit identifies an independently revisioned stock slot.
    for (std::size_t slot = 0; slot < samples.size(); ++slot) {
        const auto& raw = samples[slot];
        auto& current = local_.companions[slot];
        const bool same_assets = raw.assets == current.assets || (raw.assets && current.assets && *raw.assets == *current.assets);
        const auto capsule = raw.capsule && valid_companion_capsule(*raw.capsule) ? raw.capsule : std::nullopt;
        auto pose = valid_sample(raw.pose);
        const bool valid = stock_companion_id(raw.stock_id) && raw.instance && pose &&
                           ((same_assets && current.stock_id) || valid_companion_assets(raw.assets));
        const bool same_slot = valid && current.stock_id == raw.stock_id && current.instance == raw.instance &&
                               same_assets && current.capsule == capsule;
        auto& detail_revisions = local_.companion_detail_revisions[slot];
        if (!same_slot) {
            detail_revisions = {};
            companion_settle_at_[slot] = 0;
        }
        if (!valid) {
            if (!current.stock_id) continue;
            current = {};
        } else {
            if (!same_slot) {
                current = {raw.stock_id, raw.instance, *pose, 0, raw.assets};
                current.capsule = capsule;
            } else if (motion_due) {
                const bool active = has_velocity(*pose);
                const bool was_active = has_velocity(current.pose);
                const bool moved = changed(current.pose, *pose) || active != was_active ||
                                   current.pose.stride.speed != pose->stride.speed;
                const auto deadline = companion_settle_at_[slot];
                const bool settle = !active && (was_active || (!moved && deadline && now_ms_ >= deadline));
                if (moved || settle) {
                    current.pose = *pose;
                    ++current.sequence;
                    companion_settle_at_[slot] = settle ? 0 : now_ms_ + SettleIntervalMs;
                    auto& mask = settle ? settled : moving;
                    mask |= static_cast<std::uint8_t>(1u << slot);
                }
            }
            const auto& item = raw.held_item;
            const auto& blend = raw.locomotion;
            if (changed_detail(current.locomotion, blend) && (!blend || valid_companion_locomotion(*blend))) {
                current.locomotion = blend;
                advance(detail_revisions[static_cast<std::size_t>(CompanionDetail::locomotion)]);
                if (same_slot) forward_companion_detail(local_id_, local_, local_appearance_, slot, CompanionDetail::locomotion);
            }
            if ((changed_detail(current.held_item, item) || changed_detail(current.attachment, raw.attachment)) &&
                (!item || valid_item(*item)) && (!raw.attachment || valid_attachment(item, *raw.attachment))) {
                current.held_item = item;
                current.attachment = raw.attachment;
                advance(detail_revisions[static_cast<std::size_t>(CompanionDetail::held_item)]);
                if (same_slot) forward_companion_detail(local_id_, local_, local_appearance_, slot, CompanionDetail::held_item);
            }
            const auto& action = raw.action_animation;
            const bool action_changed = !same_action_playback(current.action_animation, action);
            if (!action || (valid_action(*action) && valid_locomotion_animation(action->asset))) {
                current.action_animation = action; // Keep the latest local phase for a newly admitted viewer.
                if (action_changed) {
                    advance(detail_revisions[static_cast<std::size_t>(CompanionDetail::action)]);
                    if (same_slot) forward_companion_detail(local_id_, local_, local_appearance_, slot, CompanionDetail::action);
                }
            }
            const auto effects = raw.effects && !raw.effects->active.empty() ? raw.effects : nullptr;
            if (changed_detail(current.effects, effects) && (!effects || valid_effects(*effects))) {
                current.effects = effects;
                advance(detail_revisions[static_cast<std::size_t>(CompanionDetail::effects)]);
                if (same_slot) forward_companion_detail(local_id_, local_, local_appearance_, slot, CompanionDetail::effects);
            }
        }
        if (same_slot) continue;
        advance(local_.companion_revisions[slot]);
        refresh_companion_carry(local_id_, local_);
        publish(slot, true);
    }
    if (!moving && !settled) return;
    companion_motion_ms_ = now_ms_;
    if (settled) publish(std::nullopt, true, settled);
    if (moving) publish(std::nullopt, false, moving);
}

void Session::refresh_visibility(PeerId subject, MapId old_map, std::uint32_t old_appearance,
                                 const Presence& presence, std::uint32_t appearance) {
    for (const auto& [viewer, guest] : guests_) {
        if (viewer == subject || !guest.presence.map) {
            continue;
        }
        if (guest.presence.map == old_map) {
            hide_remote(viewer, guest.presence.epoch, subject, old_appearance);
        }
        if (guest.presence.map == presence.map && guest.presence.campaign == presence.campaign) {
            send_remote(viewer, guest.presence.epoch, subject, presence, appearance, true, true);
            if (subject != local_id_) {
                send_remote(subject, presence.epoch, viewer, guest.presence, guest.appearance, true, true);
            }
        }
    }
    if (subject != local_id_ && presence.map && local_.map == presence.map && local_.campaign == presence.campaign) {
        send_remote(subject, presence.epoch, local_id_, local_, local_appearance_, true, true);
    }
}

void Session::send_remote(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject,
                          const Presence& presence, std::uint32_t appearance, bool entering, bool reliable) {
    if (!entering) {
        queue_motion(viewer, viewer_epoch, appearance, reliable ? nullptr : &presence);
        if (!reliable) return;
    }
    auto bytes = packet(entering ? Kind::appear : Kind::snapshot);
    append(bytes, viewer_epoch);
    append(bytes, subject);
    append(bytes, appearance);
    append(bytes, presence.sequence);
    append_player_pose(bytes, presence.pose);
    enqueue(viewer, reliable, std::move(bytes), subject);
    if (entering) {
        send_assets(viewer, viewer_epoch, subject, presence, appearance);
        if (presence.held_item) {
            send_detail(viewer, viewer_epoch, subject, presence, appearance, Detail::item);
        }
        if (presence.action_animation) {
            send_detail(viewer, viewer_epoch, subject, presence, appearance, Detail::action);
        }
        if (presence.effects) {
            send_detail(viewer, viewer_epoch, subject, presence, appearance, Detail::effects);
        }
        if (presence.locomotion_animation || presence.raid_traversal) {
            send_detail(viewer, viewer_epoch, subject, presence, appearance, Detail::locomotion_animation);
        }
        const auto recipient = guests_.find(viewer);
        if (recipient != guests_.end() && recipient->second.presence.campaign == presence.campaign) {
            for (std::size_t slot = 0; slot < presence.companions.size(); ++slot) {
                if (presence.companions[slot].stock_id) send_companions(viewer, viewer_epoch, subject, presence, appearance, slot, true);
            }
        }
    }
}

void Session::queue_motion(PeerId viewer, std::uint32_t epoch, std::uint32_t appearance, const Presence* sample) {
    // The reliable appearance baseline already maps this session-wide ID to a Steam peer.
    auto batch = std::find_if(outbox_.begin(), outbox_.end(), [viewer](const Pending& item) {
        return item.packet.peer == viewer && queued_kind(item.packet.bytes) == Kind::motion_batch;
    });
    if (batch != outbox_.end()) {
        auto& bytes = batch->packet.bytes;
        for (std::size_t offset = MotionHeader; offset < bytes.size(); offset += MotionRowBytes) {
            Reader row(bytes.data() + offset, MotionRowBytes);
            std::uint32_t prior{};
            if (!row.read(prior) || prior != appearance) continue;
            bytes.erase(bytes.begin() + offset, bytes.begin() + offset + MotionRowBytes);
            if (!sample && bytes.size() == MotionHeader) outbox_.erase(batch);
            break;
        }
        if (!sample) return;
        append(bytes, appearance);
        append(bytes, sample->sequence);
        append_player_pose(bytes, sample->pose);
        return;
    }
    if (!sample) return;
    auto bytes = packet(Kind::motion_batch);
    bytes.reserve(MotionHeader + MotionRowBytes * guests_.size());
    append(bytes, epoch);
    append(bytes, appearance);
    append(bytes, sample->sequence);
    append_player_pose(bytes, sample->pose);
    enqueue(viewer, false, std::move(bytes));
}

void Session::receive_motion(const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{};
    if (!local_.map || !reader.read(epoch) || epoch != local_.epoch || reader.empty() ||
        reader.remaining() % MotionRowBytes || reader.remaining() > MaxGuests * MotionRowBytes) return;
    struct MotionRow {
        std::uint32_t appearance{};
        std::uint16_t sequence{};
        Pose pose{};
    };
    std::array<MotionRow, MaxGuests> rows{};
    const auto count = reader.remaining() / MotionRowBytes;
    for (std::size_t i = 0; i < count; ++i) {
        auto& row = rows[i];
        if (!reader.read(row.appearance) || !row.appearance || !reader.read(row.sequence) || !reader.player_pose(row.pose)) return;
        for (std::size_t j = 0; j < i; ++j) if (rows[j].appearance == row.appearance) return;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto& row = rows[i];
        const auto found = std::find_if(replicas_.begin(), replicas_.end(), [&](const auto& entry) {
            return entry.second.epoch == row.appearance;
        });
        if (found == replicas_.end() || !newer(row.sequence, found->second.sequence)) continue;
        found->second.pose = row.pose;
        found->second.sequence = row.sequence;
    }
}

void Session::send_assets(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject,
                          const Presence& presence, std::uint32_t appearance) {
    if (!presence.appearance_assets) {
        return;
    }
    auto bytes = packet(Kind::assets);
    append(bytes, viewer_epoch);
    append(bytes, subject);
    append(bytes, appearance);
    append_assets(bytes, *presence.appearance_assets);
    enqueue(viewer, true, std::move(bytes));
}

void Session::forward_assets(PeerId subject, const Presence& presence, std::uint32_t appearance) {
    for (const auto& [viewer, guest] : guests_) {
        if (viewer != subject && guest.presence.map == presence.map) {
            send_assets(viewer, guest.presence.epoch, subject, presence, appearance);
        }
    }
}

void Session::publish_local_assets(const std::shared_ptr<const CharacterAppearance>& assets) {
    if (!assets || assets->meshes[0].empty() || assets == local_.appearance_assets ||
        (assets->colors && !assets->colors->valid()) ||
        (local_.appearance_assets && *assets == *local_.appearance_assets) ||
        !std::all_of(assets->meshes.begin(), assets->meshes.end(), valid_asset)) {
        return;
    }
    local_.appearance_assets = assets;
    if (role_ == SessionRole::host) {
        forward_assets(local_id_, local_, local_appearance_);
    } else if (host_peer_ && admitted_) {
        auto bytes = packet(Kind::assets);
        append(bytes, local_.epoch);
        append_assets(bytes, *assets);
        enqueue(host_peer_, true, std::move(bytes));
    }
}

void Session::send_detail(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject,
                          const Presence& presence, std::uint32_t appearance, Detail detail) {
    constexpr std::array Kinds{Kind::held_item, Kind::action, Kind::effects, Kind::locomotion_animation};
    auto bytes = packet(Kinds[static_cast<std::size_t>(detail)]);
    append(bytes, viewer_epoch);
    if (role_ == SessionRole::host) {
        append(bytes, subject);
        append(bytes, appearance);
    }
    switch (detail) {
        case Detail::item: append_item(bytes, presence.held_item); break;
        case Detail::action: append_action(bytes, presence.action_animation); break;
        case Detail::effects: append_effects(bytes, presence.effects); break;
        case Detail::locomotion_animation:
            if (presence.locomotion_animation) append_text(bytes, *presence.locomotion_animation);
            else if (presence.raid_traversal) append(bytes, std::uint8_t{0});
            if (presence.raid_traversal) append(bytes, RaidTraversal);
            else if (presence.crawl_at_middle_waist) append(bytes, MiddleWaistCrawl);
            break;
    }
    const auto replaceable = replaceable_state_packet(bytes); // Keeps only the newest gait clip or effect set.
    enqueue(viewer, true, std::move(bytes), replaceable ? subject : 0);
}

void Session::forward_detail(PeerId subject, const Presence& presence, std::uint32_t appearance, Detail detail) {
    if (role_ == SessionRole::guest) {
        if (host_peer_ && admitted_) {
            send_detail(host_peer_, presence.epoch, local_id_, presence, 0, detail);
        }
        return;
    }
    for (const auto& [viewer, guest] : guests_) {
        if (viewer != subject && guest.presence.map == presence.map) {
            send_detail(viewer, guest.presence.epoch, subject, presence, appearance, detail);
        }
    }
}

void Session::publish_local_details(const LocalPlayer& player) {
    if (changed_detail(local_.held_item, player.held_item) && (!player.held_item || valid_item(*player.held_item))) {
        change_weapon_visual(local_, player.held_item, now_ms_);
        forward_detail(local_id_, local_, local_appearance_, Detail::item);
    }
    if (changed_detail(local_.action_animation, player.action_animation) &&
        (!player.action_animation || valid_action(*player.action_animation))) {
        local_.action_animation = player.action_animation;
        forward_detail(local_id_, local_, local_appearance_, Detail::action);
    }
    const auto effects = player.effects && !player.effects->active.empty() ? player.effects : nullptr; // Canonical empty set.
    if (changed_detail(local_.effects, effects) && (!effects || valid_effects(*effects))) {
        local_.effects = effects;
        forward_detail(local_id_, local_, local_appearance_, Detail::effects);
    }
    const auto& gait = player.locomotion_animation;
    const auto clip = gait && !gait->empty() ? gait : nullptr;
    const bool low = player.crawl_at_middle_waist && clip && stock_crawl_loop(*clip);
    const bool traversal = player.raid_traversal && !low;
    if ((changed_detail(local_.locomotion_animation, clip) || local_.crawl_at_middle_waist != low ||
         local_.raid_traversal != traversal) &&
        (!clip || valid_player_loop(*clip))) {
        local_.locomotion_animation = clip;
        local_.crawl_at_middle_waist = low;
        local_.raid_traversal = traversal;
        forward_detail(local_id_, local_, local_appearance_, Detail::locomotion_animation);
    }
}

void Session::publish_health(std::optional<PlayerHealth> health) {
    if (!health || !valid_health(*health) || health == local_health_) {
        return;
    }
    const bool life_changed = !local_health_ || (local_health_->current <= 0) != (health->current <= 0);
    local_health_ = health;
    if (role_ == SessionRole::host) {
        if (life_changed) player_body(local_id_, local_, local_appearance_, health->current <= 0);
        forward_health(local_id_, health);
    } else if (host_peer_ && admitted_) {
        send_health(host_peer_, local_id_, health);
    }
}

void Session::publish_vitals(std::optional<PlayerVitals> vitals, std::uint64_t now_ms) {
    if (local_health_ && local_health_->current <= 0) return;
    if (role_ != SessionRole::guest || !host_peer_ || !admitted_ || !checkpoint_writable_ || now_ms < next_vitals_ms_ ||
        !vitals || vitals == reported_vitals_ || !valid_player_vitals(*vitals)) {
        return;
    }
    auto bytes = packet(Kind::vitals);
    append_vitals(bytes, *vitals);
    enqueue(host_peer_, true, std::move(bytes), local_id_);
    reported_vitals_ = vitals;
    next_vitals_ms_ = now_ms + VitalsIntervalMs;
}

void Session::publish_checkpoint_details(const LocalPlayer& player, std::uint64_t now_ms) {
    if (local_health_ && local_health_->current <= 0) return;
    if (role_ != SessionRole::guest || !host_peer_ || !admitted_ || active_peer_restore_ ||
        !checkpoint_writable_) return;
    if (details_epoch_ != local_.epoch) {
        details_epoch_ = local_.epoch;
        reported_stock_.reset();
        reported_live_.reset();
        next_details_ms_ = 0;
    }
    if (now_ms < next_details_ms_) return;
    PlayerCheckpoint changes;
    if (!same_stock_checkpoint(player.stock, reported_stock_)) changes.stock = player.stock;
    if (player.live != reported_live_) changes.live = player.live;
    auto details = encode_player_details(changes);
    if (details.empty()) return;
    auto bytes = packet(Kind::player_details);
    append(bytes, local_.epoch);
    bytes.insert(bytes.end(), details.begin(), details.end());
    enqueue(host_peer_, true, std::move(bytes), local_id_);
    if (changes.stock) reported_stock_ = changes.stock;
    if (changes.live) reported_live_ = changes.live;
    next_details_ms_ = now_ms + DetailsIntervalMs;
}

void Session::send_health(PeerId viewer, PeerId subject, std::optional<PlayerHealth> health) {
    auto bytes = packet(Kind::health);
    if (role_ == SessionRole::host) {
        append(bytes, subject);
    }
    if (health) {
        append_scalar(bytes, health->current);
        append_scalar(bytes, health->maximum);
    }
    enqueue(viewer, true, std::move(bytes), subject);
}

void Session::forward_health(PeerId subject, std::optional<PlayerHealth> health) {
    for (const auto& guest : guests_) {
        if (guest.first != subject) {
            send_health(guest.first, subject, health);
        }
    }
}

void Session::hide_remote(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject, std::uint32_t appearance) {
    queue_motion(viewer, viewer_epoch, appearance, nullptr);
    auto bytes = packet(Kind::hide);
    append(bytes, viewer_epoch);
    append(bytes, subject);
    append(bytes, appearance);
    enqueue(viewer, true, std::move(bytes), subject);
}

void Session::forward_pose(PeerId subject, const Presence& presence, std::uint32_t appearance, bool reliable) {
    for (const auto& [viewer, guest] : guests_) {
        if (viewer != subject && guest.presence.map == presence.map && guest.presence.campaign == presence.campaign) {
            send_remote(viewer, guest.presence.epoch, subject, presence, appearance, false, reliable);
        }
    }
}

void Session::update_enemies(const EnemyView& view, std::uint64_t now_ms) {
    if (!local_enemy_owner() || retry_enemy_map_ || (awaiting_enemy_census_ && view.map != local_.map)) return;
    if (view.map != local_.map) {
        if (role_ == SessionRole::host) clear_enemies();
        return;
    }
    const auto slot = now_ms * MotionRateHz / 1000;
    if (enemy_publish_slot_ == slot) {
        return;
    }
    enemy_publish_slot_ = slot;
    const bool first_after_retry = std::exchange(awaiting_enemy_census_, false);
    enemy_restore_seed_ = {};
    if (role_ == SessionRole::host) {
        const auto map = enemy_maps_.find({local_.campaign, local_.map});
        if (map != enemy_maps_.end() && map->second.owner == local_id_) map->second.handoff = false;
    }

    /// Keep validated assets and clips in place while only movement or aim changes.
    const bool reuse_roster = !first_after_retry && view.map == enemy_feed_.view.map &&
        std::equal(view.enemies.begin(), view.enemies.end(), enemy_feed_.view.enemies.begin(), enemy_feed_.view.enemies.end(),
            [this](const EnemyVisual& sample, const EnemyVisual& cached) {
                return sample.id == cached.id && sample.mesh == cached.mesh && valid_health(sample.health) &&
                       sample.health.maximum == cached.health.maximum &&
                       (sample.health.current > 0) == (cached.health.current > 0) &&
                       sample.carry == cached.carry && (!cached.carry.victim || cached.carry_visit ==
                           bird_victim_visit(cached.carry, local_.map, local_.campaign, local_id_)) &&
                       sample.moth_variant == cached.moth_variant && sample.landed == cached.landed &&
                       sample.swim_scale == cached.swim_scale &&
                       sample.settling == cached.settling && sample.fade == cached.fade &&
                       sample.animation == cached.animation && sample.presentation == cached.presentation &&
                       sample.spawn_anchor == cached.spawn_anchor &&
                       valid_sample(sample.pose) && valid_vine_aim(sample.vine_aim) &&
                       sample.pose.velocity.x == cached.pose.velocity.x && sample.pose.velocity.y == cached.pose.velocity.y &&
                       sample.pose.velocity.z == cached.pose.velocity.z;
            });
    EnemyView checked{view.map};
    std::array<bool, MaxSharedEnemies> changed_action{}; // One entry per sorted roster row.
    std::array<bool, MaxSharedEnemies> changed_presentation{};
    std::array<bool, MaxSharedEnemies> changed_anchor{}; // Cached at the lobby for the next owner.
    if (!reuse_roster) {
        const auto count = std::min(view.enemies.size(), MaxSharedEnemies);
        checked.enemies.reserve(count);
        bool carrying = false; // Only one stock talon grab is active per map.
        for (std::size_t index = 0; index < count; ++index) {
            const auto& enemy = view.enemies[index];
            const auto pose = valid_sample(enemy.pose);
            const auto* fight = story_fight(enemy.mesh);
            if (fight && (role_ != SessionRole::host || local_.campaign != Campaign::deep ||
                          local_.level != fight->level)) continue;
            const bool fish = stock_fish_mesh(enemy.mesh);
            if (!enemy.id || !pose || !valid_health(enemy.health) || enemy.mesh.size() > MaxAssetPath ||
                (!fight && !fish && !stock_enemy_mesh(enemy.mesh)) || std::any_of(checked.enemies.begin(), checked.enemies.end(),
                    [&](const EnemyVisual& added) { return added.id == enemy.id || (fight && story_fight(added.mesh)); })) continue;
            if (fish) {
                // Passive swimmers share pose and size, never combat metadata or respawn anchors.
                if (enemy.health == PlayerHealth{1.f, 1.f} && enemy.swim_scale && enemy.swim_scale <= 250) {
                    checked.enemies.push_back({enemy.id, enemy.mesh, *pose, enemy.health});
                    checked.enemies.back().swim_scale = enemy.swim_scale;
                }
                continue;
            }
            const auto& animation = enemy.animation;
            const auto aim = stock_vine_stopper_mesh(enemy.mesh) && valid_vine_aim(enemy.vine_aim) ?
                enemy.vine_aim : std::array<std::int8_t, 2>{};
            const auto variant = enemy.mesh == StockMothMesh && enemy.moth_variant <= MothVariant::strength_sucker ?
                enemy.moth_variant : MothVariant::stock_1200;
            checked.enemies.push_back({enemy.id, enemy.mesh, *pose, enemy.health,
                animation && valid_action(*animation, enemy.mesh) ? animation : nullptr,
                aim, variant, enemy.presentation && valid_enemy_presentation(*enemy.presentation, enemy.mesh) ?
                    enemy.presentation : nullptr});
            if (!fight && enemy.health.current > 0 && std::abs(enemy.fade) <= 100)
                checked.enemies.back().fade = enemy.fade;
            if (enemy.mesh.size()+2 <= MaxEnemyMeshPath) checked.enemies.back().flight_angles = enemy.flight_angles;
            if ((enemy.settling != enemy.landed) && stock_landing_clip(checked.enemies.back())) {
                checked.enemies.back().settling = enemy.settling;
                checked.enemies.back().landed = enemy.landed;
            }
            if (!fight && enemy.spawn_anchor && valid_enemy_anchor(*enemy.spawn_anchor))
                checked.enemies.back().spawn_anchor = enemy.spawn_anchor;
            if (!carrying && enemy.mesh == StockCorpseWeeperMesh && enemy.health.current > 0 &&
                enemy.carry.victim && enemy.carry.serial) {
                auto& row = checked.enemies.back();
                const auto visit = bird_victim_visit(enemy.carry, local_.map, local_.campaign, local_id_);
                if (!(enemy.carry == last_native_carry_) || enemy.id != last_carry_enemy_) {
                    last_native_carry_ = enemy.carry;
                    last_carry_enemy_ = enemy.id;
                    last_carry_visit_ = visit;
                }
                if (visit && visit == last_carry_visit_) {
                    row.carry_visit = visit;
                    row.carry = enemy.carry;
                    carrying = true;
                }
            }
        }
        std::sort(checked.enemies.begin(), checked.enemies.end(),
                  [](const EnemyVisual& first, const EnemyVisual& second) { return first.id < second.id; });
        for (std::size_t index = 0; index < checked.enemies.size(); ++index) {
            const auto& enemy = checked.enemies[index];
            const auto previous = std::find_if(enemy_feed_.view.enemies.begin(), enemy_feed_.view.enemies.end(), [&](const EnemyVisual& old) {
                return old.id == enemy.id && old.mesh == enemy.mesh && old.moth_variant == enemy.moth_variant;
            });
            changed_action[index] = previous == enemy_feed_.view.enemies.end() ? static_cast<bool>(enemy.animation) :
                !same_action_playback(previous->animation, enemy.animation) ||
                ((previous->health.current > 0) != (enemy.health.current > 0) && enemy.animation) ||
                previous->settling != enemy.settling || (!previous->landed && enemy.landed);
            changed_presentation[index] = previous == enemy_feed_.view.enemies.end() ? static_cast<bool>(enemy.presentation) :
                changed_detail(previous->presentation, enemy.presentation);
            changed_anchor[index] = previous == enemy_feed_.view.enemies.end() ? static_cast<bool>(enemy.spawn_anchor) :
                changed_detail(previous->spawn_anchor, enemy.spawn_anchor);
        }
    }
    const auto& next = reuse_roster ? view : checked;
    const bool same_roster = reuse_roster || (!first_after_retry && next.map == enemy_feed_.view.map &&
        std::equal(next.enemies.begin(), next.enemies.end(), enemy_feed_.view.enemies.begin(), enemy_feed_.view.enemies.end(),
            [](const EnemyVisual& first, const EnemyVisual& second) {
                return first.id == second.id && first.mesh == second.mesh &&
                       first.health.maximum == second.health.maximum && first.swim_scale == second.swim_scale &&
                       (first.health.current > 0) == (second.health.current > 0) &&
                       first.moth_variant == second.moth_variant && first.carry == second.carry &&
                       first.carry_visit == second.carry_visit;
            }));
    static_assert(MaxSharedEnemies <= 32);
    std::uint32_t motion_rows{};
    std::uint32_t health_rows{};
    if (same_roster) {
        /// Compare with the last published pose so small real motion accumulates rather than disappearing.
        constexpr float PositionEpsilon = 0.01f;
        constexpr float HeadingEpsilon = 0.05f;
        for (std::size_t index = 0; index < next.enemies.size(); ++index) {
            auto& enemy = enemy_feed_.view.enemies[index];
            if (!reuse_roster) {
                const auto& sample = checked.enemies[index];
                // One reliable contact transform wins over all preceding unreliable air samples.
                if (sample.landed && !enemy.landed) {
                    enemy.pose = sample.pose;
                    enemy.flight_angles = sample.flight_angles;
                    enemy.landed = true;
                }
                enemy.settling = sample.settling && !enemy.landed;
                enemy.animation = std::move(checked.enemies[index].animation);
                enemy.presentation = std::move(checked.enemies[index].presentation);
                enemy.spawn_anchor = std::move(checked.enemies[index].spawn_anchor);
            }
            if (enemy.health.current != next.enemies[index].health.current) {
                enemy.health.current = next.enemies[index].health.current;
                advance(enemy_feed_.health_versions[index]);
                health_rows |= std::uint32_t{1} << index;
            }
            if (enemy.health.current <= 0.0f && !stock_airborne_enemy_death(enemy)) {
                enemy_settle_[index] = 0;
                continue;
            }
            const auto& prior = enemy.pose;
            const auto& pose = next.enemies[index].pose;
            const auto aim = stock_vine_stopper_mesh(enemy.mesh) ? next.enemies[index].vine_aim : std::array<std::int8_t, 2>{};
            if (enemy.fade != next.enemies[index].fade || std::abs(pose.x - prior.x) >= PositionEpsilon || std::abs(pose.y - prior.y) >= PositionEpsilon ||
                std::abs(pose.z - prior.z) >= PositionEpsilon ||
                std::abs(std::remainder(pose.yaw - prior.yaw, 360.0f)) >= HeadingEpsilon || aim != enemy.vine_aim ||
                enemy.flight_angles != next.enemies[index].flight_angles) {
                enemy.pose = pose;
                enemy.vine_aim = aim;
                enemy.fade = next.enemies[index].fade;
                enemy.flight_angles = next.enemies[index].flight_angles;
                enemy_settle_[index] = EnemySettleRepeats;
            } else {
                if (!enemy_settle_[index]) continue;
                --enemy_settle_[index];
            }
            motion_rows |= std::uint32_t{1} << index;
        }
    } else {
        if (role_ == SessionRole::host) {
            if (const auto* prior = corpse_carrier(enemy_feed_.view)) settle_bird_body(prior->carry, prior->pose, checked, local_.campaign);
        }
        enemy_feed_.view = std::move(checked);
        advance(enemy_feed_.revision);
        enemy_feed_.health_versions.fill(0);
        enemy_feed_.sequence = 0;
        enemy_settle_.fill(0);
    }
    ++enemy_feed_.sequence;

    const auto publish = [&](PeerId peer, std::uint32_t epoch, bool roster, bool first, std::uint32_t generation) {
        if (!roster && health_rows) send_enemy_health(enemy_feed_, peer, epoch, health_rows, generation);
        if (roster || motion_rows || now_ms >= next_enemy_heartbeat_) {
            send_enemies(enemy_feed_, peer, epoch, roster, motion_rows, generation);
        }
        for (std::size_t index = 0; index < enemy_feed_.view.enemies.size(); ++index) {
            const auto& enemy = enemy_feed_.view.enemies[index];
            /// Rebind unsent updates (including clears) if this viewer's roster revision changed.
            const auto rebind = [&](Kind opcode) {
                return roster && std::any_of(outbox_.begin(), outbox_.end(), [&](const Pending& pending) {
                    return pending.packet.peer == peer && pending.enemy == enemy.id &&
                           queued_kind(pending.packet.bytes) == opcode;
                });
            };
            if (changed_presentation[index] || rebind(Kind::enemy_presentation) || (first && enemy.presentation)) {
                send_enemy_presentation(enemy_feed_, peer, epoch, enemy, generation);
            }
            if (changed_action[index] || rebind(Kind::enemy_action) || (first && enemy.animation)) {
                send_enemy_action(enemy_feed_, peer, epoch, enemy, generation);
            }
            if (role_ == SessionRole::guest && (changed_anchor[index] || rebind(Kind::enemy_spawn_anchor))) {
                send_enemy_anchor(enemy_feed_, peer, epoch, enemy, generation);
            }
        }
        if (roster && !generation) {
            /// A coalesced roster and its asset records precede already queued hit cues.
            std::stable_partition(outbox_.begin(), outbox_.end(), [peer](const Pending& pending) {
                const auto kind = static_cast<Kind>(pending.packet.bytes.front());
                return pending.packet.peer != peer || (kind != Kind::enemy_damage && kind != Kind::shared_hit_effect &&
                    kind != Kind::silkfang_trap && !projectile_packet(kind));
            });
        }
    };
    if (role_ == SessionRole::guest) {
        publish(host_peer_, local_.epoch, !same_roster, false, assigned_enemy_generation_);
        if (!same_roster) {
            for (auto& [peer, viewer] : map_viewers_) {
                if (!viewer.first_enemy_revision) viewer.first_enemy_revision = enemy_feed_.revision;
                viewer.enemy_revision = enemy_feed_.revision;
            }
        }
    } else {
        for (auto& [peer, guest] : guests_) {
            if (guest.presence.map != enemy_feed_.view.map || guest.presence.campaign != local_.campaign) continue;
            publish(peer, guest.presence.epoch, guest.enemy_revision != enemy_feed_.revision, !guest.enemy_revision, 0);
            if (!guest.first_enemy_revision) guest.first_enemy_revision = enemy_feed_.revision;
            guest.enemy_revision = enemy_feed_.revision;
        }
    }
    if (!same_roster || motion_rows || now_ms >= next_enemy_heartbeat_) {
        next_enemy_heartbeat_ = now_ms + EnemyHeartbeatMs;
    }
}

void Session::send_enemies(const EnemyFeed& feed, PeerId viewer, std::uint32_t viewer_epoch, bool roster,
                           std::uint32_t motion_rows, std::uint32_t generation, std::uint16_t relay_sequence) {
    if (roster) {
        /// Drop superseded poses and updates for actors removed from this viewer's roster.
        const auto stale = [&](const Pending& pending) {
            if (pending.packet.peer != viewer) {
                return false;
            }
            const auto kind = queued_kind(pending.packet.bytes);
            return kind == Kind::enemy_motion || kind == Kind::enemy_health ||
                ((kind == Kind::enemy_action || kind == Kind::enemy_presentation ||
                kind == Kind::enemy_spawn_anchor) &&
                std::none_of(feed.view.enemies.begin(), feed.view.enemies.end(), [&](const EnemyVisual& enemy) {
                    return enemy.id == pending.enemy;
                }));
        };
        erase_matching(outbox_, stale);
    } else {
        /// Preserve earlier changed rows while a pending unreliable batch is being replaced.
        for (const auto& pending : outbox_) {
            if (pending.packet.peer == viewer && queued_kind(pending.packet.bytes) == Kind::enemy_motion) {
                motion_rows |= pending.enemy;
                break;
            }
        }
    }
    auto bytes = packet(roster ? Kind::enemy_roster : Kind::enemy_motion, generation);
    append(bytes, viewer_epoch);
    append(bytes, feed.revision);
    append(bytes, feed.view.map);
    append(bytes, generation && role_ == SessionRole::host ? relay_sequence : feed.sequence);
    const auto count_position = bytes.size();
    const bool fades = std::any_of(feed.view.enemies.begin(), feed.view.enemies.end(),
        [](const EnemyVisual& row) { return row.fade != 0; });
    const bool angled = std::ranges::any_of(feed.view.enemies, [](const EnemyVisual& row) {
        return row.flight_angles[0] || row.flight_angles[1];
    });
    append(bytes, static_cast<std::uint8_t>((fades ? FadeRows : 0) | (angled ? AngledRows : 0)));
    if (angled) append(bytes, std::uint32_t{});
    unsigned ordinal{};
    for (std::size_t index = 0; index < feed.view.enemies.size(); ++index) {
        const auto bit = std::uint32_t{1} << index;
        const auto& enemy = feed.view.enemies[index];
        if (!roster && (!(motion_rows & bit) || (enemy.health.current <= 0.0f && !stock_airborne_enemy_death(enemy)))) {
            motion_rows &= ~bit; // A coalesced airborne row must not move a corpse after touchdown.
            continue;
        }
        ++bytes[count_position];
        append(bytes, enemy.id);
        if (roster) {
            append_text(bytes, enemy.mesh);
            append_pose(bytes, enemy.pose);
            append_scalar(bytes, enemy.health.current);
            append_scalar(bytes, enemy.health.maximum);
            if (stock_fish_mesh(enemy.mesh)) append(bytes, enemy.swim_scale);
            if (enemy.mesh == StockMothMesh) append(bytes, static_cast<std::uint8_t>(enemy.moth_variant));
            if (enemy.mesh == StockCorpseWeeperMesh) {
                auto visit = enemy.carry_visit;
                if (visit && role_ == SessionRole::host) {
                    const auto campaign = guests_.at(viewer).presence.campaign;
                    const auto& world = enemy_maps_.at({campaign, feed.view.map});
                    visit = visit == bird_victim_visit(enemy.carry, feed.view.map, campaign, world.owner) ?
                        bird_victim_visit(enemy.carry, feed.view.map, campaign, viewer) : 0;
                }
                append(bytes, visit ? enemy.carry.serial : 0u);
                if (visit) {
                    append_captive(bytes, enemy.carry);
                    append(bytes, visit);
                }
            }
        } else {
            /// Enemy replicas interpolate the absolute pose and do not use velocity predictions.
            append_scalar(bytes, enemy.pose.x);
            append_scalar(bytes, enemy.pose.y);
            append_scalar(bytes, enemy.pose.z);
            append_scalar(bytes, enemy.pose.yaw);
        }
        if (stock_vine_stopper_mesh(enemy.mesh)) {
            for (const auto angle : enemy.vine_aim) append(bytes, static_cast<std::uint8_t>(angle));
        }
        if (enemy.flight_angles[0] || enemy.flight_angles[1]) {
            bytes[count_position + 1 + ordinal/8] |= static_cast<std::uint8_t>(1u << (ordinal%8));
            for (const auto angle : enemy.flight_angles) append(bytes, angle);
        }
        ++ordinal;
        if (fades) append(bytes, static_cast<std::uint8_t>(enemy.fade));
    }
    enqueue(viewer, roster, std::move(bytes), 0, roster ? 0 : motion_rows);
}

void Session::send_enemy_health(const EnemyFeed& feed, PeerId viewer, std::uint32_t viewer_epoch,
                                std::uint32_t rows, std::uint32_t generation) {
    // Preserve unsent changes to other rows when this viewer's reliable queue is backed up.
    for (const auto& pending : outbox_) {
        if (pending.packet.peer == viewer && queued_kind(pending.packet.bytes) == Kind::enemy_health) {
            rows |= pending.enemy;
            break;
        }
    }
    auto bytes = packet(Kind::enemy_health, generation);
    append(bytes, viewer_epoch);
    append(bytes, feed.revision);
    append(bytes, feed.view.map);
    const auto count = bytes.size();
    append(bytes, std::uint8_t{});
    for (std::size_t index = 0; index < feed.view.enemies.size(); ++index) {
        if (!(rows & (std::uint32_t{1} << index))) continue;
        ++bytes[count];
        append(bytes, feed.view.enemies[index].id);
        append(bytes, feed.health_versions[index]);
        append_scalar(bytes, feed.view.enemies[index].health.current);
    }
    enqueue(viewer, true, std::move(bytes), 0, rows);
}

void Session::send_enemy_action(const EnemyFeed& feed, PeerId viewer, std::uint32_t viewer_epoch,
                                const EnemyVisual& enemy, std::uint32_t generation, std::uint16_t relay_sequence) {
    auto bytes = packet(Kind::enemy_action, generation);
    append(bytes, viewer_epoch);
    append(bytes, feed.revision);
    append(bytes, feed.view.map);
    append(bytes, enemy.id);
    if ((enemy.landed || enemy.settling) && stock_landing_clip(enemy)) {
        // Asset paths are nonempty. Reserve zero only on a reliable terminal action.
        append(bytes, std::uint8_t{0});
        append(bytes, static_cast<std::uint8_t>(enemy.landed ? 2 : 1));
        if (enemy.settling) append(bytes, generation && role_ == SessionRole::host ? relay_sequence : feed.sequence);
        for (const float value : {enemy.pose.x, enemy.pose.y, enemy.pose.z, enemy.pose.yaw}) append_scalar(bytes, value);
        for (const auto angle : enemy.flight_angles) append(bytes, angle);
    }
    append_action(bytes, enemy.animation);
    enqueue(viewer, true, std::move(bytes), 0, enemy.id);
}

void Session::send_enemy_presentation(const EnemyFeed& feed, PeerId viewer, std::uint32_t viewer_epoch,
                                      const EnemyVisual& enemy, std::uint32_t generation) {
    static_assert(EnemyOwnerHeader + 25 + sizeof(float) + (MaxEnemyContactCue + 3) * (MaxAssetPath + 1) +
                  6 + 13 + 1 + 12 + MaxEnemyPoisonSocket + 26 * sizeof(float) <= MaxPacket);
    auto bytes = packet(Kind::enemy_presentation, generation);
    append(bytes, viewer_epoch);
    append(bytes, feed.revision);
    append(bytes, feed.view.map);
    append(bytes, enemy.id);
    if (const auto& assets = enemy.presentation) {
        append_text(bytes, assets->sound_bank);
        for (const auto& cue : assets->impacts) append_text(bytes, cue);
        append_text(bytes, assets->blood);
        append_text(bytes, assets->death);
        append_scalar(bytes, assets->death_position);
        append_scalar(bytes, assets->max_draw_distance);
        if (assets->scale_percent != 100 || assets->material_id) {
            append(bytes, std::uint8_t{0}); // Reserved value before the optional poison colors 1 and 2.
            append(bytes, assets->scale_percent);
            append(bytes, assets->material_id);
        }
        if (assets->gauge_id || assets->gauge_site) {
            append(bytes, EnemyGaugeMarker);
            append(bytes, assets->gauge_id);
            append(bytes, assets->gauge_z);
            append(bytes, assets->gauge_site);
        }
        if (assets->splitjaw_battle) append(bytes, SplitjawBattleMarker);
        if (const auto& shape = assets->movement) {
            append(bytes, MovementMarker);
            append(bytes, static_cast<std::uint8_t>(shape->mesh_blocks));
            append(bytes, shape->radius);
            append(bytes, shape->half);
            for (auto axis : shape->offset) append(bytes, static_cast<std::uint16_t>(axis));
        }
        if (const auto& poison = assets->poison) {
            append(bytes, static_cast<std::uint8_t>(poison->color));
            append_text(bytes, poison->socket);
            for (const auto scale : poison->scale) append_scalar(bytes, scale);
            for (const auto& cloud : poison->clouds) {
                for (const auto& group : {cloud.size, cloud.velocity, cloud.acceleration}) {
                    for (const auto value : group) append_scalar(bytes, value);
                }
                append_scalar(bytes, cloud.radius);
            }
            for (const auto value : poison->ring_size) append_scalar(bytes, value);
        }
    }
    enqueue(viewer, true, std::move(bytes), 0, enemy.id);
}

void Session::send_enemy_anchor(const EnemyFeed& feed, PeerId peer, std::uint32_t epoch,
                                const EnemyVisual& enemy, std::uint32_t generation) {
    auto bytes = packet(Kind::enemy_spawn_anchor, generation);
    append(bytes, epoch);
    append(bytes, feed.revision);
    append(bytes, feed.view.map);
    append(bytes, enemy.id);
    if (const auto& anchor = enemy.spawn_anchor) {
        append_text(bytes, anchor->placement);
        append_text(bytes, anchor->enemy_class);
        append_pose(bytes, anchor->actor_pose);
        append_pose(bytes, anchor->mesh_pose);
        append(bytes, static_cast<std::uint32_t>(anchor->status_id));
        if (anchor->raid_rider) {
            append(bytes, anchor->raid_rider);
            append(bytes, anchor->raid_slot);
        }
    }
    enqueue(peer, true, std::move(bytes), 0, enemy.id);
}

void Session::clear_enemies(bool keep_roster) {
    map_viewers_.clear();
    enemy_restore_seed_ = {};
    awaiting_enemy_seed_ = false;
    bird_shots_.clear();
    last_native_carry_ = {};
    last_carry_enemy_ = last_carry_visit_ = 0;
    const bool had_view = enemy_feed_.view.map != 0;
    if (!keep_roster) {
        if (role_ == SessionRole::host) {
            if (const auto* prior = corpse_carrier(enemy_feed_.view)) settle_bird_body(prior->carry, prior->pose, {}, local_.campaign);
        }
        enemy_feed_.view = {};
        retry_enemy_map_.reset();
        awaiting_enemy_census_ = false;
    }
    enemy_hits_.clear();
    enemy_damage_.clear();
    silkfang_traps_.clear();
    active_silkfang_bind_ = 0;
    confirmed_hits_.clear();
    shared_hit_effects_.clear();
    clear_projectiles();
    unconfirmed_hits_.clear();
    enemy_feed_.sequence = 0;
    enemy_publish_slot_.reset();
    next_enemy_heartbeat_ = 0;
    enemy_settle_.fill(0);
    enemy_feed_.motion_tick = 0;
    enemy_feed_.pose_ticks.fill(0);
    enemy_feed_.received_at = 0;
    received_damage_serial_ = received_shared_hit_serial_ = last_silkfang_bind_ = 0;
    submitted_swing_ = {};
    if (role_ != SessionRole::host) {
        if (!keep_roster) enemy_feed_.revision = 0;
        return;
    }
    if (had_view) {
        erase_matching(outbox_, [](const Pending& pending) {
            const auto kind = static_cast<Kind>(pending.packet.bytes.front());
            return kind == Kind::enemy_damage || kind == Kind::enemy_hit_confirmed || kind == Kind::enemy_sweep_miss ||
                   kind == Kind::shared_hit_effect || kind == Kind::silkfang_trap;
        });
        if (keep_roster) return;
        advance(enemy_feed_.revision);
        for (auto& [peer, guest] : guests_) {
            if (guest.enemy_revision) {
                send_enemies(enemy_feed_, peer, guest.presence.epoch, true);
                guest.enemy_revision = 0;
                guest.first_enemy_revision = 0;
            }
        }
    }
}

std::optional<std::uint32_t> Session::receive_enemies(EnemyFeed& feed, MapId expected_map, std::uint32_t epoch,
        const std::uint8_t* bytes, std::size_t size, bool reliable, bool allow_clear) {
    const auto kind = static_cast<Kind>(bytes[0]);
    const bool roster = kind == Kind::enemy_roster;
    const bool health = kind == Kind::enemy_health;
    if ((roster || health) != reliable || !expected_map) {
        return std::nullopt;
    }
    Reader reader(bytes + 1, size - 1);
    std::uint32_t viewer_epoch{}, revision{};
    MapId map{};
    if (!reader.read(viewer_epoch) || viewer_epoch != epoch || !reader.read(revision) ||
        !reader.read(map) || (map != expected_map && !(allow_clear && !map))) {
        return std::nullopt;
    }
    std::uint32_t applied{}; // Rows accepted independently when packets arrive out of order.
    if (health) {
        std::uint8_t count{};
        if (!map || map != feed.view.map || !revision || revision != feed.revision ||
            !reader.read(count) || !count || count > feed.view.enemies.size()) return std::nullopt;
        // Validate the entire sorted batch before applying any row. Death stays on the full roster path.
        std::array<std::uint32_t, MaxSharedEnemies> versions{};
        std::array<float, MaxSharedEnemies> values{};
        std::size_t row{};
        for (unsigned index = 0; index < count; ++index, ++row) {
            std::uint32_t id{};
            if (!reader.read(id)) return std::nullopt;
            while (row < feed.view.enemies.size() && feed.view.enemies[row].id < id) ++row;
            if (row == feed.view.enemies.size() || feed.view.enemies[row].id != id) return std::nullopt;
            const auto& prior = feed.view.enemies[row].health;
            if (prior.current <= 0 || stock_fish_mesh(feed.view.enemies[row].mesh) ||
                !reader.read(versions[row]) || !versions[row] ||
                !reader.scalar(values[row], prior.maximum) || values[row] <= 0) return std::nullopt;
            if (newer_epoch(versions[row], feed.health_versions[row])) applied |= std::uint32_t{1} << row;
        }
        if (!applied || !reader.empty()) return std::nullopt;
        for (std::size_t index = 0; index < feed.view.enemies.size(); ++index) {
            if (!(applied & (std::uint32_t{1} << index))) continue;
            feed.view.enemies[index].health.current = values[index];
            feed.health_versions[index] = versions[index];
        }
        return applied; // HP carries no pose, so it must not refresh combat's motion deadline.
    }
    std::uint16_t sequence{};
    std::uint8_t count{};
    if (!reader.read(sequence) || !reader.read(count)) return std::nullopt;
    const bool fades = (count & FadeRows) != 0;
    const bool angled = (count & AngledRows) != 0;
    count &= 0x3f;
    std::uint32_t orientation{};
    if (count > MaxSharedEnemies || (angled && !reader.read(orientation)) ||
        (count < 32 && (orientation >> count))) return std::nullopt;
    const auto read_angles = [&](std::size_t index, std::string_view mesh, std::array<std::uint8_t,2>& values) {
        if (!(orientation & (1u << index))) return true;
        return mesh.size()+2 <= MaxEnemyMeshPath && !stock_fish_mesh(mesh) &&
               reader.read(values[0]) && reader.read(values[1]) && (values[0] || values[1]);
    };
    const auto read_fade = [&](const EnemyVisual& enemy, std::int8_t& value) {
        return !fades || (reader.read(value) && std::abs(value) <= 100 &&
            (!value || (enemy.health.current > 0 && !story_fight(enemy.mesh) && !stock_fish_mesh(enemy.mesh))));
    };
    if (roster) {
        if (!newer_epoch(revision, feed.revision) || count > MaxSharedEnemies || (!map && count)) {
            return std::nullopt;
        }
        EnemyView next{map};
        next.enemies.reserve(count);
        std::uint32_t previous_id{}; // Strictly increasing IDs reject duplicate rows.
        bool carrying = false;
        // Only direct lobby-host rosters can finish the Deep challenge. Never accept a delegated seed.
        bool allow_battle = role_ == SessionRole::guest && !assigned_enemy_generation_ &&
                            local_.campaign == Campaign::deep;
        for (std::uint8_t index = 0; index < count; ++index) {
            EnemyVisual enemy{};
            if (!reader.read(enemy.id) || enemy.id <= previous_id || !reader.text(enemy.mesh, MaxEnemyMeshPath) ||
                (!stock_enemy_mesh(enemy.mesh) && !stock_fish_mesh(enemy.mesh) && !story_fight(enemy.mesh)) ||
                !reader.pose(enemy.pose) || !read_health_values(reader, enemy.health)) {
                return std::nullopt;
            }
            if (stock_fish_mesh(enemy.mesh) && (!(enemy.health == PlayerHealth{1.f, 1.f}) ||
                !reader.read(enemy.swim_scale) || !enemy.swim_scale || enemy.swim_scale > 250)) return std::nullopt;
            if (const auto* fight = story_fight(enemy.mesh)) {
                if (!allow_battle || local_.level != fight->level) return std::nullopt;
                allow_battle = false;
            }
            if (enemy.mesh == StockMothMesh) {
                std::uint8_t variant{};
                if (!reader.read(variant) || variant > static_cast<std::uint8_t>(MothVariant::strength_sucker)) return std::nullopt;
                enemy.moth_variant = static_cast<MothVariant>(variant);
            }
            if (enemy.mesh == StockCorpseWeeperMesh) {
                if (!reader.read(enemy.carry.serial)) return std::nullopt;
                if (enemy.carry.serial) {
                    if (carrying || enemy.health.current <= 0 || !read_captive(reader, enemy.carry) ||
                        !reader.read(enemy.carry_visit) || !enemy.carry_visit) return std::nullopt;
                    carrying = true;
                    if (role_ == SessionRole::guest && (enemy.carry.victim == local_id_ || enemy.carry.companion_slot || enemy.carry.death_serial) &&
                        enemy.carry_visit != bird_victim_visit(enemy.carry, expected_map, local_.campaign, local_id_)) {
                        enemy.carry = {};
                        enemy.carry_visit = 0;
                    }
                }
            }
            if (!read_vine_aim(reader, enemy.mesh, enemy.vine_aim) ||
                !read_angles(index, enemy.mesh, enemy.flight_angles) ||
                !read_fade(enemy, enemy.fade)) return std::nullopt;
            if (map == feed.view.map) {
                const auto previous = std::find_if(feed.view.enemies.begin(), feed.view.enemies.end(), [&](const EnemyVisual& old) {
                    return old.id == enemy.id && old.mesh == enemy.mesh && old.moth_variant == enemy.moth_variant;
                });
                if (previous != feed.view.enemies.end() &&
                    (previous->health.current > 0.0f) == (enemy.health.current > 0.0f)) {
                    enemy.animation = previous->animation;
                    enemy.settling = previous->settling;
                    enemy.landed = previous->landed;
                }
                if (previous != feed.view.enemies.end()) {
                    enemy.presentation = previous->presentation;
                    enemy.spawn_anchor = previous->spawn_anchor;
                }
            }
            previous_id = enemy.id;
            next.enemies.push_back(std::move(enemy));
        }
        if (!reader.empty()) {
            return std::nullopt;
        }
        if (allow_clear && map != feed.view.map) {
            enemy_damage_.clear();
            silkfang_traps_.clear();
            active_silkfang_bind_ = 0;
            confirmed_hits_.clear();
            shared_hit_effects_.clear();
            unconfirmed_hits_.clear();
            clear_projectiles();
        }
        feed.view = std::move(next);
        feed.revision = revision;
        feed.sequence = sequence;
        feed.motion_tick = 0;
        feed.pose_ticks.fill(0);
        feed.health_versions.fill(0);
    } else {
        if (!map || map != feed.view.map || revision != feed.revision || sequence == feed.sequence ||
            count > feed.view.enemies.size()) {
            return std::nullopt;
        }
        const auto latest = newer(sequence, feed.sequence);
        const auto distance = static_cast<std::uint16_t>(latest ? sequence - feed.sequence : feed.sequence - sequence);
        if (!latest && (distance > EnemyReorderWindow || distance > feed.motion_tick)) return std::nullopt;
        const auto tick = latest ? feed.motion_tick + distance : feed.motion_tick - distance;
        /// A row's pose and aim share one sequence number and are committed together.
        struct MotionRow {
            Pose pose{};
            std::array<std::int8_t, 2> vine_aim{};
            std::array<std::uint8_t, 2> flight_angles{};
            std::int8_t fade{};
        };
        std::array<std::optional<MotionRow>, MaxSharedEnemies> motion{}; // Wait for the whole batch to validate.
        std::size_t row{};
        for (std::size_t index = 0; index < count; ++index, ++row) {
            std::uint32_t id{};
            if (!reader.read(id)) return std::nullopt;
            while (row < feed.view.enemies.size() && feed.view.enemies[row].id < id) ++row;
            if (row == feed.view.enemies.size() || id != feed.view.enemies[row].id) return std::nullopt;
            MotionRow sample;
            const auto& enemy = feed.view.enemies[row];
            if (!reader.scalar(sample.pose.x, CoordinateLimit) || !reader.scalar(sample.pose.y, CoordinateLimit) ||
                !reader.scalar(sample.pose.z, CoordinateLimit) || !reader.scalar(sample.pose.yaw, YawLimit) ||
                !read_vine_aim(reader, enemy.mesh, sample.vine_aim) ||
                !read_angles(index, enemy.mesh, sample.flight_angles) ||
                !read_fade(enemy, sample.fade)) {
                return std::nullopt;
            }
            /// Reliable phase changes can arrive ahead of older unreliable fall poses.
            if (enemy.health.current > 0.0f || stock_airborne_enemy_death(enemy)) motion[row] = sample;
        }
        if (!reader.empty()) {
            return std::nullopt;
        }
        for (std::size_t index = 0; index < feed.view.enemies.size(); ++index) {
            if (motion[index] && tick > feed.pose_ticks[index]) {
                feed.pose_ticks[index] = tick;
                applied |= std::uint32_t{1} << index;
                feed.view.enemies[index].pose = motion[index]->pose;
                feed.view.enemies[index].vine_aim = motion[index]->vine_aim;
                feed.view.enemies[index].flight_angles = motion[index]->flight_angles;
                feed.view.enemies[index].fade = motion[index]->fade;
            }
        }
        if (!latest) return applied ? std::optional(applied) : std::nullopt; // Late rows cannot refresh the feed.
        feed.sequence = sequence;
        feed.motion_tick = tick;
    }
    feed.received_at = now_ms_;
    return applied;
}

const EnemyVisual* Session::receive_enemy_detail(EnemyFeed& feed, MapId expected_map, std::uint32_t epoch,
        const std::uint8_t* bytes, std::size_t size, bool reliable) {
    if (!reliable || !expected_map || feed.view.map != expected_map) {
        return nullptr;
    }
    Reader reader(bytes + 1, size - 1);
    std::uint32_t viewer_epoch{}, revision{}, id{};
    MapId map{};
    if (!reader.read(viewer_epoch) || viewer_epoch != epoch || !reader.read(revision) ||
        revision != feed.revision || !reader.read(map) || map != feed.view.map || !reader.read(id) || !id) {
        return nullptr;
    }
    const auto enemy = std::find_if(feed.view.enemies.begin(), feed.view.enemies.end(),
                                    [id](const EnemyVisual& candidate) { return candidate.id == id; });
    if (enemy == feed.view.enemies.end() || stock_fish_mesh(enemy->mesh)) {
        return nullptr;
    }
    if (static_cast<Kind>(bytes[0]) == Kind::enemy_spawn_anchor) {
        if (reader.empty()) {
            enemy->spawn_anchor.reset();
            return &*enemy;
        }
        EnemySpawnAnchor anchor;
        if (!reader.text(anchor.placement) || !reader.text(anchor.enemy_class) ||
            !reader.pose(anchor.actor_pose) || !reader.pose(anchor.mesh_pose) || !reader.read(anchor.status_id) ||
            (!reader.empty() && (!reader.read(anchor.raid_rider) || !anchor.raid_rider || !reader.read(anchor.raid_slot))) ||
            !reader.empty() || enemy->health.current <= 0 || !valid_enemy_anchor(anchor)) return nullptr;
        enemy->spawn_anchor = std::make_shared<const EnemySpawnAnchor>(std::move(anchor));
        return &*enemy;
    }
    if (static_cast<Kind>(bytes[0]) == Kind::enemy_presentation) {
        if (reader.empty()) {
            enemy->presentation.reset();
            return &*enemy;
        }
        EnemyPresentation assets;
        if (!reader.text(assets.sound_bank)) return nullptr;
        for (auto& cue : assets.impacts) if (!reader.text(cue)) return nullptr;
        if (!reader.text(assets.blood) || !reader.text(assets.death) || !reader.scalar(assets.death_position, 600.0f) ||
            !reader.scalar(assets.max_draw_distance, MaxEnemyDrawDistance)) return nullptr;
        if (!reader.empty() && *reader.current() == 0) {
            std::uint8_t marker{};
            if (!reader.read(marker) || !reader.read(assets.scale_percent) || !reader.read(assets.material_id) ||
                (assets.scale_percent == 100 && !assets.material_id)) return nullptr;
        }
        if (!reader.empty() && *reader.current() == EnemyGaugeMarker) {
            std::uint8_t marker{};
            if (!reader.read(marker) || !reader.read(assets.gauge_id) || !reader.read(assets.gauge_z) ||
                !reader.read(assets.gauge_site) || (!assets.gauge_id && !assets.gauge_site)) return nullptr;
        }
        if (!reader.empty() && *reader.current() == SplitjawBattleMarker) {
            std::uint8_t marker{};
            if (!reader.read(marker) || enemy->mesh != StockSplitjawMesh) return nullptr;
            assets.splitjaw_battle = true;
        }
        if (!reader.empty() && *reader.current() == MovementMarker) {
            auto& shape = assets.movement.emplace();
            std::uint8_t marker{}, blocks{};
            if (!reader.read(marker) || !reader.read(blocks) || blocks > 1 ||
                !reader.read(shape.radius) || !reader.read(shape.half)) return nullptr;
            shape.mesh_blocks = blocks != 0;
            for (auto& axis : shape.offset) if (!reader.read(axis)) return nullptr;
            if (!shape.valid()) return nullptr;
        }
        if (!reader.empty()) {
            EnemyPoisonEffect poison{};
            std::uint8_t color{};
            if (!reader.read(color) || !reader.text(poison.socket, MaxEnemyPoisonSocket)) return nullptr;
            poison.color = static_cast<EnemyPoisonColor>(color);
            for (auto& scale : poison.scale) if (!reader.scalar(scale, MaxEnemyPoisonScale)) return nullptr;
            for (auto& cloud : poison.clouds) {
                for (auto* group : {&cloud.size, &cloud.velocity, &cloud.acceleration}) {
                    for (auto& value : *group) if (!reader.scalar(value, MaxEnemyPoisonParam)) return nullptr;
                }
                if (!reader.scalar(cloud.radius, MaxEnemyPoisonParam)) return nullptr;
            }
            for (auto& value : poison.ring_size) if (!reader.scalar(value, MaxEnemyPoisonParam)) return nullptr;
            assets.poison = std::move(poison);
        }
        if (!reader.empty() || !valid_enemy_presentation(assets, enemy->mesh)) return nullptr;
        if (!enemy->presentation || !(*enemy->presentation == assets)) {
            enemy->presentation = std::make_shared<const EnemyPresentation>(std::move(assets));
        }
        return &*enemy;
    }
    if (enemy->landed) return nullptr; // The roster gives a new life a fresh identity.
    if (reader.empty()) {
        enemy->animation.reset();
        enemy->settling = false;
        return &*enemy;
    }
    Pose impact{};
    std::array<std::uint8_t, 2> angles{};
    std::uint8_t phase{};
    std::uint16_t sequence{};
    if (!*reader.current()) {
        std::uint8_t marker{};
        if (enemy->health.current != 0 || !reader.read(marker) || !reader.read(phase) ||
            (phase != 1 && phase != 2) || (phase == 1 && !reader.read(sequence)) ||
            !reader.scalar(impact.x, CoordinateLimit) ||
            !reader.scalar(impact.y, CoordinateLimit) || !reader.scalar(impact.z, CoordinateLimit) ||
            !reader.scalar(impact.yaw, YawLimit) || !reader.read(angles[0]) || !reader.read(angles[1])) return nullptr;
    }
    std::shared_ptr<const ActionAnimation> animation;
    if (!read_action(reader, animation, enemy->mesh)) return nullptr;
    if (phase) {
        if (!animation || animation->looping || stock_fall_phase(enemy->mesh, animation->asset) != FallPhase::end)
            return nullptr;
        // A reliable landing section can cross unreliable poses in either direction.
        // Fence only this enemy's motion. Other rows may still use older batches.
        auto& last = feed.pose_ticks[enemy - feed.view.enemies.begin()];
        const auto tick = newer(sequence, feed.sequence) ?
            feed.motion_tick + static_cast<std::uint16_t>(sequence - feed.sequence) :
            feed.motion_tick - std::min<std::uint64_t>(feed.motion_tick, static_cast<std::uint16_t>(feed.sequence - sequence));
        if (phase == 2 || tick >= last) {
            enemy->pose = impact;
            enemy->flight_angles = angles;
            if (phase == 1) last = tick;
        }
    }
    enemy->settling = phase == 1;
    enemy->landed = phase == 2;
    enemy->animation = std::move(animation);
    return &*enemy;
}

bool Session::local_enemy_owner() const {
    if (retry_enemy_map_) return true;
    if (!local_.map) return false;
    if (role_ == SessionRole::guest)
        return admitted_ && assigned_enemy_owner_ == local_id_ && assigned_enemy_generation_ && !awaiting_enemy_seed_;
    const auto map = enemy_maps_.find({local_.campaign, local_.map});
    return role_ == SessionRole::host && map != enemy_maps_.end() && map->second.owner == local_id_;
}

PeerId Session::remote_enemy_owner() const {
    if (role_ == SessionRole::guest && admitted_) {
        if (awaiting_enemy_seed_) return host_peer_;
        if (assigned_enemy_owner_) return assigned_enemy_owner_ == local_id_ ? 0 : assigned_enemy_owner_;
        return enemy_authority_map() ? host_peer_ : 0;
    }
    const auto map = enemy_maps_.find({local_.campaign, local_.map});
    return map != enemy_maps_.end() && map->second.owner != local_id_ ? map->second.owner : 0;
}

std::uint32_t Session::enemy_owner_generation() const {
    if (role_ == SessionRole::guest) return assigned_enemy_generation_;
    const auto map = enemy_maps_.find({local_.campaign, local_.map});
    return map != enemy_maps_.end() && map->second.owner != local_id_ ? map->second.generation : 0;
}

std::uint32_t Session::bird_victim_visit(const BirdCarry& carry, MapId map, Campaign campaign, PeerId viewer) const {
    if (carry.death_serial) {
        if (!carry_dead_) return 0;
        for (const auto& record : bodies_) {
            const auto& body = record.body;
            if (same_body(body, carry) && body.map == map && body.campaign == campaign && !body.spent && !record.expired(now_ms_))
                return body.visit;
        }
        return 0;
    }
    const auto victim = carry.victim;
    if (victim == local_id_) {
        if (local_.map != map || local_.campaign != campaign || (local_health_ && local_health_->current <= 0) ||
            !has_captive(local_.companions, carry)) return 0;
        return viewer == victim ? local_.epoch : local_appearance_;
    }
    const auto health = peer_health_.find(victim);
    if (health != peer_health_.end() && health->second.current <= 0) return 0;
    if (role_ == SessionRole::guest) {
        const auto seen = replicas_.find(victim);
        return seen != replicas_.end() && seen->second.map == map && has_captive(seen->second.companions, carry) ?
            seen->second.epoch : 0;
    }
    const auto found = guests_.find(victim);
    if (found == guests_.end() || found->second.presence.map != map || found->second.presence.campaign != campaign ||
        !has_captive(found->second.presence.companions, carry)) return 0;
    return viewer == victim ? found->second.presence.epoch : found->second.appearance;
}

void Session::refresh_companion_carry(PeerId subject, const Presence& presence) {
    EnemyFeed* feed{};
    if (role_ == SessionRole::host) {
        const auto map = enemy_maps_.find({presence.campaign, presence.map});
        if (map != enemy_maps_.end() && map->second.owner != local_id_) feed = &map->second.feed;
    } else if (role_ == SessionRole::guest && !local_enemy_owner()) {
        feed = &enemy_feed_;
    }
    if (!feed) return; // A simulator publishes its own release on its next observation.
    for (auto& enemy : feed->view.enemies) {
        if (!enemy.carry.death_serial && enemy.carry.victim == subject && enemy.carry.companion_slot && !has_captive(presence.companions, enemy.carry)) {
            enemy.carry = {};
            enemy.carry_visit = 0;
        }
    }
}

namespace {
/// A zero projectile serial denotes a release requested by the physically constrained victim itself.
std::vector<std::uint8_t> bird_contact_packet(std::uint32_t epoch, MapId map, PeerId owner,
                                              std::uint32_t generation, const BirdShot& shot) {
    auto bytes = packet(Kind::bird_shot);
    append(bytes, epoch);
    append(bytes, map);
    append(bytes, owner);
    append(bytes, generation);
    append(bytes, shot.enemy);
    append_captive(bytes, shot.carry);
    append(bytes, shot.carry.serial);
    append(bytes, shot.attack);
    append(bytes, shot.shooter);
    return bytes;
}
}

bool Session::report_bird_shot(std::uint32_t enemy, BirdCarry carry, std::uint32_t attack) {
    if (!newer_epoch(attack, submitted_bird_shot_) || !can_shoot_carrier(local_.held_item.get())) return false;
    if (!submit_bird_contact({enemy, carry, attack, local_id_})) return false;
    submitted_bird_shot_ = attack;
    return true;
}

bool Session::abort_bird_carry(std::uint32_t enemy, BirdCarry carry) {
    return !carry.death_serial && carry.victim == local_id_ && submit_bird_contact({enemy, carry, 0, local_id_});
}

bool Session::submit_bird_contact(const BirdShot& shot) {
    const auto owner = remote_enemy_owner();
    if (!owner || overflowed_ || !local_.map || !has_bird_carry(visible_enemies(), shot)) return false;
    const auto generation = enemy_owner_generation();
    if (role_ == SessionRole::host) return route_bird_shot(shot, local_, owner, generation);
    const auto host = replicas_.find(host_peer_);
    if (!admitted_ || (!generation && host == replicas_.end()) || outbox_.size() >= GuestOutboxLimit) return false;
    auto bytes = bird_contact_packet(local_.epoch, local_.map, owner, generation ? generation : host->second.epoch, shot);
    enqueue(host_peer_, true, std::move(bytes));
    return true;
}

bool Session::route_bird_shot(BirdShot shot, const Presence& shooter, PeerId owner, std::uint32_t generation) {
    const auto found = enemy_maps_.find({shooter.campaign, shooter.map});
    if (found == enemy_maps_.end() || !owner || found->second.owner != owner || shot.shooter == owner ||
        (shot.attack ? !can_shoot_carrier(shooter.held_item.get()) : shot.carry.death_serial || shot.carry.victim != shot.shooter)) return false;
    auto& map = found->second;
    const auto scope = owner == local_id_ ? local_appearance_ : map.generation;
    const auto& view = owner == local_id_ ? enemy_feed_.view : map.feed.view;
    if (generation != scope || view.map != shooter.map || !has_bird_carry(view, shot) ||
        (map.dropping_enemy == shot.enemy && map.dropping_carry == shot.carry.serial) ||
        !bird_victim_visit(shot.carry, shooter.map, shooter.campaign, owner) ||
        !bird_victim_visit(BirdCarry{shot.shooter}, shooter.map, shooter.campaign, owner)) return false;
    if (owner == local_id_) {
        bird_shots_.assign(1, shot);
    } else {
        if (outbox_.size() >= HostOutboxLimit) return false;
        if (!enqueue(owner, true, bird_contact_packet(map.owner_epoch, shooter.map, owner, generation, shot))) return false;
    }
    map.dropping_enemy = shot.enemy;
    map.dropping_carry = shot.carry.serial;
    return true;
}

void Session::receive_bird_shot(PeerId sender, const std::uint8_t* bytes, std::size_t size, bool reliable) {
    if (!reliable) return;
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, generation{};
    MapId map{};
    PeerId owner{};
    BirdShot shot{};
    if (!reader.read(epoch) || !reader.read(map) || !map || !reader.read(owner) || !reader.read(generation) || !generation ||
        !reader.read(shot.enemy) || !read_captive(reader, shot.carry) || !reader.read(shot.carry.serial) ||
        !reader.read(shot.attack) || !reader.read(shot.shooter) || !shot.shooter || !reader.empty()) return;
    if (role_ == SessionRole::host) {
        const auto found = guests_.find(sender);
        if (found == guests_.end() || sender != shot.shooter) return;
        auto& guest = found->second;
        if (guest.presence.epoch != epoch || guest.presence.map != map ||
            (shot.attack && !newer_epoch(shot.attack, guest.last_bird_shot))) return;
        if (route_bird_shot(shot, guest.presence, owner, generation) && shot.attack) guest.last_bird_shot = shot.attack;
    } else if (sender == host_peer_ && local_enemy_owner() && owner == local_id_ && map == local_.map && epoch == local_.epoch &&
               assigned_enemy_generation_ == generation && has_bird_carry(enemy_feed_.view, shot)) {
        bird_shots_.assign(1, shot);
    }
}

std::vector<BirdShot> Session::take_bird_shots() {
    return std::exchange(bird_shots_, {});
}

void Session::send_festive_rule(PeerId viewer) {
    auto bytes = packet(Kind::festive_rule);
    append(bytes, festive_revision_);
    append(bytes, static_cast<std::uint8_t>(festive_hats_));
    enqueue(viewer, true, std::move(bytes));
}

void Session::set_festive_hats(bool active) {
    if (role_ != SessionRole::host || festive_hats_ == active) return;
    festive_hats_ = active;
    advance(festive_revision_);
    for (const auto& member : guests_) send_festive_rule(member.first);
}

void Session::send_body_rule(PeerId viewer) {
    auto bytes = packet(Kind::bird_body_rule);
    append(bytes, body_rule_revision_);
    append(bytes, static_cast<std::uint8_t>(carry_dead_));
    enqueue(viewer, true, std::move(bytes));
}

void Session::set_carry_dead(bool enabled) {
    if (role_ != SessionRole::host || carry_dead_ == enabled) return;
    carry_dead_ = enabled;
    advance(body_rule_revision_);
    if (!enabled) { std::erase_if(bodies_, [](const BodyRecord& r) { return r.body.companion_slot != 0; }); clear_missing_body_grips(); }
    for (const auto& [peer, guest] : guests_) send_body_rule(peer);
}

void Session::clear_missing_body_grips() {
    const auto clear = [&](EnemyFeed& feed, Campaign campaign) {
        for (auto& row : feed.view.enemies) {
            if (row.carry.death_serial && !bird_victim_visit(row.carry, feed.view.map, campaign, local_id_)) {
                row.carry = {};
                row.carry_visit = 0;
            }
        }
    };
    // The local simulation publishes its release normally. Only cached or displayed grips are cleared here.
    if (!local_enemy_owner()) clear(enemy_feed_, local_.campaign);
    for (auto& [key, map] : enemy_maps_) if (map.owner != local_id_) clear(map.feed, key.first);
}

std::vector<BirdBody> Session::bird_bodies() const {
    std::vector<BirdBody> result;
    if (!local_.map) return result;
    for (const auto& record : bodies_) {
        if ((record.body.companion_slot || record.body.owner != local_id_) && record.body.map == local_.map && record.body.campaign == local_.campaign && !record.expired(now_ms_))
            result.push_back(record.body);
    }
    return result;
}

void Session::send_bird_body(PeerId viewer, std::uint32_t epoch, const BirdBody& body, std::uint32_t remaining_ms) {
    auto bytes = packet(Kind::bird_body);
    append(bytes, body_rule_revision_);
    append(bytes, epoch);
    append(bytes, body.map);
    append_captive(bytes, {body.owner, 0, body.companion_slot, body.companion_instance, body.death_serial});
    append(bytes, body.visit);
    append(bytes, remaining_ms);
    if (remaining_ms) {
        append(bytes, static_cast<std::uint8_t>(body.spent));
        append_pose(bytes, body.pose);
        append_assets(bytes, *body.assets);
    }
    enqueue(viewer, true, std::move(bytes));
}

// The host already has a validated appearance, pose and reliable life state.
// No second client death report is needed, even when a pawn vanishes during Retry.
void Session::player_body(PeerId peer, const Presence& source, std::uint32_t appearance, bool dead) {
    if (dead) {
        BirdBody body{};
        body.owner = peer;
        body.death_serial = appearance;
        body.map = source.map;
        body.campaign = source.campaign;
        body.pose = source.pose;
        record_bird_body(body, source, appearance);
        return;
    }
    const auto removed = std::erase_if(bodies_, [&](const BodyRecord& record) {
        const auto& body = record.body;
        if (body.owner != peer || body.companion_slot) return false;
        for (const auto& [viewer, guest] : guests_)
            if (viewer != peer && guest.presence.map == body.map && guest.presence.campaign == body.campaign)
                send_bird_body(viewer, guest.presence.epoch, body, 0);
        return true;
    });
    if (removed) clear_missing_body_grips();
}

bool Session::record_bird_body(BirdBody body, const Presence& source, std::uint32_t appearance) {
    const BirdCarry target{body.owner, 0, body.companion_slot, body.companion_instance, body.death_serial};
    if ((!carry_dead_ && body.companion_slot) || !appearance || !source.map || body.map != source.map || body.campaign != source.campaign ||
        !body.death_serial || !valid_sample(body.pose) || !has_captive(source.companions, target)) return false;
    const auto* seat = body.companion_slot ? &source.companions[body.companion_slot - 1] : nullptr;
    body.assets = seat ? seat->assets : source.appearance_assets;
    if (!body.assets || body.assets->meshes.front().empty()) return false;
    const auto& anchor = seat ? seat->pose : source.pose;
    if (loot_distance_squared(body.pose, anchor) > 1000.0f * 1000.0f) body.pose = anchor;
    std::size_t count{};
    for (const auto& record : bodies_) {
        const auto& other = record.body;
        if (other.map != body.map || other.campaign != body.campaign) continue;
        ++count;
        if (other.owner == body.owner && other.visit == appearance && other.companion_slot == body.companion_slot &&
            other.companion_instance == body.companion_instance) return false;
    }
    if (count >= MaxBodiesPerMap) return false;
    body.visit = appearance;
    body.spent = false;
    body.pose.velocity = {};
    bodies_.push_back({body, now_ms_ + BodyLifetimeMs});
    for (const auto& [viewer, guest] : guests_) {
        if (guest.presence.map == body.map && guest.presence.campaign == body.campaign)
            send_bird_body(viewer, guest.presence.epoch, body, BodyLifetimeMs);
    }
    return true;
}

bool Session::report_bird_body(const BirdBody& native) {
    if (!carry_dead_ || !native.companion_slot || !local_.map || (native.owner && native.owner != local_id_) || native.map != local_.map ||
        native.campaign != local_.campaign || !newer_epoch(native.death_serial, local_body_serial_) || !valid_sample(native.pose)) return false;
    BirdBody body = native;
    body.owner = local_id_;
    const BirdCarry target{local_id_, 0, body.companion_slot, body.companion_instance, body.death_serial};
    if (!has_captive(local_.companions, target)) return false;
    if (role_ == SessionRole::host) {
        if (!record_bird_body(body, local_, local_appearance_)) return false;
    } else {
        if (role_ != SessionRole::guest || !admitted_ || !host_peer_ || overflowed_ || outbox_.size() >= GuestOutboxLimit) return false;
        auto bytes = packet(Kind::bird_body);
        append(bytes, body_rule_revision_);
        append(bytes, local_.epoch);
        append(bytes, local_.map);
        append_captive(bytes, target);
        append_pose(bytes, body.pose);
        enqueue(host_peer_, true, std::move(bytes));
    }
    local_body_serial_ = body.death_serial;
    return true;
}

void Session::receive_bird_body(PeerId sender, const std::uint8_t* bytes, std::size_t size, bool reliable) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t revision{}, epoch{};
    BirdCarry target;
    BirdBody body;
    if (!reliable || !reader.read(revision) || revision != body_rule_revision_ ||
        !reader.read(epoch) || !epoch || !reader.read(body.map) || !body.map ||
        !read_captive(reader, target) || !target.death_serial) return;
    if ((!carry_dead_ && target.companion_slot) || (role_ == SessionRole::host && !target.companion_slot)) return;
    body.owner = target.victim;
    body.companion_slot = target.companion_slot;
    body.companion_instance = target.companion_instance;
    body.death_serial = target.death_serial;
    if (role_ == SessionRole::host) {
        const auto found = guests_.find(sender);
        if (found == guests_.end() || sender != body.owner) return;
        auto& guest = found->second;
        if (epoch != guest.presence.epoch || !newer_epoch(body.death_serial, guest.last_body_serial) ||
            !reader.pose(body.pose) || !reader.empty()) return;
        body.campaign = guest.presence.campaign;
        if (record_bird_body(body, guest.presence, guest.appearance)) guest.last_body_serial = body.death_serial;
        return;
    }
    std::uint32_t ttl{};
    if (!admitted_ || sender != host_peer_ || epoch != local_.epoch || body.map != local_.map ||
        !reader.read(body.visit) || !body.visit || !reader.read(ttl) || ttl > BodyLifetimeMs) return;
    const auto found = std::find_if(bodies_.begin(), bodies_.end(), [&](const BodyRecord& row) {
        return same_body(row.body, target) && row.body.visit == body.visit;
    });
    if (!ttl) {
        if (reader.empty() && found != bodies_.end()) { bodies_.erase(found); clear_missing_body_grips(); }
        return;
    }
    std::uint8_t spent{};
    if (!reader.read(spent) || spent > 1 || !reader.pose(body.pose) || !(body.assets = read_assets(reader))) return;
    body.campaign = local_.campaign;
    body.spent = spent != 0;
    if (found != bodies_.end()) *found = {std::move(body), now_ms_ + ttl};
    else if (bodies_.size() < MaxBodiesPerMap) bodies_.push_back({std::move(body), now_ms_ + ttl});
}

void Session::settle_bird_body(BirdCarry prior, const Pose& pose, const EnemyView& after, Campaign campaign) {
    if (!prior.death_serial) return;
    const auto* next = corpse_carrier(after);
    if (next && next->carry == prior) return;
    for (auto& record : bodies_) {
        auto& body = record.body;
        if (!same_body(body, prior) || body.campaign != campaign || body.spent || record.expired(now_ms_)) continue;
        body.spent = true;
        body.pose = pose;
        body.pose.velocity = {};
        for (const auto& [viewer, guest] : guests_) {
            if (guest.presence.map == body.map && guest.presence.campaign == campaign)
                send_bird_body(viewer, guest.presence.epoch, body, record.body.companion_slot ? static_cast<std::uint32_t>(record.expires - now_ms_) : BodyLifetimeMs);
        }
        return;
    }
}

void Session::freeze_survivors(EnemyFeed& feed, MapId map) {
    feed.view.map = map;
    auto& rows = feed.view.enemies;
    erase_matching(rows, [](const EnemyVisual& enemy) {
        return enemy.health.current <= 0 || story_fight(enemy.mesh) || temporary_wolf(enemy);
    });
    for (auto& row : rows) {
        row.pose.velocity = {};
        row.fade = 0; // The former world's timeline cannot hide the adopted resident.
        // Looping locomotion survives a handoff. Never replay a previous attack.
        if (row.animation && !row.animation->looping) row.animation.reset();
        row.carry = {};
        row.carry_visit = 0;
    }
    advance(feed.revision); // Fences motion and combat from the previous simulation.
    feed.health_versions.fill(0);
    feed.sequence = 0;
    feed.motion_tick = 0;
    feed.pose_ticks.fill(0);
}

void Session::update_retry_owner(PeerId peer, const Presence& after, bool hold) {
    if (!hold) {
        for (auto& [key, map] : enemy_maps_) {
            if (map.retry_origin == peer && map.owner != peer) map.retry_origin = 0;
        }
    }
    const auto held = std::find_if(enemy_maps_.begin(), enemy_maps_.end(), [peer](const auto& entry) {
        return entry.second.owner == peer;
    });
    if (held == enemy_maps_.end()) return;
    auto& map = held->second;
    if (hold) {
        map.retrying = true;
        map.retry_origin = peer;
        auto& feed = peer == local_id_ && !map.handoff ? enemy_feed_ : map.feed;
        if (const auto* prior = corpse_carrier(feed.view)) settle_bird_body(prior->carry, prior->pose, {}, held->first.first);
        freeze_survivors(feed, held->first.second);
        if (peer == local_id_ && map.handoff) enemy_feed_ = feed;
        map.relay_sequence = 0;
        for (auto& [viewer, guest] : guests_) {
            if (viewer == peer || EnemyMapKey{guest.presence.campaign, guest.presence.map} != held->first) continue;
            const auto generation = peer == local_id_ ? 0 : map.generation;
            send_enemies(feed, viewer, guest.presence.epoch, true, 0, generation);
            for (const auto& enemy : feed.view.enemies) {
                send_enemy_action(feed, viewer, guest.presence.epoch, enemy, generation); // Keep loops, clear spent attacks.
                if (enemy.presentation) send_enemy_presentation(feed, viewer, guest.presence.epoch, enemy, generation);
            }
            if (!generation) guest.enemy_revision = feed.revision;
            guest.first_enemy_revision = 0; // Hits only reopen with a live, post-retry baseline.
        }
    } else if (map.retrying) {
        map.retrying = false;
        map.retry_origin = 0;
        map.raid.budget_at = now_ms_;
        map.raid.inherit_stock = false;
        if (EnemyMapKey{after.campaign, after.map} == held->first) map.owner_epoch = after.epoch;
    }
}

const Session::EnemyMap* Session::visiting_map() const {
    if (role_ != SessionRole::host || !local_.map || !local_appearance_) return nullptr;
    const auto found = enemy_maps_.find({local_.campaign, local_.map});
    if (found == enemy_maps_.end()) return nullptr;
    const auto& map = found->second;
    return map.owner && map.owner != local_id_ && map.host_view == local_appearance_ ? &map : nullptr;
}

void Session::handoff_departing_owner(PeerId peer, const Presence& visit, std::uint32_t generation) {
    if (role_ != SessionRole::host || !visit.map || !visit.epoch) return;
    const EnemyMapKey key{visit.campaign, visit.map};
    const auto found = enemy_maps_.find(key);
    if (found == enemy_maps_.end()) return;
    auto& map = found->second;
    if (map.owner != peer || map.owner_epoch != visit.epoch || map.retrying || map.retry_origin || map.handoff ||
        generation != (peer == local_id_ ? 0 : map.generation)) return;
    const auto& source = peer == local_id_ ? enemy_feed_ : map.feed;
    if (!source.revision || source.view.map != visit.map) return;

    if (peer != local_id_ && local_.epoch && EnemyMapKey{local_.campaign, local_.map} == key &&
        local_health_ && local_health_->current > 0.f && !active_peer_restore_) {
        begin_enemy_handoff(key, map, source, local_id_, local_.epoch, true);
        return;
    }
    for (const auto& [other, guest] : guests_) {
        const auto& p = guest.presence;
        if (other == peer || !p.epoch || !guest.appearance || guest.pending_restore_serial ||
            EnemyMapKey{p.campaign, p.map} != key || guest.enemy_owner_generation != generation) continue;
        const auto hp = peer_health_.find(other);
        if (hp == peer_health_.end() || hp->second.current <= 0.f) continue;
        begin_enemy_handoff(key, map, source, other, p.epoch, true);
        return;
    }
}

void Session::begin_enemy_handoff(const EnemyMapKey& key, EnemyMap& map, const EnemyFeed& source,
                                  PeerId successor, std::uint32_t successor_epoch, bool anchored_only) {
    EnemyFeed seed = source;
    freeze_survivors(seed, key.second);
    if (anchored_only) {
        // Ordinary departures can transfer only placements the successor can rebind.
        erase_matching(seed.view.enemies, [](const EnemyVisual& row) {
            const auto* anchor = row.spawn_anchor.get();
            return !anchor || !valid_enemy_anchor(*anchor) ||
                   loot_distance_squared(anchor->actor_pose, anchor->mesh_pose) > 1000.f * 1000.f;
        });
        if (seed.view.enemies.empty()) return;
    }
    if (const auto* carrying = corpse_carrier(source.view)) {
        settle_bird_body(carrying->carry, carrying->pose, {}, key.first);
    }
    // Delegated packets have a fresh generation. Direct host packets rely on the roster
    // revision alone to reject old motion still in flight to guests who stayed on the map.
    seed.revision = successor == local_id_ ? advance(enemy_feed_.revision) : 1;
    const auto retry_origin = map.retry_origin;
    auto ropes = std::move(map.ropes);
    auto times = std::move(map.raid.times);
    map = EnemyMap{successor, successor_epoch, advance(enemy_owner_counter_), std::move(seed), 0};
    map.raid = {std::move(times), now_ms_};
    map.ropes = std::move(ropes);
    map.handoff = true;
    map.retry_origin = retry_origin;
    if (successor == local_id_) {
        // Retire only the old viewer's delta bases before accepting local captures.
        if (displayed_loot_.map == key.second) {
            auto earned = std::move(loot_grants_);
            clear_loot();
            loot_grants_ = std::move(earned);
        }
        stage_ropes(map);
        enemy_feed_ = map.feed;
        enemy_restore_seed_ = map.feed.view;
        enemy_publish_slot_.reset();
        awaiting_enemy_census_ = true;
    } else if (retry_enemy_map_ && *retry_enemy_map_ == key) {
        retry_enemy_map_.reset(); // The dead lobby host yielded just this map.
    }
}

bool Session::map_viewer_ready() const {
    if (const auto* map = visiting_map()) return !map->retrying && !map->handoff && map->feed.view.map == local_.map;
    return role_ == SessionRole::guest && admitted_ && host_peer_ && !awaiting_enemy_seed_ &&
           assigned_enemy_owner_ != local_id_;
}

std::uint32_t Session::map_appearance(PeerId peer) const {
    if (role_ == SessionRole::host) {
        const auto guest = guests_.find(peer);
        return guest != guests_.end() && guest->second.presence.map == local_.map &&
               guest->second.presence.campaign == local_.campaign ? guest->second.appearance : 0;
    }
    const auto it = replicas_.find(peer);
    return it != replicas_.end() && it->second.map == local_.map ? it->second.epoch : 0;
}

bool Session::runs_map() const {
    return (role_ == SessionRole::host && !remote_enemy_owner()) ||
        (local_enemy_owner() && local_.map && !retry_enemy_map_ && !awaiting_enemy_census_);
}

std::map<PeerId, Session::Guest>& Session::map_viewers() {
    return role_ == SessionRole::host ? guests_ : map_viewers_;
}

namespace {
std::vector<std::uint8_t> map_header(std::uint32_t generation, PeerId peer) {
    auto bytes = packet(Kind::map_event);
    append(bytes, generation);
    append(bytes, peer);
    return bytes;
}
} // namespace

bool Session::send_map_event(PeerId peer, std::vector<std::uint8_t> bytes) {
    if (role_ == SessionRole::host && !peer) {
        // The lobby host is a viewer on an already occupied map. Use the same
        // public visit ID and request format as a relayed viewer.
        const auto* map = visiting_map();
        if (!map || !map_viewer_ready() || bytes.empty() || !map_request(static_cast<Kind>(bytes[0]))) return false;
        Reader request(bytes.data()+1, bytes.size()-1);
        std::uint32_t epoch{};
        if (!request.read(epoch) || epoch != local_.epoch) return false;
        auto out = map_header(map->generation, local_id_);
        append(out, bytes[0]);
        append(out, local_appearance_);
        out.insert(out.end(), request.current(), request.current()+request.remaining());
        if (static_cast<Kind>(bytes[0]) == Kind::loot_claim)
            append(out, static_cast<std::uint8_t>(loot_tool_ready(LootKind::ore, local_.held_item.get(), latest_local_stock_.get())));
        return enqueue(map->owner, true, std::move(out));
    }
    if (role_ == SessionRole::host || !assigned_enemy_generation_) return enqueue(peer, true, std::move(bytes));
    const bool owner = assigned_enemy_owner_ == local_id_;
    if (!admitted_ || !assigned_enemy_owner_ || awaiting_enemy_seed_ || !local_.map ||
        (owner ? !runs_map() || !map_viewers_.count(peer) : peer != host_peer_)) return false;
    auto out = map_header(assigned_enemy_generation_, owner ? peer : 0);
    out.insert(out.end(), bytes.begin(), bytes.end());
    return enqueue(host_peer_, true, std::move(out));
}

/// Relay only between the current owner and a viewer of the same campaign and map.
/// Private visit epochs never leave the lobby. The owner sees the viewer's public appearance.
void Session::receive_map_event(PeerId sender, const std::uint8_t* bytes, std::size_t size) {
    Reader message(bytes + 1, size - 1);
    std::uint32_t generation{}, epoch{};
    PeerId peer{};
    if (!message.read(generation) || !generation || !message.read(peer) || message.empty()) return;
    const auto* inner = message.current();
    const auto length = message.remaining();
    std::uint8_t opcode{};
    if (!message.read(opcode) || !message.read(epoch) || !epoch) return;
    const auto kind = static_cast<Kind>(opcode);
    if (role_ == SessionRole::host) {
        const auto from = guests_.find(sender);
        if (from == guests_.end() || from->second.enemy_owner_generation != generation) return;
        const auto& visit = from->second.presence;
        const auto found = enemy_maps_.find({visit.campaign, visit.map});
        if (!visit.map || found == enemy_maps_.end()) return;
        const auto& map = found->second;
        if (map.generation != generation || map.retrying || map.handoff || !map.feed.view.map) return;
        const bool request = sender != map.owner;
        if (request ? peer || !map_request(kind) : peer == sender || !map_result(kind)) return;
        if (kind == Kind::enemy_damage) {
            auto check = message;
            MapId world{};
            std::uint32_t serial{}, enemy{};
            if (!check.read(world) || world != visit.map || !check.read(serial) || !serial || !check.read(enemy) ||
                std::none_of(map.feed.view.enemies.begin(), map.feed.view.enemies.end(),
                    [enemy](const EnemyVisual& row) { return row.id == enemy && !stock_fish_mesh(row.mesh); })) return;
        }
        if (!request && peer == local_id_) {
            if (visiting_map() != &map || epoch != local_appearance_ || visit.epoch != map.owner_epoch ||
                visit.level != local_.level || !map_viewer_ready()) return;
            auto result = packet(kind);
            append(result, local_.epoch);
            result.insert(result.end(), message.current(), message.current()+message.remaining());
            receive_map_result(result.data(), result.size(), true);
            return;
        }
        // Only an authenticated owner may complete the exact request the lobby forwarded.
        // The claimant may already have disconnected before this durable result arrives.
        if (kind == Kind::loot_grant && !request) {
            MapId location{};
            std::uint32_t id{};
            std::uint8_t count{};
            if (!message.read(location) || location != visit.map || !message.read(id) ||
                !message.read(count) || count > MaxLootStacks) return;
            auto pending = std::find_if(awards_.begin(), awards_.end(), [&](const Award& a) {
                return a.owner == sender && a.generation == generation && a.grant.peer == peer &&
                       a.grant.claimant == epoch && a.grant.id == id && a.grant.map == location &&
                       a.grant.campaign == visit.campaign && a.grant.items.empty();
            });
            if (pending == awards_.end()) return;
            std::vector<LootStack> items(count);
            for (auto& item : items) if (!message.read(item.item) || !message.read(item.amount) ||
                !message.read(item.work) || !valid_loot_stack(item)) return;
            const bool survey = !message.empty();
            std::uint8_t flag{};
            if (survey && (count != 1 || !message.read(flag) || flag != 1 || !message.empty())) return;
            const auto target = guests_.find(peer);
            const bool current = target != guests_.end() && target->second.appearance == epoch &&
                target->second.enemy_owner_generation == generation && !target->second.pending_restore_serial;
            bool sent = false;
            if (current) {
                auto result = map_header(generation, sender);
                append(result, opcode);
                append(result, target->second.presence.epoch);
                result.insert(result.end(), inner + sizeof(opcode) + sizeof(epoch), inner + length);
                sent = enqueue(peer, true, std::move(result));
            }
            if (!count) awards_.erase(pending);
            else {
                pending->grant.items = std::move(items);
                pending->grant.survey = survey;
                pending->sent = sent;
            }
            return;
        }
        const auto target = guests_.find(request ? map.owner : peer);
        if (target == guests_.end() || target->second.enemy_owner_generation != generation ||
            target->second.presence.map != visit.map || target->second.presence.campaign != visit.campaign) return;
        const auto& owner = request ? target->second : from->second;
        const auto& viewer = request ? from->second : target->second;
        if ((kind == Kind::route_snapshot || kind == Kind::route_request || kind == Kind::rope_grip) &&
            owner.presence.level != viewer.presence.level) return;
        if (owner.presence.epoch != map.owner_epoch || viewer.pending_restore_serial ||
            epoch != (request ? viewer.presence.epoch : viewer.appearance)) return;
        if (kind == Kind::rope_grip && !receive_rope_grip(sender, from->second, inner, length, true)) return;
        if (request && kind != Kind::rope_grip && now_ms_ - viewer.pose_at > (kind == Kind::enemy_hit ? EnemyHitPoseAgeMs :
                kind == Kind::stock_spawn_request ? SpawnFreshnessMs : LootClaimPoseAgeMs)) return;
        if (kind == Kind::enemy_hit && now_ms_ - viewer.action_at > EnemyHitActionAgeMs) return;
        auto out = map_header(generation, sender);
        append(out, opcode);
        append(out, request ? viewer.appearance : viewer.presence.epoch);
        if (kind == Kind::route_snapshot) {
            if (!relay_routes(out, message.current(), message.remaining(), owner, target->second)) return;
        } else out.insert(out.end(), message.current(), message.current() + message.remaining());
        if (kind == Kind::route_request) {
            RouteRequest change;
            std::uint32_t serial{};
            auto check = message;
            if (!check.read(change.map) || change.map != visit.map || !check.read(serial) ||
                !newer_epoch(serial, from->second.route_request) || !check.read(change.index) ||
                !check.read(change.from) || !check.read(change.to) || !check.empty()) return;
            auto& claimant = from->second;
            claimant.route_request = serial;
            const auto& rows = claimant.sent_loot.routes;
            if (change.from <= 1 && change.to <= 1 && change.from != change.to &&
                std::any_of(rows.begin(), rows.end(), [&](const auto& row) {
                    return row.index == change.index && row.kind == RouteKind::rope && row.value == change.from;
                })) {
                claimant.rope_intent = change;
                claimant.rope_intent_until = now_ms_ + 3000;
            }
        }
        if (kind == Kind::loot_claim) {
            auto check = message;
            MapId location{};
            std::uint32_t id{};
            if (!check.read(location) || location != visit.map || !check.read(id) || !id || !check.empty() ||
                !reserve_award(sender, viewer, id, map.owner, generation)) return;
            const auto* stock = viewer.checkpoint ? viewer.checkpoint->stock.get() : nullptr;
            append(out, static_cast<std::uint8_t>(loot_tool_ready(LootKind::ore, viewer.presence.held_item.get(), stock)));
        }
        enqueue(target->first, true, std::move(out));
        return;
    }
    if (role_ != SessionRole::guest || !admitted_ || sender != host_peer_ || !local_.map ||
        generation != assigned_enemy_generation_ || !peer || peer == local_id_) return;
    if (assigned_enemy_owner_ != local_id_) {
        if (peer == assigned_enemy_owner_ && map_result(kind) && epoch == local_.epoch)
            receive_host(inner, length, true);
        return;
    }
    // A membership message comes only from the lobby and authorizes one appearance.
    if (kind == Kind::map_member) {
        std::uint32_t elapsed{};
        if (!message.empty() && (!message.read(elapsed) || !message.empty())) return;
        if (!map_viewers_.count(peer) && map_viewers_.size() >= MaxGuests) return;
        auto& viewer = map_viewers_[peer];
        if (viewer.appearance != epoch) {
            viewer = {};
            viewer.raid_joined_at = now_ms_;
            // This simulator can have a fraction of a second beyond the last lobby report.
            auto& credited = delegated_raid_[peer];
            credited = peer == host_peer_ ? std::max(credited, elapsed) : elapsed;
            viewer.appearance = viewer.presence.epoch = epoch;
            viewer.presence.map = local_.map;
            viewer.presence.level = local_.level;
            viewer.presence.campaign = local_.campaign;
            if (runs_map()) viewer.first_enemy_revision = viewer.enemy_revision = enemy_feed_.revision;
        }
        return;
    }
    const auto member = map_viewers_.find(peer);
    const auto source = replicas_.find(peer);
    if (!runs_map() || !map_request(kind) || member == map_viewers_.end() || member->second.appearance != epoch ||
        source == replicas_.end() || source->second.epoch != epoch || source->second.map != local_.map) return;
    auto& viewer = member->second;
    viewer.presence.pose = source->second.pose;
    viewer.presence.held_item = source->second.held_item;
    viewer.presence.action_animation = source->second.action_animation;
    viewer.presence.raid_traversal = source->second.raid_traversal;
    viewer.latest_action = source->second.action_animation ? source->second.action_animation->instance : 0;
    viewer.pose_at = viewer.action_at = now_ms_; // The relay checked both original arrival times.
    if (kind == Kind::enemy_hit) receive_enemy_hit(peer, viewer, inner, length);
    if (kind == Kind::stock_spawn_request) receive_spawn_request(peer, viewer, inner, length);
    if (kind == Kind::mining_complete) receive_mining_completion(peer, viewer, inner, length);
    if (kind == Kind::route_request) receive_route_request(peer, viewer, inner, length);
    if (kind == Kind::rope_grip) receive_rope_grip(peer, viewer, inner, length);
    if (kind == Kind::loot_claim && length > 1) receive_loot_claim(peer, viewer, inner, length - 1, inner[length - 1] == 1);
}

void Session::reconcile_enemy_maps(bool host_fight) {
    std::map<EnemyMapKey, std::pair<PeerId, std::uint32_t>> occupied; // Preferred owner for newly occupied maps.
    if (local_.map) {
        loading_world_.reset();
        occupied.emplace(EnemyMapKey{local_.campaign, local_.map}, std::make_pair(local_id_, local_.epoch));
    }
    for (const auto& [peer, guest] : guests_) {
        const auto& presence = guest.presence;
        if (presence.map && loading_world_!=EnemyMapKey{presence.campaign,presence.map})
            occupied.try_emplace({presence.campaign, presence.map}, peer, presence.epoch);
    }
    for (const auto& [key, map] : enemy_maps_) {
        if (map.retrying && (map.owner == local_id_ || guests_.count(map.owner)))
            occupied.try_emplace(key, map.owner, map.owner_epoch);
        else if (map.retry_origin && (map.retry_origin == local_id_ || guests_.count(map.retry_origin)))
            occupied.try_emplace(key, map.retry_origin, 0);
    }
    for (auto it = enemy_maps_.begin(); it != enemy_maps_.end();) {
        if (occupied.count(it->first)) ++it;
        else it = enemy_maps_.erase(it);
    }
    erase_matching(bodies_, [&](const BodyRecord& record) {
        return !occupied.count({record.body.campaign, record.body.map});
    });
    for (const auto& [key, candidate] : occupied) {
        auto& map = enemy_maps_[key];
        if (!map.owner) {
            const auto saved = stored_ropes_.find(key);
            if (saved != stored_ropes_.end()) map.ropes = saved->second;
        }
        const auto prior = guests_.find(map.owner);
        const Presence* visit = map.owner == local_id_ ? &local_ : prior != guests_.end() ? &prior->second.presence : nullptr;
        const bool current = visit && EnemyMapKey{visit->campaign, visit->map} == key && visit->epoch == map.owner_epoch;
        // A loot-only hold drains already earned awards. An actual owner death sets
        // retrying and must still elect a successor immediately.
        if (!map.retrying && map.owner == local_id_ && suspended_loot_campaign_ &&
            key == EnemyMapKey{*suspended_loot_campaign_, loot_.map}) continue;
        // Keep the existing native world (including its randomized loot and AI).
        // The lobby assigns a new simulator only on departure, death or loss of updates.
        if (current && !map.retrying && map.owner != local_id_ && local_.map &&
            key == EnemyMapKey{local_.campaign, local_.map} && (!local_health_ || local_health_->current > 0.f)) {
            if (map.host_view == local_appearance_ && (host_fight || (map.host_claim_at && now_ms_ >= map.host_claim_at))) {
                begin_enemy_handoff(key, map, map.feed, local_id_, local_.epoch);
                continue;
            }
        } else {
            map.host_view = 0;
            map.host_claim_at = 0;
        }
        if (map.retrying || (!current && (map.handoff || map.retry_origin))) {
            // Elect on presence, not placement. A player can die before even the first spawner loads.
            auto& source = map.owner == local_id_ && !map.handoff ? enemy_feed_ : map.feed;
            const auto present = [&](const Presence& p) { return EnemyMapKey{p.campaign, p.map} == key; };
            if (present(local_) && (!local_health_ || local_health_->current > 0.0f)) {
                begin_enemy_handoff(key, map, source, local_id_, local_.epoch);
                continue;
            }
            for (const auto& [peer, guest] : guests_) {
                if (!present(guest.presence) || guest.pending_restore_serial) continue;
                const auto hp = peer_health_.find(peer);
                if (hp != peer_health_.end() && hp->second.current <= 0.0f) continue;
                begin_enemy_handoff(key, map, source, peer, guest.presence.epoch);
                break;
            }
            continue;
        }
        if (!current) {
            if (const auto* carrying = corpse_carrier(map.feed.view)) settle_bird_body(carrying->carry, carrying->pose, {}, key.first);
            auto ropes = std::move(map.ropes);
            const bool fresh_host = !map.owner && candidate.first == local_id_;
            auto times = std::move(map.raid.times);
            map = EnemyMap{candidate.first, candidate.second, advance(enemy_owner_counter_), {}, 0};
            map.raid = {std::move(times), now_ms_, 0, fresh_host};
            map.ropes = std::move(ropes);
            if (map.owner == local_id_ && key == EnemyMapKey{local_.campaign, local_.map}) stage_ropes(map);
        } else if (map.owner != local_id_) {
            for (auto& row : map.feed.view.enemies) {
                if (row.carry.serial && row.carry_visit != bird_victim_visit(row.carry, key.second, key.first, map.owner)) {
                    row.carry = {};
                    row.carry_visit = 0;
                }
            }
        }
    }
    // Announce changed appearances only after their owner has received the lease.
    std::vector<std::pair<PeerId, PeerId>> additions;
    for (auto& [peer, guest] : guests_) {
        const auto& presence = guest.presence;
        const auto found = enemy_maps_.find({presence.campaign, presence.map});
        const auto* map = found != enemy_maps_.end() && found->second.owner != local_id_ ? &found->second : nullptr;
        const auto generation = map ? map->generation : 0;
        const auto send_host_baseline = [&] {
            send_enemies(enemy_feed_, peer, presence.epoch, true);
            for (const auto& row : enemy_feed_.view.enemies) {
                if (row.presentation) send_enemy_presentation(enemy_feed_, peer, presence.epoch, row);
            }
            guest.enemy_revision = enemy_feed_.revision;
        };
        if (guest.enemy_owner_generation == generation) {
            if (found != enemy_maps_.end() && !map && (found->second.retrying || found->second.handoff) &&
                guest.enemy_revision != enemy_feed_.revision) send_host_baseline();
            continue;
        }
        // Drop the old generation before publishing the new owner and its baseline.
        erase_matching(outbox_, [peer](const Pending& pending) {
            const auto kind = queued_kind(pending.packet.bytes);
            return pending.packet.peer == peer &&
                   (enemy_packet(kind) || kind == Kind::enemy_owner || kind == Kind::enemy_handoff_ready ||
                    kind == Kind::enemy_hit_confirmed || kind == Kind::enemy_sweep_miss ||
                    kind == Kind::enemy_damage || kind == Kind::bird_shot ||
                    kind == Kind::shared_hit_effect || kind == Kind::silkfang_trap || projectile_packet(kind));
        });
        guest.enemy_owner_generation = generation;
        guest.declared_grip = 0;
        guest.rope_intent = {};
        release_grip(peer);
        if (map && map->owner != peer) additions.emplace_back(map->owner, peer);
        guest.loot_revision = 0;
        guest.sent_loot = {};
        guest.loot_requests.clear();
        guest.enemy_revision = guest.first_enemy_revision = 0;
        if (!presence.map) continue;
        auto bytes = packet(Kind::enemy_owner);
        append(bytes, presence.epoch);
        append(bytes, presence.map);
        append(bytes, generation);
        append(bytes, map ? map->owner : PeerId{});
        const bool handoff = found != enemy_maps_.end() && found->second.handoff;
        append(bytes, static_cast<std::uint8_t>(handoff));
        if (map && map->owner == peer) {
            for (const auto& [index, installer] : map->ropes) {
                append(bytes, index);
                append(bytes, installer);
            }
            const auto elapsed = map->raid.times.find(peer);
            if (elapsed != map->raid.times.end() && elapsed->second) {
                append(bytes, std::uint16_t{0}); // A zero index ends the rope list before a retained clock.
                append(bytes, elapsed->second);
            }
        }
        enqueue(peer, true, std::move(bytes));
        if (map && map->feed.view.map && (map->owner != peer || handoff)) {
            send_owned_enemy_baseline(peer, guest, *map, true);
            if (map->owner == peer) {
                std::uint8_t anchors = 0;
                for (const auto& row : map->feed.view.enemies) {
                    if (!row.spawn_anchor) continue;
                    send_enemy_anchor(map->feed, peer, presence.epoch, row, generation);
                    ++anchors;
                }
                auto ready = packet(Kind::enemy_handoff_ready);
                append(ready, presence.epoch);
                append(ready, presence.map);
                append(ready, generation);
                append(ready, anchors);
                enqueue(peer, true, std::move(ready));
            }
        } else if (handoff && !map) {
            send_host_baseline();
        }
    }
    // The owner must receive its assignment and the host's appearance before membership.
    const auto active = enemy_maps_.find({local_.campaign, local_.map});
    if (active != enemy_maps_.end() && local_.map && local_appearance_ && (!local_health_ || local_health_->current > 0.f)) {
        auto& map = active->second;
        if (map.owner && map.owner != local_id_ && map.host_view != local_appearance_ && !map.retrying) {
            auto bytes = map_header(map.generation, local_id_);
            append(bytes, static_cast<std::uint8_t>(Kind::map_member));
            append(bytes, local_appearance_);
            const auto elapsed = map.raid.times.find(local_id_);
            if (elapsed != map.raid.times.end() && elapsed->second) append(bytes, elapsed->second);
            if (enqueue(map.owner, true, std::move(bytes))) {
                map.host_view = local_appearance_;
                host_raid_joined_at_ = now_ms_;
                map.host_claim_at = now_ms_ + MapOwnerTimeoutMs;
                auto earned = std::move(loot_grants_);
                clear_loot();
                loot_grants_ = std::move(earned);
                loot_revision_ = 0;
            }
        }
    }
    for (const auto& [owner, peer] : additions) {
        const auto& guest = guests_.at(peer);
        auto bytes = map_header(guest.enemy_owner_generation, peer);
        append(bytes, static_cast<std::uint8_t>(Kind::map_member));
        append(bytes, guest.appearance);
        const auto& times = enemy_maps_.at({guest.presence.campaign, guest.presence.map}).raid.times;
        const auto elapsed = times.find(peer);
        if (elapsed != times.end() && elapsed->second) append(bytes, elapsed->second);
        enqueue(owner, true, std::move(bytes));
    }
}

void Session::receive_enemy_owner(const std::uint8_t* bytes, std::size_t size, bool reliable) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, generation{};
    MapId map{};
    PeerId owner{};
    std::uint8_t handoff{};
    if (!admitted_ || !reliable || !local_.map || !reader.read(epoch) || epoch != local_.epoch ||
        !reader.read(map) || map != local_.map || !reader.read(generation) || !reader.read(owner) ||
        !reader.read(handoff) || handoff > 1 ||
        static_cast<bool>(generation) != static_cast<bool>(owner) || owner == host_peer_ ||
        (generation && !newer_epoch(generation, assigned_enemy_generation_)) ||
        (!generation && !assigned_enemy_generation_ && !handoff)) return;
    RopeSeed installations;
    std::uint32_t elapsed{};
    if (owner == local_id_) installations.map = map;
    while (!reader.empty()) {
        RopeInstallation rope;
        if (!installations.map || !reader.read(rope.index)) return;
        if (!rope.index) {
            if (!reader.read(elapsed) || !elapsed || !reader.empty()) return;
            break;
        }
        if (installations.installed.size() >= MaxRouteStates || rope.index > 1024 || !reader.read(rope.installer) ||
            !rope.installer || (!installations.installed.empty() && rope.index <= installations.installed.back().index)) return;
        installations.installed.push_back(rope);
    }
    observed_ropes_.clear();
    rope_seed_ = std::move(installations);
    delegated_raid_.clear();
    if (elapsed) delegated_raid_[local_id_] = elapsed;
    last_raid_clock_ = -1.f;
    raid_pending_ = 0;
    if (!handoff && awaiting_enemy_census_ && owner == local_id_) {
        // A solo owner's verified same-map return keeps the local retry snapshot and publish revision.
        assigned_enemy_owner_ = owner;
        assigned_enemy_generation_ = generation;
        return;
    }
    // A split handoff can take more than one pump. Keep the viewer's harvest
    // state until the successor is actually allowed to take over the world.
    auto held_loot = handoff ? std::move(displayed_loot_) : LootView{};
    auto earned = std::move(loot_grants_);
    clear_loot();
    displayed_loot_ = std::move(held_loot);
    loot_grants_ = std::move(earned);
    clear_spawn_requests();
    last_projectile_spawn_ = 0;
    auto previous = handoff ? std::move(enemy_feed_.view) : EnemyView{};
    clear_enemies();
    if (previous.map == map) {
        enemy_feed_.view = std::move(previous);
        freeze_survivors(enemy_feed_, map);
        for (auto& row : enemy_feed_.view.enemies) row.spawn_anchor.reset(); // Only trust the new seed's anchors.
        enemy_feed_.revision = 0;
    }
    erase_matching(outbox_, [](const Pending& pending) {
        const auto kind = static_cast<Kind>(pending.packet.bytes.front());
        return kind == Kind::owned_enemy || kind == Kind::map_event || kind == Kind::enemy_hit || kind == Kind::bird_shot;
    });
    assigned_enemy_owner_ = owner;
    assigned_enemy_generation_ = generation;
    awaiting_enemy_seed_ = handoff && owner == local_id_;
}

void Session::receive_enemy_handoff_ready(const std::uint8_t* bytes, std::size_t size, bool reliable) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, generation{};
    MapId map{};
    std::uint8_t anchors{};
    if (!awaiting_enemy_seed_ || !reliable || !reader.read(epoch) || epoch != local_.epoch ||
        !reader.read(map) || map != local_.map || !reader.read(generation) || generation != assigned_enemy_generation_ ||
        !reader.read(anchors) || !reader.empty() || enemy_feed_.revision != 1 || enemy_feed_.view.map != map ||
        std::count_if(enemy_feed_.view.enemies.begin(), enemy_feed_.view.enemies.end(),
            [](const EnemyVisual& row) { return static_cast<bool>(row.spawn_anchor); }) != anchors) return;
    enemy_restore_seed_ = enemy_feed_.view;
    displayed_loot_ = {}; // The new owner now uses its own stock census.
    awaiting_enemy_seed_ = false;
    awaiting_enemy_census_ = true;
}

void Session::send_owned_enemy_baseline(PeerId peer, const Guest& viewer, const EnemyMap& map, bool entering) {
    send_enemies(map.feed, peer, viewer.presence.epoch, true, 0, map.generation, map.relay_sequence);
    for (const auto& enemy : map.feed.view.enemies) {
        const auto queued = [&](Kind kind) {
            return std::any_of(outbox_.begin(), outbox_.end(), [&](const Pending& pending) {
                return pending.packet.peer == peer && pending.enemy == enemy.id && queued_kind(pending.packet.bytes) == kind;
            });
        };
        if ((entering && enemy.presentation) || queued(Kind::enemy_presentation)) {
            send_enemy_presentation(map.feed, peer, viewer.presence.epoch, enemy, map.generation);
        }
        if ((entering && enemy.animation) || queued(Kind::enemy_action)) {
            send_enemy_action(map.feed, peer, viewer.presence.epoch, enemy, map.generation, map.relay_sequence);
        }
    }
}

void Session::receive_owned_enemy(PeerId sender, const std::uint8_t* bytes, std::size_t size, bool reliable) {
    Reader envelope(bytes + 1, size - 1);
    std::uint32_t generation{};
    if (!envelope.read(generation) || !generation || envelope.empty()) return;
    const auto kind = static_cast<Kind>(*envelope.current());
    if (!enemy_packet(kind)) return;
    const bool detail = kind == Kind::enemy_action || kind == Kind::enemy_presentation || kind == Kind::enemy_spawn_anchor;
    if (role_ == SessionRole::guest) {
        if (sender != host_peer_ || generation != assigned_enemy_generation_ || !remote_enemy_owner()) return;
        if (kind == Kind::enemy_spawn_anchor && !awaiting_enemy_seed_) return;
        if (detail) receive_enemy_detail(enemy_feed_, local_.map, local_.epoch, envelope.current(), envelope.remaining(), reliable);
        else receive_enemies(enemy_feed_, local_.map, local_.epoch, envelope.current(), envelope.remaining(), reliable);
        return;
    }
    const auto source = guests_.find(sender);
    if (source == guests_.end()) return;
    const auto& visit = source->second.presence;
    const auto found = enemy_maps_.find({visit.campaign, visit.map});
    if (found == enemy_maps_.end() || found->second.owner != sender || found->second.owner_epoch != visit.epoch ||
        found->second.generation != generation) return;
    auto& map = found->second;
    if (map.handoff && (kind == Kind::enemy_motion || kind == Kind::enemy_health)) return;
    BirdCarry prior_body;
    Pose release_pose{};
    if (kind == Kind::enemy_roster) {
        if (const auto* prior = corpse_carrier(map.feed.view)) { prior_body = prior->carry; release_pose = prior->pose; }
    }
    const auto* enemy = detail ? receive_enemy_detail(map.feed, visit.map, visit.epoch,
        envelope.current(), envelope.remaining(), reliable) : nullptr;
    const auto rows = detail ? std::nullopt : receive_enemies(map.feed, visit.map, visit.epoch,
        envelope.current(), envelope.remaining(), reliable);
    if (!enemy && !rows) return;
    if (rows && map.host_view) map.host_claim_at = map.feed.received_at + MapOwnerTimeoutMs;
    if (kind == Kind::enemy_spawn_anchor) return;
    if (kind == Kind::enemy_roster) {
        map.handoff = false;
        for (auto& row : map.feed.view.enemies) {
            if (row.carry.victim && row.carry_visit != bird_victim_visit(row.carry, visit.map, visit.campaign, sender)) {
                row.carry = {};
                row.carry_visit = 0;
            }
        }
        settle_bird_body(prior_body, release_pose, map.feed.view, visit.campaign);
    }
    if (kind == Kind::enemy_motion) ++map.relay_sequence;
    for (const auto& [peer, viewer] : guests_) {
        if (peer == sender || viewer.enemy_owner_generation != generation) continue;
        const auto epoch = viewer.presence.epoch;
        if (kind == Kind::enemy_roster) send_owned_enemy_baseline(peer, viewer, map, false);
        else if (kind == Kind::enemy_motion) send_enemies(map.feed, peer, epoch, false, *rows, generation, map.relay_sequence);
        else if (kind == Kind::enemy_health) send_enemy_health(map.feed, peer, epoch, *rows, generation);
        else if (kind == Kind::enemy_presentation) send_enemy_presentation(map.feed, peer, epoch, *enemy, generation);
        else send_enemy_action(map.feed, peer, epoch, *enemy, generation, map.relay_sequence);
    }
}

const EnemyView& Session::visible_enemies() const {
    static const EnemyView empty;
    if (role_ == SessionRole::host) {
        const auto map = enemy_maps_.find({local_.campaign, local_.map});
        return map != enemy_maps_.end() && map->second.owner != local_id_ ? map->second.feed.view : empty;
    }
    return remote_enemy_owner() ? enemy_feed_.view : empty;
}

MapId Session::enemy_authority_map() const {
    if (const auto* map = visiting_map()) return map->feed.view.map;
    return role_ == SessionRole::guest && admitted_ && assigned_enemy_owner_ != local_id_ &&
           !awaiting_enemy_seed_ ? enemy_feed_.view.map : 0;
}

bool Session::enemy_motion_fresh() const {
    if (const auto* map = visiting_map())
        return map_viewer_ready() && now_ms_ - map->feed.received_at < EnemyTimeoutMs;
    return enemy_authority_map() && map_appearance(remote_enemy_owner()) && now_ms_ - enemy_feed_.received_at < EnemyTimeoutMs;
}

void Session::send_pvp_rule(PeerId peer) {
    auto bytes = packet(Kind::pvp_rule);
    append(bytes, pvp_revision_);
    append(bytes, static_cast<std::uint8_t>(pvp_enabled_));
    enqueue(peer, true, std::move(bytes));
}

void Session::set_pvp_enabled(bool enabled) {
    if (role_ != SessionRole::host || pvp_enabled_ == enabled) return;
    pvp_enabled_ = enabled;
    advance(pvp_revision_);
    pvp_strikes_.clear();
    erase_matching(outbox_, [](const Pending& pending) {
        const auto kind = static_cast<Kind>(pending.packet.bytes.front());
        return kind == Kind::pvp_rule || pvp_receipt(kind);
    });
    for (const auto& member : guests_) send_pvp_rule(member.first);
}

const Session::Presence* Session::pvp_presence(PeerId peer, std::uint32_t appearance) const {
    if (!local_.map || !latest_local_pose_ || !appearance) return nullptr;
    if (peer == local_id_) {
        return local_appearance_ == appearance && local_health_ && local_health_->current > 0.0f ? &local_ : nullptr;
    }
    const auto found = guests_.find(peer);
    const auto health = peer_health_.find(peer);
    if (found == guests_.end() || found->second.appearance != appearance || health == peer_health_.end() ||
        health->second.current <= 0.0f) return nullptr;
    const auto& presence = found->second.presence;
    if (presence.map != local_.map || presence.level != local_.level || presence.campaign != local_.campaign ||
        (has_velocity(presence.pose) && now_ms_ - found->second.pose_at > EnemyHitPoseAgeMs)) return nullptr;
    return &presence;
}

bool Session::accept_pvp_contact(const PvpContact& contact, PeerId attacker, std::uint32_t appearance,
                                 const Pose& origin, float damage) {
    if (contact.target == attacker || contact.source_slot || contact.source_instance ||
        damage <= 0.0f || pvp_strikes_.size() >= MaxPendingPvp ||
        !pvp_presence(attacker, appearance)) return false;
    const auto* target = pvp_presence(contact.target, contact.appearance);
    if (!target || !pvp_reach(origin, contact.target == local_id_ ? *latest_local_pose_ : target->pose,
                              target->companions, contact)) {
        return false;
    }
    pvp_strikes_.push_back({contact, attacker, appearance, origin, damage});
    return true;
}

bool Session::submit_pvp_contact(const PvpContact& contact) {
    if (!pvp_enabled_ || overflowed_ || contact.rule != pvp_revision_ || !contact.map || contact.map != local_.map ||
        !contact.target || contact.target == local_id_ || contact.source_slot || contact.source_instance ||
        !contact.appearance || !latest_local_pose_ ||
        !local_health_ || local_health_->current <= 0.0f || !newer_epoch(contact.attack, submitted_pvp_attack_) ||
        !local_.action_animation || local_.action_animation->instance != contact.attack) return false;
    const float damage = stock_melee_damage(local_.action_animation.get(), local_.held_item.get(), true);
    if (!damage) return false;
    if (role_ == SessionRole::host) {
        if (!accept_pvp_contact(contact, local_id_, local_appearance_, *latest_local_pose_, damage)) return false;
    } else {
        const auto host = replicas_.find(host_peer_);
        const auto target = replicas_.find(contact.target);
        if (!admitted_ || host == replicas_.end() || host->second.map != local_.map || target == replicas_.end() ||
            target->second.map != local_.map || target->second.epoch != contact.appearance ||
            !pvp_reach(*latest_local_pose_, target->second.pose, target->second.companions, contact)) return false;
        // Place the attacker at the contact before the host reads this reliable intent.
        send_interaction_pose();
        auto bytes = packet(contact.target_slot ? Kind::pvp_party_contact : Kind::pvp_contact);
        append(bytes, local_.epoch);
        append(bytes, contact.rule);
        append(bytes, contact.target);
        append(bytes, contact.appearance);
        append(bytes, contact.attack);
        append_pvp_party(bytes, contact);
        enqueue(host_peer_, true, std::move(bytes));
        if (overflowed_) return false;
    }
    submitted_pvp_attack_ = contact.attack;
    return true;
}

void Session::receive_pvp_contact(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size) {
    if (!pvp_enabled_ || now_ms_ - guest.pose_at > EnemyHitPoseAgeMs ||
        now_ms_ - guest.action_at > EnemyHitActionAgeMs ||
        (guest.pvp_attack_at && now_ms_ - *guest.pvp_attack_at < EnemyHitCooldownMs)) return;
    Reader reader(bytes + 1, size - 1);
    PvpContact contact{local_.map};
    std::uint32_t epoch{};
    if (!reader.read(epoch) || epoch != guest.presence.epoch ||
        !reader.read(contact.rule) || contact.rule != pvp_revision_ ||
        !reader.read(contact.target) || !reader.read(contact.appearance) ||
        !reader.read(contact.attack) || !read_pvp_party(reader, static_cast<Kind>(bytes[0]), contact) ||
        !newer_epoch(contact.attack, guest.last_pvp_attack) || contact.attack != guest.latest_action ||
        !guest.presence.action_animation || guest.presence.action_animation->instance != contact.attack) return;
    const auto damage = stock_melee_damage(guest.presence.action_animation.get(), guest.presence.held_item.get(), true);
    if (accept_pvp_contact(contact, peer, guest.appearance, guest.presence.pose, damage)) {
        guest.last_pvp_attack = contact.attack;
        guest.pvp_attack_at = now_ms_;
    }
}

std::vector<PvpStrike> Session::take_pvp_strikes() {
    return std::exchange(pvp_strikes_, {});
}

bool Session::send_pvp_damage(const PvpStrike& strike) {
    const auto& contact = strike.contact;
    if (role_ != SessionRole::host || overflowed_ || outbox_.size() >= HostOutboxLimit ||
        !pvp_enabled_ || contact.rule != pvp_revision_ ||
        contact.map != local_.map || contact.target == local_id_ || contact.target == strike.attacker ||
        !valid_scalar(strike.damage, MaxPvpDamage) || strike.damage <= 0.0f || !valid_sample(strike.origin)) return false;
    const auto* attacker = pvp_presence(strike.attacker, strike.attacker_appearance);
    const auto* victim = pvp_presence(contact.target, contact.appearance);
    if (!attacker || !victim ||
        !pvp_participant(attacker->companions, contact.source_slot, contact.source_instance) ||
        !pvp_participant(victim->companions, contact.target_slot, contact.target_instance)) return false;
    auto bytes = packet(contact.target_slot || contact.source_slot ? Kind::pvp_party_damage : Kind::pvp_damage);
    append(bytes, guests_.at(contact.target).presence.epoch);
    append(bytes, contact.map);
    append(bytes, contact.rule);
    append(bytes, advance(pvp_damage_serial_));
    append(bytes, contact.target);
    append(bytes, strike.attacker);
    append(bytes, strike.attacker_appearance);
    append_pose(bytes, strike.origin);
    append_scalar(bytes, strike.damage);
    append_pvp_party(bytes, contact);
    return enqueue(contact.target, true, std::move(bytes), strike.attacker);
}

void Session::receive_pvp_damage(const std::uint8_t* bytes, std::size_t size) {
    if (!pvp_enabled_ || !local_.map || !local_health_ || local_health_->current <= 0.0f ||
        pvp_strikes_.size() >= MaxPendingPvp) return;
    Reader reader(bytes + 1, size - 1);
    PvpStrike strike{};
    std::uint32_t epoch{}, serial{};
    if (!reader.read(epoch) || epoch != local_.epoch || !reader.read(strike.contact.map) || strike.contact.map != local_.map ||
        !reader.read(strike.contact.rule) || strike.contact.rule != pvp_revision_ ||
        !reader.read(serial) || !newer_epoch(serial, pvp_damage_serial_) ||
        !reader.read(strike.contact.target) || strike.contact.target != local_id_ ||
        !reader.read(strike.attacker) || strike.attacker == local_id_ ||
        !reader.read(strike.attacker_appearance) || !strike.attacker_appearance ||
        !reader.pose(strike.origin) || !reader.scalar(strike.damage, MaxPvpDamage) || strike.damage <= 0.0f ||
        !read_pvp_party(reader, static_cast<Kind>(bytes[0]), strike.contact)) return;
    const auto host = replicas_.find(host_peer_);
    const auto attacker = replicas_.find(strike.attacker);
    if (host == replicas_.end() || host->second.map != local_.map || attacker == replicas_.end() ||
        attacker->second.map != local_.map || attacker->second.epoch != strike.attacker_appearance ||
        !pvp_participant(attacker->second.companions, strike.contact.source_slot, strike.contact.source_instance) ||
        !pvp_participant(local_.companions, strike.contact.target_slot, strike.contact.target_instance)) return;
    pvp_damage_serial_ = serial;
    pvp_strikes_.push_back(strike);
}

std::uint8_t Session::SwingHistory::bit(const EnemyHit& hit) const {
    static_assert(MaxSwingEnemies <= 8);
    if (attack != hit.attack || !hit.enemy) return 0;
    const auto pos = std::ranges::find(targets, hit.enemy);
    return pos == targets.end() ? 0 : static_cast<std::uint8_t>(1u << (pos-targets.begin()));
}

// A weapon can still connect on a later frame of its active notify.
// A guard or unchanged HP after damage dispatch never opens this path.
bool Session::SwingHistory::reopen(const EnemyHit& hit) {
    const auto mask = bit(hit);
    if (!mask || hit.follow_through || ((requested | used) & mask)) return false;
    requested |= mask;
    return true;
}

bool Session::SwingHistory::permits(const EnemyHit& hit) const {
    if (hit.follow_through) return hit.sample && (requested & bit(hit));
    if (hit.attack != attack) return newer_epoch(hit.attack, attack);
    return hit.sample && !targets.back() && !bit(hit);
}

void Session::SwingHistory::remember(const EnemyHit& hit) {
    if (hit.follow_through) {
        const auto mask = bit(hit);
        requested &= ~mask;
        used |= mask;
        return;
    }
    if (attack != hit.attack) {
        attack = hit.attack;
        targets.fill(0);
        requested = used = 0;
    }
    if (auto slot = std::ranges::find(targets, 0u); slot != targets.end()) *slot = hit.enemy;
}

bool Session::submit_enemy_hit(EnemyHit hit) {
    if (local_health_ && local_health_->current <= 0) return false;
    hit.follow_through = (submitted_swing_.requested & submitted_swing_.bit(hit)) != 0;
    if (!map_viewer_ready() || overflowed_ || !local_.map || !latest_local_pose_ ||
        !hit.enemy || !valid_enemy_sweep(hit) || !submitted_swing_.permits(hit) || !local_.action_animation ||
        local_.action_animation->instance != hit.attack ||
        !stock_melee_damage(local_.action_animation.get(), local_.held_item.get(), false,
                            local_.raid_traversal && hit.sample.has_value(), &hit)) {
        return false;
    }
    const auto& view = visible_enemies();
    if (!enemy_motion_fresh() || view.map != local_.map ||
        std::none_of(view.enemies.begin(), view.enemies.end(), [&](const EnemyVisual& enemy) {
            return enemy.id == hit.enemy && enemy.health.current > 0.0f && !stock_fish_mesh(enemy.mesh);
        })) {
        return false;
    }
    // Weapon offsets are relative to this swing. Do not depend on a prior
    // unreliable movement packet arriving before the reliable contact.
    if (submitted_swing_.attack != hit.attack || hit.follow_through) send_interaction_pose();
    auto bytes = packet(Kind::enemy_hit);
    append(bytes, local_.epoch);
    const auto* delegated = visiting_map();
    append(bytes, delegated ? delegated->feed.revision : enemy_feed_.revision);
    append(bytes, hit.enemy);
    append(bytes, hit.attack);
    if (hit.sample) for (auto value : *hit.sample) append(bytes, static_cast<std::uint16_t>(value));
    if (hit.prior) for (auto value : *hit.prior) append(bytes, static_cast<std::uint16_t>(value));
    const auto flags = static_cast<std::uint8_t>((hit.follow_through ? 0x80 : 0) |
        (hit.pick_prior ? 3 : hit.has_section() ? 2 : hit.weapon_group));
    if (flags) append(bytes, flags);
    if (hit.has_section()) for (auto axis : hit.pick_section) append(bytes, static_cast<std::uint8_t>(axis));
    if (hit.pick_prior) for (auto axis : *hit.pick_prior) append(bytes, static_cast<std::uint8_t>(axis));
    if (!send_map_event(host_peer_, std::move(bytes))) return false;
    submitted_swing_.remember(hit);
    if (unconfirmed_hits_.size() == MaxPendingEnemyDamage) unconfirmed_hits_.pop_front();
    unconfirmed_hits_.emplace_back(hit, now_ms_);
    return true;
}

void Session::receive_enemy_hit(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size) {
    const auto attacker_health = peer_health_.find(peer);
    if (attacker_health != peer_health_.end() && attacker_health->second.current <= 0) return;
    if (awaiting_enemy_census_ || !enemy_feed_.view.map || enemy_feed_.view.map != local_.map || guest.presence.map != local_.map ||
        guest.presence.campaign != local_.campaign || !guest.first_enemy_revision ||
        now_ms_ - guest.pose_at > EnemyHitPoseAgeMs || now_ms_ - guest.action_at > EnemyHitActionAgeMs ||
        enemy_hits_.size() >= MaxGuests * MaxSwingEnemies) {
        return;
    }
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, revision{};
    EnemyHit hit{};
    if (!reader.read(epoch) || epoch != guest.presence.epoch || !reader.read(revision) || !revision ||
        (revision != guest.first_enemy_revision && !newer_epoch(revision, guest.first_enemy_revision)) ||
        (revision != guest.enemy_revision && !newer_epoch(guest.enemy_revision, revision)) ||
        !reader.read(hit.enemy) || !hit.enemy || !reader.read(hit.attack) ||
        !hit.attack || hit.attack != guest.latest_action ||
        !guest.presence.action_animation || guest.presence.action_animation->instance != hit.attack) {
        return;
    }
    if (!reader.empty()) for (auto& value : hit.sample.emplace()) if (!reader.read(value)) return;
    if (reader.remaining() >= 6) for (auto& value : hit.prior.emplace()) if (!reader.read(value)) return;
    if (!reader.empty()) {
        std::uint8_t flags{};
        if (!reader.read(flags) || !flags) return;
        hit.follow_through = (flags & 0x80) != 0;
        const auto group = flags & 0x7f;
        if (group == 1) hit.weapon_group = 1;
        else if (group == 2 || group == 3) {
            for (auto& axis : hit.pick_section) if (!reader.read(axis)) return;
            if (!hit.has_section()) return;
            if (group == 3) for (auto& axis : hit.pick_prior.emplace()) if (!reader.read(axis)) return;
        } else if (group) return;
    }
    if (!reader.empty() || !valid_enemy_sweep(hit) || !guest.enemy_swing.permits(hit)) return;
    const bool first = guest.enemy_swing.attack != hit.attack;
    if (first && guest.enemy_hit_at && now_ms_ - *guest.enemy_hit_at < EnemyHitCooldownMs) return;
    const bool climbing = guest.presence.raid_traversal && hit.sample.has_value();
    const auto damage = stock_melee_damage(guest.presence.action_animation.get(), guest.presence.held_item.get(), false, climbing, &hit);
    const auto enemy = std::find_if(enemy_feed_.view.enemies.begin(), enemy_feed_.view.enemies.end(),
                                    [&](const EnemyVisual& candidate) { return candidate.id == hit.enemy; });
    if (!damage || enemy == enemy_feed_.view.enemies.end() || enemy->health.current <= 0.0f || stock_fish_mesh(enemy->mesh)) return;
    const auto item = stock_melee_item_id(guest.presence.held_item.get());
    const bool machete = item >= 4403;
    const bool traversal = climbing && traversal_melee_clip(guest.presence.action_animation->asset, !machete);
    if (const auto limit = stock_body_melee_limit(enemy->mesh)) {
        // The player can face a claw or tail while facing away from the pivot.
        if (loot_distance_squared(guest.presence.pose, enemy->pose) > limit * limit) return;
    } else {
        // A flier crossing the player can have its pivot behind the pawn
        // while a wing is still in the forward sweep. Use the weapon's
        // direction when supplied. The owner still needs the exact world hit.
        const auto& origin = guest.presence.pose;
        if (traversal || hit.sample) {
            if (loot_distance_squared(origin, enemy->pose) > 375.f * 375.f ||
                (!traversal && !hit.prior && !forward_melee_sample(origin, *hit.sample) &&
                 (machete || !possible_pick_edge(origin,hit)))) return;
        } else if (!in_melee_reach(origin, enemy->pose, 375.f)) return;
    }
    const std::string_view clip = guest.presence.action_animation->asset;
    const auto path=clip.substr(0,clip.find('.'));
    const bool charged = path==(machete ? BladeChargeRelease : PickChargeRelease) || charged_melee_clip(path,!machete);
    enemy_hits_.push_back({peer, local_.map, hit, guest.presence.pose, damage, guest.appearance, machete,
                           static_cast<std::uint16_t>(item), traversal, charged});
    guest.enemy_swing.remember(hit);
    if (first) guest.enemy_hit_at = now_ms_;
}

std::vector<GuestEnemyHit> Session::take_enemy_hits() {
    return std::exchange(enemy_hits_, {});
}

/// Only the attacker receives a confirmed contact or an empty-sweep notice.
bool Session::confirm_enemy_hit(const HostEnemyHitConfirmation& impact) {
    const auto& strike = impact.strike;
    if (!runs_map() || overflowed_ || outbox_.size() >= HostOutboxLimit - 1 ||
        strike.map != local_.map || strike.map != enemy_feed_.view.map ||
        !strike.hit.enemy || !strike.hit.attack || impact.cue > MaxEnemyContactCue ||
        impact.blood > MaxEnemyContactBlood || (impact.spark != 1 && impact.spark != 2)) return false;
    const auto peer = map_viewers().find(strike.peer);
    if (peer == map_viewers().end() || peer->second.presence.map != strike.map ||
        peer->second.presence.campaign != local_.campaign || peer->second.appearance != strike.appearance) return false;
    auto bytes = packet(impact.scene_miss ? Kind::enemy_sweep_miss : Kind::enemy_hit_confirmed);
    append(bytes, peer->second.presence.epoch);
    append(bytes, strike.map);
    append(bytes, strike.hit.enemy);
    append(bytes, strike.hit.attack);
    if (impact.scene_miss) {
        auto& history = peer->second.enemy_swing;
        if (impact.contact || impact.cue || impact.blood || !strike.hit.sample ||
            peer->second.latest_action != strike.hit.attack || !history.reopen(strike.hit)) return false;
        return send_map_event(strike.peer, std::move(bytes));
    }
    if (const auto& at = impact.contact) {
        if (!valid_shared_hit_effect({strike.map,strike.hit.enemy,at->point,at->rotation,impact.cue,impact.blood,impact.spark}))
            return false;
        append(bytes, static_cast<std::uint8_t>(at->survived));
        for (float x : at->point) append_scalar(bytes, x);
        for (float x : at->rotation) append_scalar(bytes, x);
    }
    append(bytes, impact.spark);
    append(bytes, impact.cue);
    append(bytes, impact.blood);
    return send_map_event(strike.peer, std::move(bytes));
}

std::vector<EnemyHitConfirmation> Session::take_confirmed_enemy_hits() {
    return std::exchange(confirmed_hits_, {});
}

bool Session::send_shared_hit_effect(const SharedHitEffect& effect, PeerId exclude) {
    if (!runs_map() || overflowed_ || !valid_shared_hit_effect(effect) ||
        effect.map != local_.map || effect.map != enemy_feed_.view.map) return false;
    const auto slot = now_ms_ * MotionRateHz / 1000;
    if (shared_hit_slot_ != slot) {
        shared_hit_slot_ = slot;
        shared_hits_sent_ = 0;
    }
    if (shared_hits_sent_ >= MaxHitEffectsPerSlot) return false;

    const auto eligible = [&](const auto& entry) {
        const auto& [peer, guest] = entry;
        return peer != exclude && guest.presence.map == effect.map && guest.presence.campaign == local_.campaign &&
               guest.enemy_revision;
    };
    const auto viewers = static_cast<std::size_t>(std::count_if(map_viewers().begin(), map_viewers().end(), eligible));
    const auto queued = static_cast<std::size_t>(std::count_if(outbox_.begin(), outbox_.end(), [](const Pending& pending) {
        return queued_event(pending.packet, Kind::shared_hit_effect);
    }));
    if (!viewers || queued + viewers > MaxQueuedHitEffects || outbox_.size() + viewers >= HostOutboxLimit) return false;

    const auto serial = advance(shared_hit_serial_);
    ++shared_hits_sent_;
    for (const auto& entry : map_viewers()) {
        if (!eligible(entry)) continue;
        const auto& [peer, guest] = entry;
        auto bytes = packet(Kind::shared_hit_effect);
        append(bytes, guest.presence.epoch);
        append(bytes, effect.map);
        append(bytes, serial);
        append(bytes, effect.enemy);
        append(bytes, effect.cue);
        append(bytes, effect.blood);
        append(bytes, effect.spark);
        for (const auto value : effect.point) append_scalar(bytes, value);
        for (const auto value : effect.rotation) append_scalar(bytes, value);
        send_map_event(peer, std::move(bytes));
    }
    return true;
}

std::vector<SharedHitEffect> Session::take_shared_hit_effects() {
    return std::exchange(shared_hit_effects_, {});
}

bool Session::send_enemy_damage(const HostEnemyDamage& hit) {
    const auto& [peer, map, enemy, amount, appearance, stock_enemy_id, impact] = hit;
    if (!runs_map() || overflowed_ || outbox_.size() >= HostOutboxLimit || !map || !enemy || !appearance ||
        map != local_.map || map != enemy_feed_.view.map || amount <= 0.0f || !valid_scalar(amount, MaxEnemyDamage) ||
        !valid_damage_enemy_id(stock_enemy_id) || !impact.valid() || !impact.matches_attack(stock_enemy_id) ||
        (!impact.empty() && !stock_enemy_id)) {
        return false;
    }
    const auto found = map_viewers().find(peer);
    if (found == map_viewers().end() || found->second.presence.map != map || found->second.appearance != appearance ||
        found->second.presence.campaign != local_.campaign || !found->second.enemy_revision ||
        std::none_of(enemy_feed_.view.enemies.begin(), enemy_feed_.view.enemies.end(), [enemy](const EnemyVisual& entry) {
            return entry.id == enemy && !stock_fish_mesh(entry.mesh);
        })) {
        return false;
    }
    const auto pending = std::count_if(outbox_.begin(), outbox_.end(), [peer](const Pending& message) {
        return queued_event(message.packet, Kind::enemy_damage, peer);
    });
    if (static_cast<std::size_t>(pending) >= MaxPendingEnemyDamage) {
        return false;
    }
    auto& guest = found->second;
    auto bytes = packet(Kind::enemy_damage);
    append(bytes, guest.presence.epoch);
    append(bytes, map);
    append(bytes, advance(guest.damage_serial));
    append(bytes, enemy);
    append_scalar(bytes, amount);
    if (stock_enemy_id) append(bytes, stock_enemy_id);
    if (!impact.empty() && (role_ == SessionRole::host || impact.selector_only())) {
        append(bytes, impact.kind);
        for (auto c : impact.direction) append(bytes, static_cast<std::uint8_t>(c));
        if (impact.attack) {
            append(bytes, impact.attack);
            append(bytes, impact.monster);
        }
    }
    return send_map_event(peer, std::move(bytes));
}

std::vector<EnemyDamage> Session::take_enemy_damage() {
    return std::exchange(enemy_damage_, {});
}

bool Session::send_silkfang_trap(const HostSilkfangTrap& event) {
    const auto& trap = event.trap;
    if (!runs_map() || overflowed_ || outbox_.size() >= HostOutboxLimit || !trap.map ||
        trap.map != local_.map || trap.map != enemy_feed_.view.map || !trap.id ||
        trap.duration_ms > MaxSilkfangBindMs) return false;
    const auto peer = map_viewers().find(event.peer);
    if (peer == map_viewers().end() || peer->second.presence.map != trap.map ||
        peer->second.presence.campaign != local_.campaign || !peer->second.enemy_revision ||
        peer->second.appearance != event.appearance) return false;
    const auto queued = std::count_if(outbox_.begin(), outbox_.end(), [](const Pending& row) {
        return queued_event(row.packet, Kind::silkfang_trap);
    });
    if (queued >= static_cast<std::ptrdiff_t>(MaxQueuedSilkfangTraps)) return false;
    auto bytes = packet(Kind::silkfang_trap);
    append(bytes, peer->second.presence.epoch);
    append(bytes, trap.map);
    append(bytes, trap.id);
    append(bytes, trap.duration_ms);
    return send_map_event(event.peer, std::move(bytes));
}

std::vector<SilkfangTrap> Session::take_silkfang_traps() {
    return std::exchange(silkfang_traps_, {});
}

#include "player_throw_session.inc"
#include "scene_cue_session.inc"
#include "party_session.inc"

bool Session::can_queue_projectiles(std::size_t viewers, bool spawning) const {
    const auto queued = std::count_if(outbox_.begin(), outbox_.end(), [](const Pending& message) {
        return queued_event(message.packet, Kind::projectile_spawn) || queued_event(message.packet, Kind::projectile_stop);
    });
    const auto reserve = spawning ? MaxGuests : 0; // Leave room for a separate stop reaching the full party.
    const auto limit = role_ == SessionRole::host ? MaxQueuedProjectilePackets : MaxGuests * 8;
    return !overflowed_ && static_cast<std::size_t>(queued) + viewers <= limit - reserve &&
           outbox_.size() + viewers <= (role_ == SessionRole::host ? HostOutboxLimit : GuestOutboxLimit) - reserve;
}

bool Session::publish_projectile_spawn(MapId map, const StockProjectileSpawn& spawn) {
    if (!runs_map() || !map || map != local_.map || map != enemy_feed_.view.map || !map_appearance() ||
        !valid_projectile_spawn(spawn)) return false;
    const bool guidance = spawn.kind == StockProjectileKind::light_eater_guidance;
    const auto prior = guidance ? projectiles_.find(spawn.id) : projectiles_.end();
    if (guidance) {
        if (prior == projectiles_.end() || spawn.lifetime_ms >= prior->second.homing_ms) return false;
    } else if (projectiles_.size() >= MaxStockProjectiles || !newer_epoch(spawn.id, last_projectile_spawn_)) return false;
    ProjectileLife life{now_ms_ + spawn.lifetime_ms + ProjectileStopGraceMs};
    for (const auto& [peer, guest] : map_viewers()) {
        if (guidance && std::find(prior->second.viewers.begin(), prior->second.viewers.end(),
                                  std::make_pair(peer, guest.appearance)) == prior->second.viewers.end()) continue;
        if (guest.presence.map == map && guest.presence.campaign == local_.campaign && guest.enemy_revision) {
            life.viewers.emplace_back(peer, guest.appearance);
        }
    }
    if (life.viewers.empty() || !can_queue_projectiles(life.viewers.size(), true)) return false;

    for (const auto& viewer : life.viewers) {
        auto bytes = packet(Kind::projectile_spawn);
        append(bytes, map_viewers().at(viewer.first).presence.epoch);
        append(bytes, map_appearance());
        append(bytes, map);
        append(bytes, spawn.id);
        append(bytes, static_cast<std::uint8_t>(spawn.kind));
        append(bytes, spawn.lifetime_ms);
        if (spawn.kind == StockProjectileKind::silkfang_strand) {
            for (const float value : {spawn.pose.x, spawn.pose.y, spawn.pose.z, spawn.pose.yaw, spawn.strand_pitch}) {
                append_scalar(bytes, value);
            }
        } else {
            append_pose(bytes, spawn.pose);
            if (stock_projectile_arc(spawn.kind)) append_scalar(bytes, spawn.gravity_z);
        }
        send_map_event(viewer.first, std::move(bytes));
    }
    if (guidance) {
        prior->second.homing_ms = spawn.lifetime_ms;
        return true; // Never extend the launch deadline or add a new viewer on a correction.
    }
    if (spawn.kind == StockProjectileKind::light_eater_homing) life.homing_ms = spawn.lifetime_ms;
    last_projectile_spawn_ = spawn.id;
    projectiles_.emplace(spawn.id, std::move(life));
    return true;
}

bool Session::publish_projectile_stop(MapId map, const StockProjectileStop& stop) {
    if (!runs_map() || !map || map != local_.map || map != enemy_feed_.view.map ||
        stop.kind > StockProjectileEnd::vanish ||
        !std::all_of(stop.position.begin(), stop.position.end(), [](float value) { return valid_scalar(value, CoordinateLimit); })) return false;
    const auto shot = projectiles_.find(stop.id);
    if (shot == projectiles_.end()) return false;
    auto& viewers = shot->second.viewers;
    erase_matching(viewers, [&](const auto& viewer) {
        const auto guest = map_viewers().find(viewer.first);
        return guest == map_viewers().end() || guest->second.appearance != viewer.second || guest->second.presence.map != map ||
               guest->second.presence.campaign != local_.campaign || !guest->second.enemy_revision;
    });
    if (!can_queue_projectiles(viewers.size(), false)) return false;

    for (const auto& viewer : viewers) {
        auto bytes = packet(Kind::projectile_stop);
        append(bytes, map_viewers().at(viewer.first).presence.epoch);
        append(bytes, map_appearance());
        append(bytes, map);
        append(bytes, stop.id);
        append(bytes, static_cast<std::uint8_t>(stop.kind));
        for (const auto value : stop.position) append_scalar(bytes, value);
        send_map_event(viewer.first, std::move(bytes));
    }
    projectiles_.erase(shot);
    return true;
}

void Session::receive_projectile(const std::uint8_t* bytes, std::size_t size) {
    const auto host = map_appearance(remote_enemy_owner());
    const auto generation = enemy_owner_generation();
    if (!local_.map || enemy_authority_map() != local_.map || !host) return;
    Reader reader(bytes + 1, size - 1);
    std::uint32_t viewer_epoch{}, host_appearance{}, id{};
    MapId map{};
    std::uint8_t visual{};
    if (!reader.read(viewer_epoch) || viewer_epoch != local_.epoch || !reader.read(host_appearance) ||
        host_appearance != (generation ? generation : host) || !reader.read(map) || map != local_.map ||
        !reader.read(id) || !id || !reader.read(visual)) return;

    if (static_cast<Kind>(bytes[0]) == Kind::projectile_spawn) {
        StockProjectileSpawn spawn{id, static_cast<StockProjectileKind>(visual), {}, 0};
        const bool guidance = spawn.kind == StockProjectileKind::light_eater_guidance;
        if ((!guidance && !newer_epoch(id, last_projectile_spawn_)) || !reader.read(spawn.lifetime_ms)) return;
        auto& pose = spawn.pose;
        if (spawn.kind == StockProjectileKind::silkfang_strand) {
            if (!reader.scalar(pose.x, CoordinateLimit) || !reader.scalar(pose.y, CoordinateLimit) ||
                !reader.scalar(pose.z, CoordinateLimit) || !reader.scalar(pose.yaw, YawLimit) ||
                !reader.scalar(spawn.strand_pitch, 90.0f)) return;
        } else {
            if (!reader.pose(pose)) return;
            if (stock_projectile_arc(spawn.kind) && !reader.scalar(spawn.gravity_z, 10000.f)) return;
        }
        if (!reader.empty() || !valid_projectile_spawn(spawn)) return;
        if (guidance) {
            const auto shot = projectiles_.find(id);
            if (shot == projectiles_.end() || spawn.lifetime_ms >= shot->second.homing_ms ||
                projectile_events_.size() + projectiles_.size() + 1 > MaxPendingProjectileEvents) return;
            shot->second.homing_ms = spawn.lifetime_ms;
            projectile_events_.push_back({map, spawn});
            return;
        }
        if (projectiles_.size() >= MaxStockProjectiles ||
            projectile_events_.size() + projectiles_.size() + 2 > MaxPendingProjectileEvents) return;
        last_projectile_spawn_ = id;
        ProjectileLife life{now_ms_ + spawn.lifetime_ms + ProjectileStopGraceMs};
        if (spawn.kind == StockProjectileKind::light_eater_homing) life.homing_ms = spawn.lifetime_ms;
        projectiles_.emplace(id, std::move(life));
        projectile_events_.push_back({map, spawn});
    } else {
        StockProjectileStop stop{id, static_cast<StockProjectileEnd>(visual), {}};
        if (stop.kind > StockProjectileEnd::vanish) return;
        for (auto& value : stop.position) if (!reader.scalar(value, CoordinateLimit)) return;
        if (!reader.empty() || !projectiles_.erase(id)) return;
        projectile_events_.push_back({map, stop});
    }
}

std::vector<StockProjectileEvent> Session::take_projectile_events() {
    return std::exchange(projectile_events_, {});
}

void Session::clear_projectiles() {
    projectiles_.clear();
    projectile_events_.clear();
    erase_matching(outbox_, [](const Pending& message) {
        return projectile_packet(static_cast<Kind>(message.packet.bytes.front()));
    });
}

bool Session::SpawnBudget::reserve(std::uint64_t placement, std::uint64_t now) {
    Entry* available{}; // An unused or expired entry is reusable without growing the window.
    for (auto& entry : recent) {
        if (!entry.placement || now - entry.time >= SpawnWindowMs) {
            if (!available) available = &entry;
        } else if (entry.placement == placement) {
            return false;
        }
    }
    if (!available) return false;
    *available = {placement, now};
    return true;
}

bool Session::submit_spawn_request(std::uint64_t placement) {
    if (!map_viewer_ready() || overflowed_ || !placement ||
        !local_.map || enemy_authority_map() != local_.map || !latest_local_pose_ || outbox_.size() + 2 > GuestOutboxLimit) return false;
    const auto host = map_appearance(remote_enemy_owner());
    const auto generation = enemy_owner_generation();
    if (!host || !local_spawn_budget_.reserve(placement, now_ms_)) return false;

    // A single reliable movement sample precedes the detection, including for a stationary guest.
    send_interaction_pose();
    auto bytes = packet(Kind::stock_spawn_request);
    append(bytes, local_.epoch);
    append(bytes, generation ? generation : host);
    append(bytes, local_.map);
    append(bytes, placement);
    return send_map_event(host_peer_, std::move(bytes));
}

void Session::receive_spawn_request(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size) {
    const auto limit = guest.spawn_budget.recent.size(); // The host bounds pending work as well as arrivals.
    if (!local_.map || enemy_feed_.view.map != local_.map || guest.presence.map != local_.map ||
        guest.presence.campaign != local_.campaign || !guest.appearance || !guest.enemy_revision ||
        now_ms_ - guest.pose_at > SpawnFreshnessMs || spawn_requests_.size() >= MaxGuests * limit) return;

    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, host_appearance{};
    MapId map{};
    std::uint64_t placement{};
    if (!reader.read(epoch) || epoch != guest.presence.epoch || !reader.read(host_appearance) ||
        !host_appearance || host_appearance != map_appearance() || !reader.read(map) || map != local_.map ||
        !reader.read(placement) || !placement || !reader.empty()) return;
    std::size_t pending{}; // One guest cannot consume another guest's queue budget.
    for (const auto& entry : spawn_requests_) {
        if (entry.request.peer == peer) {
            if (entry.request.placement == placement) return;
            ++pending;
        }
    }
    if (pending >= limit || !guest.spawn_budget.reserve(placement, now_ms_)) return;
    spawn_requests_.push_back({{peer, map, placement, guest.appearance, guest.presence.pose}, now_ms_});
}

std::vector<GuestSpawnRequest> Session::take_spawn_requests() {
    const auto pending = std::exchange(spawn_requests_, {});
    std::vector<GuestSpawnRequest> ready;
    if (!runs_map() || !local_.map || enemy_feed_.view.map != local_.map) return ready;
    ready.reserve(pending.size());
    for (const auto& entry : pending) {
        const auto& request = entry.request;
        const auto peer = map_viewers().find(request.peer);
        if (now_ms_ - entry.received_at <= SpawnFreshnessMs && request.map == local_.map && peer != map_viewers().end() &&
            peer->second.appearance == request.appearance && peer->second.presence.map == local_.map &&
            peer->second.presence.campaign == local_.campaign) ready.push_back(request);
    }
    return ready;
}

void Session::clear_peer_actions(PeerId peer) {
    release_grip(peer);
    erase_matching(spawn_requests_, [peer](const auto& row) { return row.request.peer == peer; });
    erase_matching(pvp_strikes_, [peer](const PvpStrike& strike) {
        return strike.attacker == peer || strike.contact.target == peer;
    });
    const auto from_peer = [peer](const auto& row) { return row.peer == peer; };
    erase_matching(enemy_hits_, from_peer);
    // Untaken claims cannot have consumed anything. Retain only callbacks already
    // handed to the game thread, which may finish after the transport closes.
    if (!loot_claims_.empty()) erase_matching(awards_, [&](const Award& a) {
        return a.grant.peer == peer && a.grant.items.empty() &&
            std::any_of(loot_claims_.begin(), loot_claims_.end(), [&](const GuestLootClaim& claim) {
                return claim.peer == peer && claim.map == a.grant.map && claim.id == a.grant.id &&
                       claim.appearance == a.grant.claimant;
            });
    });
    erase_matching(loot_claims_, from_peer);
    erase_matching(mining_completions_, from_peer);
    erase_matching(route_requests_, from_peer);
}

void Session::clear_spawn_requests() {
    local_spawn_budget_ = {};
    spawn_requests_.clear();
    for (auto& [peer, guest] : map_viewers()) guest.spawn_budget = {};
    erase_matching(outbox_, [](const Pending& pending) {
        return pending.packet.bytes.front() == static_cast<std::uint8_t>(Kind::stock_spawn_request);
    });
}

#include "route_session.inc"

void Session::update_loot(const LootView& view) {
    if (!runs_map() || overflowed_ || host_loot_suspended()) return;
    if (!view.map || view.map != local_.map) {
        if (loot_.map) clear_loot();
        return;
    }
    LootView next{view.map, {}};
    if (valid_routes(view.routes)) next.routes = view.routes;
    observe_installations(next);
    const auto count = std::min(view.items.size(), MaxHostLootSources); // Bound native reads before validating them.
    next.items.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const auto& item = view.items[index];
        const auto pose = valid_sample(item.pose);
        if (!pose || !valid_loot_visual(item) || (!carve_loot(item.kind) && committed_loot_.count(item.id))) continue;
        next.items.push_back(item);
        next.items.back().pose = *pose;
        next.items.back().pose.velocity = {}; // Reliable loot sources never use motion prediction.
    }
    std::stable_sort(next.items.begin(), next.items.end(), [](const auto& first, const auto& second) {
        return first.id < second.id;
    });
    next.items.erase(std::unique(next.items.begin(), next.items.end(), [](const auto& first, const auto& second) {
        return first.id == second.id;
    }), next.items.end());
    const auto copy_depleted = [](auto& target, const auto& source, std::size_t limit, auto valid) {
        const auto end = source.begin() + std::min(source.size(), limit);
        std::copy_if(source.begin(), end, std::back_inserter(target), valid);
        std::sort(target.begin(), target.end());
        target.erase(std::unique(target.begin(), target.end()), target.end());
    };
    copy_depleted(next.depleted_mines, view.depleted_mines, MaxDepletedMines, [](std::uint16_t mine) { return mine != 0; });
    copy_depleted(next.depleted_gathers, view.depleted_gathers, MaxDepletedGathers, valid_gather_placement_key);
    const auto harvested_end = view.harvested_plants.begin() + std::min(view.harvested_plants.size(), MaxDepletedGathers);
    std::copy_if(view.harvested_plants.begin(), harvested_end, std::back_inserter(next.harvested_plants),
        [&](const HarvestedPlant& plant) {
            return std::binary_search(next.depleted_gathers.begin(), next.depleted_gathers.end(), plant.placement) &&
                   valid_harvested_plant(plant);
        });
    std::stable_sort(next.harvested_plants.begin(), next.harvested_plants.end(), [](const auto& first, const auto& second) {
        return first.placement < second.placement;
    });
    next.harvested_plants.erase(std::unique(next.harvested_plants.begin(), next.harvested_plants.end(),
        [](const auto& first, const auto& second) { return first.placement == second.placement; }), next.harvested_plants.end());
    if (next.map == loot_.map) {
        for (auto& item : next.items) {
            const auto* prior = find_loot_source(loot_.items, item.id);
            /// Keep insignificant motion on the published baseline until it accumulates enough to send.
            if (prior && !changed(prior->pose, item.pose)) item.pose = prior->pose;
        }
    }
    loot_ = std::move(next);
    for (auto& [peer, guest] : map_viewers()) {
        if (guest.presence.map == loot_.map && guest.presence.campaign == local_.campaign) send_loot(peer, guest);
    }
}

namespace {

/// Selects a viewer's nearest rows and returns them in the stable order used by loot deltas.
template <typename Row, typename Key, typename Distance>
std::vector<const Row*> visible_loot_rows(const std::vector<Row>& rows, std::size_t limit,
                                        Key Row::* key, Distance distance) {
    std::vector<const Row*> selected;
    selected.reserve(std::min(limit, rows.size()));
    if (rows.size() <= limit) {
        for (const auto& row : rows) selected.push_back(&row);
        return selected;
    }
    struct RankedRow {
        const Row* row;
        float distance;
    };
    std::vector<RankedRow> ranked;
    ranked.reserve(rows.size());
    for (const auto& row : rows) ranked.push_back({&row, distance(row)});
    const auto keep_end = ranked.begin() + static_cast<std::ptrdiff_t>(limit);
    std::nth_element(ranked.begin(), keep_end, ranked.end(), [key](const auto& left, const auto& right) {
        return left.distance == right.distance ? left.row->*key < right.row->*key : left.distance < right.distance;
    });
    for (auto it = ranked.begin(); it != keep_end; ++it) selected.push_back(it->row);
    std::sort(selected.begin(), selected.end(), [key](const auto* left, const auto* right) {
        return left->*key < right->*key;
    });
    return selected;
}

} // namespace

void Session::send_loot(PeerId peer, Guest& guest) {
    if (guest.enemy_owner_generation) return; // The lobby no longer owns this viewer's loot.
    if (role_ == SessionRole::guest) {
        const auto source = replicas_.find(peer);
        if (source == replicas_.end() || source->second.epoch != guest.appearance) return;
        guest.presence.pose = source->second.pose;
    }
    const auto& origin = guest.presence.pose;
    const auto visible = visible_loot_rows(loot_.items, MaxSharedLoot, &LootVisual::id, [&](const LootVisual& item) {
        return loot_distance_squared(origin, item.pose);
    });
    // Spent plants never take an active pickup's roster slot.
    const auto harvested = visible_loot_rows(loot_.harvested_plants, MaxHarvestedPlants, &HarvestedPlant::placement,
        [&](const HarvestedPlant& plant) {
            const auto& position = plant.body.position;
            return loot_distance_squared(origin, {position[0], position[1], position[2]});
        });
    auto& previous = guest.sent_loot;
    const bool delta = loot_.map && previous.map == loot_.map && guest.loot_revision;
    if (delta && previous.routes != loot_.routes) send_routes(peer, guest);
    if (delta && previous.depleted_mines == loot_.depleted_mines && previous.depleted_gathers == loot_.depleted_gathers &&
        std::equal(harvested.begin(), harvested.end(), previous.harvested_plants.begin(), previous.harvested_plants.end(),
            [](const auto* plant, const auto& prior) { return *plant == prior; }) &&
        std::equal(visible.begin(), visible.end(), previous.items.begin(), previous.items.end(),
            [](const auto* item, const LootVisual& prior) {
                return same_loot_description(*item, prior) && same_loot_body_state(*item, prior) && !changed(item->pose, prior.pose);
            })) return;

    const auto revision = advance(loot_revision_);
    auto bytes = packet(Kind::loot_roster);
    append(bytes, guest.presence.epoch);
    append(bytes, revision);
    append(bytes, loot_.map);
    append(bytes, delta ? guest.loot_revision : 0u);
    const auto rows = bytes.size(); // Filled after skipping unchanged sources.
    append(bytes, std::uint8_t{0});
    std::vector<LootVisual> sent;
    sent.reserve(visible.size());
    for (const auto* source : visible) {
        const auto& item = *source;
        const auto* prior = delta ? find_loot_source(previous.items, item.id) : nullptr;
        const bool describe = !prior || !same_loot_description(item, *prior);
        if (!describe && same_loot_body_state(item, *prior) && !changed(item.pose, prior->pose)) {
            sent.push_back(*prior); // Retain exactly the row that is already on the guest.
            continue;
        }
        sent.push_back(item);
        ++bytes[rows];
        append(bytes, item.id);
        append(bytes, static_cast<std::uint8_t>(describe));
        if (describe) {
            append(bytes, static_cast<std::uint8_t>(item.kind));
            append(bytes, item.enemy);
            append_text(bytes, item.mesh);
            for (const auto offset : item.reach.offset) append_scalar(bytes, offset);
            append_scalar(bytes, item.reach.radius);
            append_scalar(bytes, item.reach.half_height);
            if (has_collection_sparkle(item.kind)) {
                append(bytes, item.sparkle ? item.sparkle->blueprint : std::uint16_t{0});
                if (item.sparkle) {
                    for (const auto axis : item.sparkle->location) append_scalar(bytes, axis);
                    for (const auto angle : item.sparkle->rotation) append_scalar(bytes, angle);
                    for (const auto scale : item.sparkle->scale) append_scalar(bytes, scale);
                }
            }
        }
        append_scalar(bytes, item.pose.x);
        append_scalar(bytes, item.pose.y);
        append_scalar(bytes, item.pose.z);
        append_scalar(bytes, item.pose.yaw);
        if (separate_loot_pose(item.kind)) {
            const bool skin = describe && item.corpse_skin;
            append(bytes, static_cast<std::uint8_t>((item.body ? 1 : 0) | (item.fade_ms ? 2 : 0) | (skin ? 4 : 0) |
                (item.surface.players ? 8 : 0) | (item.surface.companions ? 16 : 0) | (item.surface.scale != 100 ? 32 : 0)));
            if (item.body) {
                for (const auto value : item.body->position) append_scalar(bytes, value);
                for (const auto angle : item.body->rotation) append_scalar(bytes, angle);
            }
            if (item.fade_ms) append(bytes, item.fade_ms);
            if (skin) append(bytes, item.corpse_skin);
            if (item.surface.scale != 100) append(bytes,item.surface.scale);
        }
    }
    const auto removals = bytes.size(); // Sorted removed IDs need no item data.
    append(bytes, std::uint8_t{0});
    if (delta) {
        for (const auto& item : previous.items) {
            const auto current = std::lower_bound(visible.begin(), visible.end(), item.id,
                [](const auto* source, std::uint32_t id) { return source->id < id; });
            if (current == visible.end() || (*current)->id != item.id) {
                ++bytes[removals];
                append(bytes, item.id);
            }
        }
    }
    const auto append_depleted = [&](const auto& current, const auto& prior) {
        const bool changed_rows = !delta || prior != current;
        append(bytes, static_cast<std::uint8_t>(changed_rows));
        if (changed_rows) {
            append(bytes, static_cast<std::uint8_t>(current.size()));
            for (const auto index : current) append(bytes, index);
        }
    };
    append_depleted(loot_.depleted_mines, previous.depleted_mines);
    const auto& gathered = loot_.depleted_gathers;
    const auto& prior_gathered = previous.depleted_gathers;
    if (delta && gathered.size() > prior_gathered.size() &&
        std::includes(gathered.begin(), gathered.end(), prior_gathered.begin(), prior_gathered.end())) {
        append(bytes, std::uint8_t{2}); // Add only newly gathered plants during the current visit.
        append(bytes, static_cast<std::uint8_t>(gathered.size() - prior_gathered.size()));
        for (const auto key : gathered) {
            if (!std::binary_search(prior_gathered.begin(), prior_gathered.end(), key)) append(bytes, key);
        }
    } else {
        append_depleted(gathered, prior_gathered);
    }
    const auto harvested_rows = bytes.size(); // Send only changed stock after-mesh rows and removed keys.
    append(bytes, std::uint8_t{0});
    for (const auto* plant : harvested) {
        const auto* old = delta ? find_harvested_plant(previous.harvested_plants, plant->placement) : nullptr;
        if (old && *old == *plant) continue;
        ++bytes[harvested_rows];
        append(bytes, plant->placement);
        append_text(bytes, plant->mesh);
        append_text(bytes, plant->material);
        for (const auto axis : plant->body.position) append_scalar(bytes, axis);
        for (const auto angle : plant->body.rotation) append_scalar(bytes, angle);
        append(bytes, static_cast<std::uint8_t>(plant->source_id != 0));
        if (plant->source_id) {
            append(bytes, plant->source_id);
            append(bytes, plant->before_ms);
            append(bytes, plant->after_ms);
            append_text(bytes, plant->before_material);
        }
    }
    const auto harvest_removals = bytes.size();
    append(bytes, std::uint8_t{0});
    if (delta) {
        for (const auto& old : previous.harvested_plants) {
            const auto current = std::lower_bound(harvested.begin(), harvested.end(), old.placement,
                [](const auto* plant, std::uint64_t key) { return plant->placement < key; });
            if (current != harvested.end() && (*current)->placement == old.placement) continue;
            ++bytes[harvest_removals];
            append(bytes, old.placement);
        }
    }
    /// Deltas depend on the preceding queued revision and must be delivered in order.
    if (!send_map_event(peer, std::move(bytes))) return;
    previous.map = loot_.map;
    previous.depleted_mines = loot_.depleted_mines;
    previous.depleted_gathers = loot_.depleted_gathers;
    previous.harvested_plants.clear();
    previous.harvested_plants.reserve(harvested.size());
    for (const auto* plant : harvested) previous.harvested_plants.push_back(*plant);
    previous.items = std::move(sent);
    guest.loot_revision = loot_.map ? revision : 0;
    if (!delta) {
        previous.routes.clear();
        if (!loot_.routes.empty()) send_routes(peer, guest);
    }
}

void Session::clear_loot() {
    const bool suspended = host_loot_suspended(); // Award packets already earned during the hold remain valid for their guest epoch.
    suspended_loot_campaign_.reset();
    loot_ = {};
    displayed_loot_ = {};
    loot_requests_.clear();
    committed_loot_.clear();
    loot_claims_.clear();
    mining_completions_.clear();
    route_requests_.clear();
    route_received_ = 0;
    clear_grips();
    loot_grants_.clear();
    erase_matching(outbox_, [suspended](const Pending& pending) {
        const auto kind = static_cast<Kind>(pending.packet.bytes.front());
        return loot_packet(kind) && (!suspended || kind != Kind::loot_grant);
    });
    if (role_ != SessionRole::host) {
        loot_revision_ = 0;
        return;
    }
    for (auto& [peer, guest] : map_viewers()) {
        guest.loot_requests.clear();
        if (guest.loot_revision) send_loot(peer, guest);
    }
}

void Session::receive_loot_roster(const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, revision{}, base{};
    std::uint8_t count{};
    MapId map{};
    if (!local_.map || !reader.read(epoch) || epoch != local_.epoch ||
        !reader.read(revision) || !newer_epoch(revision, loot_revision_) || !reader.read(map) ||
        (map && map != local_.map) || !reader.read(base) || (base && (!map || map != loot_.map || base != loot_revision_)) ||
        !reader.read(count) || count > MaxSharedLoot || (!map && count)) return;
    LootView next = base ? loot_ : LootView{map, {}}; // A malformed delta never mutates the current authenticated base.
    std::array<std::uint32_t, MaxSharedLoot> updated{}; // Upserts and removals may not name the same source.
    std::uint32_t previous_id{}; // Sorted unique IDs keep the reliable payload canonical.
    for (std::uint8_t index = 0; index < count; ++index) {
        LootVisual item{};
        std::uint8_t description{};
        if (!reader.read(item.id) || item.id <= previous_id || !reader.read(description) || description > 1) return;
        const auto position = std::lower_bound(next.items.begin(), next.items.end(), item.id,
            [](const auto& row, std::uint32_t id) { return row.id < id; });
        const bool known = position != next.items.end() && position->id == item.id;
        if (description) {
            std::uint8_t kind{};
            if (!reader.read(kind) || !reader.read(item.enemy) || !reader.text(item.mesh, MaxLootMeshPath)) return;
            item.kind = static_cast<LootKind>(kind);
            for (auto& offset : item.reach.offset) if (!reader.scalar(offset, MaxLootReachOffsetCm)) return;
            if (!reader.scalar(item.reach.radius, MaxLootReachSizeCm) ||
                !reader.scalar(item.reach.half_height, MaxLootReachSizeCm)) return;
            if (has_collection_sparkle(item.kind)) {
                std::uint16_t blueprint{};
                if (!reader.read(blueprint) || blueprint > 999) return;
                if (blueprint) {
                    auto& sparkle = item.sparkle.emplace();
                    sparkle.blueprint = blueprint;
                    for (auto& axis : sparkle.location) if (!reader.scalar(axis, 2500.0f)) return;
                    for (auto& angle : sparkle.rotation) if (!reader.scalar(angle, 360.0f)) return;
                    for (auto& scale : sparkle.scale) if (!reader.scalar(scale, 10.0f)) return;
                }
            }
        } else {
            if (!base || !known) return;
            item.kind = position->kind;
            item.enemy = position->enemy;
            item.mesh = position->mesh;
            item.reach = position->reach;
            item.sparkle = position->sparkle;
            item.corpse_skin = position->corpse_skin;
        }
        if (!reader.scalar(item.pose.x, CoordinateLimit) ||
            !reader.scalar(item.pose.y, CoordinateLimit) || !reader.scalar(item.pose.z, CoordinateLimit) ||
            !reader.scalar(item.pose.yaw, YawLimit)) return;
        if (separate_loot_pose(item.kind)) {
            std::uint8_t flags{};
            const auto allowed = item.kind == LootKind::corpse ? (description ? 63 : 59) :
                                 carve_loot(item.kind) ? 3 : 1;
            if (!reader.read(flags) || (flags & ~allowed)) return;
            if (flags & 1) {
                auto& body = item.body.emplace();
                for (auto& value : body.position) if (!reader.scalar(value, CoordinateLimit)) return;
                for (auto& angle : body.rotation) if (!reader.scalar(angle, 360.0f)) return;
            }
            if ((flags & 2) && (!reader.read(item.fade_ms) || !item.fade_ms)) return;
            if ((flags & 4) && (!reader.read(item.corpse_skin) || !item.corpse_skin)) return;
            item.surface.players = (flags & 8) != 0;
            item.surface.companions = (flags & 16) != 0;
            if ((flags & 32) && (!reader.read(item.surface.scale) || item.surface.scale==100)) return;
        }
        if (!valid_loot_visual(item)) return;
        previous_id = item.id;
        updated[index] = item.id;
        if (known) *position = std::move(item);
        else next.items.insert(position, std::move(item));
    }
    std::uint8_t removed{};
    if (!reader.read(removed) || removed > MaxSharedLoot || (!base && removed)) return;
    previous_id = 0;
    for (std::uint8_t index = 0; index < removed; ++index) {
        std::uint32_t id{};
        if (!reader.read(id) || id <= previous_id || std::binary_search(updated.begin(), updated.begin() + count, id)) return;
        const auto position = std::lower_bound(next.items.begin(), next.items.end(), id,
            [](const auto& row, std::uint32_t key) { return row.id < key; });
        if (position == next.items.end() || position->id != id) return;
        next.items.erase(position);
        previous_id = id;
    }
    const auto read_depleted = [&](auto& depleted, std::size_t limit, auto valid, bool allow_additions) {
        std::uint8_t changed_rows{}, rows{};
        if (!reader.read(changed_rows) || changed_rows > (allow_additions ? 2 : 1) || (!base && changed_rows != 1)) return false;
        if (!changed_rows) return true;
        if (!reader.read(rows) || rows > limit || (!map && rows)) return false;
        if (changed_rows == 1) depleted.clear();
        const auto prior_count = depleted.size();
        if (changed_rows == 2 && (!rows || prior_count + rows > limit)) return false;
        depleted.reserve(prior_count + rows);
        for (unsigned index = 0; index < rows; ++index) {
            typename std::decay_t<decltype(depleted)>::value_type key{};
            if (!reader.read(key) || !valid(key) || (index && key <= depleted.back())) return false;
            depleted.push_back(key);
        }
        if (changed_rows == 2) {
            std::inplace_merge(depleted.begin(), depleted.begin() + prior_count, depleted.end());
            if (std::adjacent_find(depleted.begin(), depleted.end()) != depleted.end()) return false;
        }
        return true;
    };
    if (next.items.size() > MaxSharedLoot ||
        !read_depleted(next.depleted_mines, MaxDepletedMines, [](std::uint16_t mine) { return mine != 0; }, false) ||
        !read_depleted(next.depleted_gathers, MaxDepletedGathers, valid_gather_placement_key, true)) return;
    std::uint8_t harvested_rows{}, harvest_removals{};
    std::array<std::uint64_t, MaxHarvestedPlants> harvested_keys{};
    auto& harvested = next.harvested_plants;
    if (!reader.read(harvested_rows) || harvested_rows > MaxHarvestedPlants || (!map && harvested_rows)) return;
    for (unsigned index = 0; index < harvested_rows; ++index) {
        HarvestedPlant plant;
        if (!reader.read(plant.placement) || (index && plant.placement <= harvested_keys[index - 1]) ||
            !reader.text(plant.mesh, MaxLootMeshPath) || !reader.text(plant.material, MaxLootMeshPath)) return;
        for (auto& axis : plant.body.position) if (!reader.scalar(axis, CoordinateLimit)) return;
        for (auto& angle : plant.body.rotation) if (!reader.scalar(angle, 360.0f)) return;
        std::uint8_t fade{};
        if (!reader.read(fade) || fade > 1) return;
        if (fade && (!reader.read(plant.source_id) || !plant.source_id || !reader.read(plant.before_ms) ||
                     !reader.read(plant.after_ms) || !reader.text(plant.before_material, MaxHarvestMaterialLeaf))) return;
        if (!valid_harvested_plant(plant)) return;
        harvested_keys[index] = plant.placement;
        const auto position = std::lower_bound(harvested.begin(), harvested.end(), plant.placement,
            [](const auto& row, std::uint64_t key) { return row.placement < key; });
        if (position != harvested.end() && position->placement == plant.placement) *position = std::move(plant);
        else harvested.insert(position, std::move(plant));
    }
    if (!reader.read(harvest_removals) || harvest_removals > MaxHarvestedPlants || (!base && harvest_removals)) return;
    std::uint64_t previous_key{}; // A key cannot appear in both parts of the same delta.
    for (unsigned index = 0; index < harvest_removals; ++index) {
        std::uint64_t key{};
        if (!reader.read(key) || key <= previous_key ||
            std::binary_search(harvested_keys.begin(), harvested_keys.begin() + harvested_rows, key)) return;
        const auto position = std::lower_bound(harvested.begin(), harvested.end(), key,
            [](const auto& row, std::uint64_t placement) { return row.placement < placement; });
        if (position == harvested.end() || position->placement != key) return;
        harvested.erase(position);
        previous_key = key;
    }
    if (!reader.empty() || harvested.size() > MaxHarvestedPlants ||
        std::any_of(harvested.begin(), harvested.end(), [&](const auto& plant) {
            return !std::binary_search(next.depleted_gathers.begin(), next.depleted_gathers.end(), plant.placement);
        })) return;
    if (!base) clear_grips();
    if (!next.map) {
        loot_requests_.clear();
        erase_matching(outbox_, [](const Pending& pending) {
            const auto kind = static_cast<Kind>(pending.packet.bytes.front());
            return kind == Kind::loot_claim || kind == Kind::route_request || kind == Kind::rope_grip;
        });
    }
    loot_ = std::move(next);
    displayed_loot_ = loot_;
    erase_matching(displayed_loot_.items, [&](const auto& item) { return !carve_loot(item.kind) && committed_loot_.count(item.id); });
    loot_revision_ = revision;
}

const LootView& Session::visible_loot() const {
    static const LootView empty;
    return ((role_ == SessionRole::guest && admitted_) || visiting_map()) &&
        displayed_loot_.map == local_.map ? displayed_loot_ : empty;
}

bool Session::submit_loot_claim(std::uint32_t id) {
    if (!map_viewer_ready() || !map_appearance(remote_enemy_owner()) || overflowed_ || !latest_local_pose_ ||
        !loot_.map || loot_.map != local_.map || loot_requests_.size() >= MaxPendingLootPerPeer ||
        loot_requests_.count(id) || committed_loot_.count(id)) return false;
    const auto source = std::find_if(loot_.items.begin(), loot_.items.end(), [id](const auto& item) { return item.id == id; });
    if (source == loot_.items.end() || !close_to_loot(*latest_local_pose_, *source) ||
        !loot_tool_ready(source->kind, local_.held_item.get(), latest_local_stock_.get())) return false;
    /// A reliable current pose allows stationary players to pick up items without a movement heartbeat.
    send_interaction_pose();
    auto bytes = packet(Kind::loot_claim);
    append(bytes, local_.epoch);
    append(bytes, local_.map);
    append(bytes, id);
    if (!send_map_event(host_peer_, std::move(bytes))) return false;
    loot_requests_.insert(id);
    return true;
}

void Session::receive_loot_claim(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size, bool verified_pick) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, id{};
    MapId map{};
    if (!loot_.map || loot_.map != local_.map || guest.presence.map != local_.map ||
        guest.presence.campaign != local_.campaign || !guest.loot_revision || !guest.appearance ||
        now_ms_ - guest.pose_at > LootClaimPoseAgeMs || loot_claims_.size() >= MaxPendingLootClaims ||
        guest.loot_requests.size() >= MaxPendingLootPerPeer ||
        !reader.read(epoch) || epoch != guest.presence.epoch || !reader.read(map) || map != loot_.map ||
        !reader.read(id) || !id || !reader.empty() || guest.loot_requests.count(id)) return;
    const auto source = std::find_if(loot_.items.begin(), loot_.items.end(), [id](const auto& item) { return item.id == id; });
    const auto* stock = guest.checkpoint ? guest.checkpoint->stock.get() : nullptr;
    if (source == loot_.items.end() || !find_loot_source(guest.sent_loot.items, id) ||
        committed_loot_.count(id) || !close_to_loot(guest.presence.pose, *source) ||
        (!verified_pick && !loot_tool_ready(source->kind, guest.presence.held_item.get(), stock))) {
        /// The current volume can change after the guest sees its prompt. Release that request for retry.
        const auto queued = std::count_if(outbox_.begin(), outbox_.end(), [peer](const Pending& pending) {
            return queued_event(pending.packet, Kind::loot_grant, peer);
        });
        if (static_cast<std::size_t>(queued) < MaxPendingLootPerPeer) {
            guest.loot_requests.insert(id);
            send_loot_grant({peer, map, id, {}});
        }
        return;
    }
    if (role_ == SessionRole::host && !reserve_award(peer, guest, id, local_id_, 0)) return;
    guest.loot_requests.insert(id);
    loot_claims_.push_back({peer, map, id, guest.appearance, guest.presence.pose});
}

std::vector<GuestLootClaim> Session::take_loot_claims() {
    return std::exchange(loot_claims_, {});
}

bool Session::submit_mining_completion(const MiningCompletion& node) {
    if (!map_viewer_ready() || !map_appearance(remote_enemy_owner()) || overflowed_ || !latest_local_pose_ ||
        !node.map || node.map != local_.map || node.map != loot_.map || !node.index ||
        (node.index & GlassRockIndexBit) || !node.hits || node.hits > 8 ||
        std::binary_search(loot_.depleted_mines.begin(), loot_.depleted_mines.end(), node.index)) {
        return false;
    }
    send_interaction_pose();
    auto bytes = packet(Kind::mining_complete);
    append(bytes, local_.epoch);
    append(bytes, node.map);
    append(bytes, node.index);
    append(bytes, node.hits);
    return send_map_event(host_peer_, std::move(bytes));
}

void Session::receive_mining_completion(PeerId peer, const Guest& guest, const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    MiningCompletion node;
    std::uint32_t epoch{};
    if (!loot_.map || loot_.map != local_.map || guest.presence.map != local_.map ||
        guest.presence.campaign != local_.campaign || !guest.loot_revision || !guest.appearance ||
        now_ms_ - guest.pose_at > LootClaimPoseAgeMs || mining_completions_.size() >= MaxPendingMining ||
        !reader.read(epoch) || epoch != guest.presence.epoch || !reader.read(node.map) || node.map != loot_.map ||
        !reader.read(node.index) || !node.index || (node.index & GlassRockIndexBit) ||
        !reader.read(node.hits) || !node.hits || node.hits > 8 || !reader.empty() ||
        std::binary_search(loot_.depleted_mines.begin(), loot_.depleted_mines.end(), node.index) ||
        std::any_of(mining_completions_.begin(), mining_completions_.end(), [&](const auto& pending) {
            return pending.peer == peer && pending.node.index == node.index;
        })) return;
    mining_completions_.push_back({node, peer, guest.appearance, guest.presence.pose});
}

std::vector<GuestMiningCompletion> Session::take_mining_completions() {
    return std::exchange(mining_completions_, {});
}

// A repeated snapshot must spend each new unit at most once, including split stacks.
void Session::reconcile_awards(PeerId peer, Campaign campaign, const std::shared_ptr<const PlayerStockCheckpoint>& stock) {
    if (!stock || awards_.empty()) return;
    const auto count = [](const PlayerStockCheckpoint& state, std::uint32_t id) {
        std::int64_t total{};
        for (const auto& bag : state.bags) for (const auto& row : bag)
            if (row.id == static_cast<std::int32_t>(id) && row.count > 0) total += row.count;
        return total;
    };
    std::map<std::uint32_t, std::int64_t> used;
    for (auto& award : awards_) {
        auto& grant = award.grant;
        if (grant.peer != peer || grant.campaign != campaign || grant.items.empty()) continue;
        if (award.before) for (auto& item : grant.items) {
            auto& spent = used[item.item];
            const auto delta = count(*stock,item.item) - count(*award.before,item.item) - spent;
            if (delta <= 0) continue;
            const auto received = static_cast<std::uint32_t>(std::min<std::int64_t>(delta,item.amount));
            item.amount -= received;
            spent += received;
            grant.survey = false;
        }
        award.before = stock;
        erase_matching(grant.items, [](const auto& item){ return !item.amount; });
        if (grant.items.empty()) grant.id = 0;
    }
    erase_matching(awards_, [](const Award& a){ return !a.grant.id; });
}

bool Session::reserve_award(PeerId peer, const Guest& guest, std::uint32_t id, PeerId owner, std::uint32_t generation) {
    if (awards_.size() >= MaxPendingLootClaims) return false;
    std::size_t pending{};
    for (const auto& a : awards_) if (a.grant.peer == peer) {
        if (++pending >= MaxPendingLootGrants || (a.grant.id == id && a.grant.map == guest.presence.map &&
            a.grant.campaign == guest.presence.campaign)) return false;
    }
    awards_.push_back({{peer,guest.presence.map,id,{},false,guest.presence.campaign,guest.appearance},
                       owner,generation,false,now_ms_ + 10000,guest.checkpoint ? guest.checkpoint->stock : nullptr});
    return true;
}

static std::vector<std::uint8_t> award_packet(const LootGrant& grant, std::uint32_t epoch, Kind kind) {
    auto bytes = packet(kind);
    append(bytes, epoch);
    append(bytes, grant.map);
    append(bytes, grant.id);
    append(bytes, static_cast<std::uint8_t>(grant.items.size()));
    for (const auto& stack : grant.items) {
        append(bytes, stack.item);
        append(bytes, stack.amount);
        append(bytes, static_cast<std::uint32_t>(stack.work));
    }
    if (grant.survey) append(bytes, std::uint8_t{1});
    return bytes;
}

void Session::recover_awards(PeerId peer, Guest& guest) {
    if (!guest.presence.map || guest.pending_restore_serial || guest.checkpoint_state != CheckpointState::writable) return;
    for (auto& a : awards_) {
        auto& grant = a.grant;
        if (grant.peer != peer || a.sent || grant.items.empty() || guest.presence.map != grant.map ||
            guest.presence.campaign != grant.campaign) continue;
        a.sent = enqueue(peer, true, award_packet(grant, guest.presence.epoch, Kind::loot_recovery));
    }
}

void Session::confirm_loot_grant(const LootGrant& grant) {
    if (role_ != SessionRole::guest || !admitted_ || !host_peer_ || grant.map != local_.map ||
        grant.campaign != local_.campaign || !grant.id) return;
    auto bytes = packet(Kind::loot_receipt);
    append(bytes, local_.epoch);
    append(bytes, grant.map);
    append(bytes, grant.id);
    enqueue(host_peer_, true, std::move(bytes));
}

bool Session::send_loot_grant(const LootGrant& grant) {
    const bool awarded = !grant.items.empty();
    if (!grant.id || !grant.map || grant.items.size() > MaxLootStacks ||
        (grant.survey && grant.items.size() != 1) ||
        !std::all_of(grant.items.begin(), grant.items.end(), valid_loot_stack)) return false;
    auto retained = std::find_if(awards_.begin(), awards_.end(), [&](const Award& a) {
        return a.owner == local_id_ && a.grant.peer == grant.peer && a.grant.id == grant.id &&
               a.grant.map == grant.map && (!grant.claimant || grant.claimant == a.grant.claimant);
    });
    const auto found = map_viewers().find(grant.peer);
    const auto campaign = suspended_loot_campaign_.value_or(local_.campaign);
    const bool current = runs_map() && grant.map == loot_.map && (host_loot_suspended() || grant.map == local_.map) &&
        found != map_viewers().end() && found->second.presence.map == grant.map &&
        found->second.presence.campaign == campaign && found->second.loot_requests.count(grant.id) &&
        (!grant.claimant || found->second.appearance == grant.claimant);
    if (awarded && (retained != awards_.end() && !retained->grant.items.empty())) return false;
    if (awarded && current && committed_loot_.count(grant.id)) return false;
    if (retained != awards_.end()) {
        if (!awarded) awards_.erase(retained);
        else {
            retained->grant.items = grant.items;
            retained->grant.survey = grant.survey;
            // Even if the claimant left, the current world must retire its committed source.
            if (!current && (grant.map != loot_.map || campaign != retained->grant.campaign)) return true;
        }
    }
    bool sent = false;
    if (current) {
        sent = send_map_event(grant.peer, award_packet(grant, found->second.presence.epoch, Kind::loot_grant));
    } else if (role_ == SessionRole::guest && awarded && grant.claimant && local_enemy_owner() &&
               grant.map == local_.map && grant.map == loot_.map && grant.campaign == local_.campaign &&
               !committed_loot_.count(grant.id)) {
        // After departure the host still checks the original reservation. Continue
        // through the same removal below so observers lose the prompt immediately.
        auto out = map_header(assigned_enemy_generation_, grant.peer);
        const auto body = award_packet(grant, grant.claimant, Kind::loot_grant);
        out.insert(out.end(), body.begin(), body.end());
        sent = enqueue(host_peer_, true, std::move(out));
    } else if (!awarded || retained == awards_.end()) return false;
    if (!sent && !grant.claimant) {
        // Only a verified native completion can retire the source after a failed enqueue.
        if (awarded && retained != awards_.end()) retained->grant.items.clear();
        return false;
    }
    if (awarded && retained != awards_.end()) retained->sent = sent;
    else if (!sent) return false;
    if (current) found->second.loot_requests.erase(grant.id);
    if (awarded) {
        committed_loot_.insert(grant.id);
        const auto removed = std::find_if(loot_.items.begin(), loot_.items.end(),
            [&](const auto& item) { return item.id == grant.id; });
        // The native cut fade owns visual retirement, even when the grant reaches this thread first.
        if (removed != loot_.items.end() && !carve_loot(removed->kind)) {
            loot_.items.erase(removed);
            for (auto& [peer, viewer] : map_viewers()) {
                if (viewer.presence.map == loot_.map && viewer.presence.campaign == campaign) {
                    send_loot(peer, viewer);
                }
            }
        }
    }
    return true;
}

void Session::receive_loot_grant(const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{};
    std::uint8_t count{};
    const bool recovery = bytes[0] == static_cast<std::uint8_t>(Kind::loot_recovery);
    LootGrant grant{local_id_, {}, 0, {}};
    if (!local_.map || (!recovery && loot_.map != local_.map) || !reader.read(epoch) || epoch != local_.epoch ||
        !reader.read(grant.map) || grant.map != local_.map || !reader.read(grant.id) ||
        (!recovery && !loot_requests_.count(grant.id)) || committed_loot_.count(grant.id) ||
        !reader.read(count) || (recovery && !count) || count > MaxLootStacks || (count && loot_grants_.size() >= MaxPendingLootGrants)) return;
    grant.items.reserve(count);
    for (std::uint8_t index = 0; index < count; ++index) {
        LootStack stack{};
        if (!reader.read(stack.item) || !reader.read(stack.amount) || !reader.read(stack.work) || !valid_loot_stack(stack)) return;
        grant.items.push_back(stack);
    }
    if (!reader.empty()) {
        std::uint8_t survey{};
        if (count != 1 || !reader.read(survey) || survey != 1 || !reader.empty()) return;
        grant.survey = true;
    }
    loot_requests_.erase(grant.id);
    if (!count) return;
    committed_loot_.insert(grant.id);
    erase_matching(displayed_loot_.items, [&](const auto& item) { return item.id == grant.id && !carve_loot(item.kind); });
    grant.campaign = local_.campaign;
    loot_grants_.push_back(std::move(grant));
}

std::vector<LootGrant> Session::take_loot_grants() {
    return std::exchange(loot_grants_, {});
}

void Session::receive_guest(PeerId peer, const std::uint8_t* bytes, std::size_t size, bool reliable) {
    const auto found = guests_.find(peer);
    if (found == guests_.end()) {
        return;
    }
    auto& guest = found->second;
    Reader reader(bytes + 1, size - 1);
    const auto kind = static_cast<Kind>(bytes[0]);
    if (kind == Kind::loot_receipt) {
        MapId map{};
        std::uint32_t epoch{}, id{};
        if (!reliable || !reader.read(epoch) || guest.presence.epoch != epoch || !reader.read(map) ||
            map != guest.presence.map || !reader.read(id) || !reader.empty()) return;
        erase_matching(awards_, [&](const Award& a) {
            return a.sent && a.grant.peer == peer && a.grant.map == map && a.grant.id == id &&
                   a.grant.campaign == guest.presence.campaign;
        });
        return;
    }
    if (kind == Kind::party_roles) return; // Only the host can publish permissions.
    if (kind==Kind::join_fight) {
        std::uint32_t visit{},serial{};
        std::uint64_t ticket{};
        if (!reliable || !reader.read(visit) || !visit || visit!=guest.presence.epoch ||
            !reader.read(serial) || !newer_epoch(serial,guest.last_party_command) ||
            !reader.read(ticket) || !reader.empty() || !ticket || ticket!=guest.offered_fight ||
            ticket!=fight_ticket_ || fight_epoch_!=local_.epoch || local_.raid_traversal ||
            guest.presence.raid_traversal || !party_destination(peer)) return;
        guest.last_party_command=serial;
        if (now_ms_<guest.next_party_command) return;
        guest.next_party_command=now_ms_+1000;
        const auto* boss=live_fight();
        const auto destination=party_destination(local_id_);
        if (destination && boss && boss->id==fight_actor_ &&
            story_fight(boss->mesh)->id==static_cast<std::uint16_t>(ticket))
            queue_peer_restore(peer,*destination,true);
        return;
    }
    if (kind == Kind::party_command) {
        std::uint32_t visit{}, revision{}, serial{}; // Sender's map visit, roster and request generation.
        std::uint8_t operation{}; // Deliberately excludes grants, server settings and save commands.
        PeerId target{}; // The transport supplies the caller, never the packet.
        if (!reliable || !is_admin(peer) || !guest.presence.map || guest.pending_restore_serial ||
            !reader.read(visit) || visit != guest.presence.epoch ||
            !reader.read(revision) || revision != party_revision_ ||
            !reader.read(serial) || !newer_epoch(serial, guest.last_party_command) ||
            !reader.read(operation) || !reader.read(target) || !reader.empty()) return;
        const auto action = static_cast<PartyAction>(operation);
        if (!permitted(peer, action, target)) return;
        guest.last_party_command = serial;
        if (now_ms_ < guest.next_party_command) return;
        guest.next_party_command = now_ms_ + 200;
        execute_party_action(peer, action, target);
        return;
    }
    if (kind == Kind::bird_body) {
        receive_bird_body(peer, bytes, size, reliable);
        return;
    }
    if (kind == Kind::owned_enemy) {
        receive_owned_enemy(peer, bytes, size, reliable);
        return;
    }
    if (kind == Kind::rope_installations) {
        if (reliable) receive_installations(peer, guest, bytes, size);
        return;
    }
    if (kind == Kind::raid_time) {
        if (reliable) receive_raid_time(peer, guest, bytes, size);
        return;
    }
    if (kind == Kind::bird_shot) {
        receive_bird_shot(peer, bytes, size, reliable);
        return;
    }
    if (enemy_packet(kind) || kind == Kind::enemy_owner || kind == Kind::enemy_damage || kind == Kind::shared_hit_effect ||
        kind == Kind::peer_teleport || kind == Kind::peer_restore || kind == Kind::pvp_rule || pvp_receipt(kind) ||
        kind == Kind::peer_heal || kind == Kind::silkfang_trap || projectile_packet(kind)) {
        return;
    }
    if (pvp_intent(kind)) {
        if (reliable) receive_pvp_contact(peer, guest, bytes, size);
        return;
    }
    if (guest.enemy_owner_generation && map_request(kind)) return;
    if (loot_packet(kind)) {
        if (reliable && kind == Kind::loot_claim) receive_loot_claim(peer, guest, bytes, size);
        if (reliable && kind == Kind::mining_complete) receive_mining_completion(peer, guest, bytes, size);
        if (reliable && kind == Kind::route_request) receive_route_request(peer, guest, bytes, size);
        if (reliable && kind == Kind::rope_grip) receive_rope_grip(peer, guest, bytes, size);
        return;
    }
    if (kind == Kind::enemy_hit) {
        if (reliable) {
            receive_enemy_hit(peer, guest, bytes, size);
        }
        return;
    }
    if (kind == Kind::stock_spawn_request) {
        if (reliable) receive_spawn_request(peer, guest, bytes, size);
        return;
    }
    if (kind == Kind::peer_restore_result) {
        std::uint32_t serial{};
        std::uint8_t restored{};
        if (!reliable || !reader.read(serial) || !reader.read(restored) || restored > 1 || !reader.empty()) return;
        if (!serial) {
            // A named load can supersede admission before the guest's first map.
            if (guest.checkpoint_state == CheckpointState::admitting)
                guest.checkpoint_state = restored ? CheckpointState::writable : CheckpointState::failed;
        } else if (serial == guest.pending_restore_serial) {
            guest.pending_restore_serial = 0;
            guest.named_restore.reset();
            guest.checkpoint_state = restored ? CheckpointState::writable : CheckpointState::failed;
            peer_restore_results_.insert_or_assign(peer, PeerRestoreResult{peer, restored != 0});
            // A successful restore always resets the visit. Do not promote its outgoing pawn.
            if (!restored && guest.presence.map) reconcile_enemy_maps();
        }
        return;
    }
    const auto can_checkpoint = [&] {
        const auto status = peer_health_.find(peer);
        return status == peer_health_.end() || status->second.current > 0;
    };
    if (kind == Kind::player_save) {
        // The authenticated sender owns exactly one row. A party reply never triggers another broadcast.
        std::uint32_t epoch{}, serial{};
        std::uint8_t event{};
        if (!reliable || !can_checkpoint() || !guest.presence.map || guest.pending_restore_serial ||
            guest.checkpoint_state != CheckpointState::writable || !reader.read(epoch) || epoch != guest.presence.epoch ||
            !reader.read(serial) || !serial || !reader.read(event)) return;
        const auto reason = static_cast<SaveReason>(event);
        if (reason == SaveReason::none || reason > SaveReason::departure ||
            (reason == SaveReason::party ? serial != guest.requested_save : !newer_epoch(serial, guest.last_save))) return;
        if ((reason == SaveReason::balloon && now_ms_ < guest.next_balloon) ||
            (reason == SaveReason::arrival && guest.saved_arrival) ||
            ((reason == SaveReason::teleport || reason == SaveReason::manual) && now_ms_ < guest.next_save) ||
            now_ms_ < guest.departing_until) {
            guest.last_save = serial; // A throttled event cannot be replayed later.
            return;
        }
        auto point = read_checkpoint(reader);
        if (!point || !point->stock || !point->live || !point->vitals ||
            point->map != guest.presence.map || point->level != guest.presence.level ||
            point->campaign != guest.presence.campaign) return;
        if (reason == SaveReason::party) guest.requested_save = 0;
        else guest.last_save = serial;
        if (reason == SaveReason::arrival) guest.saved_arrival = true;
        if (reason == SaveReason::teleport || reason == SaveReason::manual) guest.next_save = now_ms_ + 250;
        if (reason == SaveReason::balloon) {
            guest.next_balloon = now_ms_ + 2000;
            save_for_party(peer, point->campaign);
        }
        guest.vitals = point->vitals;
        guest.checkpoint = *point;
        reconcile_awards(peer, point->campaign, point->stock);
        if (reason == SaveReason::departure) {
            // Zero request number distinguishes the receipt from a party balloon.
            guest.departing_until = now_ms_ + 2000;
            auto ack = packet(Kind::player_save);
            append(ack, epoch);
            append(ack, std::uint32_t{});
            append(ack, serial);
            enqueue(peer, true, std::move(ack));
            return;
        }
        saved_players_.insert_or_assign(peer, std::move(*point));
        return;
    }
    if (now_ms_ < guest.departing_until &&
        (kind == Kind::movement || kind == Kind::vitals || kind == Kind::player_details)) return;
    if ((kind == Kind::vitals || kind == Kind::player_details) && !can_checkpoint()) return;
    if (kind == Kind::vitals) {
        PlayerVitals vitals{}; // The authenticated connection identifies the guest.
        if (guest.checkpoint_state == CheckpointState::writable && reliable && read_vitals(reader, vitals)) {
            guest.vitals = vitals;
            if (guest.checkpoint) {
                guest.checkpoint->vitals = vitals;
            }
        }
        return;
    }
    if (kind == Kind::player_details) {
        std::uint32_t epoch{};
        if (!reliable || guest.checkpoint_state != CheckpointState::writable || !guest.checkpoint || !guest.presence.map ||
            !reader.read(epoch) || epoch != guest.presence.epoch) return;
        PlayerCheckpoint updates;
        if (!decode_player_details(reader.current(), reader.remaining(), updates)) return;
        if (updates.stock) {
            reconcile_awards(peer, guest.presence.campaign, updates.stock);
            guest.checkpoint->stock = std::move(updates.stock);
        }
        if (updates.live) guest.checkpoint->live = updates.live;
        return;
    }
    if (kind == Kind::health) {
        PlayerHealth health{};
        if (reliable && read_health(reader, health)) {
            const auto current = peer_health_.find(peer);
            if (current == peer_health_.end() || !(current->second == health)) {
                const bool became_alive = current != peer_health_.end() && current->second.current <= 0 && health.current > 0;
                if (became_alive) guest.raid_joined_at = now_ms_;
                if (became_alive || health.current <= 0)
                    player_body(peer, guest.presence, guest.appearance, health.current <= 0);
                peer_health_.insert_or_assign(peer, health);
                if (health.current <= 0) {
                    guest.declared_grip = 0;
                    release_grip(peer);
                    // A lethal hit can race a reliable command sent to the old pawn.
                    if (guest.named_restore) guest.pending_restore_serial = 0;
                }
                forward_health(peer, health);
                if (became_alive) resume_checkpoint(peer, guest);
                if (became_alive && guest.presence.map) reconcile_enemy_maps();
            }
        }
        return;
    }
    std::uint32_t epoch{};
    if (!reader.read(epoch) || !epoch) {
        return;
    }
    if (kind == Kind::head_turn) {
        auto& visit = guest.presence;
        if (!reliable && visit.map && visit.epoch == epoch && !guest.pending_restore_serial &&
            (!visit.head_at || now_ms_ >= *visit.head_at + 25) && receive_head(reader, visit, now_ms_))
            route_head(peer, visit, guest.appearance);
        return;
    }
    if (kind == Kind::viewpoint) {
        auto& visit = guest.presence;
        if (!reliable && visit.map && visit.epoch == epoch && !guest.pending_restore_serial &&
            (!visit.camera_at || now_ms_ >= *visit.camera_at + 100) && read_camera(reader, visit.camera_offset)) {
            visit.camera_at = now_ms_;
            route_camera(peer, visit, guest.appearance);
        }
        return;
    }
    if (kind == Kind::map) {
        Presence next{};
        next.epoch = epoch;
        std::uint8_t campaign{};
        if (!reliable || !newer_epoch(epoch, guest.presence.epoch) || !reader.read(next.map) ||
            (next.map && (!reader.read(next.level) || next.level > 1000 || !reader.read(campaign) ||
                          campaign > static_cast<std::uint8_t>(Campaign::deep) || !reader.player_pose(next.pose)))) {
            return;
        }
        std::uint32_t retry_generation{};
        if (!reader.empty()) {
            // Only a departing map owner can include a Retry generation.
            if (next.map || !reader.read(retry_generation) || !retry_generation || !reader.empty()) return;
            const auto map = enemy_maps_.find({guest.presence.campaign, guest.presence.map});
            if (map == enemy_maps_.end() || map->second.owner != peer || map->second.owner_epoch != guest.presence.epoch ||
                map->second.generation != retry_generation) {
                // A death can reach us just after we changed the lease. The authenticated player
                // still left the map, but its previous generation cannot reserve enemy authority.
                retry_generation = 0;
            }
        }
        next.campaign = static_cast<Campaign>(campaign);
        if (!retry_generation && (guest.presence.map != next.map || guest.presence.campaign != next.campaign))
            handoff_departing_owner(peer, guest.presence, guest.enemy_owner_generation);
        clear_peer_effects(peer);
        const MapId prior_map = guest.presence.map;
        const auto prior_appearance = guest.appearance;
        for (auto& [key, channel] : mod_channels_) leave_mod_channel(key, channel, peer);
        clear_peer_actions(peer);
        guest.spawn_budget = {};
        const bool guarding = !next.map && guards_.count(peer);
        erase_matching(outbox_, [peer, guarding](const Pending& pending) {
            const auto opcode = queued_kind(pending.packet.bytes);
            return (companion_packet(opcode) && ((!guarding && pending.subject == peer) || pending.packet.peer == peer)) ||
                   (pvp_receipt(opcode) && pending.subject == peer) ||
                   (pending.packet.peer == peer &&
                    (enemy_packet(opcode) || opcode == Kind::motion_batch || opcode == Kind::enemy_owner || opcode == Kind::map_event ||
                     opcode == Kind::enemy_handoff_ready || opcode == Kind::enemy_damage ||
                     opcode == Kind::shared_hit_effect || opcode == Kind::silkfang_trap ||
                     opcode == Kind::peer_teleport || opcode == Kind::peer_restore || pvp_receipt(opcode) ||
                     opcode == Kind::peer_heal || opcode == Kind::mod_channel ||
                     loot_packet(opcode) || projectile_packet(opcode)));
        });
        if (next.map) end_guard(peer);
        guest.presence = next;
        if (next.map) guest.last_campaign = next.campaign;
        guest.raid_joined_at = now_ms_;
        guest.requested_save = 0;
        guest.saved_arrival = false;
        guest.departing_until = 0;
        guest.appearance = next.map ? advance(appearance_counter_) : 0;
        guest.enemy_revision = 0;
        guest.first_enemy_revision = 0;
        guest.enemy_owner_generation = 0;
        guest.loot_revision = 0;
        guest.route_request = 0;
        guest.next_route_request = 0;
        guest.grip_serial = guest.declared_grip = 0;
        guest.next_grip = 0;
        guest.rope_intent = {};
        guest.sent_loot = {};
        guest.loot_requests.clear();
        guest.latest_action = 0;
        guest.offered_fight = 0;
        guest.enemy_swing = {};
        guest.last_bird_shot = 0;
        guest.last_pvp_attack = 0;
        guest.pose_at = now_ms_;
        guest.pose_confirmed = true;
        guest.action_at = 0;
        // Reliable ordering means this fresh visit superseded a request before native execution.
        // Keep a zero-map loading notice pending: intentional restores send that first.
        if (guest.pending_restore_serial && next.map) {
            guest.pending_restore_serial = 0;
            guest.named_restore.reset();
            guest.checkpoint_state = CheckpointState::awaiting_sample;
        }
        resume_checkpoint(peer, guest);
        sample_guest_checkpoint(peer, guest);
        recover_awards(peer, guest);
        refresh_visibility(peer, prior_map, prior_appearance, next, guest.appearance);
        for (const auto& [owner, party] : guards_) send_guard(peer, next, owner, party);
        for (const auto& record : bodies_) {
            if (next.map == record.body.map && next.campaign == record.body.campaign && !record.expired(now_ms_))
                send_bird_body(peer, next.epoch, record.body, record.body.companion_slot ? static_cast<std::uint32_t>(record.expires - now_ms_) : BodyLifetimeMs);
        }
        update_retry_owner(peer, next, retry_generation != 0);
        reconcile_enemy_maps();
        if (loot_.map && next.map == loot_.map && next.campaign == local_.campaign) send_loot(peer, guest);
    } else if (kind == Kind::movement && guest.presence.map && epoch == guest.presence.epoch) {
        std::uint16_t sequence{};
        Pose pose{};
        if (!reader.read(sequence) || !newer(sequence, guest.presence.sequence) ||
            !reader.player_pose(pose) || !reader.empty()) {
            return;
        }
        // Refresh authoritative reach even when the observers already have this exact reliable pose.
        const bool redundant = reliable && guest.pose_confirmed && pose == guest.presence.pose;
        guest.presence.sequence = sequence;
        guest.presence.pose = pose;
        guest.pose_at = now_ms_;
        guest.pose_confirmed = reliable;
        if (guest.checkpoint_state == CheckpointState::awaiting_sample || !guest.checkpoint ||
            guest.checkpoint->map != guest.presence.map || guest.checkpoint->campaign != guest.presence.campaign ||
            guest.checkpoint->level != guest.presence.level) {
            sample_guest_checkpoint(peer, guest);
        } else if (can_checkpoint() && guest.checkpoint_state == CheckpointState::writable && !guest.pending_restore_serial) {
            guest.checkpoint->pose = pose;
            guest.checkpoint->pose.velocity = {};
        }
        if (!redundant) forward_pose(peer, guest.presence, guest.appearance, reliable);
    } else if (companion_packet(kind) && guest.presence.map && epoch == guest.presence.epoch) {
        auto& presence = guest.presence;
        if (kind == Kind::companion_roster && reliable) {
            std::uint8_t slot{};
            if (read_companion_slot(reader, presence.companions, presence.companion_revisions, slot)) {
                auto& display = presence.support_display[slot];
                if (display.revision) advance(display.revision);
                const auto& row = presence.companions[slot];
                if (display.instance != row.instance || display.stock_id != row.stock_id || !row.capsule)
                    display.hidden_token = 0;
                presence.companion_detail_revisions[slot] = {};
                refresh_companion_carry(peer, presence);
                forward_companions(peer, presence, guest.appearance, slot, true);
            }
        } else if (kind == Kind::companion_motion) {
            const auto mask = read_companion_motion(reader, presence.companions, presence.companion_revisions);
            if (mask) forward_companions(peer, presence, guest.appearance, std::nullopt, reliable, mask);
        } else if (const auto detail = reliable ? companion_detail_for(kind) : std::nullopt) {
            std::uint8_t slot{};
            if (read_companion_detail(reader, *detail, presence.companions, presence.companion_revisions,
                                      presence.companion_detail_revisions, slot)) {
                forward_companion_detail(peer, presence, guest.appearance, slot, *detail);
            }
        }
    } else if (kind == Kind::assets && reliable && guest.presence.map && epoch == guest.presence.epoch) {
        if (auto assets = read_assets(reader); assets && changed_detail(guest.presence.appearance_assets, assets)) {
            guest.presence.appearance_assets = std::move(assets);
            forward_assets(peer, guest.presence, guest.appearance);
        }
    } else if (reliable && guest.presence.map && epoch == guest.presence.epoch) {
        if (kind == Kind::held_item && read_weapon_visual(reader, guest.presence, now_ms_)) {
            forward_detail(peer, guest.presence, guest.appearance, Detail::item);
        } else if (kind == Kind::action && read_action(reader, guest.presence.action_animation)) {
            const auto& action = guest.presence.action_animation;
            if (action && newer_epoch(action->instance, guest.latest_action)) {
                guest.latest_action = action->instance;
                guest.action_at = now_ms_;
            }
            forward_detail(peer, guest.presence, guest.appearance, Detail::action);
        } else if (kind == Kind::effects && read_effects(reader, guest.presence.effects)) {
            forward_detail(peer, guest.presence, guest.appearance, Detail::effects);
        } else if (kind == Kind::locomotion_animation &&
                   read_locomotion_animation(reader, guest.presence)) {
            forward_detail(peer, guest.presence, guest.appearance, Detail::locomotion_animation);
        }
    }
}

/// Restricted to authenticated, visit-checked simulation results. Never process
/// lobby control, profile or admin messages from a delegated map simulator.
void Session::receive_map_result(const std::uint8_t* bytes, std::size_t size, bool reliable) {
    Reader reader(bytes + 1, size - 1);
    const auto kind = static_cast<Kind>(bytes[0]);
    if (projectile_packet(kind)) {
        if (reliable) receive_projectile(bytes, size);
        return;
    }
    if (loot_packet(kind)) {
        if (reliable && kind == Kind::loot_roster) receive_loot_roster(bytes, size);
        if (reliable && kind == Kind::route_snapshot) receive_routes(bytes, size);
        if (reliable && kind == Kind::loot_grant) receive_loot_grant(bytes, size);
        return;
    }
    if (kind == Kind::enemy_damage) {
        std::uint32_t viewer_epoch{};
        MapId map{};
        EnemyDamage damage{};
        const auto read_details = [&] {
            if (reader.empty()) return true;
            if (!reader.read(damage.stock_enemy_id) || !valid_damage_enemy_id(damage.stock_enemy_id)) return false;
            if (reader.empty()) return true;
            auto& impact = damage.impact;
            if (!damage.stock_enemy_id || !reader.read(impact.kind)) return false;
            for (auto& c : impact.direction) if (!reader.read(c)) return false;
            if (!reader.empty() && (!reader.read(impact.attack) || !impact.attack || !reader.read(impact.monster))) return false;
            // A delegated map owner may identify a stock attack, never select an effect or direction.
            if (enemy_owner_generation() && !impact.selector_only()) return false;
            return reader.empty() && !impact.empty() && impact.valid() && impact.matches_attack(damage.stock_enemy_id);
        };
        if (reliable && local_.map && enemy_authority_map() == local_.map && reader.read(viewer_epoch) &&
            viewer_epoch == local_.epoch && reader.read(map) && map == local_.map &&
            reader.read(damage.serial) && newer_epoch(damage.serial, received_damage_serial_) &&
            reader.read(damage.enemy) && damage.enemy && reader.scalar(damage.amount, MaxEnemyDamage) &&
            damage.amount > 0.0f && read_details()) {
            received_damage_serial_ = damage.serial;
            if (enemy_damage_.size() < MaxPendingEnemyDamage) {
                enemy_damage_.push_back(damage);
            }
        }
        return;
    }
    if (kind == Kind::enemy_hit_confirmed || kind == Kind::enemy_sweep_miss) {
        std::uint32_t epoch{};
        MapId map{};
        EnemyHitConfirmation impact{};
        if (!reliable || !local_.map || enemy_authority_map() != local_.map || !reader.read(epoch) || epoch != local_.epoch ||
            !reader.read(map) || map != local_.map || !reader.read(impact.hit.enemy) || !reader.read(impact.hit.attack)) return;
        impact.scene_miss = kind == Kind::enemy_sweep_miss;
        if (impact.scene_miss && !reader.empty()) return;
        if (reader.remaining() > 3) {
            auto& at = impact.contact.emplace();
            std::uint8_t alive{};
            if (!reader.read(alive) || alive > 1) return;
            at.survived = alive != 0;
            for (float& x : at.point) if (!reader.scalar(x, CoordinateLimit)) return;
            for (float& x : at.rotation) if (!reader.scalar(x, 360.f)) return;
        }
        if (!impact.scene_miss && (!reader.read(impact.spark) || (impact.spark != 1 && impact.spark != 2) ||
            !reader.read(impact.cue) || impact.cue > MaxEnemyContactCue ||
            !reader.read(impact.blood) || impact.blood > MaxEnemyContactBlood || !reader.empty())) return;
        const auto sent = std::find_if(unconfirmed_hits_.begin(), unconfirmed_hits_.end(), [&](const auto& entry) {
            return entry.first.attack == impact.hit.attack && entry.first.enemy == impact.hit.enemy;
        });
        if (sent == unconfirmed_hits_.end()) return;
        const bool fresh = now_ms_ - sent->second <= EnemyHitActionAgeMs;
        if (impact.scene_miss && (!fresh || !sent->first.sample || !local_.action_animation ||
            local_.action_animation->instance != impact.hit.attack || !submitted_swing_.reopen(sent->first))) return;
        unconfirmed_hits_.erase(sent);
        if (fresh && confirmed_hits_.size() < MaxPendingEnemyDamage) confirmed_hits_.push_back(impact);
        return;
    }
    if (kind == Kind::silkfang_trap) {
        std::uint32_t epoch{};
        SilkfangTrap trap{};
        if (!reliable || !local_.map || enemy_authority_map() != local_.map ||
            !reader.read(epoch) || epoch != local_.epoch || !reader.read(trap.map) || trap.map != local_.map ||
            !reader.read(trap.id) || !trap.id || !reader.read(trap.duration_ms) ||
            trap.duration_ms > MaxSilkfangBindMs || !reader.empty()) return;
        if (trap.duration_ms) {
            if (!newer_epoch(trap.id, last_silkfang_bind_) || silkfang_traps_.size() >= MaxPendingSilkfangTraps - 1) return;
            last_silkfang_bind_ = active_silkfang_bind_ = trap.id;
        } else {
            if (trap.id != active_silkfang_bind_) return;
            active_silkfang_bind_ = 0;
        }
        silkfang_traps_.push_back(trap);
        return;
    }
    if (kind == Kind::shared_hit_effect) {
        std::uint32_t epoch{}, serial{};
        SharedHitEffect effect{};
        if (!reliable || !local_.map || enemy_authority_map() != local_.map ||
            !reader.read(epoch) || epoch != local_.epoch || !reader.read(effect.map) || effect.map != local_.map ||
            !reader.read(serial) || !newer_epoch(serial, received_shared_hit_serial_) ||
            !reader.read(effect.enemy) || !reader.read(effect.cue) || !reader.read(effect.blood) ||
            !reader.read(effect.spark)) return;
        for (auto& value : effect.point) if (!reader.scalar(value, CoordinateLimit)) return;
        for (auto& value : effect.rotation) if (!reader.scalar(value, 360.0f)) return;
        if (!reader.empty() || !valid_shared_hit_effect(effect)) return;
        received_shared_hit_serial_ = serial;
        if (shared_hit_effects_.size() < MaxPendingHitEffects) shared_hit_effects_.push_back(effect);
        return;
    }
}

void Session::receive_host(const std::uint8_t* bytes, std::size_t size, bool reliable) {
    Reader reader(bytes + 1, size - 1);
    const auto kind = static_cast<Kind>(bytes[0]);
    if (kind == Kind::loot_recovery) {
        if (reliable && admitted_ && checkpoint_writable_) receive_loot_grant(bytes, size);
        return;
    }
    if (kind == Kind::checkpoint_retry) {
        std::uint32_t visit{};
        if (!reliable || !admitted_ || !reader.read(visit) || !visit || visit != local_.epoch ||
            !reader.empty() || visit == retry_visit_ || !local_health_ || local_health_->current > 0) return;
        retry_visit_ = visit;
        checkpoint_retry_ = true;
        return;
    }
    if (kind==Kind::fight_offer) {
        std::uint32_t visit{};
        std::uint64_t ticket{};
        if (!reliable || !admitted_ || !local_.map || local_.campaign!=Campaign::deep ||
            !reader.read(visit) || visit!=local_.epoch || !reader.read(ticket) || !reader.empty()) return;
        const auto revision=static_cast<std::uint32_t>(ticket>>16);
        if (ticket && ((ticket>>48) || !revision || !story_fight(static_cast<std::uint16_t>(ticket)) ||
            (revision!=fight_revision_ && !newer_epoch(revision,fight_revision_)))) return;
        if (ticket) fight_revision_=revision;
        fight_ticket_=ticket;
        return;
    }
    if (kind == Kind::party_command) return;
    if (kind == Kind::party_roles) {
        std::uint32_t revision{}; // Reject stale or incomplete rosters without changing current rights.
        std::uint8_t count{}; // Steam members other than the host.
        if (!reliable || !received_join_ || !reader.read(revision) || !newer_epoch(revision, party_revision_) ||
            !reader.read(count) || count > MaxGuests || reader.remaining() != count * (sizeof(PeerId) + 1)) return;
        std::map<PeerId, bool> roster; // Commit only after every account and role is valid.
        while (!reader.empty()) {
            PeerId member{}; // Authenticated Steam account.
            std::uint8_t admin{}; // A single host-assigned flag.
            if (!reader.read(member) || !member || member == host_peer_ ||
                !reader.read(admin) || admin > 1 || !roster.emplace(member, admin != 0).second) return;
        }
        if (!roster.count(local_id_)) return;
        party_roles_ = std::move(roster);
        party_revision_ = revision;
        return;
    }
    if (kind == Kind::stock_spawn_request || pvp_intent(kind) || kind == Kind::peer_restore_result ||
        kind == Kind::player_details) return;
    if (kind == Kind::join && reliable && !received_join_) {
        if (reader.empty()) {
            admitted_ = received_join_ = true;
            checkpoint_writable_ = true;
            // Zero HP must reach the host before the first map can seed a reconnect checkpoint.
            if (local_health_ && local_health_->current <= 0) send_health(host_peer_, local_id_, local_health_);
            send_map();
            if (local_health_ && local_health_->current > 0) send_health(host_peer_, local_id_, local_health_);
        } else if (const auto checkpoint = read_checkpoint(reader)) {
            restore_ = checkpoint;
            checkpoint_writable_ = false;
            received_join_ = true;
        }
        return;
    }
    if (kind == Kind::health) {
        PeerId subject{};
        if (!reliable || !received_join_ || !reader.read(subject) || !subject || subject == local_id_) {
            return;
        }
        if (reader.empty()) {
            peer_health_.erase(subject);
            release_grip(subject);
        } else {
            PlayerHealth health{};
            if (read_health(reader, health) && (peer_health_.size() < MaxGuests || peer_health_.count(subject))) {
                const auto old = peer_health_.find(subject);
                auto viewer = map_viewers_.find(subject);
                if (health.current > 0 && old != peer_health_.end() && old->second.current <= 0 &&
                    viewer != map_viewers_.end()) viewer->second.raid_joined_at = now_ms_;
                peer_health_.insert_or_assign(subject, health);
                if (health.current <= 0) release_grip(subject);
            }
        }
        return;
    }
    if (kind == Kind::festive_rule) {
        std::uint32_t revision{};
        std::uint8_t enabled{};
        if (reliable && received_join_ && reader.read(revision) && newer_epoch(revision, festive_revision_) &&
            reader.read(enabled) && enabled <= 1 && reader.empty()) {
            festive_revision_ = revision;
            festive_hats_ = enabled != 0;
        }
        return;
    }
    if (kind == Kind::bird_body_rule) {
        std::uint32_t revision{};
        std::uint8_t enabled{};
        if (reliable && reader.read(revision) && newer_epoch(revision, body_rule_revision_) &&
            reader.read(enabled) && enabled <= 1 && reader.empty()) {
            body_rule_revision_ = revision;
            carry_dead_ = enabled != 0;
            if (!carry_dead_) { std::erase_if(bodies_, [](const BodyRecord& r) { return r.body.companion_slot != 0; }); clear_missing_body_grips(); }
        }
        return;
    }
    if (kind == Kind::pvp_rule) {
        std::uint32_t revision{};
        std::uint8_t enabled{};
        if (reliable && received_join_ && reader.read(revision) && newer_epoch(revision, pvp_revision_) &&
            reader.read(enabled) && enabled <= 1 && reader.empty()) {
            pvp_revision_ = revision;
            pvp_enabled_ = enabled != 0;
            pvp_strikes_.clear();
            erase_matching(outbox_, [](const Pending& pending) {
                return pvp_intent(static_cast<Kind>(pending.packet.bytes.front()));
            });
        }
        return;
    }
    if (!admitted_) {
        return;
    }
    if (kind == Kind::motion_batch) {
        if (!reliable) receive_motion(bytes, size);
        return;
    }
    if (kind == Kind::bird_body) {
        receive_bird_body(host_peer_, bytes, size, reliable);
        return;
    }
    if (kind == Kind::bird_shot) {
        receive_bird_shot(host_peer_, bytes, size, reliable);
        return;
    }
    if (pvp_receipt(kind)) {
        if (reliable) receive_pvp_damage(bytes, size);
        return;
    }
    if (kind == Kind::player_save) {
        std::uint32_t epoch{}, serial{};
        if (!reliable || !local_.map || active_peer_restore_ || !reader.read(epoch) || epoch != local_.epoch ||
            !reader.read(serial)) return;
        if (!serial) {
            if (departure_serial_ && reader.read(serial) && serial == departure_serial_ && reader.empty())
                departure_serial_ = 0;
        } else if (newer_epoch(serial, party_save_serial_) && reader.empty()) {
            party_save_serial_ = serial;
            party_save_ = PartySaveRequest{local_.map, serial};
        }
        return;
    }
    if (kind == Kind::peer_heal) {
        std::uint32_t epoch{}, serial{};
        if (reliable && local_.map && reader.read(epoch) && epoch == local_.epoch &&
            reader.read(serial) && newer_epoch(serial, heal_serial_) && reader.empty()) {
            heal_serial_ = serial;
            heal_map_ = local_.map;
        }
        return;
    }
    if (kind == Kind::peer_teleport || kind == Kind::peer_restore) {
        std::uint32_t epoch{}, serial{};
        if (!reliable || !local_.map || !reader.read(epoch) || epoch != local_.epoch ||
            !reader.read(serial) || !newer_epoch(serial, peer_restore_serial_)) return;
        const bool teleport = kind == Kind::peer_teleport;
        std::uint8_t reload{};
        if (!teleport && (!reader.read(reload) || reload>1)) return;
        const auto checkpoint = read_checkpoint(reader);
        if (!checkpoint || checkpoint->campaign != local_.campaign ||
            (teleport && (checkpoint->vitals || checkpoint->stock || checkpoint->live || active_peer_restore_ ||
                          (peer_restore_ && queued_named_restore_)))) return;
        peer_restore_serial_ = serial;
        queued_named_restore_ = !teleport;
        const bool stays_on_map = checkpoint->map == local_.map && checkpoint->level == local_.level;
        peer_restore_ = PeerRestore{*checkpoint, teleport && stays_on_map, teleport, reload!=0};
        return;
    }
    if (map_result(kind)) {
        receive_map_result(bytes, size, reliable);
        return;
    }
    if (kind == Kind::enemy_owner) {
        receive_enemy_owner(bytes, size, reliable);
        return;
    }
    if (kind == Kind::enemy_handoff_ready) {
        receive_enemy_handoff_ready(bytes, size, reliable);
        return;
    }
    if (kind == Kind::owned_enemy) {
        receive_owned_enemy(host_peer_, bytes, size, reliable);
        return;
    }
    if (enemy_packet(kind)) {
        if (!admitted_ || assigned_enemy_generation_ || kind == Kind::enemy_spawn_anchor) return;
        if (awaiting_enemy_census_ && kind == Kind::enemy_roster) {
            // A former guest owner can return after the lobby host took the map. That host's
            // direct roster starts a new revision stream, independent of the departed lease.
            EnemyFeed baseline;
            if (receive_enemies(baseline, local_.map, local_.epoch, bytes, size, reliable)) {
                clear_enemies();
                enemy_feed_ = std::move(baseline);
            }
            return;
        }
        if (kind == Kind::enemy_action || kind == Kind::enemy_presentation) {
            receive_enemy_detail(enemy_feed_, local_.map, local_.epoch, bytes, size, reliable);
        } else {
            receive_enemies(enemy_feed_, local_.map, local_.epoch, bytes, size, reliable, true);
        }
        return;
    }
    std::uint32_t viewer_epoch{};
    PeerId subject{};
    std::uint32_t appearance{};
    if (!local_.map || !reader.read(viewer_epoch) || viewer_epoch != local_.epoch ||
        !reader.read(subject) || !subject || subject == local_id_ ||
        !reader.read(appearance) || !appearance) {
        return;
    }
    const auto found = replicas_.find(subject);
    if (kind == Kind::head_turn) {
        if (!reliable && found != replicas_.end() && found->second.epoch == appearance)
            receive_head(reader, found->second, now_ms_);
        return;
    }
    if (kind == Kind::viewpoint) {
        if (!reliable && local_enemy_owner() && found != replicas_.end() && found->second.epoch == appearance &&
            read_camera(reader, found->second.camera_offset)) found->second.camera_at = now_ms_;
        return;
    }
    if (kind == Kind::hide) {
        if (reliable && reader.empty() && found != replicas_.end() && found->second.epoch == appearance) {
            if (subject == host_peer_) {
                clear_mod_channel_scope();
            }
            if (subject == (assigned_enemy_generation_ ? assigned_enemy_owner_ : host_peer_)) {
                clear_grips();
                clear_projectiles();
                last_projectile_spawn_ = 0;
                /// Retain transmitted claim IDs to accept awards earned before the host vanished.
                erase_matching(outbox_, [](const Pending& pending) {
                    const auto opcode = static_cast<Kind>(pending.packet.bytes.front());
                    return opcode == Kind::loot_claim || opcode == Kind::mining_complete || opcode == Kind::route_request ||
                           opcode == Kind::rope_grip;
                });
            }
            clear_peer_effects(subject);
            erase_matching(route_requests_, [subject](const auto& event) { return event.peer == subject; });
            map_viewers_.erase(subject);
            // The host has one identity for the generation. Keep its partial interval
            // without crediting it while absent. A new map or owner clears this cache.
            if (subject != host_peer_) delegated_raid_.erase(subject);
            release_grip(subject);
            replicas_.erase(found);
        }
        return;
    }
    if (kind == Kind::assets) {
        if (reliable && found != replicas_.end() && found->second.epoch == appearance) {
            if (auto assets = read_assets(reader); assets && changed_detail(found->second.appearance_assets, assets)) {
                found->second.appearance_assets = std::move(assets);
            }
        }
        return;
    }
    if (companion_packet(kind)) {
        const auto guard = guards_.find(subject);
        auto* current = guard != guards_.end() && guard->second.appearance == appearance ? &guard->second.actors :
            found != replicas_.end() && found->second.epoch == appearance ? &found->second : nullptr;
        if (!current) return;
        auto& presence = *current;
        if (kind == Kind::companion_roster && reliable) {
            std::uint8_t slot{};
            if (read_companion_slot(reader, presence.companions, presence.companion_revisions, slot)) {
                presence.companion_detail_revisions[slot] = {};
                refresh_companion_carry(subject, presence);
            }
        } else if (kind == Kind::companion_motion) {
            read_companion_motion(reader, presence.companions, presence.companion_revisions);
        } else if (const auto detail = reliable ? companion_detail_for(kind) : std::nullopt) {
            std::uint8_t slot{};
            read_companion_detail(reader, *detail, presence.companions, presence.companion_revisions,
                                  presence.companion_detail_revisions, slot);
        }
        return;
    }
    if (kind == Kind::held_item || kind == Kind::action || kind == Kind::effects || kind == Kind::locomotion_animation) {
        if (reliable && found != replicas_.end() && found->second.epoch == appearance) {
            if (kind == Kind::held_item) {
                read_weapon_visual(reader, found->second, now_ms_);
            } else if (kind == Kind::action) {
                read_action(reader, found->second.action_animation);
            } else if (kind == Kind::effects) {
                read_effects(reader, found->second.effects);
            } else {
                read_locomotion_animation(reader, found->second);
            }
        }
        return;
    }
    if (kind != Kind::appear && kind != Kind::snapshot) {
        return;
    }
    // The host sends appearances only to peers in this campaign and map.
    Presence next{local_.map, appearance};
    next.campaign = local_.campaign;
    if (!reader.read(next.sequence) || !reader.player_pose(next.pose) || !reader.empty()) {
        return;
    }
    if (kind == Kind::appear) {
        if (reliable && ((found == replicas_.end() && replicas_.size() < MaxGuests) ||
                         (found != replicas_.end() && newer_epoch(appearance, found->second.epoch)))) {
            if (subject == (assigned_enemy_generation_ ? assigned_enemy_owner_ : host_peer_)) {
                clear_projectiles();
                last_projectile_spawn_ = 0;
                loot_requests_.clear(); // Earlier reliable awards precede the new host appearance.
            }
            if (found != replicas_.end()) clear_peer_effects(subject);
            replicas_.insert_or_assign(subject, next);
        }
    } else if (found != replicas_.end() && found->second.epoch == appearance &&
               newer(next.sequence, found->second.sequence)) {
        found->second.pose = next.pose;
        found->second.sequence = next.sequence;
    }
}

bool Session::enqueue(PeerId peer, bool reliable, std::vector<std::uint8_t> bytes, PeerId subject, std::uint32_t enemy) {
    if (overflowed_ || overloaded_.count(peer)) {
        return false;
    }
    const auto kind = queued_kind(bytes);
    if ((subject && !throw_packet(kind) && kind != Kind::scene_cue) || enemy_packet(kind)) {
        const bool state = replaceable_state_packet(bytes); // Enemy batches use subject zero to keep motion independent.
        const auto matching = std::find_if(outbox_.begin(), outbox_.end(), [=](const Pending& pending) {
            if (pending.packet.peer != peer || pending.subject != subject) return false;
            const auto previous = queued_kind(pending.packet.bytes);
            if (kind == Kind::head_turn || previous == Kind::head_turn) return kind == previous;
            if (companion_packet(kind) || companion_packet(previous)) {
                // Companion updates do not replace the owning player's own movement.
                return kind == previous && pending.enemy == enemy && (reliable || !pending.packet.reliable);
            }
            return state ? kind == previous && (kind == Kind::enemy_motion || kind == Kind::enemy_health ||
                                                pending.enemy == enemy) : !pending.packet.reliable;
        });
        if (matching != outbox_.end()) {
            outbox_.erase(matching);
        }
    }
    const auto capacity = role_ == SessionRole::host ? HostOutboxLimit : GuestOutboxLimit;
    if (outbox_.size() >= capacity) {
        if (!reliable) {
            return false;
        }
        const auto optional = std::find_if(outbox_.begin(), outbox_.end(), [](const Pending& pending) {
            return !pending.packet.reliable;
        });
        if (optional != outbox_.end()) {
            outbox_.erase(optional);
        } else if (role_ == SessionRole::host) {
            // At the hard limit prefer shedding the largest stalled recipient, preserving other peers' order.
            std::map<PeerId, std::size_t> counts;
            for (const auto& pending : outbox_) ++counts[pending.packet.peer];
            const auto victim = std::max_element(counts.begin(), counts.end(), [&](const auto& a, const auto& b) {
                return std::pair{blocked_since_.count(a.first), a.second} <
                       std::pair{blocked_since_.count(b.first), b.second};
            })->first;
            overloaded_.insert(victim);
            erase_matching(outbox_, [victim](const Pending& row) { return row.packet.peer == victim; });
            if (peer == victim) return false;
        } else {
            overflowed_ = true;
            return false;
        }
    }
    outbox_.push_back({{peer, reliable, std::move(bytes)}, subject, enemy});
    return true;
}

std::vector<PeerHealth> Session::peer_health() const {
    std::vector<PeerHealth> players;
    players.reserve(peer_health_.size());
    for (const auto& [peer, health] : peer_health_) {
        players.push_back({peer, health});
    }
    return players;
}

std::vector<RemotePlayer> Session::visible_remotes() const {
    std::vector<RemotePlayer> players;
    if (!local_.map) {
        return players;
    }
    const auto combat_health = [this](PeerId peer) -> const PlayerHealth* {
        const auto health = peer_health_.find(peer);
        return health == peer_health_.end() ? nullptr : &health->second;
    };
    const auto fresh_head = [this](const Presence& source) {
        return source.head_at && now_ms_ - *source.head_at < 1800;
    };
    const auto camera = [this](const Presence& source) {
        return source.camera_at && now_ms_ - *source.camera_at < 2000 ? source.camera_offset : std::array<std::int8_t, 3>{};
    };
    const auto grip = [this](PeerId peer, std::uint32_t appearance) -> std::uint16_t {
        const auto found = rope_grips_.find(peer);
        return found != rope_grips_.end() && found->second.appearance == appearance ? found->second.anchor : 0;
    };
    for (const auto& [peer, guest] : guests_) {
        if (guest.presence.map == local_.map && guest.presence.campaign == local_.campaign) {
            const auto* hp = combat_health(peer);
            players.push_back({peer, local_.map, guest.presence.pose, guest.appearance, guest.presence.sequence,
                               guest.presence.appearance_assets, guest.presence.held_item,
                               guest.presence.action_animation, guest.presence.effects, guest.presence.locomotion_animation,
                               !hp || hp->current > 0.f, guards_.count(peer) ? CompanionRoster{} : guest.presence.companions,
                               guest.presence.crawl_at_middle_waist,
                               hp ? hp->maximum : 0.f, grip(peer, guest.appearance), raid_seconds(peer), guest.presence.raid_traversal, camera(guest.presence),
                               fresh_head(guest.presence) ? guest.presence.head : HeadSample{},
                               fresh_head(guest.presence) ? guest.presence.lamp : Headlamp{}});
        }
    }
    for (const auto& [peer, presence] : replicas_) {
        if (presence.map == local_.map && presence.campaign == local_.campaign) {
            const auto* hp = combat_health(peer);
            players.push_back({peer, local_.map, presence.pose, presence.epoch, presence.sequence,
                               presence.appearance_assets, presence.held_item, presence.action_animation,
                               presence.effects, presence.locomotion_animation, !hp || hp->current > 0.f,
                               guards_.count(peer) ? CompanionRoster{} : presence.companions, presence.crawl_at_middle_waist,
                               hp ? hp->maximum : 0.f, grip(peer, presence.epoch), raid_seconds(peer), presence.raid_traversal, camera(presence),
                               fresh_head(presence) ? presence.head : HeadSample{},
                               fresh_head(presence) ? presence.lamp : Headlamp{}});
        }
    }
    // The first contact can arrive before the normal threat census. Start
    // looking for a seat during a real melee animation, without waiting for
    // the client to hit something or accepting damage from the animation.
    if (local_enemy_owner() && !pvp_enabled_) for (auto& peer : players) {
        const auto* action=peer.action_animation.get();
        if (!peer.combat_alive || !action || action->looping || action->play_rate<=0.f) continue;
        const auto* held=peer.held_item.get();
        const auto item=stock_melee_item_id(held);
        if (!item) continue;
        const std::string_view clip=action->asset;
        const auto path=clip.substr(0,clip.find('.'));
        peer.preparing_melee=stock_melee_damage(action,held,false,peer.raid_traversal)>0 ||
            charged_melee_clip(path,item<4403) || path==(item<4403 ? PickChargeRelease : BladeChargeRelease);
    }
    return players;
}

const SessionPacket* Session::next_packet() const {
    return outbox_.empty() ? nullptr : &outbox_.front().packet;
}

std::set<PeerId> Session::drain_packets(std::uint64_t now, std::size_t budget,
                                        const std::function<bool(const SessionPacket&)>& send) {
    std::set<PeerId> stalled;
    const auto sent = [&](const Pending& pending) {
        const auto& packet = pending.packet;
        if (!budget || stalled.count(packet.peer)) return false;
        --budget;
        if (send(packet)) {
            if (packet.reliable) blocked_since_.erase(packet.peer);
            return true;
        }
        if (!packet.reliable) return true; // Skip obsolete motion rather than retrying.
        stalled.insert(packet.peer);
        const auto blocked = blocked_since_.try_emplace(packet.peer, now).first;
        if (now - blocked->second >= ReliableStallMs) overloaded_.insert(packet.peer);
        return false;
    };
    // A failed reliable send skips the rest of that peer's queue for this pump only.
    erase_matching(outbox_, sent);
    for (auto it = blocked_since_.begin(); it != blocked_since_.end();) {
        const auto peer = it->first;
        if (!stalled.count(peer) && std::none_of(outbox_.begin(), outbox_.end(),
                [peer](const Pending& p) { return p.packet.peer == peer && p.packet.reliable; })) {
            it = blocked_since_.erase(it);
        } else ++it;
    }
    return std::exchange(overloaded_, {});
}

void Session::finish_packet() {
    if (!outbox_.empty()) {
        outbox_.pop_front();
    }
}

bool Session::overflowed() const {
    return overflowed_;
}

} // namespace abyss
