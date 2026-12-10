namespace {

enum class ModChannelFrame : std::uint8_t { hello = 1, welcome, intent, snapshot, closed };
constexpr std::uint8_t ModChannelWireVersion = 2;
constexpr std::uint64_t ModChannelHelloInterval = 1500;
constexpr std::uint64_t ModChannelLease = 6000;
constexpr std::uint64_t ModChannelPoseAge = 500;
// All add-ons share one ceiling well below the game's reliable outbox capacity.
constexpr std::size_t ModChannelOutboxLimit = MaxModChannelInbox;
constexpr std::size_t ModChannelKeyOffset = 3 + 4 * sizeof(std::uint32_t);
constexpr std::size_t ModChannelHeaderSize = ModChannelKeyOffset + sizeof(std::uint16_t) + 1;
static_assert(ModChannelHeaderSize + MaxModChannelName + MaxModChannelPayload <= MaxPacket);
static_assert(ModChannelOutboxLimit < GuestOutboxLimit && ModChannelOutboxLimit < HostOutboxLimit);

/// Identifies both the Steam appearance and the registration on each side.
struct ModChannelRoute {
    std::uint32_t viewer_epoch{};
    std::uint32_t host_appearance{};
    std::uint32_t guest_generation{};
    std::uint32_t host_generation{};
};

/// Builds a small reliable frame on the existing Steam session.
std::vector<std::uint8_t> mod_channel_packet(ModChannelFrame kind, const ModChannelKey& key,
                                            ModChannelRoute route, std::string_view payload = {}) {
    auto bytes = packet(Kind::mod_channel);
    bytes.reserve(ModChannelHeaderSize + key.name.size() + payload.size());
    append(bytes, ModChannelWireVersion);
    append(bytes, static_cast<std::uint8_t>(kind));
    append(bytes, route.viewer_epoch);
    append(bytes, route.host_appearance);
    append(bytes, route.guest_generation);
    append(bytes, route.host_generation);
    append(bytes, key.version);
    append_text(bytes, key.name);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    return bytes;
}

/// Adds a lifecycle event even if unread data is already at capacity.
void append_mod_channel_lifecycle(std::vector<ModChannelEvent>& events, ModChannelEvent event) {
    if (events.size() == MaxModChannelInbox) {
        const auto data = std::find_if(events.begin(), events.end(), [](const auto& pending) {
            return pending.kind == ModChannelEventKind::intent || pending.kind == ModChannelEventKind::snapshot;
        });
        events.erase(data != events.end() ? data : events.begin());
    }
    events.push_back(std::move(event));
}

} // namespace

bool Session::mod_channel_eligible() const {
    return role_ != SessionRole::idle && local_.map && local_.campaign != Campaign::unknown &&
           latest_local_pose_ && !overflowed_;
}

bool Session::mod_channel_eligible_guest(const Guest& guest) const {
    return guest.appearance && guest.presence.map == local_.map && guest.presence.level == local_.level &&
           guest.presence.campaign == local_.campaign;
}

ModChannelStatus Session::mod_channel_status(const ModChannelKey& key) const {
    const auto found = mod_channels_.find(key);
    if (found == mod_channels_.end()) return {};
    const auto& channel = found->second;
    const auto host = channel.peers.find(host_peer_);
    const bool negotiated = host != channel.peers.end() && now_ms_ < host->second.expires_at;
    return {role_, local_id_, role_ == SessionRole::host ? local_id_ : host_peer_, local_.epoch,
            role_ == SessionRole::host ? local_appearance_ : channel.observed_host,
            mod_channel_eligible() && (role_ == SessionRole::host || negotiated),
            role_ == SessionRole::host ? channel.generation : negotiated ? host->second.generation : 0};
}

void Session::remove_mod_channel_packets(const ModChannelKey& key, PeerId peer) {
    outbox_.erase(std::remove_if(outbox_.begin(), outbox_.end(), [&](const Pending& pending) {
        const auto& bytes = pending.packet.bytes;
        if ((peer && pending.packet.peer != peer) || bytes.size() < ModChannelHeaderSize ||
            bytes.front() != static_cast<std::uint8_t>(Kind::mod_channel)) return false;
        // Outgoing frames already use the validated wire layout above.
        Reader header(bytes.data() + ModChannelKeyOffset, bytes.size() - ModChannelKeyOffset);
        std::uint16_t version{};
        std::uint8_t length{};
        return header.read(version) && version == key.version && header.read(length) &&
               length == key.name.size() && header.remaining() >= length &&
               std::string_view(reinterpret_cast<const char*>(header.current()), length) == key.name;
    }), outbox_.end());
}

void Session::leave_mod_channel(const ModChannelKey& key, ModChannel& channel, PeerId peer) {
    const auto found = channel.peers.find(peer);
    if (found == channel.peers.end()) return;
    const auto appearance = found->second.appearance;
    channel.peers.erase(found);
    remove_mod_channel_packets(key, peer);
    channel.events.erase(std::remove_if(channel.events.begin(), channel.events.end(),
        [peer](const auto& event) { return event.peer == peer; }), channel.events.end());
    append_mod_channel_lifecycle(channel.events, {ModChannelEventKind::left, peer, appearance, {}, {}});
}

void Session::clear_mod_channel_scope() {
    outbox_.erase(std::remove_if(outbox_.begin(), outbox_.end(), [](const Pending& pending) {
        return pending.packet.bytes.front() == static_cast<std::uint8_t>(Kind::mod_channel);
    }), outbox_.end());
    for (auto& [key, channel] : mod_channels_) {
        channel.events.clear();
        for (const auto& [peer, remote] : channel.peers)
            channel.events.push_back({ModChannelEventKind::left, peer, remote.appearance, {}, {}});
        channel.peers.clear();
        channel.generation = advance(mod_channel_generation_);
        channel.observed_host = 0;
        channel.retry_at = 0;
    }
}

void Session::close_mod_channel(const ModChannelKey& key) {
    const auto found = mod_channels_.find(key);
    if (found == mod_channels_.end()) return;
    remove_mod_channel_packets(key);
    const auto& channel = found->second;
    for (const auto& [peer, remote] : channel.peers) {
        if (outbox_.size() >= ModChannelOutboxLimit) break;
        const auto guest = guests_.find(peer);
        if (role_ == SessionRole::host && guest != guests_.end() && guest->second.appearance == remote.appearance) {
            enqueue(peer, true, mod_channel_packet(ModChannelFrame::closed, key,
                {guest->second.presence.epoch, local_appearance_, remote.generation, channel.generation}));
        } else if (role_ == SessionRole::guest && peer == host_peer_) {
            enqueue(peer, true, mod_channel_packet(ModChannelFrame::closed, key,
                {local_.epoch, remote.appearance, channel.generation, remote.generation}));
        }
    }
    mod_channels_.erase(found);
}

void Session::set_mod_channels(const std::set<ModChannelKey>& channels) {
    for (auto current = mod_channels_.begin(); current != mod_channels_.end();) {
        const auto active = current++;
        if (channels.find(active->first) == channels.end()) close_mod_channel(active->first);
    }
    for (const auto& key : channels) {
        if (mod_channels_.size() >= MaxModChannels) break;
        if (!valid_mod_channel_key(key)) continue;
        const auto [channel, inserted] = mod_channels_.try_emplace(key);
        if (inserted) channel->second.generation = advance(mod_channel_generation_);
    }
    if (mod_channels_.empty()) return;
    if (!mod_channel_eligible()) {
        if (std::any_of(mod_channels_.begin(), mod_channels_.end(), [](const auto& entry) {
            return entry.second.observed_host || !entry.second.peers.empty();
        })) clear_mod_channel_scope();
        return;
    }
    if (role_ == SessionRole::host) {
        for (auto& [key, channel] : mod_channels_) {
            for (auto current = channel.peers.begin(); current != channel.peers.end();) {
                const auto ready = current++;
                const auto guest = guests_.find(ready->first);
                if (guest == guests_.end() || !mod_channel_eligible_guest(guest->second) ||
                    guest->second.appearance != ready->second.appearance || now_ms_ >= ready->second.expires_at)
                    leave_mod_channel(key, channel, ready->first);
            }
        }
        return;
    }
    const auto host = replicas_.find(host_peer_);
    const auto appearance = host != replicas_.end() && host->second.map == local_.map ? host->second.epoch : 0;
    for (auto& [key, channel] : mod_channels_) {
        const auto ready = channel.peers.find(host_peer_);
        if (appearance != channel.observed_host || (ready != channel.peers.end() && now_ms_ >= ready->second.expires_at)) {
            leave_mod_channel(key, channel, host_peer_);
            remove_mod_channel_packets(key, host_peer_);
            channel.generation = advance(mod_channel_generation_);
            channel.observed_host = appearance;
            channel.retry_at = 0;
        }
        if (admitted_ && appearance && now_ms_ >= channel.retry_at && outbox_.size() < ModChannelOutboxLimit) {
            enqueue(host_peer_, true, mod_channel_packet(ModChannelFrame::hello, key,
                {local_.epoch, appearance, channel.generation, 0}));
            channel.retry_at = now_ms_ + ModChannelHelloInterval;
        }
    }
}

ModChannelSendResult Session::send_mod_channel(const ModChannelKey& key, PeerId peer, std::uint32_t appearance,
                                               ModChannelEventKind kind, std::string_view payload) {
    if (!mod_channel_eligible() || !appearance || !valid_mod_channel_payload(payload)) return ModChannelSendResult::discard;
    const auto found = mod_channels_.find(key);
    if (found == mod_channels_.end()) return ModChannelSendResult::discard;
    const auto& channel = found->second;
    const auto remote = channel.peers.find(peer);
    if (remote == channel.peers.end() || remote->second.appearance != appearance || now_ms_ >= remote->second.expires_at)
        return ModChannelSendResult::discard;
    if (role_ == SessionRole::guest && kind == ModChannelEventKind::intent && peer == host_peer_) {
        if (outbox_.size() + 2 > ModChannelOutboxLimit) return ModChannelSendResult::retry;
        // Publish a fresh stock pose ahead of the intent, even while stationary.
        send_local_pose(*latest_local_pose_, true);
        last_motion_ms_ = now_ms_;
        pending_settlement_ = has_velocity(*latest_local_pose_);
        enqueue(peer, true, mod_channel_packet(ModChannelFrame::intent, key,
            {local_.epoch, appearance, channel.generation, remote->second.generation}, payload));
        return ModChannelSendResult::queued;
    }
    const auto guest = guests_.find(peer);
    if (role_ == SessionRole::host && kind == ModChannelEventKind::snapshot && guest != guests_.end() &&
        guest->second.appearance == appearance && mod_channel_eligible_guest(guest->second)) {
        if (outbox_.size() >= ModChannelOutboxLimit) return ModChannelSendResult::retry;
        enqueue(peer, true, mod_channel_packet(ModChannelFrame::snapshot, key,
            {guest->second.presence.epoch, local_appearance_, remote->second.generation, channel.generation}, payload));
        return ModChannelSendResult::queued;
    }
    return ModChannelSendResult::discard;
}

void Session::receive_mod_channel(PeerId peer, const std::uint8_t* bytes, std::size_t size, bool reliable) {
    if (!reliable || mod_channels_.empty() || !mod_channel_eligible() || size < ModChannelHeaderSize ||
        size > ModChannelHeaderSize + MaxModChannelName + MaxModChannelPayload || bytes[1] != ModChannelWireVersion) return;
    const auto kind = static_cast<ModChannelFrame>(bytes[2]);
    Reader reader(bytes + 3, size - 3);
    ModChannelRoute route;
    ModChannelKey key;
    if (!reader.read(route.viewer_epoch) || !route.viewer_epoch ||
        !reader.read(route.host_appearance) || !route.host_appearance ||
        !reader.read(route.guest_generation) || !route.guest_generation ||
        !reader.read(route.host_generation) || !reader.read(key.version) ||
        !reader.text(key.name, MaxModChannelName)) return;
    const auto found = mod_channels_.find(key);
    if (found == mod_channels_.end()) return;
    auto& channel = found->second;
    const std::string_view payload(reinterpret_cast<const char*>(reader.current()), reader.remaining());
    const auto remote = channel.peers.find(peer);
    if (role_ == SessionRole::host) {
        const auto guest = guests_.find(peer);
        if (guest == guests_.end() || !mod_channel_eligible_guest(guest->second) ||
            route.host_appearance != local_appearance_ || route.viewer_epoch != guest->second.presence.epoch) return;
        const auto appearance = guest->second.appearance;
        const bool same_appearance = remote != channel.peers.end() && remote->second.appearance == appearance;
        const bool ready = same_appearance && remote->second.generation == route.guest_generation &&
                           now_ms_ < remote->second.expires_at;
        if (kind == ModChannelFrame::hello && payload.empty() && !route.host_generation &&
            outbox_.size() < ModChannelOutboxLimit) {
            if (same_appearance && remote->second.generation != route.guest_generation &&
                !newer_epoch(route.guest_generation, remote->second.generation)) return;
            if (!ready) {
                leave_mod_channel(key, channel, peer);
                append_mod_channel_lifecycle(channel.events, {ModChannelEventKind::ready, peer, appearance,
                                                              guest->second.presence.pose, {}});
            }
            channel.peers.insert_or_assign(peer, ModChannelPeer{appearance, route.guest_generation, now_ms_ + ModChannelLease});
            route.host_generation = channel.generation;
            enqueue(peer, true, mod_channel_packet(ModChannelFrame::welcome, key, route));
        } else if (ready && route.host_generation == channel.generation) {
            if (kind == ModChannelFrame::closed && payload.empty()) {
                leave_mod_channel(key, channel, peer);
            } else if (kind == ModChannelFrame::intent && now_ms_ - guest->second.pose_at <= ModChannelPoseAge &&
                       channel.events.size() < MaxModChannelInbox && valid_mod_channel_payload(payload)) {
                channel.events.push_back({ModChannelEventKind::intent, peer, appearance, guest->second.presence.pose,
                                          std::string(payload)});
            }
        }
        return;
    }
    const auto host = replicas_.find(host_peer_);
    if (!admitted_ || peer != host_peer_ || host == replicas_.end() || host->second.map != local_.map ||
        host->second.epoch != route.host_appearance || channel.observed_host != route.host_appearance ||
        route.viewer_epoch != local_.epoch || route.guest_generation != channel.generation || !route.host_generation)
        return;
    const bool same_instance = remote != channel.peers.end() && remote->second.generation == route.host_generation;
    const bool ready = same_instance && now_ms_ < remote->second.expires_at;
    if (kind == ModChannelFrame::welcome && payload.empty()) {
        if (remote != channel.peers.end() && !same_instance &&
            !newer_epoch(route.host_generation, remote->second.generation)) return;
        if (!ready) {
            leave_mod_channel(key, channel, peer);
            append_mod_channel_lifecycle(channel.events, {ModChannelEventKind::ready, peer, route.host_appearance,
                                                          host->second.pose, {}});
        }
        channel.peers.insert_or_assign(peer, ModChannelPeer{route.host_appearance, route.host_generation,
                                                            now_ms_ + ModChannelLease});
    } else if (ready) {
        if (kind == ModChannelFrame::closed && payload.empty()) {
            leave_mod_channel(key, channel, peer);
            channel.generation = advance(mod_channel_generation_);
            channel.retry_at = 0;
        } else if (kind == ModChannelFrame::snapshot && channel.events.size() < MaxModChannelInbox &&
                   valid_mod_channel_payload(payload)) {
            channel.events.push_back({ModChannelEventKind::snapshot, peer, route.host_appearance, host->second.pose,
                                      std::string(payload)});
        }
    }
}

std::vector<ModChannelEvent> Session::take_mod_channel_events(const ModChannelKey& key) {
    const auto found = mod_channels_.find(key);
    return found != mod_channels_.end() ? std::exchange(found->second.events, {}) : std::vector<ModChannelEvent>{};
}
