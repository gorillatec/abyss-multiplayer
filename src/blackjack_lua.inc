BlackjackMailbox blackjack_mailbox;

std::string blackjack_peer_id(PeerId peer) {
    return peer ? std::to_string(peer) : std::string{};
}

int blackjack_lua_status(const RC::LuaMadeSimple::Lua& lua) {
    const auto [status, scope] = blackjack_mailbox.status();
    lua.set_string(status.role == SessionRole::host ? "host" : status.role == SessionRole::guest ? "guest" : "idle");
    lua.set_string(blackjack_peer_id(status.local));
    lua.set_string(blackjack_peer_id(status.host));
    lua.set_string(std::to_string(scope));
    lua.set_bool(status.ready);
    return 5;
}

int blackjack_lua_send(const RC::LuaMadeSimple::Lua& lua) {
    bool queued = false;
    if (lua.get_stack_size() == 3 && lua.is_string(1) && lua.is_string(2) && lua.is_string(3)) {
        const std::string id(lua.get_string());
        const std::string kind(lua.get_string());
        const std::string payload(lua.get_string());
        PeerId peer{};
        const auto parsed = std::from_chars(id.data(), id.data() + id.size(), peer);
        if (parsed.ec == std::errc{} && parsed.ptr == id.data() + id.size() && peer &&
            valid_blackjack_payload(payload)) {
            if (kind == "intent") queued = blackjack_mailbox.send(peer, BlackjackEventKind::intent, payload);
            if (kind == "snapshot") queued = blackjack_mailbox.send(peer, BlackjackEventKind::snapshot, payload);
        }
    }
    lua.set_bool(queued);
    return 1;
}

int blackjack_lua_poll(const RC::LuaMadeSimple::Lua& lua) {
    const auto event = blackjack_mailbox.poll();
    if (!event) {
        lua.set_nil();
        return 1;
    }
    switch (event->kind) {
    case BlackjackEventKind::ready: lua.set_string("ready"); break;
    case BlackjackEventKind::left: lua.set_string("left"); break;
    case BlackjackEventKind::intent: lua.set_string("intent"); break;
    case BlackjackEventKind::snapshot: lua.set_string("snapshot"); break;
    }
    lua.set_string(blackjack_peer_id(event->peer));
    lua.set_integer(event->appearance);
    lua.set_number(event->pose.x);
    lua.set_number(event->pose.y);
    lua.set_number(event->pose.z);
    lua.set_string(event->payload);
    return 7;
}
