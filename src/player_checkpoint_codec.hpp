#pragma once

#include "types.hpp"

#include <cstring>

namespace abyss {

// Stock reserves part + 1 for clothes and (part + 1) * 10 + socket for accessories.
inline bool valid_reservation(std::int32_t marker) {
    return (marker >= 0 && marker <= 6) || (marker >= 10 && marker < 70);
}

// Older records identify the worn garments but omit sockets and stack markers.
// Keep a native socket only if the same garment and its charm are still present.
inline PlayerStockCheckpoint::Equipment legacy_equipment(const PlayerStockCheckpoint& saved,
                                                        const PlayerStockCheckpoint* native) {
    PlayerStockCheckpoint::Equipment result;
    for (std::size_t i = 0; i < saved.bags.size(); ++i) result.reservations[i].resize(saved.bags[i].size());
    auto reserve = [&](std::int32_t id, std::uint8_t marker) {
        if (id <= 0) return false;
        std::optional<std::size_t> match;
        for (std::size_t i = 0; i < saved.bags[0].size(); ++i) {
            const auto item = saved.bags[0][i];
            if (item.id != id || !item.count || result.reservations[0][i]) continue;
            if (native && native->equipment && i < native->bags[0].size() && native->bags[0][i] == item &&
                i < native->equipment->reservations[0].size() && native->equipment->reservations[0][i] == marker) {
                result.reservations[0][i] = marker;
                return true;
            }
            if (!match) match = i;
            else match = saved.bags[0].size(); // Do not guess between different copies.
        }
        if (!match || *match == saved.bags[0].size()) return false;
        result.reservations[0][*match] = marker;
        return true;
    };
    for (std::size_t part = 0; part < 5 && part < saved.costume.size(); ++part)
        reserve(saved.costume[part], static_cast<std::uint8_t>(part + 1));
    if (native && native->equipment) {
        for (const auto& a : native->equipment->accessories) {
            if (a.part < 0 || a.part >= 6 || a.index < 0 || a.index >= 10 ||
                static_cast<std::size_t>(a.part) >= saved.costume.size() ||
                static_cast<std::size_t>(a.part) >= native->costume.size() || saved.costume[a.part] <= 0 ||
                saved.costume[a.part] != native->costume[a.part]) continue;
            if (reserve(a.id, static_cast<std::uint8_t>((a.part + 1) * 10 + a.index))) result.accessories.push_back(a);
        }
    }
    return result;
}

inline bool valid_equipment(const PlayerStockCheckpoint& stock) {
    if (!stock.equipment) return true;
    const auto& equipment = *stock.equipment;
    if (!stock.setting_items || equipment.accessories.size() > MaxSavedEquipment) return false;
    std::array<bool, 60> occupied{};
    for (const auto& a : equipment.accessories) {
        if (a.part < 0 || a.part >= 6 || static_cast<std::size_t>(a.part) >= stock.costume.size() ||
            a.index < 0 || a.index >= 10 || a.id <= 0 || a.id > 1'000'000 ||
            std::exchange(occupied[a.part * 10 + a.index], true)) return false;
    }
    for (std::size_t i = 0; i < stock.bags.size(); ++i) {
        const auto& markers = equipment.reservations[i];
        if (markers.size() != stock.bags[i].size()) return false;
        for (std::size_t j = 0; j < markers.size(); ++j) {
            if (!valid_reservation(markers[j]) || (markers[j] && stock.bags[i][j].count <= 0)) return false;
        }
    }
    return true;
}

/// Validates native value ranges before a checkpoint is sent, stored, or applied.
inline bool valid_player_details(const PlayerCheckpoint& point) {
    constexpr auto saved_id = [](std::int32_t id) { return id >= -1 && id <= 1'000'000; };
    if (const auto& stock = point.stock) {
        if (stock->money < 0 || !saved_id(stock->backpack_id) || !saved_id(stock->selected_item) ||
            stock->companions.size() > MaxSavedCompanions || stock->equipped_items.size() > MaxSavedEquipment ||
            stock->costume.size() > MaxSavedEquipment || !valid_equipment(*stock)) return false;
        for (const auto* ids : {&stock->companions, &stock->equipped_items, &stock->costume}) {
            if (!std::all_of(ids->begin(), ids->end(), saved_id)) return false;
        }
        for (const auto& bag : stock->bags) {
            if (bag.size() > MaxSavedItemsPerBag || std::any_of(bag.begin(), bag.end(), [&](PlayerSavedItem item) {
                return !saved_id(item.id) || item.count < 0 || item.count > 1'000'000 ||
                       (item.id <= 0 && item.count != 0);
            })) return false;
        }
        if (stock->setting_items) {
            for (auto id : *stock->setting_items) if (!setting_row(stock->bags[0], id)) return false;
        }
    }
    if (const auto& live = point.live) {
        if (!live->valid_traversal()) return false;
        const auto poison = live->conditions & 7u; // Three exclusive stock poison tiers.
        if ((live->conditions & ~63u) || (poison && (poison & (poison - 1)))) return false;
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
    const std::uint8_t format = !point.stock || !point.stock->setting_items ? 1 : point.stock->equipment ? 3 : 2;
    std::vector<std::uint8_t> bytes{format, sections};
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
        if (stock->setting_items) {
            for (const auto id : *stock->setting_items) write(bytes, id);
        }
        if (const auto& equipment = stock->equipment) {
            // Bag counts already bound these one-byte markers, even with three full bags.
            for (const auto& markers : equipment->reservations)
                bytes.insert(bytes.end(), markers.begin(), markers.end());
            write(bytes, static_cast<std::uint32_t>(equipment->accessories.size()));
            for (const auto& a : equipment->accessories) {
                write(bytes, a.part);
                write(bytes, a.id);
                write(bytes, a.index);
            }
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
    if (!bytes || size < 2 || size > MaxPlayerDetailBytes || !bytes[1] || bytes[1] > 3) return false;
    if (bytes[0] != 1 && !((bytes[0] == 2 || bytes[0] == 3) && (bytes[1] & 1))) return false;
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
        if (bytes[0] >= 2) {
            for (auto& id : stock->setting_items.emplace()) if (!reader.read(id)) return false;
        }
        if (bytes[0] == 3) {
            auto& equipment = stock->equipment.emplace();
            for (std::size_t i = 0; i < stock->bags.size(); ++i) {
                const auto length = stock->bags[i].size();
                if (length > reader.remaining) return false;
                equipment.reservations[i].assign(reader.current, reader.current + length);
                reader.current += length;
                reader.remaining -= length;
            }
            if (!reader.count(count, MaxSavedEquipment, 12)) return false;
            equipment.accessories.resize(count);
            for (auto& a : equipment.accessories) {
                if (!reader.read(a.part) || !reader.read(a.id) || !reader.read(a.index)) return false;
            }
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
