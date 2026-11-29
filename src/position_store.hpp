#pragma once

#include "types.hpp"

#include <filesystem>
#include <optional>

namespace abyss {

/// One host-owned directory of reconnect checkpoints for a co-op world.
class PositionStore {
public:
    /// An empty directory disables checkpoint storage for this session.
    explicit PositionStore(std::filesystem::path directory);

    /// Reads one player's last valid checkpoint, if any.
    std::optional<PlayerCheckpoint> load(PeerId player) const noexcept;

    /// Replaces a checkpoint only after writing and flushing the new record.
    bool save(PeerId player, const PlayerCheckpoint& checkpoint) const noexcept;

private:
    std::filesystem::path directory_; // Local directory owned by the authenticated host.
};

/// Finds this host account's default checkpoint directory for one campaign.
std::filesystem::path position_store_root(PeerId host, Campaign campaign) noexcept;

} // namespace abyss
