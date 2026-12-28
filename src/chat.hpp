#pragma once

#include "types.hpp"

namespace abyss {

inline constexpr std::size_t MaxChatUnits = 160; // UTF-16 units in the game's single-line editor.
enum class ChatKey { none, enter, cancel, older, newer };
enum class SocialInput { none, chat, wheel };

/// Stored only in this player's local settings. Zero keeps messages visible until the next session.
struct ChatSettings {
    bool show{true};
    std::uint8_t transparency{20};
    std::uint8_t seconds{10};
    bool operator==(const ChatSettings&) const = default;

    void step_time(bool previous) {
        constexpr std::uint8_t values[]{3, 5, 8, 10, 15, 20, 30, 60, 0};
        for (std::size_t i = 0; i < std::size(values); ++i) {
            if (seconds != values[i]) continue;
            seconds = values[(i + (previous ? std::size(values) - 1 : 1)) % std::size(values)];
            return;
        }
        seconds = 10;
    }
};

struct ChatMessage {
    PeerId author{}; // Assigned by the host from the authenticated connection.
    std::wstring text;
};

struct ChatLine {
    std::wstring time, name, text;
    bool local{}, host{};
};

// Reject malformed pairs, line breaks and directional overrides before any display or logging.
inline bool valid_chat_text(std::wstring_view text) {
    if (text.empty() || text.size() > MaxChatUnits) return false;
    bool visible = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned>(text[i]);
        if (c < 32 || (c >= 0x7f && c <= 0x9f) || (c >= 0x2028 && c <= 0x202e) ||
            (c >= 0x2066 && c <= 0x2069) || c == 0xfeff || c >= 0xfffe) return false;
        if (c >= 0xd800 && c <= 0xdfff) {
            if (c > 0xdbff || ++i == text.size() || text[i] < 0xdc00 || text[i] > 0xdfff) return false;
        }
        if (c != 32 && c != 0xa0 && c != 0x3000 && !(c >= 0x2000 && c <= 0x200f)) visible = true;
    }
    return visible;
}

} // namespace abyss
