#pragma once

#include "types.hpp"

#include <string>
#include <string_view>

namespace abyss {

/// Only route to playable packages from the shipping map table.
constexpr bool supported_level(std::uint32_t level) noexcept {
    return (level >= 1 && level <= 50 && level != 27 && level != 36) || level == 60 || level == 80;
}

/// A zero PlayLocation in a stock save header opens Orth. It is not a playable network level.
constexpr bool valid_server_save_location(std::uint8_t location, std::int32_t event) noexcept {
    return event >= 0 && event <= 10000000 && (!location || supported_level(location));
}

/// Stock campaign saves use numbered slots. Only accept canonical IDs in our own namespace.
inline bool valid_server_save_slot(std::wstring_view slot) noexcept {
    constexpr std::wstring_view prefix = L"AbyssMP_";
    if (slot.substr(0, prefix.size()) != prefix) return false;
    slot.remove_prefix(prefix.size());
    for (unsigned index = 0; index < 3; ++index) {
        const auto separator = slot.find(L'_');
        if ((separator == std::wstring_view::npos) != (index == 2)) return false;
        const auto id = slot.substr(0, separator);
        constexpr std::wstring_view largest = L"18446744073709551615";
        if (id.empty() || id.size() > largest.size() || id.front() == L'0' ||
            id.find_first_not_of(L"0123456789") != std::wstring_view::npos ||
            (id.size() == largest.size() && id > largest)) return false;
        if (separator != std::wstring_view::npos) slot.remove_prefix(separator + 1);
    }
    return true;
}

/// Uses the local Steam account and the authenticated host's stable server ID.
inline std::wstring server_save_slot(PeerId local, PeerId host, std::uint64_t server) {
    if (!local || !host || !server) return {};
    return L"AbyssMP_" + std::to_wstring(local) + L"_" + std::to_wstring(host) + L"_" + std::to_wstring(server);
}

// Named worlds are immutable and host-local. A duplicate slot can share
// the archive until an overwrite commits a new version of its player list.
inline std::wstring checkpoint_world_slot(std::wstring_view active, std::uint64_t revision) {
    if (!revision || !valid_server_save_slot(active)) return {};
    const auto a=active.find(L'_',8), b=active.rfind(L'_');
    if (a==active.npos || a>=b || active.substr(8,a-8)!=active.substr(a+1,b-a-1)) return {};
    return std::wstring(active.substr(0,b+1))+std::to_wstring(revision)+L"_World";
}

inline bool valid_checkpoint_world(std::wstring_view name) {
    constexpr std::wstring_view suffix=L"_World";
    if (name.size()<=suffix.size() || name.substr(name.size()-suffix.size())!=suffix) return false;
    name.remove_suffix(suffix.size());
    if (!valid_server_save_slot(name)) return false;
    const auto a=name.find(L'_',8), b=name.rfind(L'_');
    return name.substr(8,a-8)==name.substr(a+1,b-a-1);
}

/// Only carry a selection backed by an item on the saved character. The town stash
/// cannot supply a consumed item. Fall back to the stock weapon if it is still carried.
inline std::int32_t recovery_selection(const PlayerStockCheckpoint& saved, std::int32_t weapon) {
    const auto carried = [&](std::int32_t id) {
        const auto matches = [id](const PlayerSavedItem& item) { return item.id == id && item.count > 0; };
        const auto& backpack = saved.bags[0];
        const auto& important = saved.bags[2];
        return id > 0 && (std::any_of(backpack.begin(), backpack.end(), matches) ||
                          std::any_of(important.begin(), important.end(), matches));
    };
    if (saved.selected_item <= 0) return 0;
    if (carried(saved.selected_item)) return saved.selected_item;
    return carried(weapon) ? weapon : 0;
}

/// Only a confirmed SaveGame call from an active balloon may select one of the four rows.
/// Entry (0) is independent of the selectable rows (1..4) and ordinary reconnect writes.
class RecoveryVisit {
public:
    void enter(bool resuming) {
        *this = {};
        if (!resuming) pending_ = 0;
    }
    void begin_balloon() { balloon_ = true; }
    bool choosing() const { return balloon_; }
    void end_balloon() { balloon_ = false; }
    bool choose(int row) {
        if (!balloon_ || row < 0 || row >= 4) return false;
        pending_ = row + 1;
        return true;
    }
    std::optional<int> pending() const { return pending_; }
    void completed() { pending_.reset(); }

private:
    bool balloon_{};
    std::optional<int> pending_;
};

/// Player saves originate from a completed native write. Party requests contain no other player's data.
enum class SaveReason : std::uint8_t { none, arrival, balloon, teleport, party, manual, departure };

struct PlayerSave {
    SaveReason reason{};
    PlayerCheckpoint point;
    std::uint32_t serial{}; // Echoed only for an automatic party save.
};

struct PartySaveRequest {
    MapId map{};
    std::uint32_t serial{};
};

/// Commands submitted by the session pump and serviced on Unreal's game thread.
enum class ServerSaveOperation { launch, persist, duplicate, return_title };

/// DeepEvent30, 42 and 43 select sublevels from three adjacent EEventValue entries.
struct ServerRoutes {
    static constexpr std::size_t First = 66; // ASEventFlags.as, RANDOM_MAP_30 through RANDOM_MAP_43.
    std::array<std::uint8_t, 3> lots{};

    bool operator==(const ServerRoutes& other) const { return lots == other.lots; }
    bool valid() const {
        return std::all_of(lots.begin(), lots.end(), [](auto lot) { return lot >= 1 && lot <= 3; });
    }
    unsigned pack() const { return lots[0] | (lots[1] << 2) | (lots[2] << 4); }

    static ServerRoutes decode(std::uint64_t bits) {
        ServerRoutes routes;
        if (bits > 63) return {};
        for (auto& lot : routes.lots) {
            lot = static_cast<std::uint8_t>(bits & 3);
            bits >>= 2;
        }
        return routes.valid() ? routes : ServerRoutes{};
    }

    /// Keep existing host lots. C accommodates Map30's personal story events on new worlds.
    static ServerRoutes host(std::uint64_t server, const std::int32_t* values) {
        if (!server) return {};
        ServerRoutes routes{{3, static_cast<std::uint8_t>(server % 3 + 1),
                              static_cast<std::uint8_t>((server / 3) % 3 + 1)}};
        for (std::size_t i = 0; values && i < routes.lots.size(); ++i) {
            const auto lot = values[First + i];
            if (lot >= 1 && lot <= 3) routes.lots[i] = static_cast<std::uint8_t>(lot);
        }
        return routes;
    }

    void apply(std::int32_t* values) const {
        if (values && valid()) std::copy(lots.begin(), lots.end(), values + First);
    }

    /// Preserve even the stock undrawn value zero across a failed launch or return to title.
    using Prior = std::optional<std::array<std::int32_t, 3>>;
    static Prior capture(const std::int32_t* values) {
        if (!values) return {};
        return std::array{values[First], values[First + 1], values[First + 2]};
    }
    static void restore(const Prior& prior, std::int32_t* values) {
        if (values && prior) std::copy(prior->begin(), prior->end(), values + First);
    }
};

/// Coalesce authorized saves in one visit. A confirmed balloon choice satisfies the pending request.
class ServerSaveSchedule {
public:
    using Reason = SaveReason;

    void enter(std::uint64_t now, bool resume = false) {
        *this = {};
        if (resume) return;
        pending_ = Reason::arrival;
        due_ = now + 1000; // Allow possession, admission and the stock arrival autosave to finish first.
    }

    void request(std::uint64_t now, std::uint32_t serial) {
        if (pending_ == Reason::balloon || (!serial && pending_ == Reason::party)) return;
        pending_ = serial ? Reason::party : Reason::teleport;
        serial_ = serial;
        due_ = now;
    }

    std::uint32_t serial() const { return serial_; }
    void begin_balloon() { saved_during_use_ = false; }

    void end_balloon(std::uint64_t now, bool cancelled) {
        if (cancelled || saved_during_use_) return;
        pending_ = Reason::balloon;
        serial_ = 0;
        due_ = now + 250; // Queue outside the ability's callback, after stock input and HUD restoration.
    }

    void written() {
        pending_ = Reason::none;
        serial_ = 0;
        saved_during_use_ = true;
    }

    /// Keep a deferred request armed while a transition, other save or unavailable pawn prevents the write.
    Reason poll(std::uint64_t now, bool entrance_ready = false) {
        if (pending_ == Reason::none || (now < due_ && !(entrance_ready && pending_ == Reason::arrival)))
            return Reason::none;
        due_ = now + 1000;
        return pending_;
    }

private:
    Reason pending_{};
    std::uint64_t due_{};
    std::uint32_t serial_{};
    bool saved_during_use_{};
};

struct ServerSaveCommand {
    ServerSaveOperation operation{};
    std::wstring slot; ///< Dedicated source or launch slot.
    std::wstring destination; ///< A new dedicated slot when duplicating.
    Campaign campaign{Campaign::deep}; ///< The selected lobby's stock story mode.
    bool create_only{}; ///< New Server must never open an already occupied slot.
    std::uint64_t request{}; ///< Correlates the asynchronous result.
    std::wstring character_name{}; ///< Local suggestion for the first Deep character on this server.
    std::uint64_t hosting{}; ///< Only the owner chooses lots from a native profile.
    ServerRoutes routes{}; ///< Guests use the original lobby owner's choice.
    PartySaveRequest capture{}; ///< A nonzero serial identifies a host-issued party save.
    bool closing{}; ///< Persist the native world only for server shutdown.
    std::uint64_t world_revision{}; ///< Local named save or reload, never a path from a peer.
    std::shared_ptr<const PlayerCheckpoint> world_player{}; ///< Matching host record on a named load.

    /// Only automatic writes may be deferred. A switch must always receive its flush result.
    bool automatic() const noexcept { return operation == ServerSaveOperation::persist && !request; }
};

struct ServerSaveResult {
    ServerSaveOperation operation{};
    std::uint64_t request{};
    bool success{};
    ServerRoutes routes{}; ///< Set before the host publishes its dedicated Deep world.
    std::optional<PlayerSave> player{};
    bool scripted_arrival{}; ///< Native story owns the entry warp, even before possession.
};

} // namespace abyss
