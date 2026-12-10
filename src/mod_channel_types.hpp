#pragma once

#include "types.hpp"

namespace abyss {

/// Gameplay role of this endpoint, independent of transport and Unreal.
enum class SessionRole { idle, host, guest };

/// An add-on's namespaced protocol and its exact version.
struct ModChannelKey {
    std::string name;
    std::uint16_t version{};
    bool operator==(const ModChannelKey& other) const { return name == other.name && version == other.version; }
    bool operator!=(const ModChannelKey& other) const { return !(*this == other); }
    bool operator<(const ModChannelKey& other) const {
        return name < other.name || (name == other.name && version < other.version);
    }
};

enum class ModChannelEventKind { ready, left, intent, snapshot };
enum class ModChannelSendResult { queued, retry, discard };

/// One lifecycle event or reliable message from an authenticated peer.
struct ModChannelEvent {
    ModChannelEventKind kind{};
    PeerId peer{};
    std::uint32_t appearance{};
    Pose pose{};
    std::string payload;
};

/// Current local scope and readiness of an optional add-on.
struct ModChannelStatus {
    SessionRole role{};
    PeerId local{};
    PeerId host{};
    std::uint32_t epoch{};
    std::uint32_t host_appearance{};
    bool ready{};
    std::uint32_t generation{}; ///< Current host registration, even when the stock pawn has not changed.
};

inline constexpr std::size_t MaxModChannelName = 64;
inline constexpr std::size_t MaxModChannelPayload = 2048;
inline constexpr std::size_t MaxModChannelInbox = 64;
inline constexpr std::size_t MaxModChannels = 8;

/// Requires a short, lowercase name with at least two nonempty dot-separated parts.
inline bool valid_mod_channel_key(const ModChannelKey& key) {
    if (!key.version || key.name.empty() || key.name.size() > MaxModChannelName) return false;
    bool segment_start = true;
    bool namespaced = false;
    for (const auto byte : key.name) {
        const bool alphanumeric = (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9');
        if (byte == '.' && !segment_start) {
            namespaced = true;
            segment_start = true;
        } else if (alphanumeric || (!segment_start && (byte == '-' || byte == '_'))) {
            segment_start = false;
        } else {
            return false;
        }
    }
    return namespaced && !segment_start;
}

/// Version one carries bounded printable ASCII text.
inline bool valid_mod_channel_payload(std::string_view payload) {
    return !payload.empty() && payload.size() <= MaxModChannelPayload &&
           std::all_of(payload.begin(), payload.end(), [](unsigned char byte) { return byte >= 32 && byte <= 126; });
}

} // namespace abyss
