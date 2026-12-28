/// A presentation event has no ability, inventory, actor path or arbitrary effect supplied by a peer.
/// One reliable, ordered event is enough. Receivers resolve all assets from their local game.
std::vector<SceneCue> Session::take_scene_cues() { return std::exchange(scene_cues_, {}); }

bool Session::publish_scene_cue(SceneCue cue) {
    if (!local_.map || cue.map != local_.map || !latest_local_pose_ || cue.peer ||
        (role_ != SessionRole::host && !(role_ == SessionRole::guest && admitted_ && host_peer_))) return false;
    cue.peer = local_id_;
    cue.appearance = local_appearance_;
    cue.generation = enemy_owner_generation();
    cue.serial = local_.last_cue + 1;
    if (!cue.serial) ++cue.serial;
    return route_scene_cue(local_, cue);
}

void Session::receive_scene_cue(PeerId sender, const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    SceneCue cue{};
    std::uint32_t visit{};
    std::uint8_t kind{};
    if (!reader.read(visit) || !visit || !reader.read(cue.map) || !cue.map || !reader.read(cue.generation) ||
        !reader.read(cue.serial) || !cue.serial || !reader.read(kind)) return;
    cue.kind = static_cast<SceneCueKind>(kind);
    Presence* source{};
    if (role_ == SessionRole::host) {
        const auto guest = guests_.find(sender);
        if (guest == guests_.end() || guest->second.pending_restore_serial ||
            guest->second.presence.epoch != visit || guest->second.enemy_owner_generation != cue.generation) return;
        source = &guest->second.presence;
        cue.peer = sender;
        cue.appearance = guest->second.appearance;
    } else {
        if (role_ != SessionRole::guest || !admitted_ || sender != host_peer_ || visit != local_.epoch ||
            cue.map != local_.map || cue.generation != assigned_enemy_generation_ ||
            !reader.read(cue.peer) || cue.peer == local_id_ || !reader.read(cue.appearance)) return;
        const auto from = replicas_.find(cue.peer);
        if (from == replicas_.end() || from->second.epoch != cue.appearance) return;
        source = &from->second;
    }
    if (!reader.scalar(cue.position.x, CoordinateLimit) || !reader.scalar(cue.position.y, CoordinateLimit) ||
        !reader.scalar(cue.position.z, CoordinateLimit)) return;
    if (cue.kind == SceneCueKind::mine && (!reader.read(cue.node) || !reader.read(cue.stage))) return;
    if (cue.kind == SceneCueKind::pollen && !reader.read(cue.stage)) return;
    if (cue.kind == SceneCueKind::bamboo && (!reader.read(cue.placement) || !reader.read(cue.stage))) return;
    if (cue.kind == SceneCueKind::enemy_burst && (!reader.read(cue.enemy) || !reader.read(cue.stage) ||
        !reader.scalar(cue.position.yaw, YawLimit) || !reader.scalar(cue.pitch, 360.f) || !reader.scalar(cue.roll, 360.f))) return;
    if (reader.empty()) route_scene_cue(*source, cue);
}

bool Session::route_scene_cue(Presence& source, const SceneCue& cue) {
    if (source.map != cue.map || !newer_epoch(cue.serial, source.last_cue) || !valid_sample(cue.position) ||
        (cue.kind != SceneCueKind::roar && cue.kind != SceneCueKind::blast &&
         cue.kind != SceneCueKind::mine && cue.kind != SceneCueKind::enemy_burst && cue.kind != SceneCueKind::pollen &&
         cue.kind != SceneCueKind::bamboo)) return false;
    if (cue.kind == SceneCueKind::bamboo && (!cue.placement || cue.stage > 2)) return false;
    if (cue.kind == SceneCueKind::pollen && cue.stage >= 6) return false;
    const bool mining = cue.kind == SceneCueKind::mine;
    if (mining && (!cue.node || cue.node >= GlassRockIndexBit || !cue.stage || cue.stage > 8)) return false;
    const bool host = role_ == SessionRole::host;
    const bool local = cue.peer == local_id_;
    const auto* roster = &enemy_feed_.view;
    if (host) {
        const auto found = enemy_maps_.find({source.campaign, source.map});
        if (found == enemy_maps_.end() || found->second.retrying || found->second.handoff) return false;
        const bool owner = found->second.owner == cue.peer;
        if (owner && !local) roster = &found->second.feed.view;
        // A guest can report only a nearby native mining strike. Only the simulator can report enemy events.
        if (!owner && (!mining || !close_to_mining(source.pose, cue.position))) return false;
        if (!local && !owner && now_ms_ < source.next_mine_cue) return false;
        if (!owner) source.next_mine_cue = now_ms_ + 100;
    } else if (!mining && (local ? !local_enemy_owner() : remote_enemy_owner() != cue.peer)) return false;
    if (cue.kind == SceneCueKind::enemy_burst) {
        // The simulator can be a guest on another map. Verify against that
        // visit's living roster before relaying one visual to its viewers.
        if (!cue.enemy || cue.stage >= std::size(StockBursts) || !valid_scalar(cue.pitch, 360.f) ||
            !valid_scalar(cue.roll, 360.f) || roster->map != cue.map ||
            std::none_of(roster->enemies.begin(), roster->enemies.end(), [&](const auto& row) {
                return row.id == cue.enemy && row.mesh == StockBursts[cue.stage].mesh && row.health.current > 0 &&
                    std::hypot(row.pose.x - cue.position.x, row.pose.y - cue.position.y, row.pose.z - cue.position.z) <= 2000.f;
            })) return false;
    }
    if (source.cue_window + 1000 <= now_ms_) {
        source.cue_window = now_ms_;
        source.cue_count = 0;
    }
    if (source.cue_count >= MaxSceneCues) return false;
    ++source.cue_count;
    source.last_cue = cue.serial;

    const auto send = [&](PeerId viewer, std::uint32_t epoch) {
        // Leave room for gameplay, even when the recipient is stalled during travel.
        if (outbox_.size() >= (host ? HostOutboxLimit : GuestOutboxLimit) / 2) return false;
        auto bytes = packet(Kind::scene_cue);
        append(bytes, epoch);
        append(bytes, cue.map);
        append(bytes, cue.generation);
        append(bytes, cue.serial);
        append(bytes, static_cast<std::uint8_t>(cue.kind));
        if (host) {
            append(bytes, cue.peer);
            append(bytes, cue.appearance);
        }
        for (const float n : {cue.position.x, cue.position.y, cue.position.z}) append_scalar(bytes, n);
        if (cue.kind == SceneCueKind::enemy_burst) {
            append(bytes, cue.enemy);
            append(bytes, cue.stage);
            for (const float angle : {cue.position.yaw, cue.pitch, cue.roll}) append_scalar(bytes, angle);
        } else if (cue.kind == SceneCueKind::pollen) {
            append(bytes, cue.stage);
        } else if (cue.kind == SceneCueKind::bamboo) {
            append(bytes, cue.placement);
            append(bytes, cue.stage);
        } else if (mining) {
            append(bytes, cue.node);
            append(bytes, cue.stage);
        }
        return enqueue(viewer, true, std::move(bytes), cue.peer);
    };
    if (!host && local) return send(host_peer_, local_.epoch);
    const auto matches = [&](const Presence& viewer) {
        return viewer.map == source.map && viewer.campaign == source.campaign && viewer.level == source.level;
    };
    if (host) {
        for (const auto& [id, guest] : guests_) {
            if (id != cue.peer && !guest.pending_restore_serial && matches(guest.presence)) send(id, guest.presence.epoch);
        }
    }
    if (!local && (!host || matches(local_)) && scene_cues_.size() < MaxSceneCues)
        scene_cues_.push_back(cue);
    return true;
}
