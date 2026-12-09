#pragma once

#include "types.hpp"

#include <limits>

namespace abyss {

/// Remembers recent failed routes for one bird, separately for each target in its current area.
class BirdRetryHistory {
    static constexpr float AreaRadius = 300.0f;
    static constexpr std::uint64_t LifetimeMs = 15'000;
    static constexpr std::array<std::uint64_t, 4> CooldownMs{600, 1200, 2400, 4000};

    /// Keep the first center in the area so a moving target can leave the failed route behind.
    struct Entry {
        BirdCarry target{};
        Pose center{};
        std::uint64_t failed_at{};
        unsigned failures{};
    };
    std::array<Entry, 8> entries_{};

    /// The per-grip serial changes on a successful catch. It does not identify a target.
    static BirdCarry key(BirdCarry target) {
        target.serial = 0;
        return target;
    }

    static bool same_area(const Entry& entry, const Pose& center, std::uint64_t now) {
        return now >= entry.failed_at && now - entry.failed_at < LifetimeMs &&
               loot_distance_squared(entry.center, center) <= AreaRadius * AreaRadius;
    }

    const Entry* recent(BirdCarry target, const Pose& center, std::uint64_t now) const {
        if (!target.victim) return nullptr;
        target = key(target);
        for (const auto& entry : entries_) {
            if (entry.target == target && same_area(entry, center, now)) return &entry;
        }
        return nullptr;
    }

public:
    /// Exposes the failure count so the next approach can try a different entry.
    unsigned attempts(BirdCarry target, const Pose& center, std::uint64_t now) const {
        const auto* entry = recent(target, center, now);
        return entry ? entry->failures : 0;
    }

    /// A nearby unsuccessful pass delays only the target that was attempted.
    bool ready(BirdCarry target, const Pose& center, std::uint64_t now) const {
        const auto* entry = recent(target, center, now);
        if (!entry) return true;
        const auto index = std::min<std::size_t>(entry->failures, CooldownMs.size()) - 1;
        return now - entry->failed_at >= CooldownMs[index];
    }

    /// Refresh an existing target, use a vacant row, or replace the oldest failure.
    void fail(BirdCarry target, const Pose& center, std::uint64_t now) {
        if (!target.victim || !std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z)) return;
        target = key(target);
        auto* oldest = &entries_.front();
        for (auto& entry : entries_) {
            if (entry.target == target) {
                if (!same_area(entry, center, now)) entry = {target, center, now, 0};
                entry.failed_at = now;
                if (entry.failures < std::numeric_limits<unsigned>::max()) ++entry.failures;
                return;
            }
            if (!entry.target.victim || (oldest->target.victim && entry.failed_at < oldest->failed_at)) oldest = &entry;
        }
        *oldest = {target, center, now, 1};
    }

    /// A completed pickup clears the attempted target without affecting its party.
    void succeeded(BirdCarry target) {
        if (!target.victim) return;
        target = key(target);
        for (auto& entry : entries_) {
            if (!(entry.target == target)) continue;
            entry = {};
            return;
        }
    }
};

} // namespace abyss
