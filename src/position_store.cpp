#include "position_store.hpp"
#include "player_checkpoint_codec.hpp"
#include "server_save_game.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <sstream>
#include <string>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace abyss {
namespace {

namespace fs = std::filesystem;

constexpr char Signature[] = "ABYSS_POSITION"; // Identifies this mod's position files.
constexpr char SlotSignature[] = "ABYSS_SLOT"; // Identifies a named snapshot.
constexpr char ProfileSignature[] = "ABYSS_PROFILE"; // Identifies an active autosave pointer.
constexpr char ServerSignature[] = "ABYSS_SERVER"; // Identifies a multiplayer world listing.
constexpr unsigned DetailVersion = 3; // Uses the shared binary detail codec.
constexpr unsigned VitalsVersion = 2; // Supports the optional native gauges.
constexpr unsigned PositionOnlyVersion = 1; // The original position-only format.
constexpr std::size_t MaxLegacyRecordBytes = 256;
constexpr std::size_t MaxRecordBytes = MaxLegacyRecordBytes + 2 * MaxPlayerDetailBytes;
constexpr std::size_t MaxNameBytes = 120; // Bounds UTF-8 names supplied by the menu.
constexpr std::size_t MaxPersonaBytes = 128; // Steam's maximum UTF-8 display name length.
constexpr std::size_t MaxHeaderBytes = MaxLegacyRecordBytes + 64; // Allows escaping every byte of a slot label.
constexpr std::size_t MaxSlotLineBytes = MaxRecordBytes + 64; // Adds room for the player ID.
constexpr auto MaxLevel = 1000u; // Rejects invalid native map identifiers.
constexpr float CoordinateLimit = 10'000'000.0f; // Matches the session's world bounds.
constexpr float YawLimit = 1'000'000.0f; // Matches the session's rotation bounds.
std::atomic<std::uint32_t> next_temporary{}; // Makes temporary names distinct within a process.

/// Uses only known campaign identifiers for local folder names.
const wchar_t* campaign_folder(Campaign campaign) {
    switch (campaign) {
    case Campaign::hello: return L"hello";
    case Campaign::deep: return L"deep";
    default: return nullptr;
    }
}

/// Rejects travel, unrecognized campaigns and unreasonable transforms.
bool valid(const PlayerCheckpoint& checkpoint) {
    const auto& pose = checkpoint.pose;
    return checkpoint.map && checkpoint.level && checkpoint.level <= MaxLevel &&
           campaign_folder(checkpoint.campaign) &&
           std::abs(pose.x) <= CoordinateLimit && std::abs(pose.y) <= CoordinateLimit &&
           std::abs(pose.z) <= CoordinateLimit && std::abs(pose.yaw) <= YawLimit &&
           (!checkpoint.vitals || valid_player_vitals(*checkpoint.vitals));
}

/// A numeric Steam ID cannot escape the selected save directory.
std::filesystem::path record_path(const std::filesystem::path& directory, PeerId player) {
    return directory / (std::to_wstring(player) + L".dat");
}

/// Uses a same-directory atomic replacement; a failed write leaves the old file intact.
bool commit(const fs::path& destination, const std::string& record, bool replace = true) {
    if (record.size() > std::numeric_limits<DWORD>::max()) return false;
    const auto temporary = std::filesystem::path(
        destination.native() + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(next_temporary.fetch_add(1, std::memory_order_relaxed)) + L".tmp");
    const auto file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    const auto size = static_cast<DWORD>(record.size());
    DWORD written{};
    const bool flushed = WriteFile(file, record.data(), size, &written, nullptr) &&
                         written == size && FlushFileBuffers(file);
    const bool closed = CloseHandle(file) != FALSE;
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    if (flushed && closed && MoveFileExW(temporary.c_str(), destination.c_str(), flags)) {
        return true;
    }
    DeleteFileW(temporary.c_str());
    return false;
}

/// Reads a complete unsigned identifier without tolerating a minus sign or trailing text.
std::uint64_t read_id(std::istream& input) {
    std::string token;
    std::uint64_t id{};
    if (!(input >> token)) return 0;
    const auto* end = token.data() + token.size();
    const auto parsed = std::from_chars(token.data(), end, id);
    return parsed.ec == std::errc{} && parsed.ptr == end ? id : 0;
}

/// Reads the three stock gauges when the record carries them.
bool read_vitals(std::istream& input, PlayerCheckpoint& checkpoint) {
    PlayerVitals vitals{};
    if (!(input >> vitals.health >> vitals.satiety >> vitals.stamina)) return false;
    checkpoint.vitals = vitals;
    return true;
}

/// Returns the value of one hex digit, or -1 for damaged input.
int hex_value(char digit) {
    if (digit >= '0' && digit <= '9') return digit - '0';
    if (digit >= 'a' && digit <= 'f') return 10 + digit - 'a';
    if (digit >= 'A' && digit <= 'F') return 10 + digit - 'A';
    return -1;
}

/// Decodes a complete version-three trailer through the shared validator.
bool read_details(std::istream& input, PlayerCheckpoint& checkpoint) {
    const auto count = read_id(input);
    std::string encoded;
    if (!count || count > MaxPlayerDetailBytes || !(input >> encoded) ||
        encoded.size() != 2 * count) return false;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(count));
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        const auto high = hex_value(encoded[2 * index]);
        const auto low = hex_value(encoded[2 * index + 1]);
        if (high < 0 || low < 0) return false;
        bytes[index] = static_cast<std::uint8_t>(high * 16 + low);
    }
    return decode_player_details(bytes.data(), bytes.size(), checkpoint) && (checkpoint.stock || checkpoint.live);
}

/// Detects legacy and current single-player records, including records inside a slot.
std::optional<PlayerCheckpoint> read_checkpoint(std::istream& input) {
    std::string signature;
    unsigned version{};
    unsigned campaign{};
    PlayerCheckpoint checkpoint{};
    auto& pose = checkpoint.pose;
    if (!(input >> signature >> version) || signature != Signature ||
        (version != DetailVersion && version != VitalsVersion && version != PositionOnlyVersion)) return std::nullopt;
    checkpoint.map = read_id(input);
    if (!(input >> checkpoint.level >> campaign >> pose.x >> pose.y >> pose.z >> pose.yaw) ||
        (campaign != static_cast<unsigned>(Campaign::hello) &&
         campaign != static_cast<unsigned>(Campaign::deep))) return std::nullopt;
    checkpoint.campaign = static_cast<Campaign>(campaign);
    if (version == DetailVersion) {
        unsigned has_vitals{};
        if (!(input >> has_vitals) || has_vitals > 1 ||
            (has_vitals && !read_vitals(input, checkpoint)) || !read_details(input, checkpoint)) return std::nullopt;
    } else {
        input >> std::ws;
        if (version == VitalsVersion && !input.eof() && !read_vitals(input, checkpoint)) return std::nullopt;
    }
    if (!(input >> std::ws).eof() || !valid(checkpoint)) return std::nullopt;
    return checkpoint;
}

/// Writes one player with a version-three trailer only when extra details are present.
bool write_checkpoint(std::ostream& record, const PlayerCheckpoint& checkpoint, char separator) {
    const bool has_details = checkpoint.stock || checkpoint.live;
    const auto details = has_details ? encode_player_details(checkpoint) : std::vector<std::uint8_t>{};
    if (has_details && (details.empty() || details.size() > MaxPlayerDetailBytes)) return false;
    const auto& pose = checkpoint.pose;
    record << Signature << ' ' << (has_details ? DetailVersion : VitalsVersion) << separator
           << checkpoint.map << ' ' << checkpoint.level << ' '
           << static_cast<unsigned>(checkpoint.campaign) << separator
           << std::setprecision(std::numeric_limits<float>::max_digits10)
           << pose.x << ' ' << pose.y << ' ' << pose.z << ' ' << pose.yaw;
    if (has_details) record << separator << static_cast<unsigned>(checkpoint.vitals.has_value());
    if (const auto& vitals = checkpoint.vitals) {
        record << separator << vitals->health << ' ' << vitals->satiety << ' ' << vitals->stamina;
    }
    if (has_details) {
        constexpr char digits[] = "0123456789abcdef";
        std::string encoded;
        encoded.reserve(2 * details.size());
        for (const auto byte : details) {
            encoded.push_back(digits[byte >> 4]);
            encoded.push_back(digits[byte & 15]);
        }
        record << separator << details.size() << ' ' << encoded;
    }
    record << '\n';
    return static_cast<bool>(record);
}

/// Keeps prior optional values when the latest capture could not read them.
void retain_details(PlayerCheckpoint& next, const PlayerCheckpoint& previous) {
    if (!next.vitals) next.vitals = previous.vitals;
    if (!next.stock) next.stock = previous.stock;
    if (!next.live && next.map == previous.map && next.level == previous.level) next.live = previous.live;
}

/// Accepts only the numeric names this mod creates, independent of Windows locale.
std::uint64_t file_id(const fs::path& file, const wchar_t* extension) {
    if (file.extension() != extension) return 0;
    const auto name = file.stem().wstring();
    const auto id = std::wcstoull(name.c_str(), nullptr, 10);
    return id && name == std::to_wstring(id) ? id : 0;
}

/// Reads a bounded line even when a local checkpoint file is damaged.
std::string read_line(std::istream& file, char* buffer, std::size_t capacity) {
    if (!file.getline(buffer, static_cast<std::streamsize>(capacity))) return {};
    const auto size = static_cast<std::size_t>(file.gcount()) - (file.eof() ? 0 : 1);
    return std::string(buffer, size);
}

/// Uses a smaller buffer for metadata that cannot contain checkpoint data.
std::string read_line(std::istream& file) {
    std::array<char, MaxHeaderBytes + 1> buffer;
    return read_line(file, buffer.data(), buffer.size());
}

/// Keeps names displayable as one line and checks that they are valid UTF-8.
bool valid_name(std::string_view name) {
    return !name.empty() && name.size() <= MaxNameBytes &&
           std::none_of(name.begin(), name.end(), [](unsigned char value) { return value < 32 || value == 127; }) &&
           MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), nullptr, 0);
}

/// Treats a blank entered label as a request for the default label.
std::string_view trimmed_name(std::string_view name) {
    const auto first = name.find_first_not_of(' ');
    return first == std::string_view::npos ? std::string_view{} :
        name.substr(first, name.find_last_not_of(' ') - first + 1);
}

/// Snapshots and autosave profiles are siblings under the campaign directory.
fs::path slot_path(const fs::path& root, std::uint64_t id) {
    return root / L"slots" / (std::to_wstring(id) + L".slot");
}

/// Reserves retired IDs so old menu selections can never refer to a replacement snapshot.
std::uint64_t next_slot_id(const fs::path& folder) {
    std::uint64_t latest{};
    for (const auto& file : fs::directory_iterator(folder)) {
        const auto& path = file.path();
        const auto id = path.extension() == L".deleted" ? file_id(path, L".deleted") : file_id(path, L".slot");
        latest = std::max(latest, id);
    }
    return latest == std::numeric_limits<std::uint64_t>::max() ? 0 : latest + 1;
}

/// Adds a copy suffix within the original UTF-8 limit without splitting a character.
std::string duplicate_name(std::string_view original) {
    constexpr std::string_view suffix = " (Copy)";
    auto prefix = original.substr(0, MaxNameBytes - suffix.size());
    while (!prefix.empty() && !valid_name(prefix)) prefix.remove_suffix(1);
    return std::string(trimmed_name(prefix)).append(suffix);
}

/// Reads the slot metadata without parsing every player's location.
std::optional<CheckpointSlot> read_slot_header(std::istream& file, std::uint64_t id,
                                               PeerId& host, std::uint64_t& count) {
    std::istringstream header(read_line(file));
    header.imbue(std::locale::classic());
    std::string signature;
    unsigned version{};
    CheckpointSlot slot{id, {}, 0};
    if (!(header >> signature >> version >> std::quoted(slot.name)) ||
        signature != SlotSignature || (version != 1 && version != 2) || !valid_name(slot.name)) return std::nullopt;
    host = read_id(header);
    if (!host || !(header >> slot.level) || !slot.level || slot.level > MaxLevel) return std::nullopt;
    count = read_id(header);
    if (version==2 && !(slot.world=read_id(header))) return std::nullopt;
    if (!count || !(header >> std::ws).eof()) return std::nullopt;
    return slot;
}

/// Loads the complete slot from the same file handle that supplied its validated header.
std::optional<CheckpointRecords> read_slot_records(std::istream& file, PeerId host, std::uint32_t level,
                                                   std::uint64_t count, CheckpointWorld& world) {
    CheckpointRecords players;
    auto campaign = Campaign::unknown;
    bool found_host{};
    std::vector<char> buffer(MaxSlotLineBytes + 1);
    while (players.size() < count && file.peek() != std::char_traits<char>::eof()) {
        std::istringstream input(read_line(file, buffer.data(), buffer.size()));
        input.imbue(std::locale::classic());
        const auto peer = read_id(input);
        const auto checkpoint = read_checkpoint(input);
        if (players.size() >= count || !peer || !checkpoint || (!players.empty() && players.back().first >= peer) ||
            (campaign != Campaign::unknown && campaign != checkpoint->campaign)) return std::nullopt;
        campaign = checkpoint->campaign;
        if (peer == host) found_host = checkpoint->level == level;
        players.emplace_back(peer, *checkpoint);
    }
    if (!found_host || players.size() != count) return std::nullopt;
    if (world.revision) {
        // The counted tail is committed atomically with the player rows.
        unsigned anchors{}, icons{};
        if (!(file >> anchors >> icons) || anchors > 128 * MaxRouteStates || icons > StampBoard{}.size()) return {};
        for (unsigned i = 0; i < anchors; ++i) {
            const auto map = read_id(file), index = read_id(file), installer = read_id(file);
            auto& sites = world.ropes[{campaign, map}];
            if (!map || !index || index > 1024 || !installer || sites.size() >= MaxRouteStates ||
                !sites.emplace(static_cast<std::uint16_t>(index), installer).second) return {};
        }
        auto board = std::make_shared<StampBoard>();
        for (unsigned i = 0; i < icons; ++i) {
            unsigned slot{}, type{};
            MapStamp icon{};
            if (!(file >> slot >> type >> icon.level >> icon.point[0] >> icon.point[1] >> icon.point[2]) ||
                slot >= board->size() || (*board)[slot].type || type > 3) return {};
            icon.type = static_cast<std::uint8_t>(type);
            if (!valid_stamp(icon)) return {};
            (*board)[slot] = icon;
        }
        world.stamps = std::move(board);
        file >> std::ws;
    }
    if (file.peek() != std::char_traits<char>::eof() || file.bad()) return {};
    return players;
}

/// Writes either an updated or a new slot using the normal versioned checkpoint encoding.
template<typename Records>
bool write_slot(const fs::path& path, std::string_view label, PeerId host, std::uint32_t level,
                const Records& snapshot, bool replace, const CheckpointWorld& world) {
    std::ostringstream record;
    record.imbue(std::locale::classic());
    record << SlotSignature << (world.revision ? " 2 " : " 1 ") << std::quoted(label) << ' ' << host << ' ' << level << ' '
           << snapshot.size();
    if (world.revision) record << ' ' << world.revision;
    record << '\n';
    for (const auto& [peer, checkpoint] : snapshot) {
        record << peer << ' ';
        if (!write_checkpoint(record, checkpoint, ' ')) return false;
    }
    if (world.revision) {
        std::size_t anchors{};
        for (const auto& [key, sites] : world.ropes) {
            if (key.first != snapshot.begin()->second.campaign || !key.second || sites.size() > MaxRouteStates) return false;
            anchors += sites.size();
        }
        if (anchors > 128 * MaxRouteStates) return false;
        const auto icons = world.stamps ? std::ranges::count_if(*world.stamps, [](const MapStamp& s) { return s.type != 0; }) : 0;
        record << anchors << ' ' << icons << '\n';
        for (const auto& [key, sites] : world.ropes) for (const auto& [index, installer] : sites) {
            if (!index || index > 1024 || !installer) return false;
            record << key.second << ' ' << index << ' ' << installer << '\n';
        }
        if (world.stamps) for (std::size_t i = 0; i < world.stamps->size(); ++i) {
            const auto& icon = (*world.stamps)[i];
            if (!icon.type) continue;
            if (!valid_stamp(icon)) return false;
            record << i << ' ' << unsigned(icon.type) << ' ' << icon.level << ' ' << icon.point[0] << ' '
                   << icon.point[1] << ' ' << icon.point[2] << '\n';
        }
    }
    return record && commit(path, record.str(), replace);
}

} // namespace

PositionStore::PositionStore(fs::path directory)
    : directory_(std::move(directory)), root_(directory_.parent_path()) {}

std::optional<PlayerCheckpoint> PositionStore::load(PeerId player) const noexcept {
    if (directory_.empty() || !player) return std::nullopt;
    try {
        std::ifstream file(record_path(directory_, player), std::ios::binary | std::ios::ate);
        const auto count = static_cast<std::streamoff>(file.tellg());
        if (count <= 0 || count > static_cast<std::streamoff>(MaxRecordBytes)) return std::nullopt;
        std::string bytes(static_cast<std::size_t>(count), '\0');
        if (!file.seekg(0) || !file.read(bytes.data(), static_cast<std::streamsize>(count)) ||
            file.peek() != std::char_traits<char>::eof() || file.bad()) return std::nullopt;
        std::istringstream input(std::move(bytes));
        input.imbue(std::locale::classic());
        return read_checkpoint(input);
    } catch (...) {
        return std::nullopt;
    }
}

bool PositionStore::save(PeerId player, const PlayerCheckpoint& checkpoint) const noexcept {
    if (directory_.empty() || !player || !valid(checkpoint)) {
        return false;
    }
    try {
        std::error_code error;
        std::filesystem::create_directories(directory_, error);
        if (error) {
            return false;
        }
        auto next = checkpoint;
        if (!next.vitals || !next.stock || !next.live) {
            if (const auto previous = load(player); previous && previous->campaign == checkpoint.campaign) {
                retain_details(next, *previous);
            }
        }
        std::ostringstream record;
        record.imbue(std::locale::classic());
        return write_checkpoint(record, next, '\n') && commit(record_path(directory_, player), record.str());
    } catch (...) {
        return false;
    }
}

PositionStore PositionStore::open_active(fs::path default_directory) {
    PositionStore store(std::move(default_directory));
    if (store.root_.empty()) return store;
    try {
        std::ifstream file(store.root_ / L"active-profile.dat", std::ios::binary);
        std::istringstream record(read_line(file));
        record.imbue(std::locale::classic());
        std::string signature;
        unsigned version{};
        std::string name;
        if (!(record >> signature >> version) || signature != ProfileSignature || version != 1) return store;
        const auto id = read_id(record);
        if (!id || !(record >> std::quoted(name)) || !valid_name(name) || !(record >> std::ws).eof()) return store;
        auto players = store.root_ / L"profiles" / std::to_wstring(id) / L"players";
        if (fs::is_directory(players)) {
            store.directory_ = std::move(players);
            store.server_name_ = std::move(name);
        }
    } catch (...) {
        // An unreadable profile selector leaves the original autosave available.
    }
    return store;
}

std::vector<CheckpointSlot> PositionStore::slots() const noexcept {
    if (root_.empty()) return {};
    try {
        std::vector<CheckpointSlot> result;
        std::error_code error;
        for (const auto& file : fs::directory_iterator(root_ / L"slots", error)) {
            const auto id = file_id(file.path(), L".slot");
            if (!id || !file.is_regular_file()) continue;
            std::ifstream saved(file.path(), std::ios::binary);
            PeerId host{};
            std::uint64_t count{};
            if (auto slot = read_slot_header(saved, id, host, count)) result.push_back(std::move(*slot));
        }
        std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        return result;
    } catch (...) {
        return {};
    }
}

std::optional<std::uint64_t> PositionStore::save_slot(std::uint64_t id, std::string_view name, PeerId host,
                                                      const CheckpointRecords& current, const CheckpointWorld& world) const noexcept {
    if (root_.empty() || !host) return std::nullopt;
    try {
        const auto own = std::find_if(current.begin(), current.end(), [host](const auto& row) { return row.first == host; });
        if (own == current.end() || !valid(own->second)) return std::nullopt;
        const auto campaign = own->second.campaign;
        std::map<PeerId, PlayerCheckpoint> snapshot; // Includes guests who are currently offline.
        std::error_code error;
        for (const auto& file : fs::directory_iterator(directory_, error)) {
            const auto peer = file_id(file.path(), L".dat");
            if (const auto checkpoint = load(peer); checkpoint && checkpoint->campaign == campaign) {
                snapshot.emplace(peer, *checkpoint);
            }
        }
        if (error && error != std::errc::no_such_file_or_directory) return std::nullopt;
        for (const auto& [peer, checkpoint] : current) {
            if (!peer || !valid(checkpoint) || checkpoint.campaign != campaign) continue;
            auto next = checkpoint;
            auto& saved = snapshot[peer];
            retain_details(next, saved);
            saved = std::move(next);
        }
        const bool create = !id;
        std::string label(trimmed_name(name));
        const auto folder = root_ / L"slots";
        if (create) {
            fs::create_directories(folder);
            id = next_slot_id(folder);
            if (!id) return std::nullopt;
            if (label.empty()) label = "Slot " + std::to_string(id);
        } else {
            std::ifstream saved(slot_path(root_, id), std::ios::binary);
            PeerId owner{};
            std::uint64_t count{};
            const auto slot = read_slot_header(saved, id, owner, count);
            if (!slot || owner != host) return std::nullopt;
            if (label.empty()) label = slot->name;
        }
        if (!valid_name(label)) return std::nullopt;
        if (write_slot(slot_path(root_, id), label, host, own->second.level, snapshot, !create, world)) return id;
    } catch (...) {
        // Atomic replacement preserves the previous snapshot when saving fails.
    }
    return std::nullopt;
}

std::optional<CheckpointRecords> PositionStore::load_slot(std::uint64_t id, CheckpointWorld* world, PeerId owner) const noexcept {
    if (world) *world = {};
    if (root_.empty() || !id) return std::nullopt;
    try {
        std::ifstream file(slot_path(root_, id), std::ios::binary);
        PeerId host{};
        std::uint64_t count{};
        const auto slot = read_slot_header(file, id, host, count);
        if (slot && (!owner || host==owner)) {
            CheckpointWorld loaded{slot->world};
            auto players = read_slot_records(file, host, slot->level, count, loaded);
            if (world && players) *world = std::move(loaded);
            return players;
        }
    } catch (...) {
        // The caller can keep its active profile if a slot cannot be loaded.
    }
    return std::nullopt;
}

std::optional<std::uint64_t> PositionStore::duplicate_slot(std::uint64_t id, PeerId host) const noexcept {
    if (root_.empty() || !id || !host) return std::nullopt;
    try {
        std::ifstream file(slot_path(root_, id), std::ios::binary);
        PeerId owner{};
        std::uint64_t count{};
        const auto slot = read_slot_header(file, id, owner, count);
        if (!slot || owner != host) return std::nullopt;
        CheckpointWorld world{slot->world};
        const auto players = read_slot_records(file, owner, slot->level, count, world);
        if (!players) return std::nullopt;
        const auto copy = next_slot_id(root_ / L"slots");
        if (copy && write_slot(slot_path(root_, copy), duplicate_name(slot->name), host, slot->level, *players, false, world)) {
            return copy;
        }
    } catch (...) {
        // A failed duplicate leaves the source and any existing destination intact.
    }
    return std::nullopt;
}

bool PositionStore::delete_slot(std::uint64_t id, PeerId host) const noexcept {
    if (root_.empty() || !id || !host) return false;
    try {
        const auto source = slot_path(root_, id);
        {
            std::ifstream file(source, std::ios::binary);
            PeerId owner{};
            std::uint64_t count{};
            if (!read_slot_header(file, id, owner, count) || owner != host) return false;
        }
        auto retired = source;
        retired.replace_extension(L".deleted");
        return MoveFileExW(source.c_str(), retired.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
    } catch (...) {
        return false;
    }
}

std::optional<PositionStore> PositionStore::activate_profile(std::string_view name,
                                                            const CheckpointRecords& records, const RopeRegistry& ropes) const noexcept {
    if (root_.empty()) return std::nullopt;
    try {
        name = trimmed_name(name);
        if (name.empty()) name = "New server";
        if (!valid_name(name)) return std::nullopt;
        const auto profiles = root_ / L"profiles";
        fs::create_directories(profiles);
        auto id = static_cast<std::uint64_t>(std::chrono::system_clock::now().time_since_epoch().count());
        auto profile = profiles / std::to_wstring(id);
        while (!fs::create_directory(profile)) profile = profiles / std::to_wstring(++id);
        PositionStore next(profile / L"players");
        next.root_ = root_;
        next.server_name_ = name;
        fs::create_directory(next.directory_);
        for (const auto& [peer, checkpoint] : records) {
            if (!next.save(peer, checkpoint)) return std::nullopt;
        }
        if (!ropes.empty() && !next.save_ropes(ropes)) return std::nullopt;
        std::ostringstream record;
        record.imbue(std::locale::classic());
        record << ProfileSignature << " 1 " << id << ' ' << std::quoted(next.server_name_) << '\n';
        if (record && commit(root_ / L"active-profile.dat", record.str())) return next;
    } catch (...) {
        // A partial seeding never becomes the active autosave.
    }
    return std::nullopt;
}

// Profile-local anchor records only. Never persist actor pointers or replay a paid setup.
RopeRegistry PositionStore::load_ropes() const {
    if (directory_.empty()) return {};
    std::ifstream file(directory_ / L"ropes-v1.txt", std::ios::binary | std::ios::ate);
    if (!file || file.tellg() > 256 * 1024 || !file.seekg(0)) return {};
    RopeRegistry result;
    unsigned campaign{}, index{};
    MapId map{};
    PeerId installer{};
    while (file >> std::ws && !file.eof()) {
        if (!(file >> campaign >> map >> index >> installer) || campaign < 1 || campaign > 2 ||
            !map || !index || index > 1024 || !installer) return {};
        auto& anchors = result[{static_cast<Campaign>(campaign), map}];
        if (anchors.size() >= MaxRouteStates || !anchors.emplace(static_cast<std::uint16_t>(index), installer).second)
            return {};
    }
    return result;
}

bool PositionStore::save_ropes(const RopeRegistry& placements) const {
    if (directory_.empty()) return false;
    std::ostringstream data;
    for (const auto& [key, anchors] : placements)
        for (const auto& [index, installer] : anchors)
            data << static_cast<unsigned>(key.first) << ' ' << key.second << ' ' << index << ' ' << installer << '\n';
    fs::create_directories(directory_);
    return commit(directory_ / L"ropes-v1.txt", data.str());
}

bool PositionStore::pvp_enabled() const noexcept {
    return host_rule_enabled(L"pvp-enabled.dat");
}

bool PositionStore::save_pvp(bool enabled) const noexcept {
    return save_host_rule(L"pvp-enabled.dat", enabled);
}

bool PositionStore::carry_dead_enabled() const noexcept {
    return host_rule_enabled(L"carry-dead-enabled.dat");
}

bool PositionStore::save_carry_dead(bool enabled) const noexcept {
    return save_host_rule(L"carry-dead-enabled.dat", enabled);
}

bool PositionStore::host_rule_enabled(const wchar_t* filename) const noexcept {
    try {
        const auto account = root_.parent_path();
        if (account.empty()) return false;
        std::ifstream setting(account / filename, std::ios::binary);
        return read_line(setting) == "1" && setting.peek() == std::char_traits<char>::eof() && !setting.bad();
    } catch (...) {
        return false;
    }
}

bool PositionStore::save_host_rule(const wchar_t* filename, bool enabled) const noexcept {
    try {
        const auto account = root_.parent_path();
        if (account.empty()) return false;
        fs::create_directories(account);
        return commit(account / filename, enabled ? "1\n" : "0\n");
    } catch (...) {
        return false;
    }
}

/// Resolves a Steam account's common folder for checkpoints and moderation.
static std::filesystem::path host_data_root(PeerId host) noexcept {
    if (!host) return {};
    try {
        const auto required = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
        if (!required) {
            return {};
        }
        std::wstring value(required, L'\0');
        const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), required);
        if (!length || length >= required) {
            return {};
        }
        value.resize(length);
        return std::filesystem::path(value) / L"AbyssMultiplayer" / L"worlds" /
               std::to_wstring(host);
    } catch (...) {
        return {};
    }
}

RecoveryStore::RecoveryStore(fs::path directory, std::wstring_view slot) {
    if (!directory.empty() && valid_server_save_slot(slot))
        file_ = directory / (std::wstring(slot) + L".recovery");
}

RecoveryStore RecoveryStore::local(std::wstring_view slot) {
    if (!valid_server_save_slot(slot)) return {{}, {}};
    constexpr std::wstring_view prefix = L"AbyssMP_";
    const auto root = host_data_root(std::stoull(std::wstring(slot.substr(prefix.size()))));
    return {root.empty() ? root : root / L"recovery", slot};
}

// Keep the last verified floor independent of row zero and the four personal balloon saves.
static fs::path landing_path(const fs::path& slot, MapId map, std::uint32_t level, Campaign campaign) {
    return slot.native() + L"." + std::to_wstring(map) + L"." + std::to_wstring(level) +
           L"." + campaign_folder(campaign) + L".landing";
}

bool RecoveryStore::remember_landing(const PlayerCheckpoint& point) const noexcept {
    if (file_.empty() || !valid(point) || !supported_level(point.level) || !point.live ||
        !valid_player_details(point) || (point.live->flags & PlayerLiveCheckpoint::Climbing)) return false;
    try {
        std::ostringstream record;
        record.imbue(std::locale::classic());
        if (!write_checkpoint(record, {point.map, point.level, point.campaign, point.pose}, ' ')) return false;
        fs::create_directories(file_.parent_path());
        return commit(landing_path(file_, point.map, point.level, point.campaign), record.str());
    } catch (...) {
        return false;
    }
}

std::optional<Pose> RecoveryStore::landing(MapId map, std::uint32_t level, Campaign campaign) const noexcept {
    if (file_.empty() || !map || !supported_level(level) || !campaign_folder(campaign)) return {};
    try {
        std::ifstream file(landing_path(file_, map, level, campaign), std::ios::binary);
        std::istringstream line(read_line(file));
        if (!file || file.eof() || file.peek() != std::char_traits<char>::eof() || file.bad()) return {};
        line.imbue(std::locale::classic());
        const auto point = read_checkpoint(line);
        if (!point || point->map != map || point->level != level || point->campaign != campaign ||
            point->live || point->stock || point->vitals) return {};
        return point->pose;
    } catch (...) {
        return {};
    }
}

static bool complete_recovery(const PlayerCheckpoint& p) {
    return valid(p) && supported_level(p.level) && p.vitals && p.vitals->health > 0 &&
           p.live && p.stock && valid_player_details(p);
}

std::optional<RecoveryStore::Slots> RecoveryStore::read(int& active) const {
    if (file_.empty()) return std::nullopt;
    std::ifstream file(file_, std::ios::binary);
    if (!file) {
        std::error_code error;
        if (fs::exists(file_, error) || error) return std::nullopt;
        return Slots{};
    }
    std::istringstream header(read_line(file));
    std::string signature;
    unsigned count{};
    if (!(header >> signature >> active >> count) || signature != "ABYSS_RECOVERY_1" ||
        count == 0 || count > 5 || !(header >> std::ws).eof()) return std::nullopt;
    Slots result;
    std::vector<char> buffer(MaxRecordBytes + 64);
    for (unsigned i = 0; i < count; ++i) {
        std::istringstream line(read_line(file, buffer.data(), buffer.size()));
        line.imbue(std::locale::classic());
        int index{};
        if (!(line >> index) || index < 0 || index > 4) return std::nullopt;
        auto point = read_checkpoint(line);
        if (!point || !complete_recovery(*point) || !result.emplace(index, std::move(*point)).second)
            return std::nullopt;
    }
    if (!result.count(active) || file.peek() != std::char_traits<char>::eof() || file.bad()) return std::nullopt;
    return result;
}

RecoveryStore::Slots RecoveryStore::history() const {
    int active{};
    return read(active).value_or(Slots{});
}

std::optional<PlayerCheckpoint> RecoveryStore::latest(MapId map, std::uint32_t level, Campaign campaign,
                                                       int* selected) const {
    int active{};
    auto rows = read(active);
    if (!rows || rows->empty()) return std::nullopt;
    auto& p = rows->at(active);
    if (p.map != map || p.level != level || p.campaign != campaign) return std::nullopt;
    if (selected) *selected = active;
    return std::move(p);
}

bool RecoveryStore::save(int index, const PlayerCheckpoint& point) const noexcept {
    if (index < 0 || index > 4 || !complete_recovery(point)) return false;
    try {
        int active{};
        auto rows = read(active);
        if (!rows) return false;
        rows->insert_or_assign(index, point);
        std::ostringstream record;
        record.imbue(std::locale::classic());
        record << std::setprecision(std::numeric_limits<float>::max_digits10)
               << "ABYSS_RECOVERY_1 " << index << ' ' << rows->size() << '\n';
        for (const auto& [number, snapshot] : *rows) {
            record << number << ' ';
            if (!write_checkpoint(record, snapshot, ' ')) return false;
        }
        fs::create_directories(file_.parent_path());
        return commit(file_, record.str());
    } catch (...) {
        return false;
    }
}

std::filesystem::path position_store_root(PeerId host, Campaign campaign) noexcept {
    try {
        const auto* name = campaign_folder(campaign);
        const auto root = host_data_root(host);
        return !name || root.empty() ? std::filesystem::path{} : root / name / L"players";
    } catch (...) {
        return {};
    }
}

HostedServerStore::HostedServerStore(PeerId account) noexcept {
    try {
        if (auto root = host_data_root(account); !root.empty()) directory_ = root / L"servers";
    } catch (...) {
        // Leave the catalog disabled if the account directory is unavailable.
    }
}

std::optional<HostedServer> HostedServerStore::find(std::uint64_t id) const noexcept {
    if (!id || directory_.empty()) return std::nullopt;
    try {
        std::ifstream file(directory_ / std::to_wstring(id) / L"server.dat", std::ios::binary);
        std::istringstream record(read_line(file));
        record.imbue(std::locale::classic());
        std::string signature;
        unsigned version{}, campaign{}, public_lobby{}, pvp{}, carry_dead{}, festive{1};
        HostedServer server;
        server.id = id;
        if (!(record >> signature >> version >> campaign >> server.last_hosted >> server.runtime_seconds >>
              public_lobby >> pvp >> carry_dead >> std::quoted(server.name)) || signature != ServerSignature ||
            (version != 1 && version != 2) || (version == 2 && (!(record >> festive) || festive > 1)) ||
            campaign > static_cast<unsigned>(Campaign::deep) ||
            public_lobby > 1 || pvp > 1 || carry_dead > 1 || !valid_name(server.name) ||
            !(record >> std::ws).eof()) return std::nullopt;
        server.campaign = static_cast<Campaign>(campaign);
        if (!campaign_folder(server.campaign)) return std::nullopt;
        server.public_lobby = public_lobby != 0;
        server.pvp = pvp != 0;
        server.carry_dead = carry_dead != 0;
        server.festive_hats = festive != 0;
        return server;
    } catch (...) {
        return std::nullopt;
    }
}

std::vector<HostedServer> HostedServerStore::list() const noexcept {
    if (directory_.empty()) return {};
    try {
        std::vector<HostedServer> out;
        std::error_code error;
        for (const auto& entry : fs::directory_iterator(directory_, error)) {
            if (const auto server = find(file_id(entry.path(), L"")); server && server->last_hosted) {
                out.push_back(*server);
            }
        }
        std::sort(out.begin(), out.end(), [](const HostedServer& a, const HostedServer& b) {
            return a.last_hosted != b.last_hosted ? a.last_hosted > b.last_hosted : a.id > b.id;
        });
        return out;
    } catch (...) {
        return {};
    }
}

std::optional<HostedServer> HostedServerStore::create(std::string_view name, Campaign campaign,
                                                      bool public_lobby, bool pvp, bool carry_dead) const noexcept {
    if (directory_.empty() || !campaign_folder(campaign)) return std::nullopt;
    try {
        name = trimmed_name(name);
        if (name.empty()) name = "New server";
        if (!valid_name(name)) return std::nullopt;
        fs::create_directories(directory_);
        auto id = static_cast<std::uint64_t>(std::chrono::system_clock::now().time_since_epoch().count());
        while (!fs::create_directory(directory_ / std::to_wstring(id))) ++id;
        HostedServer server{id, std::string(name), campaign, 0, 0, public_lobby, pvp, carry_dead};
        if (update(server)) return server;
    } catch (...) {
        // A failed write cannot appear as a hosted world.
    }
    return std::nullopt;
}

bool HostedServerStore::update(const HostedServer& server) const noexcept {
    if (!server.id || directory_.empty() || !valid_name(server.name) || !campaign_folder(server.campaign)) return false;
    try {
        std::ostringstream record;
        record.imbue(std::locale::classic());
        record << ServerSignature << " 2 " << static_cast<unsigned>(server.campaign) << ' ' <<
            server.last_hosted << ' ' << server.runtime_seconds << ' ' << server.public_lobby << ' ' <<
            server.pvp << ' ' << server.carry_dead << ' ' << std::quoted(server.name) << ' ' << server.festive_hats << '\n';
        return record && commit(directory_ / std::to_wstring(server.id) / L"server.dat", record.str());
    } catch (...) {
        return false;
    }
}

PositionStore HostedServerStore::checkpoints(std::uint64_t id) const {
    if (!id || directory_.empty()) return PositionStore({});
    return PositionStore::open_active(directory_ / std::to_wstring(id) / L"players");
}

bool HostedServerStore::duplicate_checkpoints(const HostedServer& source, HostedServer destination) const noexcept {
    if (!source.id || source.id == destination.id || !find(source.id) || !find(destination.id)) return false;
    try {
        auto target = checkpoints(destination.id);
        auto original = checkpoints(source.id);
        const auto& start = original.directory_;
        std::error_code error;
        if (fs::exists(start)) {
            for (const auto& file : fs::directory_iterator(start, error)) {
                const auto peer = file_id(file.path(), L".dat");
                if (!peer || !file.is_regular_file()) continue;
                const auto checkpoint = original.load(peer);
                if (!checkpoint || !target.save(peer, *checkpoint)) return false;
            }
            if (error) return false;
        }
        destination.name = duplicate_name(source.name);
        destination.festive_hats = source.festive_hats;
        destination.last_hosted = source.last_hosted;
        destination.runtime_seconds = source.runtime_seconds;
        return update(destination);
    } catch (...) {
        return false;
    }
}

bool HostedServerStore::retire(std::uint64_t id) const noexcept {
    if (!find(id)) return false;
    try {
        const auto folder = directory_ / std::to_wstring(id);
        return MoveFileExW((folder / L"server.dat").c_str(), (folder / L"server.deleted").c_str(),
                           MOVEFILE_WRITE_THROUGH) != FALSE;
    } catch (...) {
        return false;
    }
}

std::filesystem::path ban_store_root(PeerId host) noexcept {
    try {
        const auto root = host_data_root(host);
        return root.empty() ? root : root / L"bans";
    } catch (...) {
        return {};
    }
}

BanStore::BanStore(std::filesystem::path directory) : directory_(std::move(directory)) {}

std::optional<std::map<PeerId, std::wstring>> BanStore::load() const noexcept {
    if (directory_.empty()) return std::nullopt;
    try {
        std::map<PeerId, std::wstring> bans;
        std::error_code error;
        auto entry = fs::directory_iterator(directory_, error);
        if (error == std::errc::no_such_file_or_directory) return bans;
        for (; !error && entry != fs::directory_iterator{}; entry.increment(error)) {
            const auto peer = file_id(entry->path(), L".ban");
            if (!peer) continue;
            std::wstring name;
            if (fs::is_regular_file(entry->symlink_status())) {
                std::ifstream file(entry->path(), std::ios::binary);
                const auto line = read_line(file);
                if (!line.empty() && line.size() <= MaxPersonaBytes &&
                    std::none_of(line.begin(), line.end(), [](unsigned char ch) { return ch < 32 || ch == 127; })) {
                    std::array<wchar_t, MaxPersonaBytes> buffer{};
                    const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line.data(),
                                                           static_cast<int>(line.size()), buffer.data(),
                                                           static_cast<int>(buffer.size()));
                    if (size > 0) name.assign(buffer.data(), static_cast<std::size_t>(size));
                }
            }
            // The numeric filename preserves the ban even when its display name is unreadable.
            bans.emplace(peer, std::move(name));
        }
        if (!error) return bans;
    } catch (...) {
        // The host must never replace an unreadable list with an empty one.
    }
    return std::nullopt;
}

bool BanStore::add(PeerId player, std::wstring_view name) const noexcept {
    if (directory_.empty() || !player) return false;
    try {
        std::string record;
        if (!name.empty() && name.size() <= MaxPersonaBytes &&
            std::none_of(name.begin(), name.end(), [](wchar_t ch) { return ch < 32 || ch == 127; })) {
            std::array<char, MaxPersonaBytes> buffer{};
            const auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(),
                                                   static_cast<int>(name.size()), buffer.data(),
                                                   static_cast<int>(buffer.size()), nullptr, nullptr);
            if (size > 0) record.assign(buffer.data(), static_cast<std::size_t>(size));
        }
        record += '\n';
        fs::create_directories(directory_);
        return commit(directory_ / (std::to_wstring(player) + L".ban"), record);
    } catch (...) {
        return false;
    }
}

bool BanStore::remove(PeerId player) const noexcept {
    if (directory_.empty() || !player) return false;
    try {
        if (DeleteFileW((directory_ / (std::to_wstring(player) + L".ban")).c_str())) return true;
        const auto error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    } catch (...) {
        return false;
    }
}

} // namespace abyss
