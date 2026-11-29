#include "position_store.hpp"

#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <utility>

#include <windows.h>

namespace abyss {
namespace {

constexpr char Signature[] = "ABYSS_POSITION"; // Identifies this mod's position files.
constexpr unsigned Version = 2; // Supports the optional native stats trailer.
constexpr unsigned PositionOnlyVersion = 1; // The original position-only format.
constexpr std::size_t MaxRecordBytes = 256; // Bounds parsing even if a file is damaged.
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
bool commit(const std::filesystem::path& destination, const std::string& record) {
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
    if (flushed && closed && MoveFileExW(temporary.c_str(), destination.c_str(),
                                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    DeleteFileW(temporary.c_str());
    return false;
}

} // namespace

PositionStore::PositionStore(std::filesystem::path directory) : directory_(std::move(directory)) {}

std::optional<PlayerCheckpoint> PositionStore::load(PeerId player) const noexcept {
    if (directory_.empty() || !player) {
        return std::nullopt;
    }
    try {
        std::ifstream file(record_path(directory_, player), std::ios::binary);
        std::array<char, MaxRecordBytes + 1> bytes{};
        file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!file.eof() || file.bad() || file.gcount() <= 0 ||
            file.gcount() > static_cast<std::streamsize>(MaxRecordBytes)) {
            return std::nullopt;
        }

        std::istringstream input(std::string(bytes.data(), static_cast<std::size_t>(file.gcount())));
        input.imbue(std::locale::classic());
        std::string signature;
        std::string map_token; // Parse unsigned map keys without accepting negative values.
        unsigned version{};
        unsigned campaign{};
        PlayerCheckpoint checkpoint;
        auto& pose = checkpoint.pose;
        if (!(input >> signature >> version >> map_token >> checkpoint.level >> campaign >>
              pose.x >> pose.y >> pose.z >> pose.yaw) ||
            signature != Signature || (version != Version && version != PositionOnlyVersion) ||
            (campaign != static_cast<unsigned>(Campaign::hello) &&
             campaign != static_cast<unsigned>(Campaign::deep))) {
            return std::nullopt;
        }
        const auto* map_end = map_token.data() + map_token.size();
        const auto parsed = std::from_chars(map_token.data(), map_end, checkpoint.map);
        checkpoint.campaign = static_cast<Campaign>(campaign);
        input >> std::ws;
        if (version == Version && !input.eof()) {
            PlayerVitals vitals{};
            if (!(input >> vitals.health >> vitals.satiety >> vitals.stamina)) {
                return std::nullopt;
            }
            checkpoint.vitals = vitals;
            input >> std::ws;
        }
        if (parsed.ec != std::errc{} || parsed.ptr != map_end || !input.eof() || !valid(checkpoint)) {
            return std::nullopt;
        }
        return checkpoint;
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
        const auto& pose = checkpoint.pose;
        auto vitals = checkpoint.vitals; // An unavailable sample must not erase saved stats.
        if (!vitals) {
            if (const auto previous = load(player); previous && previous->campaign == checkpoint.campaign) {
                vitals = previous->vitals;
            }
        }
        std::ostringstream record;
        record.imbue(std::locale::classic());
        record << Signature << ' ' << Version << '\n' << checkpoint.map << ' ' << checkpoint.level << ' '
               << static_cast<unsigned>(checkpoint.campaign) << '\n'
               << std::setprecision(std::numeric_limits<float>::max_digits10)
               << pose.x << ' ' << pose.y << ' ' << pose.z << ' ' << pose.yaw << '\n';
        if (vitals) {
            record << vitals->health << ' ' << vitals->satiety << ' ' << vitals->stamina << '\n';
        }
        return record && commit(record_path(directory_, player), record.str());
    } catch (...) {
        return false;
    }
}

std::filesystem::path position_store_root(PeerId host, Campaign campaign) noexcept {
    const auto* name = campaign_folder(campaign);
    if (!host || !name) {
        return {};
    }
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
               std::to_wstring(host) / name / L"players";
    } catch (...) {
        return {};
    }
}

} // namespace abyss
