/// Bridges each isolated UE4SS Lua environment to the game-thread channel mailbox.
ModChannelMailbox mod_channels;
std::map<lua_State*, ModChannelMailbox::Owner> mod_channel_owners;
ModChannelMailbox::Owner next_mod_channel_owner{};

/// Reads a positive handle from the front of the Lua stack.
ModChannelMailbox::Handle read_mod_channel_handle(const RC::LuaMadeSimple::Lua& lua) {
    if (!lua.is_integer()) return 0;
    const auto handle = lua.get_integer();
    if (handle <= 0 || handle > std::numeric_limits<ModChannelMailbox::Handle>::max()) return 0;
    return static_cast<ModChannelMailbox::Handle>(handle);
}

/// Keeps Steam IDs as decimal strings to preserve their full precision in Lua.
std::string mod_channel_peer_id(PeerId peer) {
    return peer ? std::to_string(peer) : std::string{};
}

/// Checks the requested name/version and binds it to this Lua mod's lifetime.
int lua_mod_channel_open(const RC::LuaMadeSimple::Lua& lua) {
    if (lua.get_stack_size() != 3 || !lua.is_integer(1) || !lua.is_string(2) || !lua.is_integer(3)) {
        lua.set_nil();
        return 1;
    }
    const auto owner = read_mod_channel_handle(lua);
    const std::string name(lua.get_string());
    const auto version = lua.get_integer();
    const auto handle = owner && version > 0 && version <= std::numeric_limits<std::uint16_t>::max()
        ? mod_channels.open({name, static_cast<std::uint16_t>(version)}, owner) : 0;
    if (handle) lua.set_integer(handle);
    else lua.set_nil();
    return 1;
}

/// Reports the current connection and scope for this channel.
int lua_mod_channel_status(const RC::LuaMadeSimple::Lua& lua) {
    const auto [status, scope] = mod_channels.status(read_mod_channel_handle(lua));
    lua.set_string(status.role == SessionRole::host ? "host" : status.role == SessionRole::guest ? "guest" : "idle");
    lua.set_string(mod_channel_peer_id(status.local));
    lua.set_string(mod_channel_peer_id(status.host));
    lua.set_string(std::to_string(scope));
    lua.set_bool(status.ready);
    return 5;
}

/// Accepts host snapshots and guest intents for already negotiated peers.
int lua_mod_channel_send(const RC::LuaMadeSimple::Lua& lua) {
    bool queued = false;
    if (lua.get_stack_size() == 4 && lua.is_integer(1) && lua.is_string(2) && lua.is_string(3) && lua.is_string(4)) {
        const auto handle = read_mod_channel_handle(lua);
        const auto id = lua.get_string();
        PeerId peer{};
        const auto parsed = std::from_chars(id.data(), id.data() + id.size(), peer);
        if (parsed.ec == std::errc{} && parsed.ptr == id.data() + id.size() && peer) {
            const auto kind = lua.get_string();
            const auto payload = lua.get_string();
            if (kind == "intent") queued = mod_channels.send(handle, peer, ModChannelEventKind::intent, payload);
            if (kind == "snapshot") queued = mod_channels.send(handle, peer, ModChannelEventKind::snapshot, payload);
        }
    }
    lua.set_bool(queued);
    return 1;
}

/// Reports network messages and the lifetime of the authenticated peer they belong to.
int lua_mod_channel_poll(const RC::LuaMadeSimple::Lua& lua) {
    const auto event = mod_channels.poll(read_mod_channel_handle(lua));
    if (!event) {
        lua.set_nil();
        return 1;
    }
    switch (event->kind) {
    case ModChannelEventKind::ready: lua.set_string("ready"); break;
    case ModChannelEventKind::left: lua.set_string("left"); break;
    case ModChannelEventKind::intent: lua.set_string("intent"); break;
    case ModChannelEventKind::snapshot: lua.set_string("snapshot"); break;
    }
    lua.set_string(mod_channel_peer_id(event->peer));
    lua.set_integer(event->appearance);
    lua.set_number(event->pose.x);
    lua.set_number(event->pose.y);
    lua.set_number(event->pose.z);
    lua.set_string(event->payload);
    return 7;
}

/// Holds native handles in Lua closures. Validate full Lua strings before UE4SS reads them.
constexpr std::string_view ModChannelLuaApi = R"lua(
local open, status, send, poll = __AbyssMPOpen, __AbyssMPStatus, __AbyssMPSend, __AbyssMPPoll
__AbyssMPOpen, __AbyssMPStatus, __AbyssMPSend, __AbyssMPPoll = nil, nil, nil, nil

AbyssMultiplayer = {
    ApiVersion = 1,
    OpenChannel = function(name, version)
        if type(name) ~= "string" or #name > 64 or name:find("%z") then return nil end
        local handle = open(owner, name, version)
        if not handle then return nil end
        return {
            Status = function() return status(handle) end,
            Send = function(peer, kind, payload)
                if type(peer) ~= "string" or #peer > 20 or not peer:match("^%d+$") then return false end
                if kind ~= "intent" and kind ~= "snapshot" then return false end
                if type(payload) ~= "string" or #payload == 0 or #payload > 2048 or payload:find("[^ -~]") then
                    return false
                end
                return send(handle, peer, kind, payload)
            end,
            Poll = function() return poll(handle) end,
        }
    end,
}
)lua";

/// UE4SS calls this before the Lua mod's main script begins.
void register_mod_channel_lua(const RC::LuaMadeSimple::Lua& lua) {
    const auto [entry, inserted] = mod_channel_owners.try_emplace(lua.get_lua_state(), 0);
    if (!inserted) return;
    entry->second = ++next_mod_channel_owner;
    lua.register_function("__AbyssMPOpen", lua_mod_channel_open);
    lua.register_function("__AbyssMPStatus", lua_mod_channel_status);
    lua.register_function("__AbyssMPSend", lua_mod_channel_send);
    lua.register_function("__AbyssMPPoll", lua_mod_channel_poll);
    const auto code = "local owner = " + std::to_string(entry->second) + "\n" + std::string(ModChannelLuaApi);
    lua.execute_string(std::string_view(code));
}

/// Unloading one Lua mod revokes its channel handles and their pending messages.
void unregister_mod_channel_lua(const RC::LuaMadeSimple::Lua& lua) {
    const auto entry = mod_channel_owners.find(lua.get_lua_state());
    if (entry == mod_channel_owners.end()) return;
    mod_channels.close_owner(entry->second);
    mod_channel_owners.erase(entry);
}
