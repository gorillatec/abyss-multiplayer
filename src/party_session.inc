/// Rescue messages are authenticated by their current visit, appearance and one knockdown token.
/// A final death is distinct from a pause or a pawn temporarily missing during map travel.
void Session::send_life(PeerId viewer, std::uint32_t visit, PeerId subject, std::uint32_t appearance, std::uint32_t token) {
    auto bytes = packet(Kind::party_life);
    append(bytes, visit);
    append(bytes, subject);
    append(bytes, appearance);
    append(bytes, token);
    enqueue(viewer, true, std::move(bytes));
}

void Session::change_life(std::uint32_t token, bool dead) {
    approved_rescue_ = 0;
    local_.downed = token;
    local_.downed_since = now_ms_;
    local_.rescue_sent = false;
    if (role_ == SessionRole::guest) {
        if (!admitted_ || !host_peer_) return;
        auto bytes = packet(Kind::party_life);
        append(bytes, local_.epoch);
        append(bytes, token);
        append(bytes, static_cast<std::uint8_t>(dead));
        enqueue(host_peer_, true, std::move(bytes));
    } else if (dead) {
        begin_guard(local_id_, local_, local_appearance_);
    } else {
        for (const auto& [peer, guest] : guests_) {
            if (guest.presence.map == local_.map && guest.presence.campaign == local_.campaign)
                send_life(peer, guest.presence.epoch, local_id_, local_appearance_, token);
        }
    }
}

/// Only the lobby host can authorize a rescue. Validate both live positions and consume the claim once.
bool Session::approve_rescue(PeerId sender, PeerId target, std::uint32_t appearance, std::uint32_t token) {
    if (role_ != SessionRole::host || !token || !appearance || sender == target) return false;
    const auto participant = [&](PeerId peer) -> Presence* {
        if (peer == local_id_) return local_health_ && local_health_->current > 0 ? &local_ : nullptr;
        const auto g = guests_.find(peer);
        const auto hp = peer_health_.find(peer);
        if (g == guests_.end() || g->second.pending_restore_serial || hp == peer_health_.end() || hp->second.current <= 0) return nullptr;
        return &g->second.presence;
    };
    auto* helper = participant(sender);
    auto* victim = participant(target);
    if (!helper || !victim || !helper->map || helper->downed || helper->map != victim->map ||
        helper->campaign != victim->campaign || helper->level != victim->level || victim->downed != token ||
        victim->rescue_sent || now_ms_ - victim->downed_since >= RescueWindowMs ||
        (target == local_id_ ? local_appearance_ : guests_.at(target).appearance) != appearance ||
        loot_distance_squared(helper->pose, victim->pose) > RescueRadius * RescueRadius) return false;
    if (target == local_id_) approved_rescue_ = token;
    else {
        auto bytes = packet(Kind::rescue);
        append(bytes, victim->epoch);
        append(bytes, token);
        if (!enqueue(target, true, std::move(bytes))) return false;
    }
    victim->rescue_sent = true;
    return true;
}

bool Session::request_rescue(PeerId target, std::uint32_t appearance, std::uint32_t token) {
    if (!local_.map || local_.downed || !token || !target || !appearance || !latest_local_pose_) return false;
    if (role_ == SessionRole::host) return approve_rescue(local_id_, target, appearance, token);
    const auto peer = replicas_.find(target);
    if (!admitted_ || role_ != SessionRole::guest || peer == replicas_.end() || peer->second.epoch != appearance ||
        peer->second.downed != token || loot_distance_squared(*latest_local_pose_, peer->second.pose) > RescueRadius * RescueRadius)
        return false;
    auto bytes = packet(Kind::rescue);
    append(bytes, local_.epoch);
    append(bytes, token);
    append(bytes, target);
    append(bytes, appearance);
    return enqueue(host_peer_, true, std::move(bytes));
}

std::uint32_t Session::take_rescue() { return std::exchange(approved_rescue_, 0u); }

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
    for (auto& slot : actors.companions) {
        slot.action_animation.reset();
        slot.effects.reset();
        slot.pose.velocity = {};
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
            append_pose(bytes, sample.pose);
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
            if (due && valid_sample(next.pose) &&
                (changed(sample.pose, next.pose) || has_velocity(sample.pose) != has_velocity(next.pose))) {
                sample.pose = next.pose;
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

void Session::receive_party_event(PeerId sender, const std::uint8_t* bytes, std::size_t size, bool reliable) {
    const auto kind = static_cast<Kind>(*bytes);
    if (!reliable && kind != Kind::guard_pose) return;
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, token{}, appearance{};
    PeerId subject{};
    if (!reader.read(epoch) || !epoch) return;
    if (role_ == SessionRole::host) {
        const auto peer = guests_.find(sender);
        if (peer == guests_.end() || peer->second.pending_restore_serial || !peer->second.presence.map ||
            peer->second.presence.epoch != epoch || !reader.read(token)) return;
        auto& from = peer->second.presence;
        if (kind == Kind::rescue) {
            if (reader.read(subject) && reader.read(appearance) && reader.empty()) approve_rescue(sender, subject, appearance, token);
        } else if (kind == Kind::party_life) {
            std::uint8_t dead{};
            if (!reader.read(dead) || dead > 1 || !reader.empty() || (dead && token)) return;
            const auto health = peer_health_.find(sender);
            if (dead) {
                if (health != peer_health_.end() && health->second.current == 0)
                    begin_guard(sender, from, peer->second.appearance);
                return;
            }
            if (token == from.downed || (token && (from.downed || health == peer_health_.end() || health->second.current <= 0))) return;
            from.downed = token;
            from.downed_since = now_ms_;
            from.rescue_sent = false;
            for (const auto& [viewer, guest] : guests_) {
                if (viewer != sender && guest.presence.map == from.map && guest.presence.campaign == from.campaign)
                    send_life(viewer, guest.presence.epoch, sender, peer->second.appearance, token);
            }
        } else if (kind == Kind::guard_action || kind == Kind::guard_pose) {
            const auto lease = enemy_maps_.find({from.campaign, from.map});
            if (lease == enemy_maps_.end() || lease->second.owner != sender || lease->second.generation != token ||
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
                if (!reader.read(sequence) || !newer(sequence, slot.sequence) || !reader.pose(pose) || !reader.empty()) return;
                slot.sequence = sequence;
                slot.pose = pose;
            }
            relay_guard(sender, subject, party, index, kind == Kind::guard_action);
        }
        return;
    }
    if (role_ != SessionRole::guest || !admitted_ || sender != host_peer_ || epoch != local_.epoch || !local_.map) return;
    if (kind == Kind::rescue) {
        if (reader.read(token) && reader.empty() && token && token == local_.downed &&
            !local_.rescue_sent && now_ms_ - local_.downed_since < RescueWindowMs) {
            approved_rescue_ = token;
            local_.rescue_sent = true;
        }
        return;
    }
    if (!reader.read(subject) || !subject || subject == local_id_ || !reader.read(appearance) || !appearance) return;
    auto peer = replicas_.find(subject);
    if (kind == Kind::party_life) {
        if (peer != replicas_.end() && peer->second.epoch == appearance && reader.read(token) && reader.empty())
            peer->second.downed = token;
    } else if (kind == Kind::guard_start) {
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
            }
        }
    } else if (kind == Kind::guard_stop && reader.empty()) {
        auto found = guards_.find(subject);
        if (found != guards_.end() && found->second.appearance == appearance) guards_.erase(found);
    }
}
