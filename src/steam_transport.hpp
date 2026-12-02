#pragma once

#include "types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace abyss {

/// Role in the currently joined Steam lobby.
enum class TransportRole { idle, host, guest };

/// Events from an authenticated, connection-oriented transport.
enum class TransportEventKind { peer_joined, peer_left, message, session_ended };

/// A transport event. Incoming messages are attributed to their socket's peer.
struct TransportEvent {
    TransportEventKind kind{};
    PeerId peer{};
    std::vector<std::uint8_t> bytes;
    bool reliable{};
};

/// A locally stored moderation entry, identified by account and labeled with the last known persona.
struct BannedPlayer {
    PeerId peer{};
    std::wstring display_name;
};

/// Owns the private Steam lobby and its star of peer connections.
/// The caller uses this object on one thread. Steam callbacks only post to an inbox.
class SteamTransport {
public:
    /// Uses the optional writer for transport status and local troubleshooting.
    explicit SteamTransport(void (*log)(const char*) = nullptr);

    /// Leaves the lobby and releases callback registrations and sockets.
    ~SteamTransport();

    /// Initializes Steam in the base game's app context. Safe to retry.
    bool initialize();

    /// Pumps Steam callbacks, updates membership and polls connected sockets.
    void tick();

    /// Creates a private lobby or reopens the current host's invite dialog.
    bool host_or_invite(bool show_invites = true, std::string_view name = {});
    /// Indicates a Steam lobby create or join has no result yet.
    bool lobby_pending() const;
    /// Lists up to sixteen accounts from the current Steam lobby.
    std::vector<PeerId> lobby_members() const;
    /// Checks native capacity, including members whose socket has just been closed.
    bool lobby_full() const;
    /// Returns the displayed server name published by Steam's lobby owner.
    std::string lobby_name() const;

    /// Ends this client's participation in the current session.
    void leave();

    /// Ends one guest connection, or leaves the session if the host is lost.
    void disconnect(PeerId peer);
    /// Indicates whether a remote account has an authenticated gameplay socket.
    bool peer_connected(PeerId peer) const;
    /// Removes one connected guest from play and permits a later reinvite.
    bool kick(PeerId peer);
    /// Persists the authenticated guest's ban before removing them from play.
    bool ban(PeerId peer);
    /// Allows an account through admission again.
    bool unban(PeerId peer);
    /// Lists the local Steam account's bans for the host's moderation menu.
    std::vector<BannedPlayer> banned_players() const;

    /// Returns the client's established lobby role.
    TransportRole role() const;

    /// Returns the local authenticated Steam identity, or zero before startup.
    PeerId local_id() const;

    /// Resolves a current lobby member's Steam display name on the transport thread.
    std::shared_ptr<const std::wstring> display_name(PeerId peer);

    /// Sends one bounded application message to an established peer.
    bool send(PeerId peer, const std::uint8_t* bytes, std::size_t length, bool reliable);

    /// Retrieves one queued event, preserving transport arrival order.
    bool next_event(TransportEvent& event);

private:
    /// Keeps SDK types and callback state out of the shared transport interface.
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace abyss
