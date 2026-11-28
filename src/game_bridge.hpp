#pragma once

#include <memory>
#include <optional>
#include <vector>

#include "types.hpp"

namespace abyss {

// Hands plain snapshots between networking and the live Unreal game thread.
class GameBridge {
public:
    // Receives short bridge diagnostics on the calling thread.
    using Log = void (*)(const char*);

    // Creates a bridge without touching Unreal before UE4SS initialization.
    explicit GameBridge(Log log = nullptr);
    // Ends sampling and queues game-thread cleanup.
    ~GameBridge();

    // Attaches the pinned UE4SS world and actor callbacks once.
    void start();
    // Stops publication and schedules retirement of the bridge's visual actors.
    void stop();
    // Returns the latest playable map and pose while the snapshot is fresh.
    std::optional<LocalPlayer> local_player() const;
    // Queues an authoritative checkpoint to apply to the local pawn on the game thread.
    void request_restore(PlayerCheckpoint checkpoint);
    // Discards queued work and any result from the previous connection.
    void cancel_restore();
    // Consumes a finished or timed-out restore result once.
    std::optional<bool> take_restore_result();
    // Replaces the session's visible actors and connected health-bar entries together.
    void publish_remotes(std::vector<RemotePlayer> players, std::vector<PeerHealth> health);
    // Copies the latest host-side enemy roster, sampled on the game thread.
    EnemyView local_enemies() const;
    // Sets enemy sharing and queues any view supplied by the authenticated host.
    void publish_enemies(bool connected, bool capture, const EnemyView& view);

    GameBridge(const GameBridge&) = delete;
    GameBridge& operator=(const GameBridge&) = delete;

private:
    // Retained by UE4SS callbacks until the game closes.
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace abyss
