#pragma once

#include "types.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace abyss {

/// A numbered checkpoint snapshot displayed in the host's save list.
struct CheckpointSlot {
    std::uint64_t id{}; ///< Zero is reserved for creating a new snapshot.
    std::string name; ///< UTF-8 name displayed to the host.
    std::uint32_t level{}; ///< Map the host occupied when this snapshot was taken.
    std::uint64_t world{}; ///< Immutable native snapshot, zero for older player-only saves.
};

/// Player state keyed by authenticated Steam account.
using CheckpointRecord = std::pair<PeerId, PlayerCheckpoint>;
using CheckpointRecords = std::vector<CheckpointRecord>;

/// Local multiplayer recovery points. A single atomic record keeps the selected row and its data together.
class RecoveryStore {
public:
    using Slots = std::map<int, PlayerCheckpoint>;
    RecoveryStore(std::filesystem::path directory, std::wstring_view slot);
    static RecoveryStore local(std::wstring_view slot);
    bool save(int index, const PlayerCheckpoint& point) const noexcept;
    Slots history() const;
    // Ground is a fallback location only, never a source of inventory or a selectable slot.
    bool remember_landing(const PlayerCheckpoint& point) const noexcept;
    std::optional<Pose> landing(MapId map, std::uint32_t level, Campaign campaign) const noexcept;
    std::optional<PlayerCheckpoint> latest(MapId map, std::uint32_t level, Campaign campaign,
                                           int* selected = nullptr) const;

private:
    std::optional<Slots> read(int& active) const;
    std::filesystem::path file_;
};

/// One host-owned directory of reconnect checkpoints for a co-op world.
class PositionStore {
public:
    /// An empty directory disables checkpoint storage for this session.
    explicit PositionStore(std::filesystem::path directory);

    /// Reads one player's last valid checkpoint, if any.
    std::optional<PlayerCheckpoint> load(PeerId player) const noexcept;

    /// Replaces a checkpoint only after writing and flushing the new record.
    bool save(PeerId player, const PlayerCheckpoint& checkpoint) const noexcept;

    /// Reopens the selected profile, falling back to the original autosave directory.
    static PositionStore open_active(std::filesystem::path default_directory);

    /// Displays this profile's server name.
    const std::string& server_name() const noexcept { return server_name_; }

    /// Enumerates all explicit snapshots in this host's campaign.
    std::vector<CheckpointSlot> slots() const noexcept;

    /// Captures current locations and existing offline checkpoints in one atomic file.
    std::optional<std::uint64_t> save_slot(std::uint64_t id, std::string_view name, PeerId host,
                                          const CheckpointRecords& current, const CheckpointWorld& world = {}) const noexcept;

    /// Validates the complete snapshot before returning the records for a restore.
    std::optional<CheckpointRecords> load_slot(std::uint64_t id, CheckpointWorld* world = nullptr,
                                                PeerId owner = 0) const noexcept;

    /// Copies the selected snapshot to a new slot without sampling the current session.
    std::optional<std::uint64_t> duplicate_slot(std::uint64_t id, PeerId host) const noexcept;

    /// Removes the selected snapshot from the list by retiring it to a recoverable file.
    bool delete_slot(std::uint64_t id, PeerId host) const noexcept;

    /// Switches autosave only after the new profile has all of its starting records.
    std::optional<PositionStore> activate_profile(std::string_view name,
                                                  const CheckpointRecords& records = {},
                                                  const RopeRegistry& ropes = {}) const noexcept;

    /// Loads the host's PvP preference across sessions and campaigns.
    bool pvp_enabled() const noexcept;
    RopeRegistry load_ropes() const;
    bool save_ropes(const RopeRegistry& placements) const;

    /// Stores the host preference before changing the running session.
    bool save_pvp(bool enabled) const noexcept;

    /// Loads the host's preference for carrying dead players and companions.
    bool carry_dead_enabled() const noexcept;

    /// Persists the Corpse-Weeper rule independently of PvP and the selected autosave.
    bool save_carry_dead(bool enabled) const noexcept;
    bool festive_hats() const noexcept { return !host_rule_enabled(L"festive-hats-disabled.dat"); }
    bool save_festive_hats(bool enabled) const noexcept { return save_host_rule(L"festive-hats-disabled.dat", !enabled); }

private:
    friend class HostedServerStore; // A duplicate includes the checkpoint profile the source actually uses.
    /// Reads an enabled flag from this host's account directory.
    bool host_rule_enabled(const wchar_t* filename) const noexcept;
    /// Atomically replaces one host rule before updating the lobby.
    bool save_host_rule(const wchar_t* filename, bool enabled) const noexcept;
    std::filesystem::path directory_; // Local directory owned by the authenticated host.
    std::filesystem::path root_; // Campaign directory shared by all the host's profiles.
    std::string server_name_{"Abyss Multiplayer"}; // Default label for the original profile.
};

/// Finds this host account's default checkpoint directory for one campaign.
std::filesystem::path position_store_root(PeerId host, Campaign campaign) noexcept;

/// A hosted world and its persistent lobby settings.
struct HostedServer {
    std::uint64_t id{};
    std::string name;
    Campaign campaign{Campaign::deep};
    std::uint64_t last_hosted{}; ///< Unix timestamp of the last successful start.
    std::uint64_t runtime_seconds{};
    bool public_lobby{};
    bool pvp{};
    bool carry_dead{};
    bool festive_hats{true};
};

/// Lists only the multiplayer worlds owned by one local authenticated Steam account.
class HostedServerStore {
public:
    explicit HostedServerStore(PeerId account) noexcept;

    std::vector<HostedServer> list() const noexcept;
    std::optional<HostedServer> find(std::uint64_t id) const noexcept;
    std::optional<HostedServer> create(std::string_view name, Campaign campaign, bool public_lobby,
                                       bool pvp, bool carry_dead) const noexcept;
    bool update(const HostedServer& server) const noexcept;

    /// Copies the durable host and guest checkpoint records before publishing the new listing.
    bool duplicate_checkpoints(const HostedServer& source, HostedServer destination) const noexcept;

    /// Retires the listing and leaves the save data recoverable.
    bool retire(std::uint64_t id) const noexcept;

    /// Opens the isolated host-side checkpoint directory for this world.
    PositionStore checkpoints(std::uint64_t id) const;

private:
    std::filesystem::path directory_;
};

/// Local, host-owned moderation records indexed by stable Steam ID.
class BanStore {
public:
    /// Accepts the per-host directory used for all campaigns and lobbies.
    explicit BanStore(std::filesystem::path directory = {});

    /// Returns an empty list for a fresh host, or no value on storage failure.
    std::optional<std::map<PeerId, std::wstring>> load() const noexcept;

    /// Persists the ban with the last known Steam display name, if available.
    bool add(PeerId player, std::wstring_view name) const noexcept;

    /// Removes a player's ban record so this host can admit them again.
    bool remove(PeerId player) const noexcept;

private:
    std::filesystem::path directory_; ///< Each Steam identity has an independent atomic record.
};

/// Resolves the default moderation directory for the current Steam host.
std::filesystem::path ban_store_root(PeerId host) noexcept;

} // namespace abyss
