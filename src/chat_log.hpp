#pragma once

#include "chat.hpp"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace abyss {

inline std::filesystem::path chat_folder() {
    const auto* root = _wgetenv(L"LOCALAPPDATA");
    return root && *root ? std::filesystem::path(root) / L"AbyssMultiplayer" : std::filesystem::path{};
}

inline ChatSettings load_chat_settings() {
    const auto dir = chat_folder();
    if (dir.empty()) return {};
    const auto path = dir / L"chat.ini";
    ChatSettings settings;
    settings.show = GetPrivateProfileIntW(L"Chat", L"Show", 1, path.c_str()) != 0;
    const auto transparency = GetPrivateProfileIntW(L"Chat", L"Transparency", 20, path.c_str());
    const auto seconds = GetPrivateProfileIntW(L"Chat", L"FadeAfterSeconds", 10, path.c_str());
    if (transparency <= 100 && transparency % 10 == 0)
        settings.transparency = static_cast<std::uint8_t>(transparency);
    if (seconds <= 60) settings.seconds = static_cast<std::uint8_t>(seconds);
    return settings;
}

inline bool save_chat_settings(ChatSettings settings) {
    const auto dir = chat_folder();
    if (dir.empty()) return false;
    std::error_code error;
    std::filesystem::create_directories(dir, error);
    if (error) return false;
    const auto path = dir / L"chat.ini";
    auto put = [&](const wchar_t* key, unsigned value) {
        return WritePrivateProfileStringW(L"Chat", key, std::to_wstring(value).c_str(), path.c_str());
    };
    return put(L"Show", settings.show) && put(L"Transparency", settings.transparency) &&
           put(L"FadeAfterSeconds", settings.seconds);
}

/// Delivery time and display text only. No account numbers, game paths or unsent drafts.
class ChatLog {
    std::ofstream stream_;
    bool started_{};

    void open(const SYSTEMTIME& now) {
        started_ = true;
        const auto root = chat_folder();
        if (root.empty()) return;
        const auto folder = root / L"ChatLogs";
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        if (error) return;
        wchar_t name[48]{};
        std::swprintf(name, 48, L"%04u-%02u-%02u_%02u-%02u-%02u-%03u.log",
                      now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
        stream_.open(folder / name, std::ios::binary | std::ios::app);
    }

public:
    void reset() {
        if (stream_.is_open()) stream_.close();
        started_ = false;
    }

    void record(ChatLine& line, bool hosting) {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        wchar_t time[12]{};
        std::swprintf(time, 12, L"%02u:%02u:%02u", now.wHour, now.wMinute, now.wSecond);
        line.time.assign(time, 5);
        if (!hosting || !valid_chat_text(line.name) || !valid_chat_text(line.text)) return;
        if (!started_) open(now);
        if (!stream_.is_open()) return;
        const auto entry = std::wstring(time) + L"\t" + line.name + L"\t" + line.text + L"\r\n";
        char buffer[1200];
        const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, entry.data(),
                                               static_cast<int>(entry.size()), buffer, sizeof(buffer), nullptr, nullptr);
        if (bytes > 0) stream_.write(buffer, bytes).flush();
    }
};

} // namespace abyss
