#include "position_store.hpp"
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
    stock->bags[1] = {{4123, 4, 0}};
    stock->bags[2] = {{4179, 1, 0}};
    stock->companions = {1, 2};
    stock->equipped_items = {4396, 4397};
    stock->costume = {21, 22};
    detailed.stock = stock;
    PlayerLiveCheckpoint live{};
    live.flags = 3;
    live.conditions = 9;
    live.timers = {3.5f, 0.0f, 0.0f, 12.25f, 0.0f, 0.0f};
    detailed.live = live;
    auto details_only = detailed;
    details_only.vitals.reset();
    require(expanded.save(FirstPlayer, detailed) && expanded.save(SecondPlayer, details_only),
            "expanded checkpoint was not written");
    saved = expanded.load(FirstPlayer);
    require(saved && matches(*saved, detailed), "version-three player state changed after reload");
    saved = expanded.load(SecondPlayer);
    require(saved && matches(*saved, details_only), "expanded checkpoint required gauges");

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
    oldest->last_hosted = 80;
    oldest->runtime_seconds = 3800;
    newest->last_hosted = 90;
    require(worlds.update(*oldest) && worlds.update(*newest), "could not publish hosted worlds");
    const auto listed = worlds.list();
    require(listed.size() == 2 && listed[0].id == newest->id && listed[1].runtime_seconds == 3800 &&
            listed[1].pvp && listed[0].public_lobby, "the catalog lost runtime, ordering, or per-world settings");
    require(worlds.checkpoints(oldest->id).save(SecondPlayer, second) &&
            !worlds.checkpoints(newest->id).load(SecondPlayer), "worlds share a guest checkpoint path");
    auto copy = worlds.create(oldest->name, oldest->campaign, oldest->public_lobby, oldest->pvp, oldest->carry_dead);
    require(copy && worlds.duplicate_checkpoints(*oldest, *copy), "could not duplicate an isolated hosted world");
    const auto copied = worlds.find(copy->id);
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
    require(!schedule.allow_periodic(1500) && schedule.poll(1999) == Reason::none &&
            schedule.poll(2000) == Reason::arrival && schedule.poll(2999) == Reason::none &&
            schedule.poll(3000) == Reason::arrival, "settle a map first and retry an unavailable pawn sparsely");
    schedule.written(3000);
    require(schedule.poll(4000) == Reason::none && !schedule.allow_periodic(3500) &&
            schedule.allow_periodic(4000), "coalesce automatic writes after the stock save succeeds");
    schedule.begin_balloon();
    schedule.end_balloon(4100, true);
    require(schedule.poll(5000) == Reason::none, "cancelling a balloon should not create a save");
    schedule.begin_balloon();
    schedule.written(5100);
    schedule.end_balloon(5200, false);
    require(schedule.poll(6000) == Reason::none, "stock Mail Balloon save must not be duplicated");
    schedule.begin_balloon();
    schedule.end_balloon(6100, false);
    require(schedule.poll(6349) == Reason::none && schedule.poll(6350) == Reason::balloon,
            "completed Mail Balloon use without a native save must schedule one");
    schedule.enter(6450);
    require(schedule.poll(7350) == Reason::none && schedule.poll(7450) == Reason::arrival,
            "new world supersedes the old balloon action");
    schedule.written(7500);
    require(schedule.poll(10000) == Reason::none, "saved destination should not require another automatic write");

    const auto native = server_save_slot(FirstPlayer, SecondPlayer, oldest->id);
    require(valid_server_save_slot(native) && native != server_save_slot(SecondPlayer, SecondPlayer, oldest->id) &&
            native != server_save_slot(FirstPlayer, SecondPlayer, newest->id) &&
            !valid_server_save_slot(L"Slot00") && !valid_server_save_slot(L"AbyssMP_1_2_.."),
            "multiplayer native slots must be scoped to the account and server without inheriting stock numbered slots");
}
