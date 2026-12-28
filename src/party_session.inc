/// Validate both map visits and the original occupied slot on send, receipt and inbox delivery.
bool Session::support_scope(SupportMessage& m, bool receiving) const {
    const bool host = role_ == SessionRole::host;
    if (!local_.map || local_.map != m.map || !m.peer || !m.token || !m.instance || !m.id ||
        m.slot >= MaxStockCompanions || pvp_enabled_ || enemy_owner_generation() || retry_enemy_map_ ||
        !local_health_ || local_health_->current <= 0 || guards_.count(m.peer) || m.phase > SupportPhase::release) return false;
    const bool from_host = host != receiving;
    if (m.phase != SupportPhase::release &&
        from_host != (m.phase == SupportPhase::offer || m.phase == SupportPhase::state)) return false;
    auto visit = local_.epoch;
    auto owner = local_appearance_;
    std::uint32_t appearance{};
    const Presence* party = &local_;
    if (host) {
        const auto it = guests_.find(m.peer);
        if (!local_enemy_owner() || it == guests_.end() || it->second.pending_restore_serial) return false;
        party = &it->second.presence;
        if (party->map != local_.map || party->campaign != local_.campaign || party->level != local_.level) return false;
        visit = party->epoch;
        appearance = it->second.appearance;
    } else {
        const auto it = replicas_.find(m.peer);
        if (role_ != SessionRole::guest || !admitted_ || host_peer_ != m.peer || remote_enemy_owner() != m.peer ||
            it == replicas_.end() || it->second.map != local_.map || awaiting_enemy_seed_) return false;
        appearance = owner = it->second.epoch;
    }
    const auto health = peer_health_.find(m.peer);
    const auto& member = party->companions[m.slot];
    if (!visit || !owner || !appearance || health == peer_health_.end() || health->second.current <= 0 ||
        member.stock_id != m.id || member.instance != m.instance || !member.capsule ||
        (receiving ? !m.guest_visit || !m.host_visit : m.appearance != appearance) ||
        (m.guest_visit && m.guest_visit != visit) || (m.host_visit && m.host_visit != owner)) return false;
    m.appearance = appearance;
    m.guest_visit = visit;
    m.host_visit = owner;
    return true;
}

/// A vacant display slot retires the spectator's model. Use a fresh baseline when it returns.
void Session::show_support_to_viewers(PeerId peer, Guest& guest, std::size_t slot, std::uint32_t hidden_token) {
    auto& party = guest.presence;
    auto& display = party.support_display[slot];
    const bool changed = static_cast<bool>(display.hidden_token) != static_cast<bool>(hidden_token);
    display.hidden_token = hidden_token;
    if (hidden_token) {
        display.instance = party.companions[slot].instance;
        display.stock_id = party.companions[slot].stock_id;
        display.host_visit = local_.epoch;
        display.expires = now_ms_ + SupportLeaseMs;
    }
    if (!changed) return;
    if (!display.revision) display.revision = party.companion_revisions[slot];
    advance(display.revision);
    if (!guards_.count(peer)) forward_companions(peer, party, guest.appearance, slot, true);
}

bool Session::send_support(SupportMessage m) {
    if (!support_scope(m, false) || outbox_.size() >= (role_ == SessionRole::host ? HostOutboxLimit : GuestOutboxLimit) / 2) return false;
    auto bytes = packet(Kind::live_support);
    // Only a hidden, defeated host supporter has a native recovery timer. Keep other frames unchanged.
    const bool recovering = m.phase == SupportPhase::state && m.resurrection_timer.has_value();
    if (recovering && (m.hp != 0.f || !m.hidden || !std::isfinite(*m.resurrection_timer) || *m.resurrection_timer < 0.f))
        return false;
    append(bytes, static_cast<std::uint8_t>(recovering ? 5 : m.phase == SupportPhase::state ? 4 : 1));
    append(bytes, static_cast<std::uint8_t>(m.phase));
    append(bytes, advance(support_serial_));
    append(bytes, m.guest_visit);
    append(bytes, m.host_visit);
    append(bytes, m.map);
    append(bytes, static_cast<std::uint8_t>(local_.campaign));
    append(bytes, m.slot);
    append(bytes, m.id);
    append(bytes, m.instance);
    append(bytes, m.token);
    if (m.phase == SupportPhase::state) {
        const auto pose = valid_sample(m.pose);
        if (!pose || !(m.hp >= 0 && m.hp <= HealthLimit)) return false;
        append_player_pose(bytes, *pose);
        append_scalar(bytes, m.hp);
        append(bytes, static_cast<std::uint8_t>(m.hidden));
        if (recovering) append_scalar(bytes, *m.resurrection_timer);
        // An unsupported cosmetic must never interrupt movement or the lease heartbeat.
        const bool tool = m.presentation && m.held_item && valid_item(*m.held_item);
        const bool child = tool && m.attachment && valid_attachment(m.held_item, *m.attachment);
        const bool blend = m.presentation && m.locomotion && valid_companion_locomotion(*m.locomotion);
        append(bytes, static_cast<std::uint8_t>((m.presentation ? 1 : 0) | (tool << 1) | (child << 2) | (blend << 3)));
        if (tool) append_item(bytes, m.held_item);
        if (child) append_item(bytes, m.attachment);
        if (blend) append_text(bytes, *m.locomotion);
        if (m.action && valid_action(*m.action) && valid_locomotion_animation(m.action->asset))
            append_action(bytes, m.action);
    }
    if (!enqueue(m.peer, true, std::move(bytes))) return false;
    if (role_ == SessionRole::host) {
        auto& guest = guests_.at(m.peer);
        if (m.phase == SupportPhase::state) {
            auto& state = guest.presence.support_display[m.slot];
            state.down = m.hp <= 0.f;
            state.instance = m.instance;
            state.stock_id = m.id;
            state.host_visit = local_.epoch;
            state.expires = now_ms_ + SupportLeaseMs;
            show_support_to_viewers(m.peer, guest, m.slot, m.hidden ? m.token : 0);
        }
        else if (m.phase == SupportPhase::release && guest.presence.support_display[m.slot].hidden_token == m.token)
            show_support_to_viewers(m.peer, guest, m.slot, 0);
    }
    return true;
}

void Session::receive_support(PeerId sender, const std::uint8_t* bytes, std::size_t size) {
    if (support_inbox_.size() >= MaxGuests * MaxStockCompanions * 2) return;
    Reader reader(bytes + 1, size - 1);
    SupportMessage m{};
    m.peer = sender;
    std::uint8_t version{}, phase{}, campaign{};
    std::uint32_t serial{};
    if (!reader.read(version) || (version < 1 || version > 5) || !reader.read(phase) || !reader.read(serial) || !serial ||
        !reader.read(m.guest_visit) || !reader.read(m.host_visit) || !reader.read(m.map) ||
        !reader.read(campaign) || campaign != static_cast<std::uint8_t>(local_.campaign) ||
        !reader.read(m.slot) || !reader.read(m.id) || !reader.read(m.instance) || !reader.read(m.token)) return;
    m.phase = static_cast<SupportPhase>(phase);
    if (version >= 2 && m.phase != SupportPhase::state) return;
    if (!support_scope(m, true) || !newer_epoch(serial, support_seen_[sender])) return;
    if (m.phase == SupportPhase::state) {
        std::uint8_t hidden{};
        if (!(version >= 4 ? reader.player_pose(m.pose) : reader.pose(m.pose)) ||
            !reader.scalar(m.hp, HealthLimit) || m.hp < 0 ||
            (version >= 2 && (!reader.read(hidden) || hidden > 1))) return;
        if (version == 5) {
            float remaining{};
            if (!hidden || m.hp != 0.f || !reader.scalar(remaining, std::numeric_limits<float>::max()) || remaining < 0.f) return;
            m.resurrection_timer = remaining;
        }
        m.sequence = static_cast<std::uint16_t>(serial);
        if (version >= 3) {
            std::uint8_t flags{};
            if (!reader.read(flags) || flags > 15 || (flags && !(flags & 1))) return;
            m.presentation = flags & 1;
            if ((flags & 2) && !read_item(reader, m.held_item, true)) return;
            if ((flags & 4) && (!read_item(reader, m.attachment, true) ||
                                !valid_attachment(m.held_item, *m.attachment))) return;
            if (flags & 8) {
                std::string key;
                if (!reader.text(key, MaxCompanionLocomotion) || !valid_companion_locomotion(key)) return;
                m.locomotion = std::make_shared<const std::string>(std::move(key));
            }
        }
        if (!reader.empty() && (!read_action(reader, m.action) || !valid_locomotion_animation(m.action->asset))) return;
        m.hidden = hidden != 0;
    }
    if (!reader.empty()) return;
    support_seen_[sender] = serial;
    if (role_ == SessionRole::host && m.phase == SupportPhase::release) {
        auto& guest = guests_.at(sender);
        if (guest.presence.support_display[m.slot].hidden_token == m.token)
            show_support_to_viewers(sender, guest, m.slot, 0);
    }
    support_inbox_.push_back(std::move(m));
}

std::vector<SupportMessage> Session::take_support() {
    erase_matching(support_inbox_, [&](auto& message) { return !support_scope(message, true); });
    return std::exchange(support_inbox_, {});
}

/// Preserve only the last living stock party. The owner never changes, even while a map is delegated.
void Session::begin_guard(PeerId peer, const Presence& source, std::uint32_t appearance) {
    if (!source.map || !appearance || guards_.count(peer) || !companion_mask(source.companions)) return;
    auto& party = guards_[peer];
    party.appearance = appearance;
    auto& actors = party.actors;
    actors.map = source.map;
    actors.campaign = source.campaign;
    actors.level = source.level;
    actors.pose = source.pose;
    actors.epoch = appearance;
    actors.companions = source.companions;
    actors.companion_revisions = source.companion_revisions;
    actors.companion_detail_revisions = source.companion_detail_revisions;
    // Existing spectators seed the guard from their displayed revisions, including vacant slots.
    for (std::size_t i = 0; i < MaxStockCompanions; ++i) {
        // A parked guest original must retain its capsule to receive a future
        // resurrection. It is not a living guard while its own active loan is down.
        const auto& state = source.support_display[i];
        const auto& member = source.companions[i];
        if (state.down && state.host_visit == local_.epoch && now_ms_ < state.expires &&
            state.instance == member.instance && state.stock_id == member.stock_id)
            actors.companions[i] = {};
        if (!state.revision) continue;
        actors.companion_revisions[i] = source.display_revision(i);
        advance(actors.companion_revisions[i]);
    }
    if (!companion_mask(actors.companions)) {
        guards_.erase(peer);
        return;
    }
    for (auto& slot : actors.companions) {
        slot.action_animation.reset();
        slot.effects.reset();
        slot.pose.velocity = {};
        slot.pose.stride = {};
    }
    for (const auto& [viewer, guest] : guests_) send_guard(viewer, guest.presence, peer, party);
}

void Session::send_guard(PeerId viewer, const Presence& viewer_state, PeerId peer, const GuardParty& party) {
    if (viewer == peer || viewer_state.map != party.actors.map || viewer_state.campaign != party.actors.campaign) return;
    auto bytes = packet(Kind::guard_start);
    append(bytes, viewer_state.epoch);
    append(bytes, peer);
    append(bytes, party.appearance);
    append_pose(bytes, party.actors.pose);
    enqueue(viewer, true, std::move(bytes));
    for (std::size_t slot = 0; slot < MaxStockCompanions; ++slot) {
        if (party.actors.companions[slot].stock_id)
            send_companions(viewer, viewer_state.epoch, peer, party.actors, party.appearance, slot, true);
    }
}

void Session::end_guard(PeerId peer) {
    const auto party = guards_.find(peer);
    if (party == guards_.end()) return;
    for (const auto& [viewer, guest] : guests_) {
        if (viewer == peer || guest.presence.map != party->second.actors.map ||
            guest.presence.campaign != party->second.actors.campaign) continue;
        auto bytes = packet(Kind::guard_stop);
        append(bytes, guest.presence.epoch);
        append(bytes, peer);
        append(bytes, party->second.appearance);
        enqueue(viewer, true, std::move(bytes));
    }
    guards_.erase(party);
}

std::vector<RemotePlayer> Session::orphaned_parties() const {
    std::vector<RemotePlayer> result;
    for (const auto& [owner, party] : guards_) {
        const auto& source = party.actors;
        if (owner == local_id_ || !local_.map || local_.map != source.map || local_.campaign != source.campaign) continue;
        auto& row = result.emplace_back();
        row.peer = owner;
        row.appearance = party.appearance;
        row.pose = source.pose;
        row.map = source.map;
        row.combat_alive = false;
        row.companions = source.companions;
    }
    return result;
}

/// Guest simulation owners send only changed slot transforms and stock action events.
/// The host uses the ordinary companion stream to deliver them to all other viewers.
void Session::relay_guard(PeerId sender, PeerId peer, GuardParty& party, std::size_t slot, bool action) {
    auto& source = party.actors;
    auto& sample = source.companions[slot];
    if (role_ == SessionRole::guest) {
        auto bytes = packet(action ? Kind::guard_action : Kind::guard_pose);
        append(bytes, local_.epoch);
        append(bytes, assigned_enemy_generation_);
        append(bytes, peer);
        append(bytes, party.appearance);
        append(bytes, static_cast<std::uint8_t>(slot));
        append(bytes, sample.instance);
        if (action) append_action(bytes, sample.action_animation);
        else {
            append(bytes, sample.sequence);
            append_player_pose(bytes, sample.pose);
        }
        enqueue(host_peer_, action || !has_velocity(sample.pose), std::move(bytes));
        return;
    }
    if (action) advance(source.companion_detail_revisions[slot][static_cast<std::size_t>(CompanionDetail::action)]);
    for (const auto& [viewer, guest] : guests_) {
        if (viewer == sender || viewer == peer || guest.presence.map != source.map || guest.presence.campaign != source.campaign) continue;
        if (action) send_companion_detail(viewer, guest.presence.epoch, peer, source, party.appearance, slot, CompanionDetail::action);
        else send_companions(viewer, guest.presence.epoch, peer, source, party.appearance, {}, !has_velocity(sample.pose),
                             static_cast<std::uint8_t>(1u << slot));
    }
}

void Session::update_guards(const std::vector<RemotePlayer>& parties) {
    if (!local_enemy_owner() || !local_.map) return;
    for (const auto& updated : parties) {
        const auto found = guards_.find(updated.peer);
        if (found == guards_.end() || found->second.appearance != updated.appearance || updated.map != local_.map) continue;
        auto& party = found->second;
        if (party.actors.map != local_.map || party.actors.campaign != local_.campaign) continue;
        const bool due = now_ms_ >= party.sent_at;
        if (due) party.sent_at = now_ms_ + 1000 / CompanionMotionHz;
        for (std::size_t i = 0; i < MaxStockCompanions; ++i) {
            auto& sample = party.actors.companions[i];
            const auto& next = updated.companions[i];
            if (!sample.stock_id || sample.instance != next.instance || sample.stock_id != next.stock_id) continue;
            const auto pose = due ? valid_sample(next.pose) : std::nullopt;
            if (pose && (changed(sample.pose, *pose) || has_velocity(sample.pose) != has_velocity(*pose) ||
                         sample.pose.stride.speed != pose->stride.speed)) {
                sample.pose = *pose;
                ++sample.sequence;
                relay_guard(local_id_, updated.peer, party, i, false);
            }
            if (changed_detail(sample.action_animation, next.action_animation) &&
                (!next.action_animation || (valid_action(*next.action_animation) && valid_locomotion_animation(next.action_animation->asset)))) {
                sample.action_animation = next.action_animation;
                relay_guard(local_id_, updated.peer, party, i, true);
            }
        }
    }
}

void Session::receive_guard(PeerId sender, const std::uint8_t* bytes, std::size_t size, bool reliable) {
    const auto kind = static_cast<Kind>(*bytes);
    if (!reliable && kind != Kind::guard_pose) return;
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, appearance{};
    PeerId subject{};
    if (!reader.read(epoch) || !epoch) return;
    if (role_ == SessionRole::host) {
        const auto peer = guests_.find(sender);
        if (peer == guests_.end() || peer->second.pending_restore_serial || !peer->second.presence.map ||
            peer->second.presence.epoch != epoch) return;
        const auto& from = peer->second.presence;
        if (kind == Kind::guard_start) {
            // A guest can leave only its own current party, following reliable zero HP.
            const auto health = peer_health_.find(sender);
            if (reader.empty() && health != peer_health_.end() && health->second.current == 0)
                begin_guard(sender, from, peer->second.appearance);
        } else if (kind == Kind::guard_action || kind == Kind::guard_pose) {
            std::uint32_t generation{};
            const auto lease = enemy_maps_.find({from.campaign, from.map});
            if (lease == enemy_maps_.end() || lease->second.owner != sender || !reader.read(generation) ||
                lease->second.generation != generation ||
                lease->second.retrying || !reader.read(subject) || !reader.read(appearance)) return;
            const auto found = guards_.find(subject);
            if (found == guards_.end() || found->second.appearance != appearance ||
                found->second.actors.map != from.map || found->second.actors.campaign != from.campaign) return;
            std::uint8_t index{};
            std::uint32_t instance{};
            if (!reader.read(index) || index >= MaxStockCompanions || !reader.read(instance) || !instance) return;
            auto& party = found->second;
            auto& slot = party.actors.companions[index];
            if (slot.instance != instance || !slot.stock_id) return;
            if (kind == Kind::guard_action) {
                auto next = slot.action_animation;
                if (!read_action(reader, next) || (next && !valid_locomotion_animation(next->asset))) return;
                slot.action_animation = std::move(next);
            } else {
                Pose pose{};
                std::uint16_t sequence{};
                if (!reader.read(sequence) || !newer(sequence, slot.sequence) || !reader.player_pose(pose) || !reader.empty()) return;
                slot.sequence = sequence;
                slot.pose = pose;
            }
            relay_guard(sender, subject, party, index, kind == Kind::guard_action);
        }
        return;
    }
    if (role_ != SessionRole::guest || !admitted_ || sender != host_peer_ || epoch != local_.epoch || !local_.map) return;
    if (!reader.read(subject) || !subject || subject == local_id_ || !reader.read(appearance) || !appearance) return;
    auto peer = replicas_.find(subject);
    if (kind == Kind::guard_start) {
        Pose anchor{};
        if (!reader.pose(anchor) || !reader.empty() || guards_.size() >= MaxGuests ||
            (peer != replicas_.end() && peer->second.epoch != appearance)) return;
        auto& party = guards_[subject];
        party = {};
        party.appearance = appearance;
        party.actors.map = local_.map;
        party.actors.epoch = appearance;
        party.actors.pose = anchor;
        party.actors.campaign = local_.campaign;
        if (peer != replicas_.end()) {
            party.actors.companions = peer->second.companions;
            party.actors.companion_revisions = peer->second.companion_revisions;
            for (auto& slot : party.actors.companions) {
                slot.action_animation.reset();
                slot.effects.reset();
                slot.pose.velocity = {};
                slot.pose.stride = {};
            }
        }
    } else if (kind == Kind::guard_stop && reader.empty()) {
        auto found = guards_.find(subject);
        if (found != guards_.end() && found->second.appearance == appearance) guards_.erase(found);
    }
}
