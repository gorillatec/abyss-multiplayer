#pragma once

#include <chrono>

namespace abyss {

/// Share the game thread between newly visible actors. Existing actors update every frame.
class ReplicaBudget {
    using Clock = std::chrono::steady_clock;
    Clock::time_point deadline_{};
    unsigned remaining_{4};

public:
    // An Unreal spawn cannot be preempted. Check elapsed time before starting the next one.
    enum Cost : unsigned { pickup = 1, enemy = 2, character = 4 };

    bool used() const { return remaining_ != character; }

    bool take(Cost cost, Clock::time_point now = Clock::now()) {
        if (remaining_ < cost) return false;
        if (!used()) deadline_ = now + std::chrono::microseconds(1500);
        else if (now >= deadline_) return false;
        remaining_ -= cost;
        return true;
    }
};

} // namespace abyss
