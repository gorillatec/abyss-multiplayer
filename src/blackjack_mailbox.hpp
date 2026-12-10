#pragma once

#include <algorithm>
#include <deque>
#include <map>
#include <mutex>

#include "session.hpp"

namespace abyss {

/// Lua only accesses bounded plain-data queues. Only the existing pump touches the session.
class BlackjackMailbox {
public:
    void activate(bool enabled) {
        const std::lock_guard lock(mutex_);
        enabled_ = enabled;
        restart_ = true;
        reset_locked();
    }

    void reset() {
        const std::lock_guard lock(mutex_);
        reset_locked();
    }

    std::pair<BlackjackStatus, std::uint64_t> status() {
        const std::lock_guard lock(mutex_);
        return {status_, scope_};
    }

    bool send(PeerId peer, BlackjackEventKind kind, std::string payload) {
        const std::lock_guard lock(mutex_);
        if (!enabled_ || !status_.ready || commands_.size() >= MaxBlackjackInbox) return false;
        std::uint32_t appearance{};
        if (status_.role == SessionRole::guest && kind == BlackjackEventKind::intent && peer == status_.host) {
            appearance = status_.host_appearance;
        } else if (status_.role == SessionRole::host && kind == BlackjackEventKind::snapshot) {
            const auto ready = negotiated_.find(peer);
            if (ready != negotiated_.end()) appearance = ready->second;
        }
        if (!appearance) return false;
        commands_.push_back({peer, appearance, kind, std::move(payload)});
        return true;
    }

    std::optional<BlackjackEvent> poll() {
        const std::lock_guard lock(mutex_);
        if (events_.empty()) return std::nullopt;
        auto event = std::move(events_.front());
        events_.pop_front();
        return event;
    }

    void pump(Session& session) {
        const std::lock_guard lock(mutex_);
        if (std::exchange(restart_, false)) session.tick_blackjack(false);
        session.tick_blackjack(enabled_);
        const auto current = session.blackjack_status();
        if (current.role != status_.role || current.local != status_.local || current.host != status_.host ||
            current.epoch != status_.epoch || current.host_appearance != status_.host_appearance ||
            current.ready != status_.ready) {
            reset_locked();
            status_ = current;
        }
        for (auto& event : session.take_blackjack_events()) {
            if (event.kind == BlackjackEventKind::left) {
                const auto ready = negotiated_.find(event.peer);
                if (ready != negotiated_.end() && ready->second == event.appearance) negotiated_.erase(ready);
                commands_.erase(std::remove_if(commands_.begin(), commands_.end(), [&](const auto& command) {
                    return command.peer == event.peer && command.appearance == event.appearance;
                }), commands_.end());
                events_.erase(std::remove_if(events_.begin(), events_.end(), [&](const auto& prior) {
                    return prior.peer == event.peer && prior.appearance == event.appearance;
                }), events_.end());
            } else if (event.kind == BlackjackEventKind::ready && status_.role == SessionRole::host) {
                negotiated_.insert_or_assign(event.peer, event.appearance);
            }
            if (events_.size() >= 2 * MaxBlackjackInbox) {
                // Rescope the optional endpoint instead of starving or dropping a lifecycle event in co-op.
                reset_locked();
                restart_ = true;
                return;
            }
            events_.push_back(std::move(event));
        }
        while (!commands_.empty()) {
            const auto& command = commands_.front();
            const auto result = session.send_blackjack(command.peer, command.appearance, command.kind, command.payload);
            if (result == BlackjackSendResult::retry) break;
            commands_.pop_front();
        }
    }

private:
    struct Command {
        PeerId peer{};
        std::uint32_t appearance{};
        BlackjackEventKind kind{};
        std::string payload;
    };

    void reset_locked() {
        status_ = {};
        ++scope_;
        negotiated_.clear();
        events_.clear();
        commands_.clear();
    }

    std::mutex mutex_;
    bool enabled_{};
    bool restart_{};
    BlackjackStatus status_;
    std::uint64_t scope_{};
    std::map<PeerId, std::uint32_t> negotiated_;
    std::deque<BlackjackEvent> events_;
    std::deque<Command> commands_;
};

} // namespace abyss
