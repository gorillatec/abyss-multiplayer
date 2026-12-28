#include "position_store.hpp"
#include "player_checkpoint_codec.hpp"
#include "server_save_game.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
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
        fs::remove_all(path, error);
    }

    const fs::path path; // Exact directory created by this fixture.
};

// Compares the fields stored in a rejoin checkpoint.
bool matches(const PlayerCheckpoint& left, const PlayerCheckpoint& right) {
    return left.map == right.map && left.level == right.level && left.campaign == right.campaign &&
           left.pose.x == right.pose.x && left.pose.y == right.pose.y && left.pose.z == right.pose.z &&
           left.pose.yaw == right.pose.yaw && !left.pose.velocity.x && !left.pose.velocity.y &&
           !left.pose.velocity.z && left.vitals == right.vitals &&
           same_stock_checkpoint(left.stock, right.stock) && left.live == right.live;
}

void ring_settings() {
    PlayerCheckpoint point, decoded;
    auto stock = std::make_shared<PlayerStockCheckpoint>();
    stock->bags[0] = {{3101, 3, 0}, {3102, 5, 0}, {3201, 5, 0}, {4374, 1, 0}};
    point.stock = stock;
    const auto legacy = encode_player_details(point);
    require(legacy.size() == 38 + 4 * 12 && legacy[0] == 1 &&
            decode_player_details(legacy.data(), legacy.size(), decoded) && !decoded.stock->setting_items,
            "legacy stock must leave ring choices unspecified");
    stock->setting_items = PlayerStockCheckpoint::Settings{3102, 3201, 4374};
    require(stock->matches_saved(*decoded.stock) && !same_stock_checkpoint(point.stock, decoded.stock),
            "legacy Retry accepts current choices while the next sample publishes them");
    auto bytes = encode_player_details(point);
    require(bytes.size() == legacy.size() + 12 && bytes[0] == 2 &&
            decode_player_details(bytes.data(), bytes.size(), decoded) && same_stock_checkpoint(point.stock, decoded.stock),
            "round trip all three ring choices");
    require(!decode_player_details(bytes.data(), bytes.size() - 1, decoded), "accepted incomplete settings");
    bytes[0] = 4;
    require(!decode_player_details(bytes.data(), bytes.size(), decoded), "accepted unknown stock format");
    bytes[0] = 2;
    bytes.back() = 128;
    require(!decode_player_details(bytes.data(), bytes.size(), decoded) && same_stock_checkpoint(point.stock, decoded.stock),
            "invalid bait changed the previous checkpoint");
    auto& bag = stock->bags[0];
    std::swap(bag[0], bag[1]);
    require(setting_row(bag, 3102) == 0 && setting_row(bag, 3101) == 1 && setting_row(bag, 0) == -1 &&
            !setting_row(bag, 3103), "resolve the saved ID after reorder without choosing a substitute");
    bag[0].count = 0;
    require(!valid_player_details(point), "selected an empty stack");
    (*stock->setting_items)[0] = 0;
    require(valid_player_details(point), "an explicit empty choice is valid with other ammo available");

    // Two identical accessories in different stacks must keep the reservation on the equipped copy.
    stock->costume = {3322}; // Old Cave Raider Hat has two sockets.
    bag.insert(bag.end(), {{3322, 1, 6}, {4610, 1, 0}, {4610, 1, 0}});
    auto& equipment = stock->equipment.emplace();
    equipment.accessories = {{0, 4610, 1}};
    equipment.reservations[0] = {0, 0, 0, 0, 1, 0, 11};
    bytes = encode_player_details(point);
    require(!bytes.empty() && bytes[0] == 3 && decode_player_details(bytes.data(), bytes.size(), decoded) &&
            same_stock_checkpoint(point.stock, decoded.stock), "accessory socket and exact stack survive the codec");
    require(!decode_player_details(bytes.data(), bytes.size() - 1, decoded), "reject a truncated accessory");
    bytes[bytes.size() - 4] = 10;
    require(!decode_player_details(bytes.data(), bytes.size(), decoded) && same_stock_checkpoint(point.stock, decoded.stock),
            "reject invalid socket without replacing the last good record");
    auto older = *stock;
    older.equipment.reset();
    require(legacy_equipment(older, stock.get()) == equipment, "keep compatible native slots for a legacy record");
    const auto no_native = legacy_equipment(older, nullptr);
    require(no_native.accessories.empty() && no_native.reservations[0][4] == 1 && !no_native.reservations[0][6],
            "old records recover the worn garment without inventing accessories");
    older.costume[0] = 3323;
    require(legacy_equipment(older, stock.get()).accessories.empty(), "never carry a socket onto a different garment");
    equipment.accessories.push_back({0, 4610, 1});
    require(!valid_player_details(point), "reject two assignments to the same socket");
    equipment.accessories.pop_back();
    equipment.reservations[0].back() = 255;
    require(!valid_player_details(point), "reject an invalid native reservation");
    equipment.reservations[0].pop_back();
    require(!valid_player_details(point), "reject missing stack markers");
    equipment.reservations[0].push_back(0);
    equipment.accessories.clear();
    bytes = encode_player_details(point);
    require(!bytes.empty() && decode_player_details(bytes.data(), bytes.size(), decoded) && decoded.stock->equipment &&
            decoded.stock->equipment->accessories.empty(), "explicitly unequipped accessories survive the codec");
}

// Simulate disconnect, host movement, named save and a process restart using real disk codecs.
void disconnect_then_save(const fs::path& root, PlayerCheckpoint guest) {
    guest.live->flags = PlayerLiveCheckpoint::Climbing | PlayerLiveCheckpoint::Rope;
    guest.live->rope_anchor = 29;
    const auto world = PositionStore::open_active(root);
    require(world.save(SecondPlayer, guest), "write the disconnect snapshot");
    auto host = guest;
    host.pose.x += 1530.f;
    host.live = PlayerLiveCheckpoint{};
    host.vitals = PlayerVitals{180, 70, 50};
    auto inventory = std::make_shared<PlayerStockCheckpoint>(*host.stock);
    inventory->money += 110;
    host.stock = inventory;
    require(world.save(FirstPlayer, host), "commit the freshly captured host");
    const auto slot = world.save_slot(0, "Camp", FirstPlayer, {{FirstPlayer, host}});
    require(slot.has_value(), "write a host slot without the offline player in the live roster");
    const auto reopened = PositionStore::open_active(root);
    const auto loaded = reopened.load_slot(*slot);
    require(loaded && loaded->size()==2, "slot retains disconnected players");
    const auto resumed = reopened.activate_profile("Camp", *loaded);
    require(resumed.has_value(), "reopen the named slot");
    for (auto* store : {&reopened, &*resumed}) {
        const auto a = store->load(FirstPlayer);
        const auto b = store->load(SecondPlayer);
        require(a && b && matches(*a, host) && matches(*b, guest),
                "reopening retains the host's new snapshot and the guest's earlier snapshot");
    }
}

// A party balloon can replace the automatic Retry row while the recipient is on a wall.
void landing_history(const fs::path& root, PlayerCheckpoint floor) {
    using Live = PlayerLiveCheckpoint;
    floor.level = 3;
    floor.live = Live{};
    const auto slot = server_save_slot(FirstPlayer, SecondPlayer, 9);
    const RecoveryStore store(root, slot);
    require(store.remember_landing(floor), "verified landing was not saved");
    const auto path = fs::directory_iterator(root)->path();
    require(fs::file_size(path) < 256 && store.history().empty(), "landing should contain a pose only");
    auto expected = floor.pose;
    expected.velocity = {};
    auto wall = floor;
    wall.pose.z += 800;
    wall.live->flags = Live::Climbing | Live::Wall;
    require(store.save(0, floor) && store.save(4, floor) && store.save(0, wall), "set up suspended Retry");
    auto invalid = wall;
    invalid.live->flags = Live::Rope;
    require(!store.remember_landing(wall) && !store.remember_landing(invalid), "suspended or invalid landing accepted");
    invalid.live.reset();
    require(!store.remember_landing(invalid), "a missing traversal observation cannot prove a landing");
    invalid.live = Live{};
    invalid.pose.x = std::numeric_limits<float>::infinity();
    require(!store.remember_landing(invalid), "unbounded landing accepted");
    const RecoveryStore reopened(root, slot);
    require(reopened.landing(Map, 3, Campaign::deep) == expected &&
            !reopened.landing(Map+1, 3, Campaign::deep) && !reopened.landing(Map, 4, Campaign::deep) &&
            !reopened.landing(Map, 3, Campaign::hello) &&
            !RecoveryStore(root, server_save_slot(SecondPlayer, FirstPlayer, 9)).landing(Map, 3, Campaign::deep),
            "landing must stay with its player, server, campaign and map");
    const auto lock = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(lock != INVALID_HANDLE_VALUE, "could not lock prior landing");
    floor.pose.y += 42;
    const bool replaced = store.remember_landing(floor);
    CloseHandle(lock);
    require(!replaced && store.landing(Map, 3, Campaign::deep) == expected, "failed replacement lost prior landing");
    int active = -1;
    const auto latest = store.latest(Map, 3, Campaign::deep, &active);
    require(latest && active == 0 && matches(*latest, wall) && store.history().count(4),
            "remembering ground must not change a native Retry selection or a balloon row");
    std::ofstream(path, std::ios::app | std::ios::binary) << "junk";
    require(!store.landing(Map, 3, Campaign::deep), "damaged landing data must be ignored");
}

// Writes one deliberately malformed record to the test file.
void corrupt(const fs::path& directory, const char* contents) {
    std::ofstream file(record(directory, SecondPlayer), std::ios::binary);
    require(static_cast<bool>(file << contents), "could not write the corrupt fixture");
}

} // namespace

int main() {
    ring_settings();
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
    corrupt(scratch.path, "ABYSS_POSITION 4\n321 60 2\n-34 56 78 -179\n");
    require(!store.load(SecondPlayer), "accepted an unsupported version");
    corrupt(scratch.path, "ABYSS_POSITION 2\n321 60 2\n-34 56 78 -179\n200 50 100\n");
    auto with_legacy_gauges = second;
    with_legacy_gauges.vitals = PlayerVitals{200, 50, 100};
    saved = reopened.load(SecondPlayer);
    require(saved && matches(*saved, with_legacy_gauges), "version-two gauges no longer load");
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

    // Run the menu storage against isolated host/campaign paths.
    const auto base = scratch.path / L"host" / L"deep" / L"players";
    const PositionStore legacy(base);
    require(legacy.save(FirstPlayer, second) && legacy.save(SecondPlayer, second), "could not seed legacy autosave");
    require(!legacy.pvp_enabled(), "PvP must start off");
    require(!legacy.carry_dead_enabled(), "dead-target pickup must start off");
    const CheckpointRecords playing{{FirstPlayer, first}};
    const auto id = legacy.save_slot(0, R"(A "named" save\Deep)", FirstPlayer, playing);
    require(id && *id == 1, "failed to create a named slot");
    const auto slots = legacy.slots();
    require(slots.size() == 1 && slots[0].id == *id && slots[0].level == first.level &&
            slots[0].name == R"(A "named" save\Deep)", "slot header failed to round trip");
    const auto snapshot = legacy.load_slot(*id);
    require(snapshot && snapshot->size() == 2 &&
            (*snapshot)[0].first == FirstPlayer && matches((*snapshot)[0].second, first) &&
            (*snapshot)[1].first == SecondPlayer && matches((*snapshot)[1].second, second),
            "snapshot lost the host's latest point or offline player's checkpoint");

    require(legacy.save_pvp(true), "failed to persist PvP enable");
    require(!legacy.carry_dead_enabled() && legacy.save_carry_dead(true), "dead-target pickup is an independent opt-in");
    const auto other_campaign = scratch.path / L"host" / L"hello" / L"players";
    const auto fresh = legacy.activate_profile("New relay lobby");
    require(fresh && fresh->server_name() == "New relay lobby" && !fresh->load(FirstPlayer) &&
            matches(*legacy.load(FirstPlayer), second), "fresh server inherited or changed default checkpoints");
    require(fresh->pvp_enabled() && PositionStore(other_campaign).pvp_enabled(), "PvP did not follow the host across profiles/campaigns");
    require(fresh->carry_dead_enabled() && PositionStore(other_campaign).carry_dead_enabled(),
            "dead-target pickup preference did not follow the host across profiles/campaigns");
    require(!PositionStore(scratch.path / L"other-host" / L"deep" / L"players").pvp_enabled(),
            "PvP settings leaked across host accounts");
    require(!PositionStore(scratch.path / L"other-host" / L"deep" / L"players").carry_dead_enabled(),
            "dead-target pickup setting leaked across host accounts");
    require(PositionStore::open_active(base).server_name() == "New relay lobby", "active profile was not persisted");
    require(!fresh->activate_profile("Broken save", {{FirstPlayer, invalid}}),
            "activated a partially seeded profile");
    require(PositionStore::open_active(base).server_name() == "New relay lobby",
            "a failed seed changed the active profile");

    const auto loaded = fresh->activate_profile(fresh->server_name(), *snapshot);
    require(loaded && loaded->load(FirstPlayer) && matches(*loaded->load(FirstPlayer), first) &&
            loaded->load(SecondPlayer) && matches(*loaded->load(SecondPlayer), second),
            "restoring a slot failed to seed the next autosave");
    require(loaded->save(FirstPlayer, second), "new active profile was not writable");
    const auto prior = loaded->load_slot(*id);
    require(prior && matches((*prior)[0].second, first), "autosave mutated the named snapshot");
    require(loaded->save_pvp(false) && !PositionStore::open_active(base).pvp_enabled(), "PvP disable did not persist");
    require(loaded->carry_dead_enabled() && loaded->save_carry_dead(false) && !PositionStore::open_active(base).carry_dead_enabled(),
            "disabling dead-target pickup did not persist independently of PvP");
    require(loaded->save_slot(*id, {}, FirstPlayer, {{FirstPlayer, second}}) == id &&
            loaded->slots()[0].name == slots[0].name, "overwrite replaced the existing name");
    const std::string escaped_label(120, '\\');
    const auto escaped_slot = loaded->save_slot(0, escaped_label, FirstPlayer, playing);
    require(escaped_slot && loaded->load_slot(*escaped_slot) && loaded->slots()[1].name == escaped_label,
            "the maximum escaped label was not readable");

    for (unsigned slot = 0; slot < 33; ++slot) {
        require(loaded->save_slot(0, {}, FirstPlayer, playing).has_value(), "save list was capped");
    }
    require(loaded->slots().size() == 35, "list did not include every explicit save");

    const auto truncated_slot = base.parent_path() / L"slots" / L"35.slot";
    std::string header;
    std::string only_host;
    {
        std::ifstream file(truncated_slot, std::ios::binary);
        require(static_cast<bool>(std::getline(file, header) && std::getline(file, only_host)), "could not read slot fixture");
    }
    {
        std::ofstream file(truncated_slot, std::ios::binary);
        require(static_cast<bool>(file << header << '\n' << only_host << '\n'), "could not truncate slot fixture");
    }
    require(!loaded->load_slot(35), "accepted a truncated snapshot after a complete host record");
    require(!loaded->duplicate_slot(35, FirstPlayer), "duplicated a truncated snapshot");

    // Exercise a large expanded record independently of the older save fixtures.
    const auto expanded_dir = scratch.path / L"detailed" / L"deep" / L"players";
    const PositionStore expanded(expanded_dir);
    auto detailed = first;
    auto stock = std::make_shared<PlayerStockCheckpoint>();
    stock->money = 48250;
    stock->backpack_id = 1;
    stock->selected_item = 4396;
    for (std::int32_t item_id = 4396; item_id < 4780; ++item_id) stock->bags[0].push_back({item_id, 1, 23});
    stock->bags[0].push_back({3201, 5, 0});
    stock->setting_items = PlayerStockCheckpoint::Settings{0, 3201, 0};
    stock->bags[1] = {{4123, 4, 0}};
    stock->bags[2] = {{4179, 1, 0}};
    stock->companions = {1, 2};
    stock->equipped_items = {4396, 4397};
    stock->costume = {3322, 3509};
    stock->bags[0].insert(stock->bags[0].end(), {{3322, 1, 0}, {3509, 1, 0}});
    auto& gear = stock->equipment.emplace();
    for (std::size_t i = 0; i < stock->bags.size(); ++i) gear.reservations[i].resize(stock->bags[i].size());
    gear.accessories = {{1, 4610, 0}};
    gear.reservations[0][4610 - 4396] = 20;
    gear.reservations[0][gear.reservations[0].size() - 2] = 1;
    gear.reservations[0].back() = 2;
    detailed.stock = stock;
    PlayerLiveCheckpoint live{};
    live.flags = 3;
    live.conditions = 9;
    live.timers = {3.5f, 0.0f, 0.0f, 12.25f, 0.0f, 0.0f};
    detailed.live = live;
    landing_history(scratch.path / L"landings", detailed);
    disconnect_then_save(scratch.path / L"disconnect" / L"players", detailed);
    auto details_only = detailed;
    details_only.vitals.reset();
    require(expanded.save(FirstPlayer, detailed) && expanded.save(SecondPlayer, details_only),
            "expanded checkpoint was not written");
    saved = expanded.load(FirstPlayer);
    require(saved && matches(*saved, detailed), "version-three player state changed after reload");
    saved = expanded.load(SecondPlayer);
    require(saved && matches(*saved, details_only), "expanded checkpoint required gauges");

    // The old suspended bit remains readable. New saves distinguish wall, placed rope and Reg.
    const PositionStore traversal_store(scratch.path / L"traversal" / L"deep" / L"players");
    using Live = PlayerLiveCheckpoint;
    for (const auto kind : {Live::Wall, Live::Rope, Live::Assisted}) {
        auto point = detailed;
        point.live->flags |= kind;
        point.live->rope_anchor = kind == Live::Rope ? 37 : 0;
        require(traversal_store.save(SecondPlayer, point), "traversal save failed");
        const auto traversal = traversal_store.load(SecondPlayer);
        require(traversal && traversal->live && matches(*traversal, point) && traversal->live->flags == point.live->flags &&
                traversal->live->rope_anchor == point.live->rope_anchor, "traversal state survived save and reload");
    }
    auto legacy_rope = detailed;
    legacy_rope.live->rope_anchor = 17;
    require(traversal_store.save(SecondPlayer, legacy_rope), "store a pre-mode rope checkpoint");
    const auto old_rope = traversal_store.load(SecondPlayer);
    require(old_rope && old_rope->live && old_rope->live->rope_anchor == 17, "read a pre-mode rope checkpoint");
    auto invalid_grip = legacy_rope;
    invalid_grip.live->flags |= Live::Wall;
    require(!traversal_store.save(SecondPlayer, invalid_grip), "a wall climb cannot name an installed rope");
    invalid_grip.live->rope_anchor = 0;
    invalid_grip.live->flags |= Live::Assisted;
    require(!traversal_store.save(SecondPlayer, invalid_grip), "reject conflicting traversal modes");
    invalid_grip.live->flags = Live::Rope;
    require(!traversal_store.save(SecondPlayer, invalid_grip), "a rope mode requires a suspended player");
    const auto retained = traversal_store.load(SecondPlayer);
    require(retained && matches(*retained, legacy_rope), "invalid traversal must preserve the last verified checkpoint");

    auto next_location = first;
    next_location.pose.x += 10;
    next_location.vitals.reset();
    require(expanded.save(FirstPlayer, next_location), "position-only autosave failed");
    auto expected = detailed;
    expected.pose.x = next_location.pose.x;
    saved = expanded.load(FirstPlayer);
    require(saved && matches(*saved, expected), "position-only autosave discarded detailed state");
    const auto detailed_slot = expanded.save_slot(0, "Detailed checkpoint", FirstPlayer, {{FirstPlayer, next_location}});
    require(detailed_slot.has_value(), "expanded named slot was not written");
    const auto detailed_snapshot = expanded.load_slot(*detailed_slot);
    require(detailed_snapshot && detailed_snapshot->size() == 2 &&
            matches(detailed_snapshot->at(0).second, expected) &&
            matches(detailed_snapshot->at(1).second, details_only),
            "expanded named slot lost details for an active or offline player");

    require(expanded.save(FirstPlayer, second), "cross-map checkpoint was not written");
    auto moved = second;
    moved.vitals = detailed.vitals;
    moved.stock = stock;
    saved = expanded.load(FirstPlayer);
    require(saved && matches(*saved, moved), "cross-map save lost stock details or retained obsolete live flags");

    require(!expanded.duplicate_slot(*detailed_slot, SecondPlayer) &&
            !expanded.delete_slot(*detailed_slot, SecondPlayer), "a different account changed the host's slot");
    const auto duplicate = expanded.duplicate_slot(*detailed_slot, FirstPlayer);
    require(duplicate && *duplicate > *detailed_slot, "duplicate did not allocate a new slot");
    const auto duplicate_snapshot = expanded.load_slot(*duplicate);
    require(duplicate_snapshot && duplicate_snapshot->size() == 2 &&
            matches(duplicate_snapshot->at(0).second, expected) &&
            matches(duplicate_snapshot->at(1).second, details_only),
            "duplicate used live autosave or lost player data from the source");
    const auto expanded_slots = expanded.slots();
    require(expanded_slots.size() == 2 && expanded_slots[0].name == "Detailed checkpoint" &&
            expanded_slots[1].id == *duplicate && expanded_slots[1].name == "Detailed checkpoint (Copy)",
            "duplicate renamed its source or lost the copy suffix");

    std::string utf8_name;
    for (unsigned index = 0; index < 60; ++index) utf8_name += "\xc3\xa9";
    const auto utf8_slot = expanded.save_slot(0, utf8_name, FirstPlayer, {{FirstPlayer, moved}});
    require(utf8_slot.has_value(), "could not create a UTF-8 name at the slot limit");
    const auto utf8_copy = expanded.duplicate_slot(*utf8_slot, FirstPlayer);
    require(utf8_copy && expanded.slots().back().name == utf8_name.substr(0, 112) + " (Copy)",
            "copy suffix cut a UTF-8 character");
    const auto removed = expanded_dir.parent_path() / L"slots" / (std::to_wstring(*utf8_copy) + L".deleted");
    require(expanded.delete_slot(*utf8_copy, FirstPlayer) && fs::is_regular_file(removed) &&
            !expanded.load_slot(*utf8_copy) && !expanded.delete_slot(*utf8_copy, FirstPlayer),
            "delete did not retire only the requested slot");
    require(expanded.slots().size() == 3 && expanded.load_slot(*detailed_slot) && expanded.load_slot(*duplicate),
            "deleting a slot changed other snapshots");
    const auto after_delete = expanded.save_slot(0, {}, FirstPlayer, {{FirstPlayer, moved}});
    require(after_delete && *after_delete > *utf8_copy, "a retired ID was reused");
    saved = expanded.load(FirstPlayer);
    require(saved && matches(*saved, moved), "slot duplication or deletion changed the active autosave");
    CheckpointWorld revision{123};
    require(expanded.load_slot(*detailed_slot, &revision, FirstPlayer) && !revision.revision,
            "old checkpoints remain player-only");
    CheckpointWorld camp{1001};
    camp.ropes[{moved.campaign, moved.map}][4] = SecondPlayer;
    auto icons = std::make_shared<StampBoard>();
    (*icons)[98] = {19, {100.25f, -54.5f, 3200.f}, 2};
    camp.stamps = icons;
    const auto world_slot = expanded.save_slot(0, "Camp", FirstPlayer, {{FirstPlayer, moved}}, camp);
    require(world_slot && expanded.load_slot(*world_slot, &revision, FirstPlayer) && revision.revision == 1001 &&
            expanded.slots().back().world == revision.revision && revision.ropes == camp.ropes &&
            revision.stamps && *revision.stamps == *camp.stamps, "world reference, shared ropes and stamps are preserved");
    const auto copied_world = expanded.duplicate_slot(*world_slot, FirstPlayer);
    require(copied_world && expanded.save_slot(*world_slot, {}, FirstPlayer, {{FirstPlayer, moved}}, {1002}) &&
            expanded.load_slot(*world_slot, &revision, FirstPlayer) && revision.revision == 1002 && revision.ropes.empty() &&
            expanded.load_slot(*copied_world, &revision, FirstPlayer) && revision.revision == 1001 &&
            revision.ropes == camp.ropes && revision.stamps && *revision.stamps == *camp.stamps,
            "overwriting a checkpoint preserves the copy's earlier world");
    require(!expanded.load_slot(*world_slot, &revision, SecondPlayer) && !revision.revision && !revision.stamps,
            "an unrelated host cannot select a checkpoint archive");

    auto over_limit = detailed;
    auto overstock = std::make_shared<PlayerStockCheckpoint>(*stock);
    overstock->bags[0].resize(MaxSavedItemsPerBag + 1, {4396, 1, 23});
    over_limit.stock = overstock;
    require(!expanded.save(FirstPlayer, over_limit), "over-capacity stock data was written");
    saved = expanded.load(FirstPlayer);
    require(saved && matches(*saved, moved), "failed detail write damaged the prior checkpoint");

    std::string complete;
    {
        std::ifstream file(record(expanded_dir, SecondPlayer), std::ios::binary);
        complete.assign(std::istreambuf_iterator<char>(file), {});
    }
    require(complete.rfind("ABYSS_POSITION 3\n", 0) == 0 && complete.size() > 4096,
            "expanded save did not use the new bounded format");
    complete.resize(complete.size() - 2);
    corrupt(expanded_dir, complete.c_str());
    require(!expanded.load(SecondPlayer), "accepted truncated hex checkpoint");
    const auto oversize = std::string("ABYSS_POSITION 3 321 60 2 -34 56 78 -179 0 ") +
                          std::to_string(MaxPlayerDetailBytes + 1) + " 00\n";
    corrupt(expanded_dir, oversize.c_str());
    require(!expanded.load(SecondPlayer), "accepted an oversized declared trailer");

    const auto bans_folder = scratch.path / L"host" / L"bans";
    const BanStore bans(bans_folder);
    const auto no_bans = bans.load();
    require(no_bans && no_bans->empty(), "a fresh host did not have an empty ban list");
    constexpr auto name = L"Explorer \"\u00c9lan\"";
    require(bans.add(SecondPlayer, name) && bans.add(FirstPlayer, {}), "failed to persist bans");
    const auto persisted = BanStore(bans_folder).load();
    require(persisted && persisted->size() == 2 && persisted->at(SecondPlayer) == name &&
            persisted->at(FirstPlayer).empty(), "ban names or Steam IDs changed after restart");
    const auto separate_host = BanStore(scratch.path / L"other-host" / L"bans").load();
    require(separate_host && separate_host->empty(), "a ban leaked to a different host");

    // A damaged name still blocks the Steam ID in the file name.
    const auto damaged = bans_folder / (std::to_wstring(SecondPlayer) + L".ban");
    {
        std::ofstream file(damaged, std::ios::binary | std::ios::trunc);
        require(static_cast<bool>(file << "\xff\n"), "could not write a damaged moderation fixture");
    }
    const auto recovered = bans.load();
    require(recovered && recovered->size() == 2 && recovered->at(SecondPlayer).empty(),
            "an unreadable display name removed the corresponding ban");
    require(bans.remove(SecondPlayer), "could not persist unban");
    const auto after_unban = BanStore(bans_folder).load();
    require(after_unban && after_unban->size() == 1 && after_unban->count(FirstPlayer) == 1,
            "unban did not clear only the selected account");

    require(SetEnvironmentVariableW(L"LOCALAPPDATA", scratch.path.c_str()) != FALSE,
            "could not isolate the hosted-world catalog in this test process");
    const HostedServerStore worlds(FirstPlayer);
    auto oldest = worlds.create("First world", Campaign::deep, false, true, false);
    auto newest = worlds.create("Newer world", Campaign::deep, true, false, true);
    require(oldest && newest && worlds.list().empty(), "only successfully hosted worlds are listed");
    oldest->festive_hats = false;
    oldest->last_hosted = 80;
    oldest->runtime_seconds = 3800;
    newest->last_hosted = 90;
    require(worlds.update(*oldest) && worlds.update(*newest), "could not publish hosted worlds");
    // Pre-hat servers have no trailing preference.
    const auto legacy_record = scratch.path / L"AbyssMultiplayer" / L"worlds" / std::to_wstring(FirstPlayer) /
                               L"servers" / std::to_wstring(newest->id) / L"server.dat";
    std::ofstream(legacy_record) << "ABYSS_SERVER 1 2 90 0 1 0 1 \"Newer world\"\n";
    const auto listed = worlds.list();
    require(listed.size() == 2 && listed[0].id == newest->id && listed[1].runtime_seconds == 3800 &&
            listed[1].pvp && listed[0].public_lobby, "the catalog lost runtime, ordering, or per-world settings");
    require(listed[0].festive_hats && !listed[1].festive_hats, "festive setting must be per world");
    require(worlds.checkpoints(oldest->id).save(SecondPlayer, second) &&
            !worlds.checkpoints(newest->id).load(SecondPlayer), "worlds share a guest checkpoint path");
    auto copy = worlds.create(oldest->name, oldest->campaign, oldest->public_lobby, oldest->pvp, oldest->carry_dead);
    require(copy && worlds.duplicate_checkpoints(*oldest, *copy), "could not duplicate an isolated hosted world");
    const auto copied = worlds.find(copy->id);
    require(copied && !copied->festive_hats, "duplicated world keeps festive preference");
    const auto copied_guest = worlds.checkpoints(copy->id).load(SecondPlayer);
    require(copied && copied_guest && copied->name == "First world (Copy)" && matches(*copied_guest, second) &&
            copied->runtime_seconds == oldest->runtime_seconds,
            "duplication lost the hosted settings or guest checkpoint");
    require(worlds.retire(copy->id) && !worlds.find(copy->id) &&
            worlds.checkpoints(copy->id).load(SecondPlayer) && worlds.find(oldest->id),
            "delete did not retire only the requested listing and leave a recoverable save");

    require(!supported_level(0) && valid_server_save_location(0, 0) &&
            valid_server_save_location(60, 100210) && valid_server_save_location(80, 200100) &&
            valid_server_save_location(1, 200210) && valid_server_save_location(50, 10000000),
            "stock Orth, introduction and descent save locations must reopen");
    require(!valid_server_save_location(27, 200210) && !valid_server_save_location(36, 200210) &&
            !valid_server_save_location(51, 200210) && !valid_server_save_location(255, 200210) &&
            !valid_server_save_location(1, -1) && !valid_server_save_location(1, 10000001),
            "temporary maps or invalid events cannot replace a readable server save");
    ServerSaveCommand scheduled{ServerSaveOperation::persist};
    require(scheduled.automatic() && !ServerSaveCommand{ServerSaveOperation::return_title}.automatic(),
            "a scheduled native save can be skipped during death or travel, but leaving cannot");
    scheduled.request = 1;
    require(!scheduled.automatic(), "a server switch needs a definite flush result even during travel");

    ServerSaveSchedule schedule;
    using Reason = ServerSaveSchedule::Reason;
    schedule.enter(1000);
    require(schedule.poll(1500) == Reason::none && schedule.poll(1999) == Reason::none &&
            schedule.poll(2000) == Reason::arrival && schedule.poll(2999) == Reason::none &&
            schedule.poll(3000) == Reason::arrival, "settle a map first and retry an unavailable pawn sparsely");
    schedule.written();
    require(schedule.poll(3500) == Reason::none && schedule.poll(4000) == Reason::none &&
            schedule.poll(30000) == Reason::none, "elapsed time alone never schedules a player save");
    schedule.begin_balloon();
    schedule.end_balloon(4100, true);
    require(schedule.poll(5000) == Reason::none, "cancelling a balloon should not create a save");
    schedule.begin_balloon();
    schedule.written();
    schedule.end_balloon(5200, false);
    require(schedule.poll(6000) == Reason::none, "stock Mail Balloon save must not be duplicated");
    schedule.begin_balloon();
    schedule.end_balloon(6100, false);
    require(schedule.poll(6349) == Reason::none && schedule.poll(6350) == Reason::balloon,
            "completed Mail Balloon use without a native save must schedule one");
    schedule.enter(6450);
    require(schedule.poll(7350) == Reason::none && schedule.poll(7450) == Reason::arrival,
            "new world supersedes the old balloon action");
    schedule.written();
    require(schedule.poll(10000) == Reason::none, "saved destination should not require another automatic write");

    schedule.enter(10500);
    require(schedule.poll(10500, true) == Reason::arrival, "capture a settled entrance before the player walks away");
    schedule.enter(11000, true);
    require(schedule.poll(60000) == Reason::none, "loading or retrying a profile never creates a new entrance");
    schedule.request(61000, 0);
    require(schedule.poll(61000) == Reason::teleport, "a completed teleport creates a personal automatic recovery point");
    schedule.written();
    schedule.request(61100, 17);
    require(schedule.poll(61100) == Reason::party && schedule.serial() == 17, "a party save keeps its request identity");
    schedule.enter(62000, true);
    require(schedule.poll(90000) == Reason::none && !schedule.serial(), "a different world discards a pending party request");

    const auto native = server_save_slot(FirstPlayer, SecondPlayer, oldest->id);
    const auto active_world = server_save_slot(FirstPlayer, FirstPlayer, oldest->id);
    const auto archive = checkpoint_world_slot(active_world, 1001);
    require(valid_checkpoint_world(archive) && !valid_server_save_slot(archive) &&
            !valid_checkpoint_world(active_world) && !valid_checkpoint_world(native + L"_World") &&
            !valid_checkpoint_world(archive + L"_World") && checkpoint_world_slot(native, 1001).empty() &&
            checkpoint_world_slot(active_world, 0).empty() && checkpoint_world_slot(L"Slot00", 1001).empty(),
            "world archives are host-only and disjoint from player, active and stock saves");
    require(valid_server_save_slot(native) && native != server_save_slot(SecondPlayer, SecondPlayer, oldest->id) &&
            native != server_save_slot(FirstPlayer, SecondPlayer, newest->id) &&
            !valid_server_save_slot(L"Slot00") && !valid_server_save_slot(L"AbyssMP_1_2_.."),
            "multiplayer native slots must be scoped to the account and server without inheriting stock numbered slots");
}
