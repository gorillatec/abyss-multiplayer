#include "position_store.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>

#include <windows.h>

namespace {

using namespace abyss;
namespace fs = std::filesystem;

constexpr PeerId FirstPlayer = 0xf000000000000001ull; // Synthetic identity; exercises unsigned peer IDs.
constexpr PeerId SecondPlayer = 0xf000000000000002ull; // Distinct synthetic identity, not a Steam account.
constexpr MapId Map = 0xf011aa0987654321ull; // Exercises the complete unsigned map-key range.

// Reports a failure in both Debug and Release builds.
void require(bool condition, const char* description) {
    if (!condition) {
        std::cerr << description << '\n';
        std::exit(1);
    }
}

// Computes the test path for a record written by the store.
fs::path record(const fs::path& directory, PeerId player) {
    return directory / (std::to_wstring(player) + L".dat");
}

// A scratch directory that never touches the game's real profile.
class ScratchDirectory {
public:
    ScratchDirectory()
        : path(fs::current_path() / ("position-store-" + std::to_string(
                   std::chrono::steady_clock::now().time_since_epoch().count()))) {
        require(fs::create_directory(path), "test directory already exists");
    }

    ~ScratchDirectory() {
        std::error_code error;
        fs::remove(record(path, FirstPlayer), error);
        fs::remove(record(path, SecondPlayer), error);
        fs::remove(path, error);
    }

    const fs::path path; // Exact directory created by this fixture.
};

// Compares the fields stored in a rejoin checkpoint.
bool matches(const PlayerCheckpoint& left, const PlayerCheckpoint& right) {
    return left.map == right.map && left.level == right.level && left.campaign == right.campaign &&
           left.pose.x == right.pose.x && left.pose.y == right.pose.y && left.pose.z == right.pose.z &&
           left.pose.yaw == right.pose.yaw && !left.pose.velocity.x && !left.pose.velocity.y &&
           !left.pose.velocity.z && left.vitals == right.vitals;
}

// Writes one deliberately malformed record to the test file.
void corrupt(const fs::path& directory, const char* contents) {
    std::ofstream file(record(directory, SecondPlayer), std::ios::binary);
    require(static_cast<bool>(file << contents), "could not write the corrupt fixture");
}

} // namespace

int main() {
    const ScratchDirectory scratch;
    const PositionStore store(scratch.path);
    const PlayerCheckpoint first{Map, 1, Campaign::deep, {1234.5678f, -12.25f, 0.25f, 178.5f, {7, 8, 9}},
                                 PlayerVitals{233.5f, 80.75f, 64.25f}};
    const PlayerCheckpoint second{321, 60, Campaign::deep, {-34, 56, 78, -179, {}}};
    require(!store.load(FirstPlayer), "a first join must have no checkpoint");
    require(store.save(FirstPlayer, first) && store.save(SecondPlayer, second), "failed to save two players");

    const PositionStore reopened(scratch.path);
    auto saved = reopened.load(FirstPlayer);
    require(saved && matches(*saved, first), "first transform did not round trip");
    saved = reopened.load(SecondPlayer);
    require(saved && matches(*saved, second), "players shared a record incorrectly");

    require(store.save(FirstPlayer, second), "atomic replacement failed");
    auto with_retained_vitals = second;
    with_retained_vitals.vitals = first.vitals;
    saved = reopened.load(FirstPlayer);
    require(saved && matches(*saved, with_retained_vitals), "position-only replacement lost the preceding valid vitals");

    auto invalid = second;
    invalid.level = 1001;
    require(!store.save(FirstPlayer, invalid), "accepted an invalid level");
    invalid = second;
    invalid.vitals = PlayerVitals{0, 60, 60};
    require(!store.save(FirstPlayer, invalid), "accepted a dead player's vitals");
    invalid.vitals = PlayerVitals{100, std::numeric_limits<float>::infinity(), 60};
    require(!store.save(FirstPlayer, invalid), "accepted non-finite vitals");
    invalid = second;
    invalid.pose.x = std::numeric_limits<float>::infinity();
    require(!store.save(FirstPlayer, invalid), "accepted a non-finite transform");
    invalid = second;
    invalid.campaign = Campaign::unknown;
    require(!store.save(FirstPlayer, invalid) && !store.save(0, first), "accepted an invalid save key or campaign");
    saved = reopened.load(FirstPlayer);
    require(saved && matches(*saved, with_retained_vitals), "invalid save changed the previous checkpoint");

    // A reader that denies deletion prevents replacement on Windows.
    const auto live_record = record(scratch.path, FirstPlayer);
    const auto blocker = CreateFileW(live_record.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(blocker != INVALID_HANDLE_VALUE, "could not lock the existing record for this test");
    const bool replaced = store.save(FirstPlayer, first);
    CloseHandle(blocker);
    saved = reopened.load(FirstPlayer);
    require(!replaced && saved && matches(*saved, with_retained_vitals), "a blocked replacement damaged the existing record");

    corrupt(scratch.path, "ABYSS_POSITION 1\n321 60 2\n-34 56 78 -179\n");
    saved = reopened.load(SecondPlayer);
    require(saved && matches(*saved, second), "legacy position-only checkpoints still load without vitals");
    corrupt(scratch.path, "ABYSS_POSITION 3\n321 60 2\n-34 56 78 -179\n");
    require(!store.load(SecondPlayer), "accepted an unsupported version");
    corrupt(scratch.path, "ABYSS_POSITION 2\n321 60 2\n-34 56 78 -179\n200 50\n");
    require(!store.load(SecondPlayer), "accepted a truncated vitals trailer");
    corrupt(scratch.path, "ABYSS_POSITION 2\n321 60 2\n-34 56 78 -179\n200 50 10001\n");
    require(!store.load(SecondPlayer), "accepted out-of-range saved stamina");
    corrupt(scratch.path, "ABYSS_POSITION 1\n-1 60 2\n-34 56 78 -179\n");
    require(!store.load(SecondPlayer), "accepted a negative map key");
    corrupt(scratch.path, "ABYSS_POSITION 1\n321 60 2\n-34 56\n");
    require(!store.load(SecondPlayer), "accepted a truncated record");
    corrupt(scratch.path, "ABYSS_POSITION 1\n321 60 2\n-34 56 78 -179 trailing\n");
    require(!store.load(SecondPlayer), "accepted trailing tokens");

    require(position_store_root(0, Campaign::deep).empty(), "accepted an unauthenticated host");
    require(position_store_root(FirstPlayer, Campaign::unknown).empty(), "accepted an unknown host campaign");
}
