namespace {

enum class BlackjackFrame : std::uint8_t { hello = 1, welcome, intent, snapshot };
constexpr std::uint8_t BlackjackVersion = 1;
constexpr std::uint64_t BlackjackHelloInterval = 1500;
constexpr std::uint64_t BlackjackLease = 6000;
constexpr std::uint64_t BlackjackPoseAge = 500;
constexpr std::size_t BlackjackHeaderSize = 3 + 2 * sizeof(std::uint32_t);
// Leave capacity for stock map changes and reliable gameplay events.
constexpr std::size_t BlackjackOutboxLimit = MaxBlackjackInbox;

std::vector<std::uint8_t> blackjack_packet(BlackjackFrame kind, std::uint32_t viewer_epoch,
                                          std::uint32_t host_appearance, std::string_view payload = {}) {
    auto bytes = packet(Kind::blackjack);
    bytes.reserve(BlackjackHeaderSize + payload.size());
    append(bytes, BlackjackVersion);
    append(bytes, static_cast<std::uint8_t>(kind));
    append(bytes, viewer_epoch);
    append(bytes, host_appearance);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    return bytes;
}

} // namespace

bool Session::blackjack_eligible() const {
    return blackjack_enabled_ && role_ != SessionRole::idle && local_.map &&
           local_.campaign != Campaign::unknown && latest_local_pose_ && !overflowed_;
}

bool Session::blackjack_eligible_guest(PeerId peer) const {
    const auto guest = guests_.find(peer);
    return guest != guests_.end() && guest->second.appearance && guest->second.presence.map == local_.map &&
           guest->second.presence.level == local_.level && guest->second.presence.campaign == local_.campaign;
}

BlackjackStatus Session::blackjack_status() const {
    const bool eligible = blackjack_eligible();
    return {role_, local_id_, role_ == SessionRole::host ? local_id_ : host_peer_, local_.epoch,
            role_ == SessionRole::host ? local_appearance_ : blackjack_observed_host_,
            eligible && (role_ == SessionRole::host || blackjack_host_appearance_ != 0)};
}

void Session::clear_blackjack() {
    blackjack_host_appearance_ = 0;
    blackjack_observed_host_ = 0;
    blackjack_retry_at_ = 0;
    blackjack_host_lease_ = 0;
    blackjack_peers_.clear();
    blackjack_events_.clear();
    outbox_.erase(std::remove_if(outbox_.begin(), outbox_.end(), [](const Pending& pending) {
        return pending.packet.bytes.front() == static_cast<std::uint8_t>(Kind::blackjack);
    }), outbox_.end());
}

void Session::tick_blackjack(bool enabled) {
    if (!enabled) {
        if (blackjack_enabled_) clear_blackjack();
        blackjack_enabled_ = false;
        return;
    }
    blackjack_enabled_ = true;
    if (!blackjack_eligible()) {
        if (blackjack_observed_host_ || !blackjack_peers_.empty()) clear_blackjack();
        return;
    }
    if (role_ == SessionRole::host) {
        for (auto peer = blackjack_peers_.begin(); peer != blackjack_peers_.end();) {
            if (blackjack_eligible_guest(peer->first) && guests_.at(peer->first).appearance == peer->second.appearance &&
                now_ms_ < peer->second.lease) {
                ++peer;
                continue;
            }
            const auto id = peer->first;
            const auto appearance = peer->second.appearance;
            blackjack_events_.erase(std::remove_if(blackjack_events_.begin(), blackjack_events_.end(),
                [id, appearance](const auto& event) { return event.peer == id && event.appearance == appearance; }),
                blackjack_events_.end());
            blackjack_events_.push_back({BlackjackEventKind::left, id, appearance, {}, {}});
            peer = blackjack_peers_.erase(peer);
        }
        return;
    }

    const auto host = replicas_.find(host_peer_);
    const auto appearance = host != replicas_.end() && host->second.map == local_.map ? host->second.epoch : 0;
    if (blackjack_observed_host_ != appearance || (blackjack_host_appearance_ && now_ms_ >= blackjack_host_lease_)) {
        clear_blackjack();
        blackjack_observed_host_ = appearance;
    }
    if (admitted_ && appearance && now_ms_ >= blackjack_retry_at_ &&
        outbox_.size() < BlackjackOutboxLimit) {
        enqueue(host_peer_, true, blackjack_packet(BlackjackFrame::hello, local_.epoch, appearance));
        blackjack_retry_at_ = now_ms_ + BlackjackHelloInterval;
    }
}

BlackjackSendResult Session::send_blackjack(PeerId peer, std::uint32_t appearance, BlackjackEventKind kind,
                                           std::string_view payload) {
    if (!blackjack_status().ready || !appearance || !valid_blackjack_payload(payload)) return BlackjackSendResult::discard;
    if (role_ == SessionRole::guest && kind == BlackjackEventKind::intent && peer == host_peer_ &&
        appearance == blackjack_host_appearance_) {
        if (outbox_.size() + 2 > BlackjackOutboxLimit) return BlackjackSendResult::retry;
        // Send the stock pose first for proximity checks, even if the guest is stationary.
        send_local_pose(*latest_local_pose_, true);
        last_motion_ms_ = now_ms_;
        pending_settlement_ = has_velocity(*latest_local_pose_);
        enqueue(peer, true, blackjack_packet(BlackjackFrame::intent, local_.epoch, blackjack_host_appearance_, payload));
        return BlackjackSendResult::queued;
    }
    if (role_ == SessionRole::host && kind == BlackjackEventKind::snapshot && blackjack_eligible_guest(peer)) {
        const auto negotiated = blackjack_peers_.find(peer);
        const auto& guest = guests_.at(peer);
        if (negotiated != blackjack_peers_.end() && negotiated->second.appearance == appearance &&
            guest.appearance == appearance) {
            if (outbox_.size() >= BlackjackOutboxLimit) return BlackjackSendResult::retry;
            enqueue(peer, true, blackjack_packet(BlackjackFrame::snapshot, guest.presence.epoch, local_appearance_, payload));
            return BlackjackSendResult::queued;
        }
    }
    return BlackjackSendResult::discard;
}

void Session::receive_blackjack(PeerId peer, const std::uint8_t* bytes, std::size_t size, bool reliable) {
    if (!reliable || !blackjack_eligible() || size < BlackjackHeaderSize ||
        size > BlackjackHeaderSize + MaxBlackjackPayload || bytes[1] != BlackjackVersion) return;
    Reader header(bytes + 3, BlackjackHeaderSize - 3);
    std::uint32_t viewer_epoch{}, host_appearance{};
    if (!header.read(viewer_epoch) || !viewer_epoch || !header.read(host_appearance) || !host_appearance) return;
    const auto frame = static_cast<BlackjackFrame>(bytes[2]);
    const std::string_view payload(reinterpret_cast<const char*>(bytes + BlackjackHeaderSize), size - BlackjackHeaderSize);

    if (role_ == SessionRole::host) {
        if (host_appearance != local_appearance_ || !blackjack_eligible_guest(peer)) return;
        const auto& guest = guests_.at(peer);
        if (viewer_epoch != guest.presence.epoch) return;
        const auto negotiated = blackjack_peers_.find(peer);
        const bool ready = negotiated != blackjack_peers_.end() && negotiated->second.appearance == guest.appearance;
        if (frame == BlackjackFrame::hello && payload.empty() && outbox_.size() < BlackjackOutboxLimit &&
            (ready || blackjack_events_.size() < MaxBlackjackInbox)) {
            if (!ready) {
                if (negotiated != blackjack_peers_.end()) {
                    const auto previous = negotiated->second.appearance;
                    blackjack_events_.erase(std::remove_if(blackjack_events_.begin(), blackjack_events_.end(),
                        [peer, previous](const auto& event) { return event.peer == peer && event.appearance == previous; }),
                        blackjack_events_.end());
                    blackjack_events_.push_back({BlackjackEventKind::left, peer, previous, {}, {}});
                }
                blackjack_events_.push_back({BlackjackEventKind::ready, peer, guest.appearance, guest.presence.pose, {}});
            }
            blackjack_peers_.insert_or_assign(peer, BlackjackPeer{guest.appearance, now_ms_ + BlackjackLease});
            enqueue(peer, true, blackjack_packet(BlackjackFrame::welcome, viewer_epoch, host_appearance));
        } else if (frame == BlackjackFrame::intent && ready && valid_blackjack_payload(payload) &&
                   now_ms_ - guest.pose_at <= BlackjackPoseAge && blackjack_events_.size() < MaxBlackjackInbox) {
            blackjack_events_.push_back({BlackjackEventKind::intent, peer, guest.appearance, guest.presence.pose,
                                         std::string(payload)});
        }
        return;
    }

    const auto host = replicas_.find(host_peer_);
    if (!admitted_ || peer != host_peer_ || host == replicas_.end() || host->second.map != local_.map ||
        host_appearance != host->second.epoch || host_appearance != blackjack_observed_host_ ||
        viewer_epoch != local_.epoch || blackjack_events_.size() >= MaxBlackjackInbox) return;
    if (frame == BlackjackFrame::welcome && payload.empty()) {
        if (!blackjack_host_appearance_) {
            blackjack_events_.push_back({BlackjackEventKind::ready, peer, host_appearance, host->second.pose, {}});
        }
        blackjack_host_appearance_ = host_appearance;
        blackjack_host_lease_ = now_ms_ + BlackjackLease;
    } else if (frame == BlackjackFrame::snapshot && blackjack_host_appearance_ && valid_blackjack_payload(payload)) {
        blackjack_events_.push_back({BlackjackEventKind::snapshot, peer, host_appearance, host->second.pose,
                                     std::string(payload)});
    }
}

std::vector<BlackjackEvent> Session::take_blackjack_events() {
    return std::exchange(blackjack_events_, {});
}
