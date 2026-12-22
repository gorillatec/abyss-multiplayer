#pragma once

#include "types.hpp"

#include <cstring>

namespace abyss {

/// Validates native value ranges before a checkpoint is sent, stored, or applied.
inline bool valid_player_details(const PlayerCheckpoint& point) {
    constexpr auto saved_id = [](std::int32_t id) { return id >= -1 && id <= 1'000'000; };
    if (const auto& stock = point.stock) {
        if (stock->money < 0 || !saved_id(stock->backpack_id) || !saved_id(stock->selected_item) ||
            stock->companions.size() > MaxSavedCompanions || stock->equipped_items.size() > MaxSavedEquipment ||
            stock->costume.size() > MaxSavedEquipment) return false;
        for (const auto* ids : {&stock->companions, &stock->equipped_items, &stock->costume}) {
            if (!std::all_of(ids->begin(), ids->end(), saved_id)) return false;
        }
        for (const auto& bag : stock->bags) {
            if (bag.size() > MaxSavedItemsPerBag || std::any_of(bag.begin(), bag.end(), [&](PlayerSavedItem item) {
                return !saved_id(item.id) || item.count < 0 || item.count > 1'000'000 ||
                       (item.id <= 0 && item.count != 0);
            })) return false;
        }
    }
    if (const auto& live = point.live) {
        if (live->rope_anchor > 1024 || (live->rope_anchor && !(live->flags & PlayerLiveCheckpoint::Climbing))) return false;
        const auto poison = live->conditions & 7u; // Three exclusive stock poison tiers.
        if ((live->flags & ~3u) || (live->conditions & ~63u) || (poison && (poison & (poison - 1)))) return false;
        for (std::size_t index = 0; index < live->timers.size(); ++index) {
            const auto time = live->timers[index];
            const bool active = (live->conditions & (1u << index)) != 0;
            if (active ? time != -1.0f && !(time > 0.0f && time <= 604800.0f) : time != 0.0f) return false;
        }
    }
    return true;
}

namespace player_detail_codec {

/// Writes only explicit 32-bit stock values in little-endian order.
template <typename Value>
void write(std::vector<std::uint8_t>& bytes, Value value) {
    static_assert(sizeof(Value) == sizeof(std::uint32_t), "Only fixed stock scalar values are supported.");
    std::uint32_t bits{};
    std::memcpy(&bits, &value, sizeof(bits));
    for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>(bits >> shift));
}

/// Reads bounded little-endian player state without interpreting any Unreal object memory.
struct Reader {
    const std::uint8_t* current;
    std::size_t remaining;

    template <typename Value>
    bool read(Value& value) {
        static_assert(sizeof(Value) == sizeof(std::uint32_t), "Only fixed stock scalar values are supported.");
        if (remaining < sizeof(Value)) return false;
        std::uint32_t bits{};
        for (unsigned shift = 0; shift < 32; shift += 8) bits |= static_cast<std::uint32_t>(*current++) << shift;
        remaining -= sizeof(Value);
        std::memcpy(&value, &bits, sizeof(bits));
        return true;
    }

    /// Rejects declared containers that could exceed the frame before allocating them.
    bool count(std::uint32_t& size, std::size_t limit, std::size_t element_bytes) {
        return read(size) && size <= limit && size <= remaining / element_bytes;
    }
};

} // namespace player_detail_codec

/// Encodes independent stock and live sections for a checkpoint or a sparse reliable update.
inline std::vector<std::uint8_t> encode_player_details(const PlayerCheckpoint& point) {
    using player_detail_codec::write;
    const auto sections = static_cast<std::uint8_t>((point.stock ? 1 : 0) | (point.live ? 2 : 0));
    if (!sections || !valid_player_details(point)) return {};
    std::vector<std::uint8_t> bytes{1, sections}; // Detail format, then present sections.
    if (const auto& stock = point.stock) {
        write(bytes, stock->money);
        write(bytes, stock->backpack_id);
        write(bytes, stock->selected_item);
        for (const auto& bag : stock->bags) {
            write(bytes, static_cast<std::uint32_t>(bag.size()));
            for (const auto item : bag) {
                write(bytes, item.id);
                write(bytes, item.count);
                write(bytes, item.work);
            }
        }
        for (const auto* ids : {&stock->companions, &stock->equipped_items, &stock->costume}) {
            write(bytes, static_cast<std::uint32_t>(ids->size()));
            for (const auto id : *ids) write(bytes, id);
        }
    }
    if (const auto& live = point.live) {
        bytes.push_back(live->flags);
        bytes.push_back(live->conditions);
        for (const auto time : live->timers) write(bytes, time);
        if (live->rope_anchor) write(bytes, live->rope_anchor);
    }
    return bytes;
}

/// Decodes the full bounded payload before making any changes to the recipient's checkpoint.
inline bool decode_player_details(const std::uint8_t* bytes, std::size_t size, PlayerCheckpoint& point) {
    if (!bytes || size < 2 || size > MaxPlayerDetailBytes || bytes[0] != 1 || !bytes[1] || bytes[1] > 3) return false;
    player_detail_codec::Reader reader{bytes + 2, size - 2};
    PlayerCheckpoint fields;
    if (bytes[1] & 1) {
        auto stock = std::make_shared<PlayerStockCheckpoint>();
        if (!reader.read(stock->money) || !reader.read(stock->backpack_id) || !reader.read(stock->selected_item)) return false;
        std::uint32_t count{};
        for (auto& bag : stock->bags) {
            if (!reader.count(count, MaxSavedItemsPerBag, 12)) return false;
            bag.resize(count);
            for (auto& item : bag) {
                if (!reader.read(item.id) || !reader.read(item.count) || !reader.read(item.work)) return false;
            }
        }
        for (auto* ids : {&stock->companions, &stock->equipped_items, &stock->costume}) {
            if (!reader.count(count, ids == &stock->companions ? MaxSavedCompanions : MaxSavedEquipment, 4)) return false;
            ids->resize(count);
            for (auto& id : *ids) if (!reader.read(id)) return false;
        }
        fields.stock = std::move(stock);
    }
    if (bytes[1] & 2) {
        if (reader.remaining < 2) return false;
        PlayerLiveCheckpoint live;
        live.flags = *reader.current++;
        live.conditions = *reader.current++;
        reader.remaining -= 2;
        for (auto& time : live.timers) if (!reader.read(time)) return false;
        if (reader.remaining && (!reader.read(live.rope_anchor) || !live.rope_anchor)) return false;
        fields.live = live;
    }
    if (reader.remaining || !valid_player_details(fields)) return false;
    point.stock = std::move(fields.stock);
    point.live = fields.live;
    return true;
}

} // namespace abyss
