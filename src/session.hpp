#pragma once

#include "chat.hpp"

#include "mod_channel_types.hpp"
#include "server_save_game.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace abyss {

/// One outbound message and its requested delivery guarantee.
struct SessionPacket {
    PeerId peer{};
    bool reliable{};
    std::vector<std::uint8_t> bytes;
};

/// The complete set of player actions an admin can request from the host.
enum class PartyAction : std::uint8_t { bring, visit, bring_all, heal, kick, ban };

/// A checked removal for the host's Steam transport, keyed by authenticated accounts.
struct Moderation {
    PartyAction action{}; ///< Kick or ban.
    PeerId target{}; ///< Connected guest to remove.
    PeerId issuer{}; ///< Host or admin to recheck before removal.
};

/// An authenticated host command to move a player after admission.
struct PeerRestore {
    PlayerCheckpoint checkpoint; ///< Destination and optional saved gauges.
    bool same_map_only{}; ///< Prevent same-map moves from following a player into a later map.
    bool teleport{}; ///< Only a successful party warp creates a new personal recovery point.
    bool reload_world{}; ///< A named world restore also replaces a same-map scene.
};

/// Outcome reported by the authenticated recipient of a named checkpoint load.
struct PeerRestoreResult {
    PeerId peer{}; ///< Steam identity that completed its pending named-slot command.
    bool restored{}; ///< Native location and any supplied gauges were applied.
    bool interrupted{}; ///< Travel or expiry retired the command and a fresh sample is now writable.
};

/// Independent reliable visual state for an authenticated native Party slot.
enum class CompanionDetail : std::size_t { action, effects, held_item, locomotion, count };
using CompanionDetailRevisions = std::array<std::array<std::uint32_t, static_cast<std::size_t>(CompanionDetail::count)>, MaxStockCompanions>;

/// The guest can request or acknowledge a supporter, only the host supplies combat state.
inline constexpr std::uint64_t SupportLeaseMs = 1800;
enum class SupportPhase : std::uint8_t { request, offer, ack, state, release };
struct SupportMessage {
    PeerId peer{};
    MapId map{};
    std::uint32_t appearance{}, instance{}, token{}, guest_visit{}, host_visit{};
    std::uint16_t id{};
    std::uint8_t slot{};
    SupportPhase phase{};
    Pose pose{};
    float hp{};
    std::shared_ptr<const ActionAnimation> action;
    bool hidden{}; ///< The host's native supporter can disappear after its death montage.
    std::uint16_t sequence{}; // Derived from the accepted host serial.
    bool presentation{};
    std::shared_ptr<const HeldItemAppearance> held_item, attachment;
    std::shared_ptr<const std::string> locomotion;
    std::optional<float> resurrection_timer; ///< Host's remaining native seconds after the defeated supporter disappears.
};

/// Routes presence and movement through the host. All methods run on the session pump.
class Session {
public:
    /// Starts an empty session and clears any unsent messages.
    void reset(SessionRole role, PeerId local_id);

    /// Registers an authenticated transport peer with the current session.
    void on_peer_joined(PeerId peer, std::optional<PlayerCheckpoint> checkpoint = std::nullopt);

    /// Clears a peer and sends reliable disappearance notices where applicable.
    void on_peer_left(PeerId peer);

    /// Validates one message from an authenticated transport peer.
    void on_message(PeerId peer, const std::uint8_t* bytes, std::size_t size, bool reliable);

    /// Lobby chat survives map travel. Guests display their own messages only on the host echo.
    bool send_chat(std::wstring_view text);
    std::vector<ChatMessage> take_chat() { return std::exchange(chat_, {}); }

    void seed_stamps(const StampBoard& saved);
    bool edit_stamp(const StampEdit& edit);
    std::shared_ptr<const StampBoard> stamps() const { return stamps_; }

    /// Samples the local player at a monotonic millisecond timestamp.
    void update(std::optional<LocalPlayer> player, std::uint64_t now_ms, bool retain_host_loot = false,
                bool retain_owner_enemies = false, bool dead = false);

    /// Supporters left in the current world while their owner is at the stock defeat screen.
    std::vector<RemotePlayer> orphaned_parties() const;
    void update_guards(const std::vector<RemotePlayer>& parties);
    bool send_support(SupportMessage message);
    std::vector<SupportMessage> take_support();

    /// Advances each registered add-on's same-map handshake and lease.
    void set_mod_channels(const std::set<ModChannelKey>& channels);
    /// Discards one registration's queued traffic before the same key can reopen.
    void close_mod_channel(const ModChannelKey& key);
    /// Reports the stock session scope and whether the registration can communicate.
    ModChannelStatus mod_channel_status(const ModChannelKey& key) const;
    /// Queues one authenticated message or reports temporary backpressure.
    ModChannelSendResult send_mod_channel(const ModChannelKey& key, PeerId peer, std::uint32_t appearance,
                                         ModChannelEventKind kind, std::string_view payload);
    /// Drains only the specified add-on's events.
    std::vector<ModChannelEvent> take_mod_channel_events(const ModChannelKey& key);

    /// Existing stock loot awards must leave before a returning host advertises its pawn again.
    bool host_loot_suspended() const { return suspended_loot_campaign_.has_value(); }

    /// Publishes the bounded enemy view from this map's simulation owner.
    void update_enemies(const EnemyView& view, std::uint64_t now_ms);
    /// Borrows the current map's remote roster and most recent known poses.
    const EnemyView& visible_enemies() const;
    /// Borrows the complete retained roster while the new owner restores its stock enemies.
    const EnemyView& enemy_restore_seed() const { return enemy_restore_seed_; }
    /// Reports whether the local game is responsible for native enemy simulation.
    bool local_enemy_owner() const;
    /// Identifies the remote owner of this map, if one has been assigned.
    PeerId remote_enemy_owner() const;
    /// Identifies the particular guest-owned map assignment. The host path uses zero.
    std::uint32_t enemy_owner_generation() const;
    /// Reports stock firearm contact against the specific remote carry observed by the shooter.
    bool report_bird_shot(std::uint32_t enemy, BirdCarry carry, std::uint32_t attack);
    /// Lets the captive end its own grab if its physical movement is blocked or interrupted.
    bool abort_bird_carry(std::uint32_t enemy, BirdCarry carry);
    /// Consumes confirmed shots awaiting release by this map's simulation owner.
    std::vector<BirdShot> take_bird_shots();
    /// Only the host computes the seasonal window.
    void set_festive_hats(bool active);
    bool festive_hats() const { return festive_hats_; }
    /// Allows the lobby host to enable temporary dead player and companion targets.
    void set_carry_dead(bool enabled);
    bool carry_dead_enabled() const { return carry_dead_; }
    /// Reports one stock death for the local player or their current stock supporter.
    bool report_bird_body(const BirdBody& body);
    /// Returns the current map's bounded body snapshots for local presentation and bird selection.
    std::vector<BirdBody> bird_bodies() const;
    /// Retains the legacy host combat scope across temporary gaps in the motion feed.
    MapId enemy_authority_map() const;
    /// Reports motion freshness independently of reliable enemy lifetime.
    bool enemy_motion_fresh() const;
    /// Exposes the authenticated host for guest-side world presentation.
    bool guest_admitted() const { return role_ == SessionRole::guest && admitted_; }
    /// A short-lived invitation to the host's actual Deep encounter.
    std::uint64_t fight_offer() const;
    bool join_fight(std::uint64_t offer);
    PeerId host_id() const { return host_peer_; }
    /// The host owns the rule. Guests receive the current setting with their admission.
    void set_pvp_enabled(bool enabled);
    bool pvp_enabled() const { return pvp_enabled_; }
    std::uint32_t pvp_rule() const { return pvp_enabled_ ? pvp_revision_ : 0; }
    bool submit_pvp_contact(const PvpContact& contact);
    std::vector<PvpStrike> take_pvp_strikes();
    bool send_pvp_damage(const PvpStrike& strike);
    /// Queues one guest hit intent for the current stock melee swing.
    bool submit_enemy_hit(EnemyHit hit);
    /// Hands the host's verified requests to its game thread and clears the inbox.
    std::vector<GuestEnemyHit> take_enemy_hits();
    /// Confirms native enemy HP loss to the guest who landed the strike.
    bool confirm_enemy_hit(const HostEnemyHitConfirmation& impact);
    /// Consumes confirmed impacts for presentation by the local guest.
    std::vector<EnemyHitConfirmation> take_confirmed_enemy_hits();
    /// Shares a stock cosmetic impact with same-map viewers other than its local striker.
    bool send_shared_hit_effect(const SharedHitEffect& effect, PeerId exclude = 0);
    /// Consumes host-authenticated visual only impacts for the local guest.
    std::vector<SharedHitEffect> take_shared_hit_effects();
    /// Reports one native, host-observed enemy hit to its same-map guest.
    bool send_enemy_damage(const HostEnemyDamage& hit);
    /// Hands authenticated, non-duplicate damage events to the guest game thread.
    std::vector<EnemyDamage> take_enemy_damage();
    /// Routes verified stock web binds and releases only to their same-map victim.
    bool send_silkfang_trap(const HostSilkfangTrap& event);
    /// Drains verified web events for the local stock pawn.
    std::vector<SilkfangTrap> take_silkfang_traps();

    /// Relays a locally observed throw without echoing it to its owner.
    bool publish_throw(const PlayerThrowEvent& event);
    /// Drains authenticated launches and stops for this map visit.
    std::vector<PlayerThrowEvent> take_throws();
    /// Forward one witnessed, bounded cosmetic event within the same encounter.
    bool publish_scene_cue(SceneCue cue);
    /// Consume the ordered events once on the receiving game thread.
    std::vector<SceneCue> take_scene_cues();

    /// Publishes one native projectile visual to authenticated viewers of this encounter.
    bool publish_projectile_spawn(MapId map, const StockProjectileSpawn& spawn);
    /// Ends a launched visual for the same appearances that received it.
    bool publish_projectile_stop(MapId map, const StockProjectileStop& stop);
    /// Drains ordered guest presentation events without affecting combat state.
    std::vector<StockProjectileEvent> take_projectile_events();

    /// Reports a naturally detected stock placement for the same-map host to validate.
    bool submit_spawn_request(std::uint64_t placement);
    /// Hands only fresh authenticated detection events to the host game thread.
    std::vector<GuestSpawnRequest> take_spawn_requests();

    /// Reliably publishes the host's current loot sources without sending motion updates.
    void update_loot(const LootView& view);
    const LootView& visible_loot() const;
    /// Requests one visible source without letting the guest choose its contents.
    bool submit_loot_claim(std::uint32_t id);
    /// Consumes authenticated loot claims awaiting host validation.
    std::vector<GuestLootClaim> take_loot_claims();
    /// Routes a committed inventory grant or an empty decline to the matching claimant.
    bool send_loot_grant(const LootGrant& grant);
    /// Consumes committed loot results addressed to this guest.
    std::vector<LootGrant> take_loot_grants();
    void confirm_loot_grant(const LootGrant& grant);
    /// Reports one completed native excavation to the current host.
    bool submit_mining_completion(const MiningCompletion& node);
    /// Hands same-map completions to the host's stock mining bridge.
    std::vector<GuestMiningCompletion> take_mining_completions();
    /// Request a locally observed route change and consume authenticated requests on the map owner.
    bool submit_route(const RouteRequest& request);
    std::vector<GuestRouteRequest> take_routes();
    RopeSeed take_rope_seed();
    void load_ropes(RopeRegistry saved) { stored_ropes_ = std::move(saved); }
    const RopeRegistry& saved_ropes() const { return stored_ropes_; }
    void observe_installations(const LootView& view);
    float local_raid_seconds() const;

    /// Hands a guest the host's reliable restore request once.
    std::optional<PlayerCheckpoint> take_restore();
    /// Releases guest publication after the game has completed or declined the restore.
    void complete_restore(bool restored);
    /// Grant or revoke an authenticated guest's role for this connection. Host only.
    bool set_admin(PeerId guest, bool enabled);
    /// Whether this account is a delegated admin in the current party.
    bool is_admin(PeerId peer) const;
    /// Only connected guests in the host's roster can be selected for moderation.
    bool party_guest(PeerId peer) const { return party_roles_.count(peer) != 0; }
    /// Hosts act locally. Admins send a reliable intent with no caller ID or coordinates.
    bool request_party_action(PartyAction action, PeerId target = 0);
    /// Consume a still-authorized kick or ban on the host pump.
    std::optional<Moderation> take_moderation();
    /// Queue a connected guest's selected checkpoint until their first eligible visit.
    bool restore_peer(PeerId peer, const PlayerCheckpoint& checkpoint, bool reload_world = false);
    void replace_world(const PlayerCheckpoint& host, const CheckpointWorld& world = {});
    /// Requests full native health for one authenticated guest's current map visit.
    bool heal_peer(PeerId peer);
    /// Consumes one authenticated host heal for the local guest's current visit.
    std::optional<MapId> take_heal();
    /// Hands the game thread the latest valid menu command for the local guest.
    std::optional<PeerRestore> take_peer_restore();
    bool take_checkpoint_retry() { return std::exchange(checkpoint_retry_, false); }
    /// Acknowledges a consumed named-slot restore after native completion.
    void complete_peer_restore(bool restored);
    /// Returns the latest matched acknowledgments from the connected guests.
    std::vector<PeerRestoreResult> take_peer_restore_results();
    /// Returns last playable positions, including peers currently between maps.
    std::vector<std::pair<PeerId, PlayerCheckpoint>> checkpoints() const;
    bool publish_save(PlayerSave save);
    bool departure_pending() const { return departure_serial_ != 0; }
    std::optional<PartySaveRequest> take_party_save();
    std::map<PeerId, PlayerCheckpoint> take_saved_players(bool closing = false, bool restoring = false);
    bool has_saved_players() const { return !saved_players_.empty(); }

    /// Copies the players currently visible in the local map.
    std::vector<RemotePlayer> visible_remotes() const;

    /// Copies reported health for connected peers, including peers on other maps.
    std::vector<PeerHealth> peer_health() const;

    /// Borrows the oldest pending message until the next mutating call.
    const SessionPacket* next_packet() const;

    /// Removes the borrowed message after it is sent or intentionally dropped.
    void finish_packet();

    /// Drains ready peers in order. Returns only recipients that must be disconnected.
    std::set<PeerId> drain_packets(std::uint64_t now, std::size_t budget,
                                   const std::function<bool(const SessionPacket&)>& send);

    /// Signals that reliable state can no longer be queued and the session must end.
    bool overflowed() const;

private:
    /// Map generation and motion sequence describe the last valid pose.
    struct Presence {
        MapId map{};
        std::uint32_t epoch{};
        std::uint16_t sequence{};
        Pose pose{};
        std::uint32_t level{}; // Native map number, when travel is supported.
        Campaign campaign{};
        std::shared_ptr<const CharacterAppearance> appearance_assets{};
        std::shared_ptr<const HeldItemAppearance> held_item{};
        std::shared_ptr<const ActionAnimation> action_animation{};
        std::shared_ptr<const CharacterEffects> effects{}; // Active cosmetic components for this map presence.
        std::shared_ptr<const std::string> locomotion_animation{}; // Selected gait clip for this map presence.
        bool crawl_at_middle_waist{}; // Optional stance on the reliable loop detail.
        bool raid_traversal{}; // Native tag match, carried on the same detail even without a clip.
        std::array<std::int8_t, 3> camera_offset{};
        std::optional<std::uint64_t> camera_at{};
        HeadSample head{};
        Headlamp lamp{};
        std::uint16_t head_sequence{};
        std::optional<std::uint64_t> head_at{};
        CompanionRoster companions{}; // Supported native slots for this exact player appearance.
        std::array<std::uint32_t, MaxStockCompanions> companion_revisions{}; // Reliable slot lifetimes and appearance revisions.
        CompanionDetailRevisions companion_detail_revisions{}; // Independent visual revisions per slot.
        // The host may withdraw a spectator's visual without changing the owner's slot or revision.
        struct SupportDisplay {
            std::uint32_t revision{}, hidden_token{}, instance{}, host_visit{};
            std::uint64_t expires{};
            std::uint16_t stock_id{};
            bool down{}; // Last host-simulated health, independent of cosmetic hiding.
        };
        std::array<SupportDisplay, MaxStockCompanions> support_display{};
        std::uint32_t display_revision(std::size_t slot) const {
            return support_display[slot].revision ? support_display[slot].revision : companion_revisions[slot];
        }
        std::uint32_t last_cue{}, cue_count{};
        std::uint64_t next_mine_cue{}, cue_window{};
        struct Flights {
            std::uint32_t latest{};
            std::uint64_t next_launch{};
            // At most one in-flight visual may follow a reliable unequip in this visit.
            std::uint64_t unequipped_until{};
            bool was_bow{};
            struct Flight {
                std::uint32_t id{};
                std::uint64_t expires{};
                std::uint8_t bounce{};
                std::uint32_t item{};
                std::array<float, 3> origin{};
                std::uint16_t flying{};
            };
            std::array<Flight, MaxPlayerThrows> active{};
        } flights{};
    };

    /// Keeps a small sliding window of unique detection requests per peer.
    struct SpawnBudget {
        /// One placement already requested in the current time window.
        struct Entry {
            std::uint64_t placement{};
            std::uint64_t time{};
        };
        std::array<Entry, 4> recent{}; // Allows nearby stock placements to trigger together.

        /// Admits one distinct placement until the earlier requests expire.
        bool reserve(std::uint64_t placement, std::uint64_t now);
    };

    /// A rejected native load protects its disk seed, while interrupted travel can resume on fresh input.
    enum class CheckpointState { writable, admitting, restoring, awaiting_sample, failed };

    /// A host-assigned appearance ID distinguishes reconnects and map re-entry.
    struct SwingHistory {
        std::uint32_t attack{};
        std::array<std::uint32_t, MaxSwingEnemies> targets{};
        std::uint8_t requested{}, used{};
        std::uint8_t bit(const EnemyHit& hit) const;
        bool permits(const EnemyHit& hit) const;
        void remember(const EnemyHit& hit);
        bool reopen(const EnemyHit& hit);
    };
    struct Guest {
        Presence presence{};
        std::uint32_t stamp_sent{}, stamp_request{};
        std::uint64_t next_stamp{};
        std::uint32_t appearance{};
        std::optional<PlayerCheckpoint> checkpoint{};
        std::optional<PlayerVitals> vitals{}; // Survives travel until this guest disconnects.
        std::uint32_t pending_restore_serial{}; // Only this outstanding named command can be acknowledged.
        std::optional<PeerRestore> named_restore; // Retain the selected row through death and stock Retry.
        Campaign last_campaign{};
        std::uint32_t retry_visit{}; // Ask the stock defeat menu once per death.
        std::uint32_t last_save{}, requested_save{};
        std::uint64_t next_save{}, next_balloon{}, departing_until{};
        bool saved_arrival{};
        std::uint32_t last_party_command{}; // Reject duplicate reliable intents on this connection.
        std::uint64_t offered_fight{};
        std::uint64_t next_party_command{}; // Bound bursts of delegated actions.
        std::uint32_t last_chat{};
        std::uint64_t next_chat{};
        std::uint64_t restore_deadline{}; // Bound the wait for a terminal response from this guest.
        CheckpointState checkpoint_state{CheckpointState::writable};
        std::uint32_t enemy_revision{}; // Last enemy roster queued for this map visit.
        std::uint32_t first_enemy_revision{}; // Earliest roster sent in the current host world.
        std::uint32_t enemy_owner_generation{}; // Last map assignment sent to this visit.
        std::uint32_t latest_action{}; // Monotonic stock animation instance last received.
        SwingHistory enemy_swing;
        std::uint32_t last_bird_shot{}; // Latest firearm contact accepted in this map visit.
        std::uint32_t last_body_serial{}; // Monotonic stock death receipt from this connection.
        std::uint32_t last_pvp_attack{}; // One victim per authenticated stock swing.
        std::optional<std::uint64_t> pvp_attack_at{};
        std::uint64_t pose_at{}; // Arrival time of the latest authenticated position.
        bool pose_confirmed{}; // A reliable baseline or settlement already reached this viewer stream.
        std::uint64_t action_at{}; // Arrival time of this swing, excluding rate updates.
        std::optional<std::uint64_t> enemy_hit_at{}; // Retains the cooldown across map visits.
        std::uint32_t damage_serial{}; // Host-issued event order for this connected viewer.
        std::uint32_t loot_revision{}; // Latest reliable loot baseline or delta queued for this map visit.
        std::uint32_t route_request{};
        std::uint64_t next_route_request{};
        std::uint32_t grip_serial{};
        std::uint16_t declared_grip{}; // The lobby witnesses the viewer's own request before relaying any grip.
        std::uint64_t next_grip{};
        RouteRequest rope_intent{}; // A delegated owner can only confirm this viewer's own witnessed change.
        std::uint64_t rope_intent_until{};
        std::uint64_t raid_joined_at{}; // A new visit or revival never earns an earlier clock interval.
        LootView sent_loot; // The bounded view this guest uses as its reliable delta base.
        std::set<std::uint32_t> loot_requests; // Requests awaiting a native result for this appearance.
        SpawnBudget spawn_budget; // Incoming natural detection limit for the authenticated guest.
    };

    using EnemyMapKey = std::pair<Campaign, MapId>; ///< Campaign and map identify one shared simulation.

    /// Validated enemy roster and sequence state used by publishers, viewers, and the lobby relay.
    struct EnemyFeed {
        EnemyView view;
        std::uint32_t revision{}; // Advances when reliable roster state changes.
        std::uint16_t sequence{}; // Orders motion within the current revision.
        std::uint64_t motion_tick{}; // Sequence expanded across 16-bit wraps.
        std::array<std::uint64_t, MaxSharedEnemies> pose_ticks{}; // Last applied motion per roster row.
        std::array<std::uint32_t, MaxSharedEnemies> health_versions{}; // Independently ordered HP within a roster.
        std::uint64_t received_at{}; // Local time of the latest accepted batch.
    };

    using RaidTimes = std::map<PeerId, std::uint32_t>; // Milliseconds by player, independent of combat slots.
    struct Raid {
        RaidTimes times;
        std::uint64_t budget_at{}; // The lobby bounds the elected simulator's elapsed time.
        std::uint32_t serial{};
        bool inherit_stock{}; // Only the first host on a fresh map inherits the stock clock.
    };

    /// One active map's owner and the relay's cached roster when a guest simulates it.
    struct EnemyMap {
        PeerId owner{};
        std::uint32_t owner_epoch{};
        std::uint32_t generation{};
        EnemyFeed feed;
        std::uint16_t relay_sequence{}; // Orders accepted changes independently of the incoming sequence.
        std::uint32_t dropping_enemy{}, dropping_carry{}; // One owner notification per active grip.
        bool retrying{}; // The authenticated owner has lost its pawn during a stock death retry.
        bool handoff{}; // The frozen roster remains authoritative until the successor publishes its first roster.
        PeerId retry_origin{}; // Retains a pending handoff while the original owner is still retrying.
        std::uint64_t host_claim_at{}; // Fail over only if the simulator stops publishing.
        std::uint32_t host_view{}; // Public host appearance admitted to this generation.
        RouteRequest host_rope_intent{};
        std::uint64_t host_rope_until{};
        std::map<std::uint16_t, PeerId> ropes{}; // Lives with the occupied campaign/map, across owner changes.
        std::uint32_t rope_serial{};
        Raid raid{};
    };

    /// The subject allows unsent updates for each player to be coalesced independently.
    struct Pending {
        SessionPacket packet;
        PeerId subject{};
        std::uint32_t enemy{}; // Enemy ID for an action or a row mask for a coalesced motion batch.
    };

    /// Validates a sample while preserving raw finite position and velocity values.
    static std::optional<Pose> valid_sample(Pose pose);

    /// Detects display-worthy translation or rotation since the last sent pose.
    static bool changed(const Pose& old_pose, const Pose& new_pose);

    /// Bounds the outbox and retains each latest replaceable snapshot per peer and subject.
    bool enqueue(PeerId peer, bool reliable, std::vector<std::uint8_t> bytes, PeerId subject = 0,
                 std::uint32_t enemy = 0);
    /// Sends a reliable command scoped to the connected guest's current map visit.
    bool queue_peer_restore(PeerId peer, const PlayerCheckpoint& checkpoint, bool teleport, bool reload_world = false);
    void resume_checkpoint(PeerId peer, Guest& guest);
    const EnemyVisual* live_fight() const;
    void update_fight_offer();
    /// Send the current membership only when delegation is active or the last grant ended.
    void publish_party_roles(bool changed = false);
    /// Apply the same targeting rules to the menu and authenticated incoming requests.
    bool permitted(PeerId issuer, PartyAction action, PeerId target) const;
    /// Execute one authorized action, resolving all destinations on the host.
    bool execute_party_action(PeerId issuer, PartyAction action, PeerId target);
    /// Resolve an active pawn without importing another player's inventory or gauges.
    std::optional<PlayerCheckpoint> party_destination(PeerId player) const;
    /// Move eligible guests to the named host or admin.
    bool bring_guests(PeerId issuer, std::optional<PeerId> target);
    /// Accepts only a newly validated playable map or post-timeout movement as the next checkpoint.
    void sample_guest_checkpoint(PeerId peer, Guest& guest);

    /// Handles the controlled pawn entering a different map or leaving gameplay.
    void change_map(MapId map, const Pose& pose, std::uint32_t level = 0,
                    Campaign campaign = Campaign::unknown, bool retain_host_loot = false, bool retain_owner_enemies = false);

    /// Sends the guest's current map and initial pose to the host reliably.
    void send_map();

    /// Sends a movement sample or a reliable final pose after movement stops.
    void send_local_pose(const Pose& pose, bool reliable);
    /// Several interactions sampled together share one ordered position report to the host.
    void send_interaction_pose();

    struct ModChannel;
    void receive_mod_channel(PeerId peer, const std::uint8_t* bytes, std::size_t size, bool reliable);
    bool mod_channel_eligible() const;
    bool mod_channel_eligible_guest(const Guest& guest) const;
    void remove_mod_channel_packets(const ModChannelKey& key, PeerId peer = 0);
    void leave_mod_channel(const ModChannelKey& key, ModChannel& channel, PeerId peer);
    void clear_mod_channel_scope();

    /// Publishes changed stock slot descriptions and rate-limited owner poses.
    void publish_local_companions(const CompanionRoster& samples);
    /// Forwards one changed slot or one combined motion sample to viewers sharing map and campaign.
    void forward_companions(PeerId subject, const Presence& presence, std::uint32_t appearance,
                            std::optional<std::size_t> slot, bool reliable, std::uint8_t motion_mask = 0);
    void send_companions(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject, const Presence& presence,
                         std::uint32_t appearance, std::optional<std::size_t> slot, bool reliable,
                         std::uint8_t motion_mask = 0);
    /// Sends one slot's reliable cosmetic state to an authenticated same-world viewer.
    void send_companion_detail(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject, const Presence& presence,
                               std::uint32_t appearance, std::size_t slot, CompanionDetail detail);
    /// Routes only the changed cosmetic state, without resending the slot baseline.
    void forward_companion_detail(PeerId subject, const Presence& presence, std::uint32_t appearance,
                                  std::size_t slot, CompanionDetail detail);

    /// Updates visibility when an authoritative host-side presence changes maps.
    void refresh_visibility(PeerId subject, MapId old_map, std::uint32_t old_appearance,
                            const Presence& presence, std::uint32_t appearance);

    /// Sends an appearance or movement sample tagged with both map generations.
    void send_remote(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject,
                     const Presence& presence, std::uint32_t appearance, bool entering, bool reliable);

    /// Replaces a pending unreliable row or retires it before a reliable stop or hide.
    void queue_motion(PeerId viewer, std::uint32_t epoch, std::uint32_t appearance, const Presence* sample);
    /// Validates the entire batch, then advances each matching appearance independently.
    void receive_motion(const std::uint8_t* bytes, std::size_t size);

    /// Removes a specific appearance from a viewer.
    void hide_remote(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject, std::uint32_t appearance);

    /// Fans a valid sample out to connected guests in the subject's map.
    void forward_pose(PeerId subject, const Presence& presence, std::uint32_t appearance, bool reliable);
    /// Sends a stock outfit only to players who can currently see the subject.
    void send_assets(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject,
                     const Presence& presence, std::uint32_t appearance);
    /// Sends the subject outfit to each currently authorized viewer.
    void forward_assets(PeerId subject, const Presence& presence, std::uint32_t appearance);
    /// Publishes changed outfit state for the local presence.
    void publish_local_assets(const std::shared_ptr<const CharacterAppearance>& assets);
    /// Handles independent cosmetic state changes outside the motion stream.
    enum class Detail { item, action, effects, locomotion_animation };
    void send_detail(PeerId viewer, std::uint32_t viewer_epoch, PeerId subject,
                     const Presence& presence, std::uint32_t appearance, Detail detail);
    /// Forwards one changed cosmetic detail to viewers of the subject.
    void forward_detail(PeerId subject, const Presence& presence, std::uint32_t appearance, Detail detail);
    /// Publishes changed held item, action, effects, or locomotion state.
    void publish_local_details(const LocalPlayer& player);

    /// Publishes local health and forwards changed or removed entries through the host.
    void publish_health(std::optional<PlayerHealth> health);
    /// Sends one peer health value or its removal to an authorized viewer.
    void send_health(PeerId viewer, PeerId subject, std::optional<PlayerHealth> health);
    /// Routes changed health state to connected viewers.
    void forward_health(PeerId subject, std::optional<PlayerHealth> health);

    /// Sends changed native stats without adding data to movement or other peers' HUD.
    void publish_vitals(std::optional<PlayerVitals> vitals, std::uint64_t now_ms);
    /// Sends only changed checkpoint sections to the host, outside the fast movement path.
    void publish_checkpoint_details(const LocalPlayer& player, std::uint64_t now_ms);

    /// Sends the whole reliable roster or only the indicated motion rows.
    void send_enemies(const EnemyFeed& feed, PeerId viewer, std::uint32_t viewer_epoch, bool roster,
                      std::uint32_t motion_rows = 0, std::uint32_t generation = 0, std::uint16_t relay_sequence = 0);
    /// Sends changed living HP values with the same owner, map, and roster scope as motion.
    void send_enemy_health(const EnemyFeed& feed, PeerId viewer, std::uint32_t viewer_epoch,
                           std::uint32_t rows, std::uint32_t generation);
    /// Sends one enemy's animation, with an absent action clearing the previous one.
    void send_enemy_action(const EnemyFeed& feed, PeerId viewer, std::uint32_t viewer_epoch, const EnemyVisual& enemy,
                           std::uint32_t generation = 0, std::uint16_t relay_sequence = 0);
    /// Sends one enemy's SDK-authored cosmetic assets independently of its motion and animation.
    void send_enemy_presentation(const EnemyFeed& feed, PeerId viewer, std::uint32_t viewer_epoch,
                                 const EnemyVisual& enemy, std::uint32_t generation = 0);
    /// Clears the old map's enemy authority and notifies guests that received it.
    void clear_enemies(bool keep_roster = false);
    /// Refreshes assignments when an authenticated presence or map visit changes.
    void reconcile_enemy_maps(bool host_fight = false);
    /// Returns only a live assignment for the host's current visit.
    const EnemyMap* visiting_map() const;
    /// Keep anchored residents only when another living player stays in this exact world.
    void handoff_departing_owner(PeerId peer, const Presence& visit, std::uint32_t generation);
    /// Reuses the same frozen roster and fresh lease for travel, death or the host's arrival.
    void begin_enemy_handoff(const EnemyMapKey& key, EnemyMap& map, const EnemyFeed& source,
                             PeerId successor, std::uint32_t successor_epoch, bool anchored_only = false);
    /// Reserves or releases an existing assignment on the lobby host when its owner's presence changes.
    void update_retry_owner(PeerId peer, const Presence& after, bool hold);
    /// Host-owned body announcement, expiry and release handling.
    void player_body(PeerId peer, const Presence& source, std::uint32_t appearance, bool dead);
    bool record_bird_body(BirdBody body, const Presence& source, std::uint32_t appearance);
    void send_bird_body(PeerId peer, std::uint32_t epoch, const BirdBody& body, std::uint32_t remaining_ms);
    void receive_bird_body(PeerId sender, const std::uint8_t* bytes, std::size_t size, bool reliable);
    void settle_bird_body(BirdCarry prior, const Pose& pose, const EnemyView& after, Campaign campaign);
    void clear_missing_body_grips();
    void send_festive_rule(PeerId viewer);
    void send_body_rule(PeerId viewer);
    /// Drops transient combat state from a retained roster and starts a fresh reliable revision.
    static void freeze_survivors(EnemyFeed& feed, MapId map);
    /// Resolves a captive in the authenticated map and campaign, relative to one peer's view.
    std::uint32_t bird_victim_visit(const BirdCarry& carry, MapId map, Campaign campaign, PeerId viewer) const;
    /// Drops a cached grip when its authenticated companion slot is cleared or replaced.
    void refresh_companion_carry(PeerId subject, const Presence& presence);
    /// Checks a firearm contact, then routes it only to the live map owner.
    bool route_bird_shot(BirdShot shot, const Presence& shooter, PeerId owner, std::uint32_t generation);
    bool submit_bird_contact(const BirdShot& shot);
    /// Checks the authenticated map visit and owner assignment on receipt.
    void receive_bird_shot(PeerId sender, const std::uint8_t* bytes, std::size_t size, bool reliable);
    /// Receives the lobby host's assignment for the current guest visit.
    void receive_enemy_owner(const std::uint8_t* bytes, std::size_t size, bool reliable);
    /// Validates a guest-owned stream at the host and fans it out to viewers on that map.
    void receive_owned_enemy(PeerId sender, const std::uint8_t* bytes, std::size_t size, bool reliable);
    /// Queues a guest-owned roster and only the details needed for this viewer.
    void send_owned_enemy_baseline(PeerId peer, const Guest& viewer, const EnemyMap& map, bool entering);
    /// Caches the native source with the current reliable enemy row.
    void send_enemy_anchor(const EnemyFeed& feed, PeerId peer, std::uint32_t epoch,
                           const EnemyVisual& enemy, std::uint32_t generation);
    /// Completes the ordered seed so local simulation can start only after all source records arrive.
    void receive_enemy_handoff_ready(const std::uint8_t* bytes, std::size_t size, bool reliable);
    /// Validates a roster or motion batch and returns its applied motion row mask.
    std::optional<std::uint32_t> receive_enemies(EnemyFeed& feed, MapId expected_map, std::uint32_t epoch,
        const std::uint8_t* bytes, std::size_t size, bool reliable, bool allow_clear = false);
    /// Applies reliable animation or stock assets to a matching roster row.
    const EnemyVisual* receive_enemy_detail(EnemyFeed& feed, MapId expected_map, std::uint32_t epoch,
        const std::uint8_t* bytes, std::size_t size, bool reliable);
    /// Checks one guest request against host state before selecting damage locally.
    void receive_enemy_hit(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size);
    /// Accepts only a reliable request from a current guest with a fresh validated position.
    void receive_spawn_request(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size);
    /// Drops pending actions and detections for one peer before its presence changes.
    void clear_peer_actions(PeerId peer);
    /// Releases current-world detections and any unsent requests on travel.
    void clear_spawn_requests();

    /// Resolves one host-only visual packet against the current reliable world scope.
    void receive_projectile(const std::uint8_t* bytes, std::size_t size);
    void receive_throw(PeerId sender, const std::uint8_t* bytes, std::size_t size);
    void receive_scene_cue(PeerId sender, const std::uint8_t* bytes, std::size_t size);
    bool route_scene_cue(Presence& source, const SceneCue& cue);
    std::vector<SceneCue> scene_cues_;
    bool relay_throw(Presence& source, const PlayerThrowEvent& event);
    void clear_peer_effects(PeerId peer);
    /// Releases active visuals and undelivered events for the outgoing encounter.
    void clear_projectiles();
    /// Keeps projectile traffic below the reliable session's general queue budget.
    bool can_queue_projectiles(std::size_t viewers, bool spawning) const;

    /// Sends one appearance baseline or the exact changes from its preceding revision.
    void send_loot(PeerId peer, Guest& guest);
    /// Clears the active host loot revision and notifies guests.
    void clear_loot();
    /// Validates and applies a reliable loot roster or delta from the host.
    void receive_loot_roster(const std::uint8_t* bytes, std::size_t size);
    /// Validates a guest claim against the current host view and peer state.
    void receive_loot_claim(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size, bool verified_pick = false);
    void receive_mining_completion(PeerId peer, const Guest& guest, const std::uint8_t* bytes, std::size_t size);
    void send_routes(PeerId peer, Guest& guest);
    void receive_routes(const std::uint8_t* bytes, std::size_t size);
    void receive_route_request(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size);
    bool receive_rope_grip(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size, bool relay = false);
    bool relay_routes(std::vector<std::uint8_t>& out, const std::uint8_t* data, std::size_t size, const Guest& owner, Guest& viewer);
    void receive_installations(PeerId peer, Guest& owner, const std::uint8_t* bytes, std::size_t size);
    void stage_ropes(const EnemyMap& map);
    float raid_seconds(PeerId peer) const;
    void update_raid_clock(float sample);
    void advance_raid(RaidTimes& times, const Presence& visit, std::uint32_t generation, std::uint32_t elapsed);
    void send_raid_time();
    void route_camera(PeerId subject, const Presence& source, std::uint32_t appearance);
    void route_head(PeerId subject, const Presence& source, std::uint32_t appearance);
    void receive_raid_time(PeerId peer, const Guest& owner, const std::uint8_t* bytes, std::size_t size);
    void update_rope_grips(std::uint16_t anchor);
    void release_grip(PeerId peer);
    void clear_grips();
    /// Applies a host grant or decline for a pending guest loot claim.
    void receive_loot_grant(const std::uint8_t* bytes, std::size_t size);

    /// Validates guest-authored map and movement messages using transport identity.
    void receive_guest(PeerId peer, const std::uint8_t* bytes, std::size_t size, bool reliable);
    bool relay_chat(PeerId sender, std::wstring_view text);
    bool apply_stamp(const StampEdit& edit);
    void send_stamps(PeerId peer, Guest& guest);
    void receive_stamps(PeerId peer, const std::uint8_t* bytes, std::size_t size);
    void receive_chat(PeerId peer, const std::uint8_t* bytes, std::size_t size);
    void send_pvp_rule(PeerId peer);
    void receive_pvp_contact(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size);
    void receive_pvp_damage(const std::uint8_t* bytes, std::size_t size);
    const Presence* pvp_presence(PeerId peer, std::uint32_t appearance) const;
    bool accept_pvp_contact(const PvpContact& contact, PeerId attacker, std::uint32_t appearance,
                            const Pose& origin, float damage);

    /// Validates the host's visibility and movement messages for the active local map.
    void receive_host(const std::uint8_t* bytes, std::size_t size, bool reliable);
    void receive_map_result(const std::uint8_t* bytes, std::size_t size, bool reliable);

    /// Session identity and the one host connection on guests.
    SessionRole role_{SessionRole::idle};
    PeerId local_id_{};
    PeerId host_peer_{};
    std::map<PeerId, bool> party_roles_; // Admitted Steam guests and their session-only grants.
    std::uint32_t party_revision_{}; // Invalidate pending intents on membership and role changes.
    std::uint32_t party_command_{}; // Guest-side monotonically increasing intent ID.
    std::uint32_t fight_revision_{}, fight_actor_{}, fight_epoch_{};
    std::uint64_t fight_ticket_{}, next_fight_check_{};
    std::deque<Moderation> moderation_; // At most one pending removal per guest.
    std::vector<ChatMessage> chat_;
    std::uint32_t chat_serial_{}, received_chat_{};
    std::shared_ptr<const StampBoard> stamps_;
    std::uint32_t stamp_revision_{}, stamp_request_{};
    std::uint64_t next_chat_{};
    bool admitted_{}; // The guest may publish a map only after host admission or restore.
    bool received_join_{}; // A second join message cannot replace an in-flight checkpoint.
    std::optional<PlayerCheckpoint> restore_{};
    std::optional<PeerRestore> peer_restore_{}; // Latest menu command for the current guest map visit.
    std::optional<MapId> heal_map_{}; // A single full heal is enough for this local visit.
    std::uint32_t heal_serial_{}; // Commands advance on the host and reject replays on the guest.
    bool queued_named_restore_{}; // Cross-map party teleports do not acknowledge a saved slot.
    bool checkpoint_retry_{};
    std::uint32_t retry_visit_{};
    std::uint32_t peer_restore_serial_{}; // Commands advance on the host and reject replays on a guest.
    std::uint32_t active_peer_restore_{}; // Guest command currently applying natively.
    std::map<PeerId, PeerRestoreResult> peer_restore_results_; // Latest outcome awaiting persistence handling.
    bool pvp_enabled_{};
    std::uint32_t pvp_revision_{}, pvp_damage_serial_{}, submitted_pvp_attack_{};
    std::vector<PvpStrike> pvp_strikes_; // Host checks contacts live. Guests receive only their approved damage.

    /// One local presence, host-side guests, and rendered remote presences on guests.
    struct GuardParty {
        Presence actors;
        std::uint32_t appearance{};
        std::uint64_t sent_at{};
    };
    std::map<PeerId, GuardParty> guards_;
    std::vector<SupportMessage> support_inbox_;
    std::map<PeerId, std::uint32_t> support_seen_;
    std::uint32_t support_serial_{};
    bool support_scope(SupportMessage& message, bool receiving) const;
    void show_support_to_viewers(PeerId peer, Guest& guest, std::size_t slot, std::uint32_t hidden_token);
    void receive_support(PeerId sender, const std::uint8_t* bytes, std::size_t size);
    void begin_guard(PeerId peer, const Presence& source, std::uint32_t appearance);
    void end_guard(PeerId peer);
    void send_guard(PeerId viewer, const Presence& viewer_state, PeerId peer, const GuardParty& party);
    void receive_guard(PeerId sender, const std::uint8_t* bytes, std::size_t size, bool reliable);
    void relay_guard(PeerId sender, PeerId peer, GuardParty& party, std::size_t slot, bool action);
    Presence local_{};
    std::map<PeerId, Guest> guests_;
    // Only the active delegated owner tracks per-viewer combat cooldowns and reliable loot delta bases.
    std::map<PeerId, Guest> map_viewers_;
    bool runs_map() const;
    bool map_viewer_ready() const;
    std::uint32_t map_appearance(PeerId peer) const;
    std::uint32_t map_appearance() const {
        return role_ == SessionRole::guest ? assigned_enemy_generation_ : local_appearance_;
    }
    std::map<PeerId, Guest>& map_viewers();
    bool send_map_event(PeerId peer, std::vector<std::uint8_t> bytes);
    void receive_map_event(PeerId sender, const std::uint8_t* bytes, std::size_t size);
    std::map<PeerId, Presence> replicas_;
    std::optional<PlayerCheckpoint> local_checkpoint_{};
    std::uint32_t save_serial_{}, party_save_serial_{}, departure_serial_{};
    std::optional<PartySaveRequest> party_save_;
    std::map<PeerId, PlayerCheckpoint> saved_players_; // Immutable until the disk writer takes them.
    void save_for_party(PeerId source, Campaign campaign);

    std::optional<PlayerHealth> local_health_; // Last valid value, retained through map changes.
    std::map<PeerId, PlayerHealth> peer_health_; // Bounded session roster, excluding the local player.

    /// Appearance sequence is assigned by the host and is independent of guest epochs.
    std::uint32_t appearance_counter_{};
    std::uint32_t local_appearance_{};

    /// Timing is local to each sender. A reliable settlement repairs any dropped tail packet.
    std::uint64_t last_motion_ms_{};
    bool pending_settlement_{};
    bool interaction_pose_sent_{}; // Cleared on each fresh game sample.
    std::uint64_t companion_motion_ms_{}; // Last outgoing companion motion sample, independent of player movement.
    std::array<std::uint64_t, MaxStockCompanions> companion_settle_at_{}; // Reliable repair deadline per moved slot.
    std::optional<PlayerVitals> reported_vitals_; // Guest's last queued native stats.
    std::shared_ptr<const PlayerStockCheckpoint> reported_stock_; // Last inventory and profile sent to the host.
    std::optional<PlayerLiveCheckpoint> reported_live_; // Last reported condition and movement flags.
    std::uint32_t details_epoch_{}; // A fresh map always reports its own conditions.
    std::uint64_t next_details_ms_{}; // Sparse reliable updates, even when conditions have active timers.
    bool checkpoint_writable_{true}; // A failed restore protects the full saved character until a successful restore or rejoin.
    std::uint64_t next_vitals_ms_{}; // Earliest next changed report.

    EnemyFeed enemy_feed_; // Current local publisher or received roster.
    EnemyView enemy_restore_seed_; // Reliable handoff state consumed by the first restored local publication.
    bool awaiting_enemy_seed_{}; // Incomplete successor assignment must never enable native simulation.
    std::map<EnemyMapKey, EnemyMap> enemy_maps_; // Host only, bounded by occupied maps.
    std::optional<EnemyMapKey> retry_enemy_map_; // Owner's world while the local pawn is absent.
    std::optional<EnemyMapKey> loading_world_; // Reserve the restored host map through the first possession.
    bool awaiting_enemy_census_{}; // A missing bridge sample cannot clear the returned owner's survivors.
    PeerId assigned_enemy_owner_{}; // Guest-only authority announced by the lobby host.
    std::uint32_t assigned_enemy_generation_{}; // Rejects packets from an earlier map owner.
    std::uint32_t enemy_owner_counter_{}; // Host allocates a fresh generation per assignment.
    std::optional<std::uint64_t> enemy_publish_slot_; // The most recent 60 Hz owner sample slot.
    std::uint64_t next_enemy_heartbeat_{}; // Earliest empty heartbeat while every enemy is stationary.
    std::array<std::uint8_t, MaxSharedEnemies> enemy_settle_{}; // Final-pose repeats aligned to the owner roster.
    std::uint64_t now_ms_{}; // Last session pump timestamp for expiration.
    std::optional<Pose> latest_local_pose_{}; // Latest valid sample, not necessarily the last pose sent.
    std::shared_ptr<const PlayerStockCheckpoint> latest_local_stock_; // Stock selection when a tool is stowed on a wall.
    SwingHistory submitted_swing_; // One per actual target during a stock swing.
    std::uint32_t submitted_bird_shot_{}; // Deduplicates local stock projectile contacts.
    std::vector<BirdShot> bird_shots_; // Bounded owner inbox for the active grab.
    struct BodyRecord {
        BirdBody body;
        std::uint64_t expires{};
        bool expired(std::uint64_t now) const { return body.companion_slot && expires <= now; }
    };
    std::vector<BodyRecord> bodies_; // Host tracks occupied maps; guests retain only their own map.
    bool festive_hats_{};
    std::uint32_t festive_revision_{};
    bool carry_dead_{}; // Defaults off and follows the host's setting.
    std::uint32_t body_rule_revision_{}, local_body_serial_{};
    BirdCarry last_native_carry_{}; // Pins a grab to the victim's original visit through map travel.
    std::uint32_t last_carry_enemy_{}, last_carry_visit_{};
    std::vector<GuestEnemyHit> enemy_hits_; // Bounded host inbox awaiting native validation.
    std::uint32_t received_damage_serial_{}; // Last valid damage event from the connected host.
    std::vector<EnemyDamage> enemy_damage_; // Bounded guest inbox awaiting the game thread.
    std::vector<SilkfangTrap> silkfang_traps_; // Ordered native bind and release events for this guest.
    std::uint32_t last_silkfang_bind_{}; // Highest received bind ID from the current host.
    std::uint32_t active_silkfang_bind_{}; // Exact active bind that may be released.
    std::vector<EnemyHitConfirmation> confirmed_hits_; // Successful guest swings awaiting presentation.
    std::deque<std::pair<EnemyHit, std::uint64_t>> unconfirmed_hits_; // Exact swings awaiting a fresh host receipt.
    std::uint64_t shared_hit_slot_{}; // Most recent 60 Hz send budget slot.
    std::uint8_t shared_hits_sent_{}; // Effects admitted in that slot, independent of viewer count.
    std::uint32_t shared_hit_serial_{}; // Ordered host broadcasts for the current session.
    std::uint32_t received_shared_hit_serial_{}; // Last verified cosmetic impact from this host.
    std::vector<SharedHitEffect> shared_hit_effects_; // Bounded guest inbox awaiting the game thread.

    std::vector<PlayerThrowEvent> throw_events_; // Reliable arrival order, independent of enemy ownership.
    /// Match native stops and any homing corrections to the original launch.
    struct ProjectileLife {
        std::uint64_t expires{}; ///< Local monotonic deadline including brief stop grace.
        std::vector<std::pair<PeerId, std::uint32_t>> viewers{}; ///< Host-only viewer IDs and appearances at launch.
        std::uint16_t homing_ms{}; ///< Decreasing stock time remaining, zero for every other shot.
    };
    std::map<std::uint32_t, ProjectileLife> projectiles_; // Active launches on this side of the session.
    std::uint32_t last_projectile_spawn_{}; // Monotone ID rejects replays after stop or expiry.
    std::vector<StockProjectileEvent> projectile_events_; // Bounded guest inbox in reliable wire order.

    /// A request can age while the session pump waits for the host game thread.
    struct QueuedSpawn {
        GuestSpawnRequest request;
        std::uint64_t received_at{};
    };
    SpawnBudget local_spawn_budget_; // Bounded guest reports for the current local map.
    std::vector<QueuedSpawn> spawn_requests_; // Host's pending validated detection events.

    LootView loot_; // Last checked native view or complete authenticated delta base.
    LootView displayed_loot_; // Filters locally committed claims before their host removal arrives.
    std::uint32_t loot_revision_{}; // Reliable revision for the current host world.
    std::optional<Campaign> suspended_loot_campaign_; // Binds retained loot to the exact campaign during verified host death.
    std::set<std::uint32_t> loot_requests_; // Guest intents retained across ordinary roster removals.
    std::set<std::uint32_t> committed_loot_; // Distinct source IDs awarded in this map lifetime.
    std::vector<GuestLootClaim> loot_claims_; // Native host validations still pending.
    std::vector<GuestMiningCompletion> mining_completions_; // Native host validations still pending.
    std::vector<GuestRouteRequest> route_requests_;
    std::uint32_t route_serial_{}, route_received_{};
    RopeRegistry stored_ropes_; // Server placements survive the last player leaving a map.
    RopeSeed rope_seed_;
    RaidTimes delegated_raid_;
    std::uint64_t host_raid_joined_at_{}; // First creditable time for the host visiting a guest-owned map.
    float last_raid_clock_{-1.f};
    std::uint32_t raid_pending_{}, raid_serial_{};
    std::uint64_t next_raid_report_{};
    std::map<std::uint16_t, PeerId> observed_ropes_; // Never infer removal from an unseeded or unloaded anchor.
    struct RopeGrip { std::uint32_t appearance{}; std::uint16_t anchor{}; };
    std::map<PeerId, RopeGrip> rope_grips_; // Current authority's validated riders, including the local acknowledgment.
    std::uint16_t requested_grip_{};
    std::uint64_t retry_grip_{};
    bool grips_changed_{};
    std::vector<LootGrant> loot_grants_; // Verified results awaiting the guest game thread.
    // Native consumption and receipt in the backpack are separate commits.
    struct Award {
        LootGrant grant;
        PeerId owner{};
        std::uint32_t generation{};
        bool sent{};
        std::uint64_t reserved_until{};
        std::shared_ptr<const PlayerStockCheckpoint> before;
    };
    std::vector<Award> awards_; // Bounded by the native claim budget and this lobby.
    bool reserve_award(PeerId peer, const Guest& guest, std::uint32_t id, PeerId owner, std::uint32_t generation);
    void reconcile_awards(PeerId peer, Campaign campaign, const std::shared_ptr<const PlayerStockCheckpoint>& stock);
    void recover_awards(PeerId peer, Guest& guest);

    /// Steam appearance and add-on registration lifetime of one negotiated endpoint.
    struct ModChannelPeer {
        std::uint32_t appearance{};
        std::uint32_t generation{};
        std::uint64_t expires_at{};
    };
    /// Independent negotiated peers and events for one add-on.
    struct ModChannel {
        std::uint32_t generation{};
        std::uint32_t observed_host{};
        std::uint64_t retry_at{};
        std::map<PeerId, ModChannelPeer> peers;
        std::vector<ModChannelEvent> events;
    };
    std::map<ModChannelKey, ModChannel> mod_channels_;
    std::uint32_t mod_channel_generation_{};

    /// One ordered outbox with independent backpressure for each recipient.
    std::deque<Pending> outbox_;
    std::map<PeerId, std::uint64_t> blocked_since_;
    std::set<PeerId> overloaded_;
    bool overflowed_{};
};

} // namespace abyss
