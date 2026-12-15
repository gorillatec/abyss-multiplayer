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
        case RouteKind::seesaw: return !request.from && request.to == 1 ? &row : nullptr;
        case RouteKind::door: return !request.from && request.to == 4 ? &row : nullptr;
        case RouteKind::domino: return !request.from && request.to <= 2 ? &row : nullptr;
        case RouteKind::block: case RouteKind::mirror: return request.to && request.to <= 64 ? &row : nullptr;
        default: return nullptr;
        }
    }
    return nullptr;
}

} // namespace

/// Keep route changes off both stock movement packets and the existing pickup wire format.
void Session::send_routes(PeerId peer, Guest& guest) {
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
    if (send_map_event(peer, std::move(bytes))) guest.sent_loot.routes = loot_.routes;
}

void Session::receive_routes(const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t epoch{}, serial{};
    MapId map{};
    std::uint8_t count{};
    if (!admitted_ || !local_.map || !local_.level || local_.campaign == Campaign::unknown ||
        !loot_revision_ || !reader.read(epoch) || epoch != local_.epoch ||
        !reader.read(map) || map != loot_.map || map != local_.map || !reader.read(serial) ||
        !newer_epoch(serial, route_received_) || !reader.read(count) || count > MaxRouteStates) return;
    std::vector<RouteState> rows(count);
    for (auto& row : rows) {
        if (!reader.read(row.index) || !reader.read(row.kind) || !reader.read(row.value) || !reader.read(row.phase)) return;
        if (row.kind == RouteKind::seesaw || row.phase)
            for (auto& axis : row.mesh) if (!reader.read(axis)) return;
    }
    if (!reader.empty() || !valid_routes(rows)) return;
    route_received_ = serial;
    loot_.routes = rows;
    displayed_loot_.routes = std::move(rows);
}

bool Session::submit_route(const RouteRequest& request) {
    if (role_ != SessionRole::guest || !admitted_ || !host_peer_ || !latest_local_pose_ || overflowed_ ||
        !replicas_.count(assigned_enemy_generation_ ? assigned_enemy_owner_ : host_peer_) ||
        request.map != local_.map || !witnessed_route(loot_, request)) return false;
    send_interaction_pose();
    auto bytes = packet(Kind::route_request);
    append(bytes, local_.epoch);
    append(bytes, request.map);
    append(bytes, advance(route_serial_));
    append(bytes, request.index);
    append(bytes, request.from);
    append(bytes, request.to);
    return send_map_event(host_peer_, std::move(bytes));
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
