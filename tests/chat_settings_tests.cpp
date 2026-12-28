#include "chat_log.hpp"

#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace abyss;

static void require(bool condition) {
    if (!condition) throw std::runtime_error("Local party chat test failed");
}

int main() {
    const auto root = fs::temp_directory_path() / (L"abyss-chat-" + std::to_wstring(GetCurrentProcessId()));
    require(fs::create_directory(root));
    const auto select = [&](const wchar_t* profile) {
        require(_wputenv_s(L"LOCALAPPDATA", (root / profile).c_str()) == 0);
    };
    select(L"client");
    ChatSettings client;
    require(load_chat_settings() == client);
    client.show = false;
    client.transparency = 60;
    client.step_time(true);
    require(client.seconds == 8);
    require(save_chat_settings(client));
    ChatLine line{L"", L"Scout", L"Meet me at the gate."};
    ChatLog log;
    log.record(line, false);
    require(line.time.size() == 5 && !fs::exists(chat_folder() / "ChatLogs"));
    select(L"host");
    require(load_chat_settings() == ChatSettings{});
    auto host = load_chat_settings();
    host.seconds = 60;
    host.step_time(false);
    require(host.seconds == 0 && save_chat_settings(host) && load_chat_settings() == host);
    log.record(line, true);
    ChatLine invalid{L"", L"Scout", L"invalid\nsecond line"};
    log.record(invalid, true);
    log.reset();
    const auto logs = chat_folder() / "ChatLogs";
    auto file = fs::directory_iterator(logs)->path();
    {
        std::ifstream in(file);
        std::string row;
        require(std::getline(in, row) && row.ends_with("\tScout\tMeet me at the gate."));
        require(!std::getline(in, row));
    }
    fs::remove(file);
    fs::remove(logs);
    select(L"client");
    require(load_chat_settings() == client);
    for (auto role : {L"client", L"host"}) {
        select(role);
        fs::remove(chat_folder() / "chat.ini");
        fs::remove(chat_folder());
        fs::remove(root / role);
    }
    fs::remove(root);
}
