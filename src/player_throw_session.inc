/// Discard stale throws and cosmetic cues before a reconnect, map transition or replacement appearance.
void Session::clear_peer_effects(PeerId peer) {
    erase_matching(scene_cues_, [peer](const SceneCue& row) { return row.peer == peer; });
    erase_matching(throw_events_, [peer](const auto& row) { return row.peer == peer; });
    erase_matching(outbox_, [peer](const Pending& row) {
        return (row.subject == peer || row.packet.peer == peer) && (throw_packet(queued_kind(row.packet.bytes)) ||
                queued_kind(row.packet.bytes) == Kind::scene_cue);
    });
}

std::vector<PlayerThrowEvent> Session::take_throws() {
    return std::exchange(throw_events_, {});
}

bool Session::publish_throw(const PlayerThrowEvent& event) {
    if (!local_.map || event.map != local_.map || event.peer || event.appearance || !latest_local_pose_ ||
        (role_ != SessionRole::host && !(role_ == SessionRole::guest && admitted_ && host_peer_))) return false;
    auto local = event;
    local.peer = local_id_;
    local.appearance = local_appearance_;
    return relay_throw(local_, local);
}

/// Guest requests contain no sender identity. Only host deliveries carry peer and appearance.
void Session::receive_throw(PeerId sender, const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    PlayerThrowEvent event;
    std::uint32_t epoch{};
    if (!reader.read(epoch) || !epoch || !reader.read(event.map) || !event.map || !reader.read(event.id) || !event.id) return;
    Presence* source{};
    if (role_ == SessionRole::host) {
        const auto guest = guests_.find(sender);
        if (guest == guests_.end() || guest->second.pending_restore_serial ||
            guest->second.presence.epoch != epoch || guest->second.presence.map != event.map) return;
        event.peer = sender;
        event.appearance = guest->second.appearance;
        source = &guest->second.presence;
    } else {
        if (role_ != SessionRole::guest || sender != host_peer_ || !admitted_ || epoch != local_.epoch ||
            event.map != local_.map || !reader.read(event.peer) || event.peer == local_id_ ||
            !reader.read(event.appearance)) return;
        const auto remote = replicas_.find(event.peer);
        if (remote == replicas_.end() || remote->second.epoch != event.appearance) return;
        source = &remote->second;
    }
    if (static_cast<Kind>(bytes[0]) == Kind::throw_launch) {
        std::uint8_t skeletal{};
        if (!reader.read(event.item) || !reader.text(event.mesh) || event.mesh.empty() || !reader.read(skeletal) || skeletal > 1 ||
            !reader.pose(event.pose) || !reader.scalar(event.gravity, 10000) || !reader.scalar(event.scale, 10) ||
            !reader.scalar(event.pitch, 360) || !reader.scalar(event.roll, 360)) return;
        for (auto& rate : event.spin) if (!reader.scalar(rate, 7200)) return;
        event.skeletal = skeletal != 0;
        if (event.item == ShotgunAmmo) {
            std::uint8_t count{};
            if (!reader.read(count) || count >= MaxShotgunPellets) return;
            event.spread.resize(count);
            for (auto& v : event.spread)
                if (!reader.scalar(v.x, VelocityLimit) || !reader.scalar(v.y, VelocityLimit) ||
                    !reader.scalar(v.z, VelocityLimit)) return;
        }
    } else if (static_cast<Kind>(bytes[0]) == Kind::throw_stop) {
        if (!reader.empty() && (!reader.read(event.flying) || !event.flying)) return;
    } else if (static_cast<Kind>(bytes[0]) == Kind::throw_bounce) {
        if (!reader.read(event.bounce) || !event.bounce || !reader.pose(event.pose)) return;
    } else if (static_cast<Kind>(bytes[0]) == Kind::throw_landed) {
        event.landed = true;
        if (!reader.read(event.item) || !reader.scalar(event.pose.x, CoordinateLimit) ||
            !reader.scalar(event.pose.y, CoordinateLimit) || !reader.scalar(event.pose.z, CoordinateLimit) ||
            !reader.scalar(event.pose.yaw, 360) || !reader.scalar(event.pitch, 360) || !reader.scalar(event.roll, 360) ||
            !reader.scalar(event.remaining, 750) ||
            (event.remaining != 0 && !reader.scalar(event.duration, 750))) return;
    }
    if (reader.empty()) relay_throw(*source, event);
}

/// Match each correction and verified landing to one authenticated launch in this appearance.
bool Session::relay_throw(Presence& source, const PlayerThrowEvent& event) {
    const bool launch = !event.mesh.empty();
    const bool stop = !launch && !event.bounce;
    const bool terminal = stop && !event.flying;
    const bool local = event.peer == local_id_;
    auto& flights = source.flights;
    if (!event.id || overflowed_ || event.item > 65535 || (event.landed && !stop) ||
        ((event.remaining != 0 || event.duration != 0) && !event.active_device())) return false;
    if (event.flying && (!stop || event.landed)) return false;
    if (!event.spread.empty()) {
        if (!launch || !event.pellet_mask()) return false;
        const auto valid = [](Velocity v) {
            const auto speed = std::hypot(v.x, v.y, v.z);
            return speed > 0 && speed <= PelletSpeed + 1;
        };
        if (!valid(event.pose.velocity) || !std::all_of(event.spread.begin(), event.spread.end(), valid)) return false;
    }
    if (launch) {
        const auto& path = event.mesh;
        const auto leaf = path.rfind('/') + 1;
        const auto dot = path.find('.');
        const auto& p = event.pose;
        const auto& v = p.velocity;
        const bool shot = stock_ammo(event.item);
        if (shot) {
            const bool bow = stock_arrow(event.item);
            const bool delayed = !source.held_item && now_ms_ < flights.unequipped_until && flights.was_bow == bow;
            if (event.skeletal || (!delayed && !stock_ranged_weapon(source.held_item.get(), bow))) return false;
            // Flash and bone ammunition use the ordinary round mesh.
            const auto id = event.item == 3105 || event.item == 3106 ? 3101u : event.item;
            const auto folder = std::to_string(id) + (bow ? "Arrow" : "Bullet");
            const auto mesh = "S_" + folder + (bow ? "" : "0" + std::to_string(id - 3100));
            if (path != "/Game/MadeInAbyss/Items/" + folder + "/" + mesh + "." + mesh) return false;
        }
        if (!newer_epoch(event.id, flights.latest) || !valid_stock_path(path) ||
            path.rfind("/Game/MadeInAbyss/Items/", 0) != 0 || path.find("//") != path.npos ||
            dot <= leaf || !same_stock_name(path.substr(leaf, dot - leaf), path.substr(dot + 1)) ||
            !valid_sample(p) || !valid_scalar(std::hypot(v.x, v.y, v.z), stock_round(event.item) ? 10001.f : 8000.f) ||
            !valid_scalar(event.gravity, 10000) || !(event.scale >= 0.01f && event.scale <= 10) ||
            !valid_scalar(event.pitch, 360) || !valid_scalar(event.roll, 360) ||
            !std::all_of(event.spin.begin(), event.spin.end(), [](float rate) { return valid_scalar(rate, 7200); })) return false;
        if (role_ == SessionRole::host && !local &&
            (now_ms_ < flights.next_launch || std::hypot(p.x - source.pose.x, p.y - source.pose.y, p.z - source.pose.z) > 500.f))
            return false;
    }
    auto slot = std::find_if(flights.active.begin(), flights.active.end(), [&](const auto& row) {
        return launch ? row.expires <= now_ms_ : row.id == event.id && row.expires > now_ms_;
    });
    if (slot == flights.active.end()) return false;
    // Only a strict subset of the currently flying pellets can survive a partial stop.
    if (event.flying && (event.flying == slot->flying || (event.flying & ~slot->flying))) return false;
    if (!launch && stock_ammo(slot->item) && (event.landed || event.bounce)) return false;
    if (event.landed) {
        const auto& p = event.pose;
        if (!event.item || event.item != slot->item || !valid_sample(p) || !valid_scalar(p.yaw, 360) ||
            !valid_scalar(event.pitch, 360) || !valid_scalar(event.roll, 360) ||
            std::hypot(p.x - slot->origin[0], p.y - slot->origin[1], p.z - slot->origin[2]) > 20000.f) return false;
    }
    if (event.bounce) {
        const auto& p = event.pose;
        if (launch || event.bounce <= slot->bounce || event.bounce > MaxThrowBounces || !valid_sample(p) ||
            !valid_scalar(std::hypot(p.velocity.x, p.velocity.y, p.velocity.z), 8000) ||
            (role_ == SessionRole::host && !local &&
             std::hypot(p.x - source.pose.x, p.y - source.pose.y, p.z - source.pose.z) > 20000.f)) return false;
    }
    const bool host = role_ == SessionRole::host;
    const auto visible = [&](const Presence& viewer) {
        return viewer.map == event.map && viewer.level == source.level && viewer.campaign == source.campaign;
    };
    const bool display = !local && (!host || visible(local_));
    const auto eligible = [&](const auto& peer) {
        return peer.first != event.peer && !peer.second.pending_restore_serial && !overloaded_.count(peer.first) &&
               visible(peer.second.presence);
    };
    const auto viewers = host ? static_cast<std::size_t>(std::count_if(guests_.begin(), guests_.end(), eligible)) :
                                 static_cast<std::size_t>(local);
    if (!viewers && !display) return false;
    if (display && throw_events_.size() >= (terminal ? MaxThrowEvents : MaxThrowEvents / 2)) return false;
    if (viewers) {
        // Allow a simultaneous party burst while reserving one stop per possible in-flight broadcast.
        const auto capacity = host ? HostOutboxLimit : GuestOutboxLimit;
        const auto burst = host ? MaxGuests * MaxPlayers : MaxPlayerThrows;
        const auto reserve = !terminal ? (host ? MaxGuests * MaxPlayers * MaxPlayerThrows : MaxPlayerThrows) : 0;
        const auto queued = std::count_if(outbox_.begin(), outbox_.end(), [](const Pending& row) {
            return throw_packet(queued_kind(row.packet.bytes));
        });
        if (outbox_.size() + viewers + reserve > capacity ||
            (!terminal && static_cast<std::size_t>(queued) + viewers > burst)) return false;
    }
    if (launch) {
        const auto lifetime = event.item == ShotgunAmmo ? PelletLifetimeMs + ProjectileStopGraceMs : ThrowLifetimeMs;
        *slot = {event.id, now_ms_ + lifetime, 0, event.item, {event.pose.x, event.pose.y, event.pose.z}, event.pellet_mask()};
        flights.unequipped_until = 0;
        flights.latest = event.id;
        flights.next_launch = now_ms_ + 100;
    } else if (event.bounce) slot->bounce = event.bounce;
    else if (event.flying) slot->flying = event.flying;
    else *slot = {};
    if (display) throw_events_.push_back(event);
    if (!viewers) return display;

    const auto send = [&](PeerId viewer, std::uint32_t epoch) {
        auto bytes = packet(launch ? Kind::throw_launch : event.bounce ? Kind::throw_bounce :
                            event.landed ? Kind::throw_landed : Kind::throw_stop);
        append(bytes, epoch);
        append(bytes, event.map);
        append(bytes, event.id);
        if (host) {
            append(bytes, event.peer);
            append(bytes, event.appearance);
        }
        if (launch) {
            append(bytes, event.item);
            append_text(bytes, event.mesh);
            append(bytes, static_cast<std::uint8_t>(event.skeletal));
            append_pose(bytes, event.pose);
            for (const float n : {event.gravity, event.scale, event.pitch, event.roll}) append_scalar(bytes, n);
            for (const float n : event.spin) append_scalar(bytes, n);
            if (event.item == ShotgunAmmo) {
                append(bytes, static_cast<std::uint8_t>(event.spread.size()));
                for (const auto& v : event.spread)
                    for (const float n : {v.x, v.y, v.z}) append_scalar(bytes, n);
            }
        } else if (event.flying) {
            append(bytes, event.flying);
        } else if (event.bounce) {
            append(bytes, event.bounce);
            append_pose(bytes, event.pose);
        } else if (event.landed) {
            append(bytes, event.item);
            for (const float n : {event.pose.x, event.pose.y, event.pose.z, event.pose.yaw, event.pitch, event.roll, event.remaining})
                append_scalar(bytes, n);
            if (event.remaining > 0) append_scalar(bytes, event.duration);
        }
        return enqueue(viewer, true, std::move(bytes), event.peer);
    };
    if (!host) return send(host_peer_, local_.epoch);
    for (const auto& peer : guests_)
        if (eligible(peer)) send(peer.first, peer.second.presence.epoch);
    return true;
}
