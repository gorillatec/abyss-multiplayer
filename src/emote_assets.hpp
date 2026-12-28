#pragma once

#include <string_view>

namespace abyss {

struct Emote { const wchar_t* label; std::string_view asset; };
inline constexpr Emote PlayerGestures[]{
    {L"Wave",  "/Game/AbyssMultiplayer/Emotes/A_Wave.A_Wave"},
    {L"Yes",   "/Game/AbyssMultiplayer/Emotes/A_Yes.A_Yes"},
    {L"Dance", "/Game/AbyssMultiplayer/Emotes/A_Dance.A_Dance"},
    {L"Cheer", "/Game/AbyssMultiplayer/Emotes/A_Cheer.A_Cheer"},
    {L"No",    "/Game/AbyssMultiplayer/Emotes/A_No.A_No"},
    {L"Laugh", "/Game/AbyssMultiplayer/Emotes/A_Laugh.A_Laugh"},
    {L"Bow",   "/Game/AbyssMultiplayer/Emotes/A_Bow.A_Bow"},
    {L"Shrug", "/Game/AbyssMultiplayer/Emotes/A_Shrug.A_Shrug"}
};

inline bool is_emote(std::string_view path) {
    for (auto& item : PlayerGestures) if (item.asset == path) return true;
    return false;
}

} // namespace abyss
