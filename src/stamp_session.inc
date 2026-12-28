// One 99-slot board belongs to the lobby host across all map ownership changes.
// Send a sparse, reliable snapshot on join and edits. The guest can propose a
// single add or remove, never a replacement table or a story marker.
namespace {
void write_stamp(std::vector<std::uint8_t>& out, std::uint8_t slot, const MapStamp& s) {
    append(out, slot);
    append(out, static_cast<std::uint8_t>(s.level));
    append(out, s.type);
    for (float x : s.point) append_scalar(out, x);
}

bool read_stamp(Reader& reader, std::uint8_t& slot, MapStamp& s) {
    std::uint8_t level{};
    if (!reader.read(slot) || slot >= StampBoard{}.size() || !reader.read(level) || !reader.read(s.type)) return false;
    s.level = level;
    for (float& x : s.point) if (!reader.scalar(x, CoordinateLimit)) return false;
    return valid_stamp(s);
}
}

void Session::seed_stamps(const StampBoard& saved) {
    if (role_ != SessionRole::host || stamps_) return;
    for (const auto& s : saved) if (s.type && !valid_stamp(s)) return;
    stamps_ = std::make_shared<const StampBoard>(saved);
    advance(stamp_revision_);
}

bool Session::apply_stamp(const StampEdit& edit) {
    const auto& board = *stamps_;
    std::size_t slot = edit.slot;
    if (edit.remove) {
        if (board[slot] != edit.stamp) return false; // The index may have been reused.
    } else {
        if (std::ranges::find(board, edit.stamp) != board.end()) return false;
        // Simultaneous additions can have the same proposed slot.
        if (board[slot].type) {
            const auto empty = std::ranges::find(board, 0, &MapStamp::type);
            if (empty == board.end()) return false;
            slot = static_cast<std::size_t>(empty - board.begin());
        }
    }
    auto next = std::make_shared<StampBoard>(board);
    (*next)[slot] = edit.remove ? MapStamp{} : edit.stamp;
    stamps_ = std::move(next);
    advance(stamp_revision_);
    return true;
}

bool Session::edit_stamp(const StampEdit& edit) {
    if (!stamps_ || !valid_stamp(edit.stamp) || edit.slot >= stamps_->size() ||
        (edit.remove ? (*stamps_)[edit.slot] != edit.stamp : (*stamps_)[edit.slot].type != 0)) return false;
    if (role_ == SessionRole::host) return apply_stamp(edit);
    if (!guest_admitted() || !host_peer_ || !local_.map || overflowed_ || outbox_.size() >= GuestOutboxLimit / 2)
        return false;
    auto bytes = packet(Kind::stamp_request);
    append(bytes, local_.epoch);
    auto serial = stamp_request_;
    append(bytes, advance(serial));
    append(bytes, static_cast<std::uint8_t>(edit.remove));
    write_stamp(bytes, edit.slot, edit.stamp);
    if (!enqueue(host_peer_, true, std::move(bytes))) return false;
    stamp_request_ = serial;
    return true;
}

void Session::send_stamps(PeerId peer, Guest& guest) {
    if (overflowed_ || outbox_.size() >= HostOutboxLimit - 1) return;
    auto bytes = packet(Kind::stamp_board);
    append(bytes, stamp_revision_);
    append(bytes, guest.stamp_request);
    for (std::size_t i = 0; i < stamps_->size(); ++i)
        if (const auto& s = (*stamps_)[i]; s.type) write_stamp(bytes, static_cast<std::uint8_t>(i), s);
    if (enqueue(peer, true, std::move(bytes))) guest.stamp_sent = stamp_revision_;
}

void Session::receive_stamps(PeerId peer, const std::uint8_t* bytes, std::size_t size) {
    Reader reader(bytes + 1, size - 1);
    std::uint32_t revision{}, serial{};
    if (!reader.read(revision) || !revision || !reader.read(serial)) return;
    if (role_ == SessionRole::host && bytes[0] == static_cast<std::uint8_t>(Kind::stamp_request)) {
        const auto it = guests_.find(peer);
        if (!stamps_ || it == guests_.end()) return;
        auto& guest = it->second;
        // stamp_sent also becomes zero while a reply is pending. More edits can
        // arrive in the same receive batch before that board goes out.
        if ((!guest.stamp_sent && !guest.stamp_request) || !newer_epoch(serial, guest.stamp_request)) return;
        StampEdit edit{};
        std::uint8_t remove{};
        if (!reader.read(remove) || remove > 1 || !read_stamp(reader, edit.slot, edit.stamp) || !reader.empty()) return;
        edit.remove = remove != 0;
        guest.stamp_request = serial;
        // Allow the map screen's eight queued edits while retaining the 10/s
        // sustained limit. Echo even a refused serial to reconcile local edits.
        if (guest.presence.map && revision == guest.presence.epoch && !guest.pending_restore_serial &&
            guest.next_stamp <= now_ms_ + 700) {
            guest.next_stamp = std::max(now_ms_, guest.next_stamp) + 100;
            apply_stamp(edit);
        }
        guest.stamp_sent = 0; // Also reconcile a rejected edit with the actual host board.
    } else if (guest_admitted() && peer == host_peer_ && bytes[0] == static_cast<std::uint8_t>(Kind::stamp_board)) {
        if (serial != stamp_request_ || (revision != stamp_revision_ && !newer_epoch(revision, stamp_revision_))) return;
        StampBoard next{};
        while (!reader.empty()) {
            std::uint8_t slot{};
            MapStamp s;
            if (!read_stamp(reader, slot, s) || next[slot].type) return;
            next[slot] = s;
        }
        stamp_revision_ = revision;
        stamps_ = std::make_shared<const StampBoard>(next);
    }
}
