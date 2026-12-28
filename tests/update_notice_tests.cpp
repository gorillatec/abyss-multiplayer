#include "update_notice.hpp"

#include <windows.h>

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace abyss::updates;

static void require(bool ok) {
    if (!ok) throw std::runtime_error("Unexpected title update routing");
}

int main(int argc, char** argv) {
    require(notice(Channel::github, L"0.1.9", L"0.1.10").find(L"GitHub Releases") != std::wstring::npos);
    require(!notice(Channel::nexus, L"0.99.99", L"1.0.0").empty());
    require(notice(Channel::none, L"1.2.3", L"2.0.0").empty());
    for (auto bad : {L"", L"1.2", L"1.2.3", L"0.2.100", L"1.2.10-beta", L"v2.0.0", L"-1.0.0",
                     L"2.0.0.1", L"2.0.0\nOther", L" 2.0.0", L"9999999999.1.2", L"2..0"}) {
        require(notice(Channel::vortex, L"1.2.3", bad).empty());
    }
    const auto dir = fs::temp_directory_path() / (L"abyss-updates-" + std::to_wstring(GetCurrentProcessId()));
    require(fs::create_directory(dir));
    require(_wputenv_s(L"LOCALAPPDATA", dir.c_str()) == 0);
    const auto mod = dir / "AbyssMultiplayer";
    fs::create_directories(mod / "dlls");
    const auto marker = mod / "enabled.txt", cache = mod / "vortex.version";
    require(check_release(mod, L"0.1.1").empty());
    std::ofstream(marker) << "Nexus";
    require(check_release(mod, L"0.1.1").empty());
    std::ofstream(cache) << "0.1.12";
    require(check_release(mod, L"0.1.1").ends_with(L"Nexus Mods"));
    std::ofstream(marker) << "Vortex";
    require(check_release(mod, L"0.1.1").ends_with(L"Vortex"));
    require(check_release(mod, L"0.1.12").empty() && check_release(mod, L"0.1.20").empty());
    std::ofstream(marker) << "GitHub";
    for (auto folder : {mod, mod / "dlls"}) {
        const auto flag = folder / "__folder_managed_by_vortex";
        std::ofstream(flag) << "";
        require(check_release(mod, L"0.1.1").ends_with(L"Vortex"));
        fs::remove(flag);
    }
    // The ordinary test suite stays offline. Opt in to check the published redirect.
    if (argc == 2 && std::string_view(argv[1]) == "--online") {
        const auto text = check_release(mod, L"0.0.0");
        std::wcout << text << std::endl;
        require(text.ends_with(L"GitHub Releases"));
    }
    std::ofstream(marker) << "other";
    require(check_release(mod, L"0.1.1").empty());
    std::ofstream(marker) << "Vortex";
    std::ofstream(cache) << "1.0.0" << std::string(50, ' ');
    require(check_release(mod, L"0.1.1").empty());
    fs::remove(cache);
    fs::remove(marker);
    fs::remove(mod / "dlls");
    fs::remove(mod);
    fs::remove(dir);
}
