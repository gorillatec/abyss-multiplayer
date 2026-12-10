#pragma once

#include "session.hpp"

#include <algorithm>
#include <iterator>
#include <mutex>

namespace abyss {

/// Gives Lua bounded queues. Only the multiplayer update thread calls into Session.
class ModChannelMailbox {
public:
    using Handle = std::uint32_t;
    using Owner = std::uint32_t;

    /// One loaded Lua mod owns a name locally, including any versions it opens.
    Handle open(const ModChannelKey& key, Owner owner = 0) {
        if (!valid_mod_channel_key(key)) return 0;
        const std::lock_guard lock(mutex_);
        for (const auto& [handle, channel] : channels_) {
            if (channel.key.name != key.name) continue;
            if (channel.owner != owner) return 0;
            if (channel.key == key) return handle;
        }
        if (channels_.size() >= MaxModChannels) return 0;
        const auto handle = ++next_handle_;
        channels_.emplace(handle, Channel{key, owner});
        active_.insert(key);
        return handle;
    }

    /// Retires a local channel without disturbing any other add-on.
    void close(Handle handle) {
        const std::lock_guard lock(mutex_);
        if (const auto channel = channels_.find(handle); channel != channels_.end()) erase(channel);
    }

    /// Discards every channel owned by a Lua mod when its state unloads.
    void close_owner(Owner owner) {
        const std::lock_guard lock(mutex_);
        for (auto channel = channels_.begin(); channel != channels_.end();) {
            channel = channel->second.owner == owner ? erase(channel) : std::next(channel);
        }
    }

    /// Retains registrations across Steam sessions while invalidating their previous scopes.
    void reset() {
        const std::lock_guard lock(mutex_);
        for (auto& [handle, channel] : channels_) channel.reset();
    }

    /// Returns the current lobby role and scope for an open channel.
    std::pair<ModChannelStatus, std::uint64_t> status(Handle handle) {
        const std::lock_guard lock(mutex_);
        const auto channel = channels_.find(handle);
        if (channel == channels_.end()) return {};
        return {channel->second.status, channel->second.scope};
    }

    /// Queues a reliable message for the peer's current negotiated appearance.
    bool send(Handle handle, PeerId peer, ModChannelEventKind kind, std::string_view payload) {
        if (!valid_mod_channel_payload(payload)) return false;
        const std::lock_guard lock(mutex_);
        const auto channel = channels_.find(handle);
        if (channel == channels_.end()) return false;
        auto& route = channel->second;
        if (!route.status.ready || route.commands.size() >= MaxModChannelInbox) return false;
        std::uint32_t appearance{};
        if (route.status.role == SessionRole::guest && kind == ModChannelEventKind::intent && peer == route.status.host) {
            appearance = route.status.host_appearance;
        } else if (route.status.role == SessionRole::host && kind == ModChannelEventKind::snapshot) {
            const auto ready = route.negotiated.find(peer);
            if (ready != route.negotiated.end()) appearance = ready->second;
        }
        if (!appearance) return false;
        route.commands.push_back({peer, appearance, kind, std::string(payload)});
        return true;
    }

    /// Removes one event from the channel's Lua inbox.
    std::optional<ModChannelEvent> poll(Handle handle) {
        const std::lock_guard lock(mutex_);
        const auto channel = channels_.find(handle);
        if (channel == channels_.end() || channel->second.events.empty()) return std::nullopt;
        auto& events = channel->second.events;
        auto event = std::move(events.front());
        events.pop_front();
        return event;
    }

    /// Updates registered capabilities and moves a bounded batch per channel.
    void pump(Session& session) {
        const std::lock_guard lock(mutex_);
        for (const auto& key : closed_) session.close_mod_channel(key);
        closed_.clear();
        session.set_mod_channels(active_);
        for (auto& [handle, channel] : channels_) {
            const auto current = session.mod_channel_status(channel.key);
            const auto& previous = channel.status;
            if (current.role != previous.role || current.local != previous.local || current.host != previous.host ||
                current.epoch != previous.epoch || current.host_appearance != previous.host_appearance ||
                current.ready != previous.ready || current.generation != previous.generation) {
                channel.reset();
                channel.status = current;
            }
            for (auto& event : session.take_mod_channel_events(channel.key)) {
                channel.accept(std::move(event));
            }
            if (channel.events.size() >= 2 * MaxModChannelInbox) {
                // An unattended inbox forces a fresh scope for this channel only.
                channel.reset();
                session.close_mod_channel(channel.key);
                continue;
            }
            // Keep one busy add-on from consuming the shared reliable budget in one update.
            constexpr std::size_t SendBatch = 4;
            for (std::size_t sent = 0; sent < SendBatch && !channel.commands.empty(); ++sent) {
                const auto& command = channel.commands.front();
                const auto result = session.send_mod_channel(channel.key, command.peer, command.appearance,
                                                             command.kind, command.payload);
                if (result == ModChannelSendResult::retry) break;
                channel.commands.pop_front();
            }
        }
    }

private:
    /// Holds a message until there is room in the stock reliable outbox.
    struct Command {
        PeerId peer{};
        std::uint32_t appearance{};
        ModChannelEventKind kind{};
        std::string payload;
    };

    /// Isolates a channel's queues and ready peers from other local add-ons.
    struct Channel {
        ModChannelKey key;
        Owner owner{};
        ModChannelStatus status{};
        std::uint64_t scope{};
        std::map<PeerId, std::uint32_t> negotiated;
        std::deque<ModChannelEvent> events;
        std::deque<Command> commands;

        /// Invalidates traffic when the map, lobby, or negotiation changes.
        void reset() {
            status = {};
            ++scope;
            negotiated.clear();
            events.clear();
            commands.clear();
        }

        /// Keeps Lua's view of ready appearances aligned with the session.
        void accept(ModChannelEvent event) {
            if (event.kind == ModChannelEventKind::left) {
                const auto ready = negotiated.find(event.peer);
                if (ready != negotiated.end() && ready->second == event.appearance) negotiated.erase(ready);
                const auto stale = [&](const auto& old) {
                    return old.peer == event.peer && old.appearance == event.appearance;
                };
                commands.erase(std::remove_if(commands.begin(), commands.end(), stale), commands.end());
                events.erase(std::remove_if(events.begin(), events.end(), stale), events.end());
            } else if (event.kind == ModChannelEventKind::ready && status.role == SessionRole::host) {
                negotiated.insert_or_assign(event.peer, event.appearance);
            }
            events.push_back(std::move(event));
        }
    };

    /// Defers session teardown to the update thread, even for a same-key reopen.
    auto erase(std::map<Handle, Channel>::iterator channel) -> std::map<Handle, Channel>::iterator {
        closed_.insert(channel->second.key);
        active_.erase(channel->second.key);
        return channels_.erase(channel);
    }

    std::mutex mutex_;
    Handle next_handle_{};
    std::map<Handle, Channel> channels_;
    std::set<ModChannelKey> active_;
    std::set<ModChannelKey> closed_;
};

} // namespace abyss
