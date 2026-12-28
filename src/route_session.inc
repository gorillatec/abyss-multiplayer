namespace {

/// Each map-local index has a single owner, even across different mechanism classes.
bool valid_routes(const std::vector<RouteState>& rows) {
    std::uint16_t prior{};
    if (rows.size() > MaxRouteStates) return false;
    for (const auto& row : rows) {
        if (row.index <= prior || !valid_route(row)) return false;
        prior = row.index;
    }
    return true;
}

const RouteState* witnessed_route(const LootView& view, const RouteRequest& request) {
    if (!request.map || request.map != view.map || request.from == request.to) return nullptr;
    for (const auto& row : view.routes) {
        if (row.index != request.index || row.value != request.from || row.phase) continue;
        switch (row.kind) {
        case RouteKind::rope: return request.to <= 1 ? &row : nullptr;
        case RouteKind::seesaw: return !request.from && request.to == 1 ? &row : nullptr;
        case RouteKind::door: return request.to > request.from && request.to <= 4 ? &row : nullptr;
        case RouteKind::domino: return !request.from && request.to <= 2 ? &row : nullptr;
        case RouteKind::block: case RouteKind::mirror: return request.to && request.to <= 64 ? &row : nullptr;
        default: return nullptr;
        }
    }
    return nullptr;
}

const RouteState* installed_anchor(const std::vector<RouteState>& rows, std::uint16_t index) {
    if (!index) return nullptr;
    for (const auto& row : rows)
        if (row.index == index && row.kind == RouteKind::rope && row.value == 1) return &row;
    return nullptr;
}

// Allow a first observation partway down the cable. Only the map owner supplies the endpoints.
bool rope_reach(const RouteState& row, const Pose& pose, bool attached) {
    if (!row.rope_span) return false;
    const auto& [top, bottom] = *row.rope_span;
    constexpr float slack = 350.f; // Same approach allowance as stock rope placement.
    const float length2 = loot_distance_squared(top, bottom);
    if (!(length2 > 0.f && std::isfinite(length2))) return false;
    // Allow a swing away from the resting line, bounded by this cable's actual length.
    const float reach = std::sqrt(length2) + slack;
    if (!(loot_distance_squared(pose, top) <= reach * reach && pose.z >= bottom.z - slack &&
          pose.z <= top.z + slack)) return false;
    if (attached) return true;
    const float x = bottom.x - top.x, y = bottom.y - top.y, z = bottom.z - top.z;
    const float t = std::clamp(((pose.x-top.x)*x + (pose.y-top.y)*y + (pose.z-top.z)*z) / length2, 0.f, 1.f);
    return loot_distance_squared(pose, {top.x + t*x, top.y + t*y, top.z + t*z}) <= slack * slack;
}

bool read_routes(Reader& reader, std::vector<RouteState>& rows) {
    std::uint8_t count{};
    if (!reader.read(count) || count > MaxRouteStates) return false;
    rows.resize(count);
    for (auto& row : rows) {
        if (!reader.read(row.index) || !reader.read(row.kind) || !reader.read(row.value) || !reader.read(row.phase)) return false;
        if (row.kind == RouteKind::seesaw || row.phase)
            for (auto& axis : row.mesh) if (!reader.read(axis)) return false;
    }
    return valid_routes(rows);
}

// An absent tail is an empty rider list. Zero peer and appearance denote the current map owner.
constexpr std::size_t GripBytes = sizeof(PeerId) + sizeof(std::uint32_t) + sizeof(std::uint16_t);
template<class Visit>
bool read_grips(Reader& reader, const std::vector<RouteState>& rows, Visit visit) {
    if (reader.remaining() > MaxPlayers * GripBytes || reader.remaining() % GripBytes) return false;
    std::set<PeerId> seen;
    while (!reader.empty()) {
        PeerId peer{};
        std::uint32_t appearance{};
        std::uint16_t anchor{};
        if (!reader.read(peer) || !reader.read(appearance) || !reader.read(anchor) ||
            ((peer == 0) != (appearance == 0)) || !seen.insert(peer).second || !installed_anchor(rows, anchor)) return false;
        visit(peer, appearance, anchor);
    }
    return true;
}

} // namespace

// The lobby knows each claimant's identity. A delegated simulator may validate their grip
// against its stock cable, but cannot attach an uninvolved party member.
bool Session::relay_routes(std::vector<std::uint8_t>& out, const std::uint8_t* data, std::size_t size,
                           const Guest& owner, Guest& viewer) {
    Reader reader(data, size);
    MapId map{};
    std::uint32_t serial{};
    std::vector<RouteState> rows;
    if (!reader.read(map) || map != owner.presence.map || !reader.read(serial) || !serial || !read_routes(reader, rows)) return false;
    out.insert(out.end(), data, reader.current());
    if (!read_grips(reader, rows, [&](PeerId peer, std::uint32_t appearance, std::uint16_t anchor) {
        if (peer == local_id_) {
            // The lobby host is a viewer too when another player owns this map.
            // Its own request, not a guest entry, authenticates the grip.
            const auto* visit = visiting_map();
            if (!visit || visit->generation != owner.enemy_owner_generation || local_.map != map ||
                local_.campaign != owner.presence.campaign || local_.level != owner.presence.level ||
                appearance != local_appearance_ || anchor != requested_grip_ || active_peer_restore_ ||
                (local_health_ && local_health_->current <= 0.f)) return;
        } else if (peer) {
            const auto it = guests_.find(peer);
            if (it == guests_.end()) return;
            const auto& rider = it->second;
            if (rider.appearance != appearance || rider.declared_grip != anchor || rider.pending_restore_serial ||
                rider.enemy_owner_generation != owner.enemy_owner_generation || rider.presence.map != map ||
                rider.presence.campaign != owner.presence.campaign || rider.presence.level != owner.presence.level) return;
        }
        append(out, peer);
        append(out, appearance);
        append(out, anchor);
    })) return false;
    viewer.sent_loot.routes = std::move(rows);
    return true;
}

void Session::stage_ropes(const EnemyMap& map) {
    observed_ropes_.clear();
    rope_seed_ = {local_.map, {}};
    for (const auto& [index, installer] : map.ropes) rope_seed_.installed.push_back({index, installer});
}

float Session::raid_seconds(PeerId peer) const {
    if (!local_.map || !local_enemy_owner()) return 0.f;
    const auto* times = &delegated_raid_;
    if (role_ == SessionRole::host) {
        const auto map = enemy_maps_.find({local_.campaign, local_.map});
        if (map == enemy_maps_.end()) return 0.f;
        times = &map->second.raid.times;
    }
    const auto it = times->find(peer);
    return it == times->end() ? 0.f : static_cast<float>(it->second) / 1000.f;
}

float Session::local_raid_seconds() const { return raid_seconds(local_id_); }

// Attribute a single stock timer interval to living members only. Each machine
// derives membership itself; a client cannot nominate a beneficiary or a total.
void Session::advance_raid(RaidTimes& times, const Presence& visit, std::uint32_t generation, std::uint32_t elapsed) {
    if (!elapsed) return;
    const auto add = [&](PeerId peer, std::uint32_t amount) {
        // Keep reconnects while the map lives. Reuse a departed player's entry only at capacity.
        if (times.size() >= MaxPlayers && !times.count(peer)) {
            const auto departed = std::find_if(times.begin(), times.end(), [&](const auto& row) {
                return row.first != local_id_ && !map_viewers().count(row.first);
            });
            if (departed == times.end()) return;
            times.erase(departed);
        }
        auto& ms = times[peer];
        ms += std::min(amount, std::numeric_limits<std::uint32_t>::max() - ms);
    };
    const auto credit_viewer = [&](PeerId peer, std::uint64_t& joined_at) {
        if (now_ms_ <= joined_at) return;
        const auto grant = static_cast<std::uint32_t>(std::min<std::uint64_t>(elapsed, now_ms_ - joined_at));
        if (generation) joined_at += grant; // Delayed reports cannot reuse a new member's first interval.
        add(peer, grant);
    };
    if (!local_health_ || local_health_->current > 0) {
        if (!generation) add(local_id_, elapsed);
        // The lobby's guest roster omits the host, even when the host is a viewer.
        else if (const auto* map = visiting_map(); map && map->generation == generation && local_.level == visit.level)
            credit_viewer(local_id_, host_raid_joined_at_);
    }
    for (auto& [peer, member] : map_viewers()) {
        const auto& presence = member.presence;
        if (!member.appearance || member.pending_restore_serial || presence.map != visit.map ||
            presence.campaign != visit.campaign || presence.level != visit.level ||
            member.enemy_owner_generation != generation) continue;
        if (role_ == SessionRole::guest && map_appearance(peer) != member.appearance) continue;
        const auto hp = peer_health_.find(peer);
        if (hp != peer_health_.end() && hp->second.current <= 0.f) continue;
        credit_viewer(peer, member.raid_joined_at);
    }
}

void Session::update_raid_clock(float sample) {
    if (!local_enemy_owner() || !local_.map || retry_enemy_map_ || !std::isfinite(sample) || sample < 0.f) {
        last_raid_clock_ = -1.f;
        return;
    }
    const auto millis = [](float clock) {
        return static_cast<std::uint32_t>(std::min<double>(std::round(static_cast<double>(clock) * 1000.0),
                                                          std::numeric_limits<std::uint32_t>::max()));
    };
    auto* times = &delegated_raid_;
    if (role_ == SessionRole::host) {
        auto& raid = enemy_maps_.at({local_.campaign, local_.map}).raid;
        times = &raid.times;
        if (std::exchange(raid.inherit_stock, false) && (!local_health_ || local_health_->current > 0))
            times->try_emplace(local_id_, millis(sample));
    }
    const auto prior = std::exchange(last_raid_clock_, sample);
    if (prior < 0.f && !raid_pending_) next_raid_report_ = now_ms_ + 1000;
    if (prior >= 0.f && sample > prior) {
        const auto elapsed = millis(sample) - millis(prior);
        advance_raid(*times, local_, 0, elapsed);
        if (role_ == SessionRole::guest)
            raid_pending_ += std::min(elapsed, std::numeric_limits<std::uint32_t>::max() - raid_pending_);
    }
    if (raid_pending_ && now_ms_ >= next_raid_report_) send_raid_time();
}

void Session::send_raid_time() {
    if (!raid_pending_ || role_ != SessionRole::guest || !admitted_ || !host_peer_ ||
        !local_.map || assigned_enemy_owner_ != local_id_ || !assigned_enemy_generation_) return;
    auto bytes = packet(Kind::raid_time);
    append(bytes, local_.epoch);
    append(bytes, assigned_enemy_generation_);
    append(bytes, local_.map);
    append(bytes, advance(raid_serial_));
    append(bytes, raid_pending_);
    if (enqueue(host_peer_, true, std::move(bytes))) {
        raid_pending_ = 0;
        next_raid_report_ = now_ms_ + 1000;
    }
}

void Session::receive_raid_time(PeerId peer, const Guest& owner, const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, generation{}, serial{}, elapsed{};
    MapId id{};
    if (owner.pending_restore_serial || !reader.read(epoch) || !epoch || epoch != owner.presence.epoch ||
        !reader.read(generation) || !generation || generation != owner.enemy_owner_generation ||
        !reader.read(id) || !id || id != owner.presence.map ||
        !reader.read(serial) || !reader.read(elapsed) || !elapsed || !reader.empty()) return;
    const auto found = enemy_maps_.find({owner.presence.campaign, id});
    if (found == enemy_maps_.end()) return;
    auto& map = found->second;
    auto& raid = map.raid;
    const auto hp = peer_health_.find(peer);
    if (map.owner != peer || map.owner_epoch != epoch || map.generation != generation || map.retrying ||
        (hp != peer_health_.end() && hp->second.current <= 0.f) || !newer_epoch(serial, raid.serial)) return;
    raid.serial = serial;
    // At most three seconds of delayed traffic can accumulate. Each millisecond
    // of the lobby's monotonic time can be spent only once in this assignment.
    if (now_ms_ > 3000) raid.budget_at = std::max(raid.budget_at, now_ms_ - 3000);
    if (raid.budget_at >= now_ms_) return;
    elapsed = static_cast<std::uint32_t>(std::min<std::uint64_t>(elapsed, now_ms_ - raid.budget_at));
    raid.budget_at += elapsed;
    advance_raid(raid.times, owner.presence, generation, elapsed);
}

RopeSeed Session::take_rope_seed() {
    if (!local_.map || rope_seed_.map != local_.map || !local_enemy_owner()) return {};
    return std::exchange(rope_seed_, {});
}

// Only stock installations count. An absent streamed site, or the first empty scan on a
// new owner, cannot withdraw a previous owner's rope. No item or save data crosses here.
void Session::observe_installations(const LootView& view) {
    if (!view.map || view.map != local_.map || !local_enemy_owner() || !local_.level ||
        local_.campaign == Campaign::unknown || !valid_routes(view.routes)) return;
    auto map = enemy_maps_.find({local_.campaign, local_.map});
    if (role_ == SessionRole::host && (map == enemy_maps_.end() || map->second.owner != local_id_ ||
        map->second.owner_epoch != local_.epoch)) return;
    std::vector<std::uint8_t> changes;
    for (const auto& row : view.routes) {
        if (row.kind != RouteKind::rope) continue;
        auto prior = observed_ropes_.find(row.index);
        if (row.value ? prior != observed_ropes_.end() : prior == observed_ropes_.end()) continue;
        const auto payer = row.value ? (row.rope_installer ? row.rope_installer : local_id_) : prior->second;
        if (row.value) observed_ropes_[row.index] = payer;
        else observed_ropes_.erase(prior);
        if (role_ == SessionRole::host) {
            auto& installed = map->second.ropes;
            if (row.value) {
                if (installed.size() < MaxRouteStates) installed.try_emplace(row.index, payer);
            } else {
                const auto old = installed.find(row.index);
                if (old != installed.end() && old->second == payer) installed.erase(old);
            }
            const auto key = map->first;
            if (installed.empty()) stored_ropes_.erase(key);
            else stored_ropes_[key] = installed;
            continue;
        }
        // The lobby resolves another player's public appearance against its own request log.
        const auto member = map_viewers_.find(payer);
        if (payer != local_id_ && member == map_viewers_.end()) continue;
        if (changes.empty()) {
            changes = packet(Kind::rope_installations);
            append(changes, local_.epoch);
            append(changes, assigned_enemy_generation_);
            append(changes, local_.map);
            append(changes, advance(route_serial_));
        }
        append(changes, row.index);
        append(changes, row.value);
        append(changes, payer == local_id_ ? 0u : member->second.appearance);
    }
    if (!changes.empty()) enqueue(host_peer_, true, std::move(changes));
}

// An elected owner reports changes even when it is the last player on that map.
void Session::receive_installations(PeerId peer, Guest& owner, const std::uint8_t* bytes, std::size_t size) {
    constexpr std::size_t row_size = 2 + 1 + 4;
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, generation{}, serial{};
    MapId id{};
    if (owner.pending_restore_serial || !reader.read(epoch) || !epoch || epoch != owner.presence.epoch ||
        !reader.read(generation) || !generation || generation != owner.enemy_owner_generation ||
        !reader.read(id) || !id || id != owner.presence.map || !reader.read(serial) ||
        reader.empty() || reader.remaining() > MaxRouteStates * row_size || reader.remaining() % row_size) return;
    const auto found = enemy_maps_.find({owner.presence.campaign, id});
    if (found == enemy_maps_.end()) return;
    auto& map = found->second;
    if (map.owner != peer || map.owner_epoch != epoch || map.generation != generation || map.retrying ||
        !newer_epoch(serial, map.rope_serial)) return;
    auto next = map.ropes;
    std::uint16_t prior{};
    while (!reader.empty()) {
        std::uint16_t index{};
        std::uint8_t placed{};
        std::uint32_t appearance{};
        if (!reader.read(index) || index <= prior || index > 1024 || !reader.read(placed) || placed > 1 ||
            !reader.read(appearance)) return;
        prior = index;
        auto payer = peer;
        if (appearance && appearance == map.host_view) {
            const auto& request = map.host_rope_intent;
            if (appearance != local_appearance_ || now_ms_ > map.host_rope_until ||
                request.map != id || request.index != index || request.to != placed) continue;
            payer = local_id_;
        } else if (appearance) {
            const auto claim = std::find_if(guests_.begin(), guests_.end(), [appearance](const auto& entry) {
                return entry.second.appearance == appearance;
            });
            if (claim == guests_.end() || claim->first == peer) continue;
            auto& rider = claim->second;
            const auto& request = rider.rope_intent;
            if (rider.enemy_owner_generation != generation || rider.pending_restore_serial ||
                rider.presence.campaign != owner.presence.campaign || rider.presence.level != owner.presence.level ||
                now_ms_ > rider.rope_intent_until || request.map != id || request.index != index || request.to != placed) continue;
            payer = claim->first;
        }
        if (placed) next.try_emplace(index, payer);
        else if (const auto old = next.find(index); old != next.end() && old->second == payer) next.erase(old);
    }
    if (next.size() > MaxRouteStates) return;
    const EnemyMapKey placement{owner.presence.campaign, id};
    if (next.empty()) stored_ropes_.erase(placement);
    else stored_ropes_[placement] = next;
    map.ropes = std::move(next);
    map.rope_serial = serial;
}

/// Keep route changes off both stock movement packets and the existing pickup wire format.
void Session::send_routes(PeerId peer, Guest& guest) {
    static_assert(MapEventHeader + 18 + MaxRouteStates * (5 + 6 * sizeof(std::int16_t)) + MaxPlayers * GripBytes <= MaxSessionPayload);
    if (!loot_.map || local_.level != guest.presence.level || local_.campaign == Campaign::unknown) return;
    auto bytes = packet(Kind::route_snapshot);
    append(bytes, guest.presence.epoch);
    append(bytes, loot_.map);
    append(bytes, advance(route_serial_));
    append(bytes, static_cast<std::uint8_t>(loot_.routes.size()));
    for (const auto& row : loot_.routes) {
        append(bytes, row.index);
        append(bytes, static_cast<std::uint8_t>(row.kind));
        append(bytes, row.value);
        append(bytes, row.phase);
        if (row.kind == RouteKind::seesaw || row.phase)
            for (const auto axis : row.mesh) append(bytes, static_cast<std::uint16_t>(axis));
    }
    for (const auto& [rider, grip] : rope_grips_) {
        if (!installed_anchor(loot_.routes, grip.anchor)) continue;
        append(bytes, rider == local_id_ ? PeerId{} : rider);
        append(bytes, grip.appearance);
        append(bytes, grip.anchor);
    }
    if (send_map_event(peer, std::move(bytes))) guest.sent_loot.routes = loot_.routes;
}

void Session::receive_routes(const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, serial{};
    MapId map{};
    if (!map_viewer_ready() || !local_.map || !local_.level || local_.campaign == Campaign::unknown ||
        !loot_revision_ || !reader.read(epoch) || epoch != local_.epoch ||
        !reader.read(map) || map != loot_.map || map != local_.map || !reader.read(serial) ||
        !newer_epoch(serial, route_received_)) return;
    std::vector<RouteState> rows;
    decltype(rope_grips_) grips;
    const auto owner = remote_enemy_owner();
    if (!read_routes(reader, rows) || !read_grips(reader, rows, [&](PeerId peer, std::uint32_t appearance, std::uint16_t anchor) {
        if (peer == local_id_) {
            if (anchor == requested_grip_) grips[peer] = {appearance, anchor};
            return;
        }
        if (peer == owner) return;
        if (!peer) peer = owner;
        const auto visit = map_appearance(peer);
        if (!visit || (appearance && appearance != visit)) return;
        const auto health = peer_health_.find(peer);
        if (health != peer_health_.end() && health->second.current <= 0) return;
        grips[peer] = {visit, anchor};
    })) return;
    rope_grips_ = std::move(grips);
    route_received_ = serial;
    loot_.routes = rows;
    displayed_loot_.routes = std::move(rows);
}

void Session::release_grip(PeerId peer) {
    if (rope_grips_.erase(peer) && runs_map()) grips_changed_ = true;
}

void Session::clear_grips() {
    rope_grips_.clear();
    requested_grip_ = 0;
    retry_grip_ = 0;
    grips_changed_ = false;
}

bool Session::receive_rope_grip(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size, bool relay) {
    Reader reader(bytes + 1, size - 1);
    MapId map{};
    std::uint32_t epoch{}, serial{};
    std::uint16_t anchor{};
    if (!guest.appearance || guest.pending_restore_serial || !guest.presence.level ||
        guest.presence.campaign == Campaign::unknown || !reader.read(epoch) || epoch != guest.presence.epoch ||
        !reader.read(map) || !map || map != guest.presence.map || !reader.read(serial) ||
        !newer_epoch(serial, guest.grip_serial) || !reader.read(anchor) || anchor > 1024 || !reader.empty()) return false;
    if (!relay && (!runs_map() || map != local_.map || guest.presence.level != local_.level ||
                   guest.presence.campaign != local_.campaign)) return false;
    guest.grip_serial = serial;
    if (!anchor) {
        if (relay && !guest.declared_grip) return false; // Ignore duplicate releases without forwarding them.
        guest.declared_grip = 0;
        if (!relay) release_grip(peer);
        return true; // Dismount never waits for a fresh pose, an installed rope, or the placement throttle.
    }
    const auto health = peer_health_.find(peer);
    if (now_ms_ < guest.next_grip || now_ms_ - guest.pose_at > LootClaimPoseAgeMs ||
        (health != peer_health_.end() && health->second.current <= 0)) return false;
    guest.next_grip = now_ms_ + 150;
    if (relay) {
        guest.declared_grip = anchor;
        return true;
    }
    const auto* row = installed_anchor(loot_.routes, anchor);
    if (loot_.map != map || guest.sent_loot.map != map || !guest.loot_revision || !row ||
        !installed_anchor(guest.sent_loot.routes, anchor) || !rope_reach(*row, guest.presence.pose, false)) return false;
    auto& grip = rope_grips_[peer];
    if (grip.anchor != anchor || grip.appearance != guest.appearance) {
        grip = {guest.appearance, anchor};
        grips_changed_ = true;
    }
    return true;
}

void Session::update_rope_grips(std::uint16_t anchor) {
    if (!anchor && !requested_grip_ && rope_grips_.empty() && !grips_changed_) return;
    const auto* rope = loot_.map == local_.map ? installed_anchor(loot_.routes, anchor) : nullptr;
    if (!runs_map()) {
        // A locally installed cable can already be gripped before the owner confirms placement.
        // Sample again until the occupied row arrives, then retry only while awaiting its acknowledgment.
        if (!rope) anchor = 0;
        const auto ack = rope_grips_.find(local_id_);
        if (anchor == requested_grip_ && (!anchor || now_ms_ < retry_grip_ ||
            (ack != rope_grips_.end() && ack->second.anchor == anchor))) return;
        if (!map_viewer_ready() || !latest_local_pose_ || !local_.level || local_.campaign == Campaign::unknown ||
            !map_appearance(remote_enemy_owner())) return;
        if (anchor) send_interaction_pose();
        auto bytes = packet(Kind::rope_grip);
        append(bytes, local_.epoch);
        append(bytes, local_.map);
        append(bytes, advance(route_serial_));
        append(bytes, anchor);
        if (send_map_event(host_peer_, std::move(bytes))) {
            requested_grip_ = anchor;
            retry_grip_ = now_ms_ + 750;
            rope_grips_.erase(local_id_);
        }
        return;
    }

    const auto self = rope_grips_.find(local_id_);
    const bool attached = self != rope_grips_.end() && self->second.anchor == anchor;
    if (!rope || !latest_local_pose_ || !rope_reach(*rope, *latest_local_pose_, attached)) release_grip(local_id_);
    else if (!attached) {
        rope_grips_[local_id_] = {0, anchor};
        grips_changed_ = true;
    }
    auto& viewers = map_viewers();
    for (auto it = rope_grips_.begin(); it != rope_grips_.end();) {
        const auto [peer, grip] = *it++;
        if (peer == local_id_) continue;
        const auto member = viewers.find(peer);
        const auto* row = installed_anchor(loot_.routes, grip.anchor);
        if (!row || member == viewers.end() || member->second.appearance != grip.appearance ||
            member->second.pending_restore_serial) { release_grip(peer); continue; }
        const auto& presence = member->second.presence;
        const auto source = replicas_.find(peer);
        const auto* pose = role_ == SessionRole::host ? &presence.pose :
            source != replicas_.end() && source->second.epoch == grip.appearance ? &source->second.pose : nullptr;
        if (presence.map != local_.map || presence.level != local_.level || presence.campaign != local_.campaign ||
            !pose || !rope_reach(*row, *pose, true)) release_grip(peer);
    }
    if (!grips_changed_) return;
    grips_changed_ = false;
    for (auto& [peer, guest] : viewers) {
        if (guest.loot_revision && !guest.enemy_owner_generation && guest.presence.map == local_.map &&
            guest.presence.campaign == local_.campaign) send_routes(peer, guest);
    }
}

bool Session::submit_route(const RouteRequest& request) {
    const auto* row = witnessed_route(loot_, request);
    if (!map_viewer_ready() || !latest_local_pose_ || overflowed_ || !map_appearance(remote_enemy_owner()) ||
        request.map != local_.map || !row) return false;
    send_interaction_pose();
    auto bytes = packet(Kind::route_request);
    append(bytes, local_.epoch);
    append(bytes, request.map);
    append(bytes, advance(route_serial_));
    append(bytes, request.index);
    append(bytes, request.from);
    append(bytes, request.to);
    if (!send_map_event(host_peer_, std::move(bytes))) return false;
    if (role_ == SessionRole::host && row->kind == RouteKind::rope) {
        auto& map = enemy_maps_.at({local_.campaign, local_.map});
        map.host_rope_intent = request;
        map.host_rope_until = now_ms_ + 3000;
    }
    return true;
}

void Session::receive_route_request(PeerId peer, Guest& guest, const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    RouteRequest request;
    std::uint32_t epoch{}, serial{};
    if (!runs_map() || !local_.map || !guest.appearance || guest.pending_restore_serial ||
        guest.presence.map != local_.map || guest.presence.level != local_.level ||
        guest.presence.campaign != local_.campaign || now_ms_ - guest.pose_at > LootClaimPoseAgeMs ||
        now_ms_ < guest.next_route_request || route_requests_.size() >= MaxGuests ||
        !reader.read(epoch) || epoch != guest.presence.epoch || !reader.read(request.map) || request.map != local_.map ||
        !reader.read(serial) || !newer_epoch(serial, guest.route_request) || !reader.read(request.index) ||
        !reader.read(request.from) || !reader.read(request.to) || !reader.empty()) return;
    const auto* row = witnessed_route(loot_, request);
    const auto* sent = witnessed_route(guest.sent_loot, request);
    if (!row || !sent || !(*row == *sent) || (row->kind == RouteKind::door &&
        !loot_tool_ready(LootKind::ore, guest.presence.held_item.get(), guest.checkpoint ? guest.checkpoint->stock.get() : nullptr))) return;
    guest.route_request = serial;
    guest.next_route_request = now_ms_ + 150;
    route_requests_.push_back({request, peer, guest.appearance, guest.presence.pose, row->kind, now_ms_ + LootClaimPoseAgeMs});
}

std::vector<GuestRouteRequest> Session::take_routes() { return std::exchange(route_requests_, {}); }
