#include "runtime/plugin_release_source.hpp"

#include "json.hpp"
#include "release_url.hpp"

#include <Windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace leonidaradio::runtime {

namespace {

using resources::JsonKind;
using resources::JsonParser;
using resources::JsonValue;
using resources::detail::is_allowed_release_url;

struct ScopedWinHttpHandle {
    HINTERNET handle = nullptr;
    ~ScopedWinHttpHandle() {
        if (handle != nullptr) {
            WinHttpCloseHandle(handle);
        }
    }
};

bool parse_https_url(
    std::string_view url,
    std::wstring& host,
    std::wstring& path) {
    constexpr std::string_view prefix = "https://";
    if (url.rfind(prefix, 0) != 0) {
        return false;
    }
    const std::string_view rest = url.substr(prefix.size());
    const std::size_t slash = rest.find('/');
    const std::string_view authority =
        slash == std::string_view::npos ? rest : rest.substr(0, slash);
    if (authority.empty() ||
        authority.find(':') != std::string_view::npos ||
        authority.find('@') != std::string_view::npos) {
        return false;
    }
    host.assign(authority.begin(), authority.end());
    path = slash == std::string_view::npos
        ? std::wstring{L"/"}
        : std::wstring(rest.substr(slash).begin(), rest.substr(slash).end());
    return !path.empty();
}

std::wstring widen_utf8(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(needed), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
            result.data(), needed) <= 0) {
        return {};
    }
    return result;
}

bool is_plugin_zip_asset(
    const std::string& name,
    const std::string& url,
    std::string& download_url) {
    if (!is_allowed_release_url(url) || name.size() < 4 ||
        name.size() > 128) {
        return false;
    }
    std::string lower;
    lower.reserve(name.size());
    for (const unsigned char character : name) {
        lower.push_back(static_cast<char>(std::tolower(character)));
    }
    if (lower.rfind(".zip") != lower.size() - 4 ||
        lower.find("leonidaradio") == std::string::npos) {
        return false;
    }
    download_url = url;
    return true;
}

PluginReleaseHttpResult winhttp_get(
    const std::string& url,
    const std::atomic<bool>& stop_requested) {
    PluginReleaseHttpResult result;
    std::wstring host;
    std::wstring path;
    if (stop_requested.load(std::memory_order_acquire) ||
        !is_allowed_release_url(url) || !parse_https_url(url, host, path)) {
        return result;
    }
    ScopedWinHttpHandle session(WinHttpOpen(
        L"LeonidaRadio/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (session.handle == nullptr) {
        return result;
    }
    DWORD timeout_ms = 8000;
    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    (void)WinHttpSetOption(session.handle, WINHTTP_OPTION_CONNECT_TIMEOUT,
                           &timeout_ms, sizeof(timeout_ms));
    (void)WinHttpSetOption(session.handle, WINHTTP_OPTION_RECEIVE_TIMEOUT,
                           &timeout_ms, sizeof(timeout_ms));
    (void)WinHttpSetOption(session.handle, WINHTTP_OPTION_REDIRECT_POLICY,
                           &redirect_policy, sizeof(redirect_policy));
    ScopedWinHttpHandle connect(
        WinHttpConnect(session.handle, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (connect.handle == nullptr) {
        return result;
    }
    ScopedWinHttpHandle request(WinHttpOpenRequest(
        connect.handle, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (request.handle == nullptr) {
        return result;
    }
    (void)WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY,
                           &redirect_policy, sizeof(redirect_policy));
    if (!WinHttpSendRequest(request.handle,
                            L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2026-03-10\r\n",
                            0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        return result;
    }
    if (!WinHttpReceiveResponse(request.handle, nullptr)) {
        return result;
    }
    DWORD status = 0;
    DWORD status_size = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
        return result;
    }
    result.status_code = static_cast<int>(status);
    // 超出限长的响应直接视为无效，避免后台线程堆积任意大小正文。
    constexpr std::size_t kMaxBodyBytes = 2 * 1024 * 1024;
    for (;;) {
        if (stop_requested.load(std::memory_order_acquire)) {
            return {};
        }
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.handle, &available)) {
            return {};
        }
        if (available == 0) {
            break;
        }
        if (result.body.size() + static_cast<std::size_t>(available) >
            kMaxBodyBytes) {
            return {};
        }
        std::vector<char> buffer(available);
        DWORD read_bytes = 0;
        if (!WinHttpReadData(request.handle, buffer.data(), available, &read_bytes)) {
            return {};
        }
        if (read_bytes == 0) {
            break;
        }
        result.body.append(buffer.data(), read_bytes);
    }
    result.transport_ok = true;
    return result;
}

bool is_allowed_web_url(std::wstring_view url) {
    if (url.size() <= 8 ||
        (url.substr(0, 7) != L"http://" && url.substr(0, 8) != L"https://")) {
        return false;
    }
    for (const wchar_t character : url) {
        if (character < 0x20 || character == 0x7F) {
            return false;
        }
    }
    return true;
}

}  // namespace

bool parse_github_latest_release(
    const std::string& body,
    GitHubLatestRelease& out) {
    out = {};
    JsonValue root;
    if (!JsonParser(body).parse(root) || root.kind != JsonKind::object) {
        return false;
    }
    const auto tag = root.object.find("tag_name");
    const auto html = root.object.find("html_url");
    const auto assets = root.object.find("assets");
    if (tag == root.object.end() || tag->second.kind != JsonKind::string ||
        tag->second.string.empty() || tag->second.string.size() > 64 ||
        assets == root.object.end() || assets->second.kind != JsonKind::array) {
        return false;
    }
    out.tag_name = tag->second.string;
    if (html != root.object.end() && html->second.kind == JsonKind::string &&
        is_allowed_web_url(widen_utf8(html->second.string))) {
        out.html_url = html->second.string;
    }
    for (const JsonValue& asset : assets->second.array) {
        if (asset.kind != JsonKind::object) {
            continue;
        }
        const auto name = asset.object.find("name");
        const auto url = asset.object.find("browser_download_url");
        if (name == asset.object.end() || name->second.kind != JsonKind::string ||
            url == asset.object.end() || url->second.kind != JsonKind::string) {
            continue;
        }
        if (is_plugin_zip_asset(
                name->second.string, url->second.string, out.zip_download_url)) {
            break;
        }
    }
    return true;
}

settings::SettingsOptions::PluginUpdateResponse fetch_github_latest_release(
    const std::atomic<bool>& stop_requested,
    PluginReleaseHttpFetch http_fetch) {
    settings::SettingsOptions::PluginUpdateResponse response;
    const PluginReleaseHttpResult http =
        (http_fetch ? http_fetch : PluginReleaseHttpFetch(&winhttp_get))(
            kPluginReleaseApiUrl, stop_requested);
    if (stop_requested.load(std::memory_order_acquire) ||
        !http.transport_ok || http.status_code != 200) {
        return response;
    }
    // 收到并保持 HTTP 200 响应后即标记传输成功：后续结构错误应被
    // SettingsController 判为 invalid_response，而不是 offline。
    response.transport_ok = true;
    GitHubLatestRelease release;
    if (!parse_github_latest_release(http.body, release) ||
        (release.zip_download_url.empty() && release.html_url.empty())) {
        return response;
    }
    response.latest_tag = release.tag_name;
    const std::string& target =
        release.zip_download_url.empty() ? release.html_url
                                         : release.zip_download_url;
    const std::wstring widened = widen_utf8(target);
    if (is_allowed_web_url(widened)) {
        response.releases_url = widened;
    }
    return response;
}

}  // namespace leonidaradio::runtime
