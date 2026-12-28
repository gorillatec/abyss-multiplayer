#include "update_notice.hpp"

#include <windows.h>
#include <winhttp.h>

#include <fstream>
#include <memory>

namespace abyss::updates {
namespace {

// Both the installer marker and Vortex's version file contain one short ASCII token.
std::string token(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    char data[32];
    file.read(data, sizeof(data));
    if (!file.eof()) return {};
    std::string value(data, static_cast<std::size_t>(file.gcount()));
    while (value.ends_with('\n') || value.ends_with('\r')) value.pop_back();
    return value;
}

std::wstring vortex_version() {
    const auto* root = _wgetenv(L"LOCALAPPDATA");
    if (!root || !*root) return {};
    auto value = token(std::filesystem::path(root) / L"AbyssMultiplayer" / L"vortex.version");
    return {value.begin(), value.end()};
}

// Read just the redirect to the stable tag. Never follow it or download a response body.
std::wstring github_version() {
    using Handle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
    Handle session(WinHttpOpen(L"AbyssMultiplayer", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              nullptr, nullptr, 0), WinHttpCloseHandle);
    if (!session || !WinHttpSetTimeouts(session.get(), 2000, 2500, 2500, 3000)) return {};
    Handle connection(WinHttpConnect(session.get(), L"github.com", INTERNET_DEFAULT_HTTPS_PORT, 0), WinHttpCloseHandle);
    if (!connection) return {};
    Handle request(WinHttpOpenRequest(connection.get(), L"HEAD", L"/gorillatec/abyss-multiplayer/releases/latest",
                                      nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE), WinHttpCloseHandle);
    DWORD disable = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_REDIRECTS;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
        !WinHttpSendRequest(request.get(), nullptr, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) return {};
    DWORD status{}, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                             &status, &size, nullptr) || status != HTTP_STATUS_REDIRECT) return {};
    wchar_t location[160]{};
    size = sizeof(location);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION, nullptr, location, &size, nullptr)) return {};
    URL_COMPONENTS url{};
    url.dwStructSize = sizeof(url);
    url.dwHostNameLength = url.dwUrlPathLength = 1; // Return views into location, including any query suffix.
    if (!WinHttpCrackUrl(location, size / sizeof(wchar_t), 0, &url) || url.nScheme != INTERNET_SCHEME_HTTPS ||
        url.nPort != INTERNET_DEFAULT_HTTPS_PORT || std::wstring_view(url.lpszHostName, url.dwHostNameLength) != L"github.com")
        return {};
    constexpr std::wstring_view prefix = L"/gorillatec/abyss-multiplayer/releases/tag/v";
    const std::wstring_view path(url.lpszUrlPath, url.dwUrlPathLength);
    return path.starts_with(prefix) ? std::wstring(path.substr(prefix.size())) : std::wstring{};
}

} // namespace

std::wstring check_release(const std::filesystem::path& folder, std::wstring_view installed) {
    if (folder.empty()) return {};
    const auto source = channel(token(folder / L"enabled.txt"),
        std::filesystem::exists(folder / L"__folder_managed_by_vortex") ||
        std::filesystem::exists(folder / L"dlls" / L"__folder_managed_by_vortex"));
    if (source == Channel::none) return {};
    return notice(source, installed, source == Channel::github ? github_version() : vortex_version());
}

} // namespace abyss::updates
