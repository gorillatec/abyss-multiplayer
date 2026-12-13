#include "replica_budget.hpp"

using abyss::ReplicaBudget;
using namespace std::chrono_literals;

int main() {
    const auto start = std::chrono::steady_clock::time_point{};
    ReplicaBudget join;
    if (!join.take(ReplicaBudget::character, start) || join.take(ReplicaBudget::pickup, start)) return 1;

    ReplicaBudget mixed;
    if (!mixed.take(ReplicaBudget::enemy, start) || !mixed.take(ReplicaBudget::pickup, start) ||
        mixed.take(ReplicaBudget::enemy, start) || !mixed.take(ReplicaBudget::pickup, start) ||
        mixed.take(ReplicaBudget::pickup, start)) return 2;

    ReplicaBudget cold;
    if (!cold.take(ReplicaBudget::pickup, start) || cold.take(ReplicaBudget::enemy, start + 1500us) ||
        cold.take(ReplicaBudget::pickup, start + 10ms)) return 3;

    // A fresh frame can make progress after even a slow synchronous stock load.
    ReplicaBudget next;
    if (!next.take(ReplicaBudget::enemy, start + 10ms) || !next.take(ReplicaBudget::enemy, start + 11ms) ||
        next.take(ReplicaBudget::enemy, start + 11ms)) return 4;
}
