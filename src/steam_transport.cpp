#include "steam_transport.hpp"
#include "position_store.hpp"

#include <Windows.h>
#include <steam/steam_api.h>
#include <steam/isteamnetworkingsockets.h>
#include <steam/isteamnetworkingutils.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace abyss {
namespace {

/// Isolate this mod's lobbies from the base game and other mods.
constexpr AppId_t GameAppId = 1324340;
constexpr int VirtualPort = 146;
constexpr char LobbyKey[] = "abyss_multiplayer_protocol";
constexpr char LobbyVersion[] = "48"; // Adds authenticated, reliable player checkpoint details.
constexpr char LobbyNameKey[] = "abyss_server_name"; // Display metadata owned by the active host.
constexpr char LobbyHostKey[] = "abyss_multiplayer_host";
constexpr int KickedReason = k_ESteamNetConnectionEnd_App_Min + 10; // Disconnected by the current host.
constexpr int BannedReason = k_ESteamNetConnectionEnd_App_Min + 11; // Rejected by the host's persistent ban list.

/// Limit session fan-out and work per game update.
constexpr std::size_t MaxPayload = MaxSessionPayload;
static_assert(MaxHostLootPayload <= k_cbMaxSteamNetworkingSocketsMessageSizeSend);
static_assert(MaxPlayerCheckpointPacket <= k_cbMaxSteamNetworkingSocketsMessageSizeSend);
constexpr int ReceiveBatch = 16;
constexpr std::size_t MaxEvents = MaxGuests * ReceiveBatch + MaxPlayers; // All sockets plus one set of control events.
constexpr std::size_t CallbackCapacity = 128;
constexpr auto MembershipGrace = std::chrono::milliseconds(2500);
constexpr auto PersonaPollInterval = std::chrono::seconds(1);
constexpr auto PersonaRequestInterval = std::chrono::seconds(5);
using Clock = std::chrono::steady_clock;

/// A Steam operation stays pending until its call result arrives.
enum class Request { none, create, join };

/// Compact data copied from Steam before leaving the callback.
enum class SignalKind { created, joined, invite, socket, membership };
struct Signal {
    SignalKind kind{};
    PeerId id{};
    PeerId subject{};
    HSteamNetConnection connection{};
    HSteamListenSocket listener{};
    ESteamNetworkingConnectionState state{};
    int reason{};
    bool success{};
};

/// A socket waiting for lobby admission, connecting, or ready for gameplay.
enum class ConnectionPhase { awaiting_membership, connecting, ready };
struct Connection {
    PeerId peer{};
    ConnectionPhase phase{};
    Clock::time_point admission_deadline{};
};

/// Holds the immutable label shared with the HUD until Steam provides a new name.
struct PersonaLabel {
    std::shared_ptr<const std::wstring> name; // Empty while Steam loads account details.
    Clock::time_point next_poll{}; // Cached Steam answers can refresh on rename.
    Clock::time_point next_request{}; // Throttles unresolved requests to Steam.
};

/// Copies Steam's UTF-8 display text into a bounded single-line Windows string.
std::wstring decode_persona_name(const char* utf8) {
    constexpr auto limit = static_cast<std::size_t>(k_cchPersonaNameMax);
    const auto length = strnlen_s(utf8, limit + 1);
    if (!length || length > limit || std::string_view(utf8, length) == "[unknown]") {
        return {};
    }
    std::array<wchar_t, limit> buffer{};
    const int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, static_cast<int>(length),
                                          buffer.data(), static_cast<int>(buffer.size()));
    if (units <= 0) {
        return {};
    }
    std::replace_if(buffer.begin(), buffer.begin() + units, [](wchar_t ch) {
        return ch < L' ' || ch == L'\x7f' || ch == L'\u2028' || ch == L'\u2029';
    }, L' ');
    return std::wstring(buffer.data(), static_cast<std::size_t>(units));
}

} // namespace

/// Owns the Steam API attachment, connection table and queued events.
struct SteamTransport::Impl {
    /// Attaches an optional logger without requiring Steam during construction.
    explicit Impl(void (*logger)(const char*)) : log_(logger) {}

    /// Detaches callbacks, leaving a Steam API pipe opened by the game intact.
    ~Impl() {
        if (!sockets_) {
            return;
        }
        connection_changed_.Unregister();
        invite_.Unregister();
        membership_changed_.Unregister();
        create_result_.Cancel();
        join_result_.Cancel();
        close_session();
        if (owns_steam_) {
            SteamAPI_Shutdown();
        }
    }

    /// Writes a local diagnostic when the caller supplied a logger.
    void log(const char* text) const {
        if (log_) {
            log_(text);
        }
    }

    /// Initializes the SDK or borrows the existing app pipe.
    bool initialize() {
        if (sockets_) {
            return true;
        }
        const bool new_pipe = SteamAPI_GetHSteamPipe() == 0;
        if (new_pipe && !SteamAPI_Init()) {
            log("Steam initialization failed. Launch Made in Abyss through Steam.");
            return false;
        }
        /// Resolve all interfaces before registering callbacks.
        auto* utils = SteamUtils();
        auto* user = SteamUser();
        auto* sockets = SteamNetworkingSockets();
        auto* networking = SteamNetworkingUtils();
        auto* matchmaking = SteamMatchmaking();
        auto* friends = SteamFriends();
        if (!utils || utils->GetAppID() != GameAppId || !user || !user->BLoggedOn() ||
            !sockets || !networking || !matchmaking || !friends) {
            log("Made in Abyss Steam interfaces or online identity unavailable.");
            if (new_pipe) {
                SteamAPI_Shutdown();
            }
            return false;
        }
        owns_steam_ = new_pipe;
        local_id_ = user->GetSteamID().ConvertToUint64();
        bans_ = BanStore(ban_store_root(local_id_));
        reload_bans();
        sockets_ = sockets;
        matchmaking_ = matchmaking;
        friends_ = friends;
        connection_changed_.Register(this, &Impl::on_connection_changed);
        invite_.Register(this, &Impl::on_invite);
        membership_changed_.Register(this, &Impl::on_membership_changed);
        networking->InitRelayNetworkAccess();
        log("Steam transport ready for Made in Abyss (1324340).");
        return true;
    }

    /// Copies callback data while holding a lock independent of Steam API calls.
    void post(Signal signal) {
        std::lock_guard<std::mutex> lock(inbox_mutex_);
        /// Reserve one slot for the one lobby request allowed in flight.
        const bool result = signal.kind == SignalKind::created || signal.kind == SignalKind::joined;
        if (inbox_count_ < inbox_.size() - (result ? 0 : 1)) {
            inbox_[inbox_count_++] = signal;
        } else {
            inbox_overflow_ = true;
        }
    }

    /// Queues completed Steam lobby creation.
    void on_created(LobbyCreated_t* info, bool io_failure) {
        post({SignalKind::created, info ? info->m_ulSteamIDLobby : 0, 0, 0, 0, {},
              0, info && !io_failure && info->m_eResult == k_EResultOK});
    }

    /// Queues completed Steam lobby entry.
    void on_joined(LobbyEnter_t* info, bool io_failure) {
        post({SignalKind::joined, info ? info->m_ulSteamIDLobby : 0, 0, 0, 0, {},
              0, info && !io_failure && info->m_EChatRoomEnterResponse == k_EChatRoomEnterResponseSuccess});
    }

    /// Queues a lobby invite accepted through the overlay or Steam chat.
    void on_invite(GameLobbyJoinRequested_t* info) {
        post({SignalKind::invite, info->m_steamIDLobby.ConvertToUint64()});
    }

    /// Copies lobby departure data without changing shared transport state.
    void on_membership_changed(LobbyChatUpdate_t* info) {
        constexpr auto Departure = k_EChatMemberStateChangeLeft | k_EChatMemberStateChangeDisconnected |
                                   k_EChatMemberStateChangeKicked | k_EChatMemberStateChangeBanned;
        if ((info->m_rgfChatMemberStateChange & Departure) != 0) {
            post({SignalKind::membership, info->m_ulSteamIDLobby, info->m_ulSteamIDUserChanged});
        }
    }

    /// Copies a socket state transition and its authenticated identity.
    void on_connection_changed(SteamNetConnectionStatusChangedCallback_t* info) {
        const auto& connection = info->m_info;
        post({SignalKind::socket, connection.m_identityRemote.GetSteamID64(), 0, info->m_hConn,
              connection.m_hListenSocket, connection.m_eState, connection.m_eEndReason});
    }

    /// Creates an invite-only Steam lobby and a Steam P2P listen socket.
    bool host_or_invite(bool show_invites, std::string_view name) {
        if (!initialize()) {
            return false;
        }
        if (role_ == TransportRole::host) {
            return !show_invites || show_invite_dialog();
        }
        if (role_ != TransportRole::idle || request_ != Request::none) {
            log("Leave the current Steam lobby before hosting.");
            return false;
        }
        if (!reload_bans()) return false;
        listener_ = sockets_->CreateListenSocketP2P(VirtualPort, 0, nullptr);
        if (listener_ == k_HSteamListenSocket_Invalid) {
            log("Could not open the Steam P2P listener.");
            return false;
        }
        const auto call = matchmaking_->CreateLobby(k_ELobbyTypePrivate, static_cast<int>(MaxPlayers));
        if (call == k_uAPICallInvalid) {
            log("Could not request a private Steam lobby.");
            close_session();
            return false;
        }
        invite_on_create_ = show_invites;
        name_on_create_ = name;
        request_ = Request::create;
        create_result_.Set(call, this, &Impl::on_created);
        return true;
    }

    /// Uses Steam's existing overlay for friend selection.
    bool show_invite_dialog() {
        if (SteamUtils()->IsOverlayEnabled()) {
            friends_->ActivateGameOverlayInviteDialog(lobby_);
            return true;
        }
        log("Steam Overlay is unavailable. Invite players from your Steam friends list.");
        return false;
    }

    /// Commits a newly created room, then publishes its immutable host identity.
    void finish_create(const Signal& signal) {
        request_ = Request::none;
        if (!signal.success || cancelled_) {
            if (signal.success) {
                matchmaking_->LeaveLobby(CSteamID(signal.id));
            }
            if (!cancelled_) {
                log("Steam did not create the lobby.");
            }
            cancelled_ = false;
            close_session();
            return;
        }
        lobby_ = CSteamID(signal.id);
        const auto host = std::to_string(local_id_);
        if (!matchmaking_->SetLobbyData(lobby_, LobbyHostKey, host.c_str()) ||
            !matchmaking_->SetLobbyData(lobby_, LobbyKey, LobbyVersion)) {
            log("Steam could not set the lobby's mod protocol.");
            close_session();
            return;
        }
        role_ = TransportRole::host;
        matchmaking_->SetLobbyData(lobby_, LobbyNameKey, name_on_create_.empty() ? "Abyss Multiplayer" : name_on_create_.c_str());
        if (invite_on_create_) show_invite_dialog();
    }

    /// Reads Steam's current lobby roster without inferring membership from motion packets.
    std::vector<PeerId> lobby_members() const {
        std::vector<PeerId> members;
        if (!matchmaking_ || !lobby_.IsValid() || role_ == TransportRole::idle) return members;
        const auto count = std::min(matchmaking_->GetNumLobbyMembers(lobby_), static_cast<int>(MaxPlayers));
        for (int index = 0; index < count; ++index) {
            const auto id = matchmaking_->GetLobbyMemberByIndex(lobby_, index).ConvertToUint64();
            if (id && (role_ != TransportRole::host || moderation_reason(id) == 0)) members.push_back(id);
        }
        return members;
    }

    /// Uses Steam's native member count, since socket closure and lobby departure are asynchronous.
    bool lobby_full() const {
        return matchmaking_ && lobby_.IsValid() &&
               matchmaking_->GetNumLobbyMembers(lobby_) >= static_cast<int>(MaxPlayers);
    }

    /// Returns a bounded label set by the lobby owner.
    std::string lobby_name() const {
        if (!matchmaking_ || !lobby_.IsValid() || role_ == TransportRole::idle) return {};
        const auto* name = matchmaking_->GetLobbyData(lobby_, LobbyNameKey);
        return name && std::strlen(name) <= 128 ? name : "";
    }

    /// Starts joining only while idle so a late invite cannot disrupt a game.
    void join_lobby(PeerId id) {
        if (role_ != TransportRole::idle || request_ != Request::none) {
            log("Invite ignored while a Steam lobby is active or being joined.");
            return;
        }
        if (!CSteamID(id).IsLobby()) {
            return;
        }
        const auto call = matchmaking_->JoinLobby(CSteamID(id));
        if (call == k_uAPICallInvalid) {
            log("Could not request entry to the Steam lobby.");
            return;
        }
        request_ = Request::join;
        join_result_.Set(call, this, &Impl::on_joined);
    }

    /// Checks both the mod marker and unchanged host before dialing Steam.
    void finish_join(const Signal& signal) {
        request_ = Request::none;
        if (!signal.success || cancelled_) {
            if (signal.success) {
                matchmaking_->LeaveLobby(CSteamID(signal.id));
            }
            if (!cancelled_) {
                log("Steam did not let this player join the lobby.");
            }
            cancelled_ = false;
            return;
        }
        lobby_ = CSteamID(signal.id);
        const char* marker = matchmaking_->GetLobbyData(lobby_, LobbyKey);
        if (!marker || std::strcmp(marker, LobbyVersion) != 0) {
            log("The Steam lobby is not a compatible Abyss Multiplayer lobby.");
            close_session();
            return;
        }
        const char* host_value = matchmaking_->GetLobbyData(lobby_, LobbyHostKey);
        PeerId host{};
        if (!host_value) {
            log("The Steam lobby did not provide a host identity.");
            close_session();
            return;
        }
        const auto* end = host_value + std::strlen(host_value);
        const auto parsed = std::from_chars(host_value, end, host);
        if (parsed.ec != std::errc{} || parsed.ptr != end || host == local_id_ ||
            !CSteamID(host).BIndividualAccount() || !CSteamID(host).IsValid() ||
            matchmaking_->GetLobbyOwner(lobby_).ConvertToUint64() != host) {
            log("Steam could not verify the lobby's original host.");
            close_session();
            return;
        }
        SteamNetworkingIdentity identity{};
        identity.SetSteamID(CSteamID(host));
        const auto handle = sockets_->ConnectP2P(identity, VirtualPort, 0, nullptr);
        if (handle == k_HSteamNetConnection_Invalid) {
            log("Could not connect to the Steam lobby host.");
            close_session();
            return;
        }
        role_ = TransportRole::guest;
        connections_.emplace(handle, Connection{host, ConnectionPhase::connecting});
    }

    /// Finds the socket bound to an authenticated identity.
    auto find_peer(PeerId peer) {
        return std::find_if(connections_.begin(), connections_.end(),
                            [peer](const auto& entry) { return entry.second.peer == peer; });
    }

    /// Checks whether the remote identity completed the Steam socket handshake.
    bool peer_connected(PeerId peer) const {
        return std::any_of(connections_.begin(), connections_.end(), [peer](const auto& entry) {
            return entry.second.peer == peer && entry.second.phase == ConnectionPhase::ready;
        });
    }

    /// Reloads before opening a new lobby so a stored ban survives disconnects and restarts.
    bool reload_bans() {
        auto records = bans_.load();
        if (!records) {
            log("Could not read this Steam host's moderation list.");
            return false;
        }
        banned_ = std::move(*records);
        return true;
    }

    /// Uses the connection's Steam-supplied account rather than any gameplay payload or display name.
    int moderation_reason(PeerId peer) const {
        if (banned_.find(peer) != banned_.end()) return BannedReason;
        return kicked_.find(peer) != kicked_.end() ? KickedReason : 0;
    }

    /// Removes this guest until they have left the lobby, allowing a later reinvite.
    bool kick(PeerId peer) {
        if (role_ != TransportRole::host || !peer || peer == local_id_) return false;
        const auto connection = find_peer(peer);
        if (connection == connections_.end() || connection->second.phase != ConnectionPhase::ready) return false;
        kicked_.insert(peer);
        close_peer(connection, KickedReason, "Removed by the host.");
        return true;
    }

    /// Writes the ban first so a storage error leaves the connected guest alone.
    bool ban(PeerId peer) {
        if (role_ != TransportRole::host || !peer || peer == local_id_) return false;
        const auto connection = find_peer(peer);
        if (connection == connections_.end() || connection->second.phase != ConnectionPhase::ready) return false;
        const auto persona = display_name(peer);
        auto [entry, inserted] = banned_.try_emplace(peer, persona ? *persona : std::wstring{});
        if (!inserted) return false;
        if (!bans_.add(peer, entry->second)) {
            banned_.erase(entry);
            return false;
        }
        close_peer(connection, BannedReason, "Banned by the host.");
        return true;
    }

    /// Updates only this host account's existing record.
    bool unban(PeerId peer) {
        if (role_ == TransportRole::guest || !peer || peer == local_id_) return false;
        const auto entry = banned_.find(peer);
        if (entry == banned_.end() || !bans_.remove(peer)) return false;
        banned_.erase(entry);
        return true;
    }

    /// Reports the last known Steam persona even when the account is offline.
    std::vector<BannedPlayer> banned_players() const {
        std::vector<BannedPlayer> players;
        if (role_ == TransportRole::guest) return players;
        players.reserve(banned_.size());
        for (const auto& [peer, saved] : banned_) {
            players.push_back({peer, saved.empty() ? std::to_wstring(peer) : saved});
        }
        return players;
    }

    /// Resolves members through the lobby, including guests without a direct socket here.
    bool lobby_has_member(CSteamID account, int member_count) const {
        for (int index = 0; index < member_count; ++index) {
            if (matchmaking_->GetLobbyMemberByIndex(lobby_, index) == account) {
                return true;
            }
        }
        return false;
    }

    /// Uses the local Steam cache and asynchronously requests a name only when needed.
    std::shared_ptr<const std::wstring> display_name(PeerId peer) {
        const CSteamID account(peer);
        if (!friends_ || !lobby_.IsValid() || role_ == TransportRole::idle ||
            peer == local_id_ || !account.IsValid() || !account.BIndividualAccount()) {
            return {};
        }
        const auto now = Clock::now();
        const auto cached = personas_.find(peer);
        if (cached != personas_.end() && now < cached->second.next_poll) {
            return cached->second.name;
        }
        if (!lobby_has_member(account, matchmaking_->GetNumLobbyMembers(lobby_))) {
            personas_.erase(peer);
            return {};
        }
        if (cached == personas_.end() && personas_.size() >= MaxGuests) {
            return {};
        }
        auto& label = personas_[peer];
        label.next_poll = now + PersonaPollInterval;
        auto name = decode_persona_name(friends_->GetFriendPersonaName(account));
        if (name.empty() && now >= label.next_request) {
            label.next_request = now + PersonaRequestInterval;
            if (!friends_->RequestUserInformation(account, true)) {
                name = decode_persona_name(friends_->GetFriendPersonaName(account));
            }
        }
        if (!name.empty() && (!label.name || *label.name != name)) {
            label.name = std::make_shared<const std::wstring>(std::move(name));
        }
        return label.name;
    }

    /// Accepts only sockets on this listener and keeps future admission bounded.
    void incoming(const Signal& signal) {
        if (signal.id == 0 || signal.id == local_id_ ||
            !CSteamID(signal.id).BIndividualAccount() || !CSteamID(signal.id).IsValid() ||
            connections_.size() >= MaxGuests || find_peer(signal.id) != connections_.end()) {
            sockets_->CloseConnection(signal.connection, 0, nullptr, false);
            return;
        }
        if (const auto reason = moderation_reason(signal.id)) {
            sockets_->CloseConnection(signal.connection, reason, "Connection refused by the host.", false);
            return;
        }
        connections_.emplace(signal.connection, Connection{signal.id, ConnectionPhase::awaiting_membership,
                                                           Clock::now() + MembershipGrace});
    }

    /// Handles only connection callbacks belonging to this mod.
    void socket_event(const Signal& signal) {
        auto connection = connections_.find(signal.connection);
        if (connection == connections_.end()) {
            if (role_ == TransportRole::host && signal.listener == listener_ &&
                signal.state == k_ESteamNetworkingConnectionState_Connecting) {
                incoming(signal);
            }
            return;
        }
        const auto phase = connection->second.phase;
        if (signal.state == k_ESteamNetworkingConnectionState_Connected &&
            phase == ConnectionPhase::connecting) {
            connection->second.phase = ConnectionPhase::ready;
            events_.push_back({TransportEventKind::peer_joined, connection->second.peer, {}});
            log_connection(signal.connection);
        } else if (signal.state == k_ESteamNetworkingConnectionState_ClosedByPeer ||
                   signal.state == k_ESteamNetworkingConnectionState_ProblemDetectedLocally) {
            char message[96]{};
            std::snprintf(message, sizeof(message), "Steam peer connection ended (reason %d).", signal.reason);
            log(message);
            disconnect(connection->second.peer);
        }
    }

    /// Logs the relay point of presence when Steam reports an active one.
    void log_connection(HSteamNetConnection handle) {
        SteamNetConnectionInfo_t info{};
        if (!sockets_->GetConnectionInfo(handle, &info) || !info.m_idPOPRelay) {
            log("Steam peer connection established.");
            return;
        }
        char pop[5]{};
        char message[88]{};
        GetSteamNetworkingLocationPOPStringFromID(info.m_idPOPRelay, pop);
        std::snprintf(message, sizeof(message), "Steam peer connection established via relay %s.", pop);
        log(message);
    }

    /// Ends a socket when its user leaves the private lobby.
    void lobby_departure(const Signal& signal) {
        if (lobby_.ConvertToUint64() == signal.id) {
            if (signal.subject == local_id_) {
                close_session();
            } else {
                kicked_.erase(signal.subject);
                personas_.erase(signal.subject);
                disconnect(signal.subject);
            }
        }
    }

    /// Waits briefly for Steam membership to catch up to an arriving socket.
    void admit_members() {
        if (role_ != TransportRole::host) {
            return;
        }
        const int member_count = matchmaking_->GetNumLobbyMembers(lobby_);
        for (auto entry = connections_.begin(); entry != connections_.end();) {
            const auto current = entry++;
            auto& connection = current->second;
            if (connection.phase != ConnectionPhase::awaiting_membership) {
                continue;
            }
            const bool authorized = lobby_has_member(CSteamID(connection.peer), member_count);
            if (authorized && sockets_->AcceptConnection(current->first) == k_EResultOK) {
                connection.phase = ConnectionPhase::connecting;
            } else if (authorized || Clock::now() >= connection.admission_deadline) {
                close_peer(current);
            }
        }
    }

    /// Wraps a received message in an event and releases Steam's buffer.
    void receive() {
        for (const auto& entry : connections_) {
            if (entry.second.phase != ConnectionPhase::ready || events_.size() >= MaxEvents) {
                continue;
            }
            std::array<SteamNetworkingMessage_t*, ReceiveBatch> messages{};
            const int room = static_cast<int>(std::min(messages.size(), MaxEvents - events_.size()));
            const int count = sockets_->ReceiveMessagesOnConnection(entry.first, messages.data(), room);
            for (int i = 0; i < count; ++i) {
                auto* message = messages[i];
                const auto size = message->GetSize();
                const auto* bytes = static_cast<const std::uint8_t*>(message->GetData());
                if (bytes && size > 0) {
                    const bool reliable = (message->m_nFlags & k_nSteamNetworkingSend_Reliable) != 0;
                    /// A guest's only ready connection is the verified Steam lobby host.
                    const bool host_loot = role_ == TransportRole::guest && reliable && bytes[0] == LootRosterOpcode;
                    const bool checkpoint = reliable && large_player_checkpoint_packet(bytes[0], role_ == TransportRole::guest);
                    if (static_cast<std::size_t>(size) <= (host_loot ? MaxHostLootPayload :
                                                         checkpoint ? MaxPlayerCheckpointPacket : MaxPayload)) {
                        events_.push_back({TransportEventKind::message, entry.second.peer,
                                           {bytes, bytes + size}, reliable});
                    }
                }
                message->Release();
            }
        }
    }

    /// Services Steam and serializes every game-facing transport event.
    void tick() {
        if (!sockets_) {
            return;
        }
        SteamAPI_RunCallbacks();
        std::array<Signal, CallbackCapacity> signals{};
        std::size_t count{};
        bool overflow{};
        {
            std::lock_guard<std::mutex> lock(inbox_mutex_);
            count = std::exchange(inbox_count_, 0);
            overflow = std::exchange(inbox_overflow_, false);
            std::copy_n(inbox_.begin(), count, signals.begin());
        }
        if (overflow) {
            log("Steam callback backlog exceeded the session limit.");
            leave();
        }
        for (std::size_t i = 0; i < count; ++i) {
            const auto& signal = signals[i];
            switch (signal.kind) {
            case SignalKind::created:
                finish_create(signal);
                break;
            case SignalKind::joined:
                finish_join(signal);
                break;
            case SignalKind::invite:
                if (!overflow) {
                    join_lobby(signal.id);
                }
                break;
            case SignalKind::socket:
                socket_event(signal);
                break;
            case SignalKind::membership:
                lobby_departure(signal);
                break;
            }
        }
        admit_members();
        receive();
    }

    /// Closes one socket and reports departure only if it had established.
    void close_peer(std::map<HSteamNetConnection, Connection>::iterator entry, int reason = 0,
                    const char* detail = nullptr) {
        sockets_->CloseConnection(entry->first, reason, detail, false);
        personas_.erase(entry->second.peer);
        if (entry->second.phase == ConnectionPhase::ready) {
            const auto peer = entry->second.peer;
            /// Remove buffered messages from the departing connection.
            events_.erase(std::remove_if(events_.begin(), events_.end(), [peer](const auto& event) {
                return event.peer == peer && event.kind == TransportEventKind::message;
            }), events_.end());
            events_.push_back({TransportEventKind::peer_left, peer, {}});
        }
        connections_.erase(entry);
    }

    /// A guest session always ends when its host connection ends.
    void disconnect(PeerId peer) {
        const auto connection = find_peer(peer);
        if (connection == connections_.end()) {
            return;
        }
        if (role_ == TransportRole::guest) {
            close_session();
        } else {
            close_peer(connection);
        }
    }

    /// Drops all session state while retaining Steam API initialization.
    void close_session() {
        for (const auto& entry : connections_) {
            sockets_->CloseConnection(entry.first, 0, nullptr, false);
        }
        connections_.clear();
        kicked_.clear();
        personas_.clear();
        if (listener_ != k_HSteamListenSocket_Invalid) {
            sockets_->CloseListenSocket(listener_);
            listener_ = k_HSteamListenSocket_Invalid;
        }
        if (lobby_.IsValid()) {
            matchmaking_->LeaveLobby(lobby_);
            lobby_ = CSteamID{};
        }
        if (std::exchange(role_, TransportRole::idle) != TransportRole::idle) {
            events_.clear();
            events_.push_back({TransportEventKind::session_ended, 0, {}});
        }
    }

    /// Marks asynchronous joins or creates for cleanup on eventual completion.
    void leave() {
        cancelled_ = request_ != Request::none;
        close_session();
    }

    /// Uses unreliable no-delay delivery for motion and reliable delivery for RPCs.
    bool send(PeerId peer, const std::uint8_t* data, std::size_t size, bool reliable) {
        if (!data || !size) {
            return false;
        }
        const bool host_loot = role_ == TransportRole::host && reliable && data[0] == LootRosterOpcode;
        const bool checkpoint = reliable && large_player_checkpoint_packet(data[0], role_ == TransportRole::host);
        if (size > (host_loot ? MaxHostLootPayload : checkpoint ? MaxPlayerCheckpointPacket : MaxPayload)) {
            return false;
        }
        const auto entry = find_peer(peer);
        if (entry == connections_.end() || entry->second.phase != ConnectionPhase::ready) {
            return false;
        }
        const int flags = reliable ? k_nSteamNetworkingSend_ReliableNoNagle
                                   : k_nSteamNetworkingSend_UnreliableNoDelay;
        return sockets_->SendMessageToConnection(entry->first, data, static_cast<uint32>(size),
                                                flags, nullptr) == k_EResultOK;
    }

    /// Writer and Steam interfaces belong to the caller's transport thread.
    void (*log_)(const char*){};
    ISteamNetworkingSockets* sockets_{};
    ISteamMatchmaking* matchmaking_{};
    ISteamFriends* friends_{};
    PeerId local_id_{};
    bool owns_steam_{};

    /// Lobby state and authenticated peers, excluding the local user.
    CSteamID lobby_;
    HSteamListenSocket listener_{};
    TransportRole role_{TransportRole::idle};
    Request request_{Request::none};
    bool cancelled_{};
    bool invite_on_create_{}; // New Server can create an empty private lobby without opening the overlay.
    std::string name_on_create_; // Name retained across Steam's asynchronous creation callback.
    std::map<HSteamNetConnection, Connection> connections_;
    std::map<PeerId, PersonaLabel> personas_; // Display text for connected lobby peers.
    BanStore bans_; // Local storage shared across this host's lobbies.
    std::map<PeerId, std::wstring> banned_; // Applied before new Steam connections are admitted.
    std::set<PeerId> kicked_; // Transient removals until the accounts leave this lobby.
    std::deque<TransportEvent> events_;

    /// Callback inbox may be written by Steam on another game thread.
    std::mutex inbox_mutex_;
    std::array<Signal, CallbackCapacity> inbox_{};
    std::size_t inbox_count_{};
    bool inbox_overflow_{};
    CCallResult<Impl, LobbyCreated_t> create_result_;
    CCallResult<Impl, LobbyEnter_t> join_result_;
    CCallbackManual<Impl, SteamNetConnectionStatusChangedCallback_t> connection_changed_;
    CCallbackManual<Impl, GameLobbyJoinRequested_t> invite_;
    CCallbackManual<Impl, LobbyChatUpdate_t> membership_changed_;
};

SteamTransport::SteamTransport(void (*log)(const char*)) : impl_(std::make_unique<Impl>(log)) {}
SteamTransport::~SteamTransport() = default;
bool SteamTransport::initialize() { return impl_->initialize(); }
void SteamTransport::tick() { impl_->tick(); }
bool SteamTransport::host_or_invite(bool show_invites, std::string_view name) {
    return impl_->host_or_invite(show_invites, name);
}

std::vector<PeerId> SteamTransport::lobby_members() const { return impl_->lobby_members(); }
bool SteamTransport::lobby_full() const { return impl_->lobby_full(); }
bool SteamTransport::lobby_pending() const { return impl_->request_ != Request::none; }

std::string SteamTransport::lobby_name() const { return impl_->lobby_name(); }
void SteamTransport::leave() { impl_->leave(); }
void SteamTransport::disconnect(PeerId peer) { impl_->disconnect(peer); }
bool SteamTransport::peer_connected(PeerId peer) const { return impl_->peer_connected(peer); }
bool SteamTransport::kick(PeerId peer) { return impl_->kick(peer); }
bool SteamTransport::ban(PeerId peer) { return impl_->ban(peer); }
bool SteamTransport::unban(PeerId peer) { return impl_->unban(peer); }
std::vector<BannedPlayer> SteamTransport::banned_players() const { return impl_->banned_players(); }
TransportRole SteamTransport::role() const { return impl_->role_; }
PeerId SteamTransport::local_id() const { return impl_->local_id_; }

std::shared_ptr<const std::wstring> SteamTransport::display_name(PeerId peer) {
    return impl_->display_name(peer);
}

bool SteamTransport::send(PeerId peer, const std::uint8_t* bytes, std::size_t length, bool reliable) {
    return impl_->send(peer, bytes, length, reliable);
}

bool SteamTransport::next_event(TransportEvent& event) {
    if (impl_->events_.empty()) {
        return false;
    }
    event = std::move(impl_->events_.front());
    impl_->events_.pop_front();
    return true;
}

} // namespace abyss
