#include "leonidaradio/resources/pack_download.hpp"

#include "leonidaradio/resources/offline_pack_import.hpp"
#include "leonidaradio/resources/windows_path.hpp"

#include <Windows.h>
#include <bcrypt.h>
#include <winhttp.h>
#include <winerror.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace leonidaradio::resources {

namespace {

struct ScopedHandle {
    HINTERNET handle = nullptr;
    ~ScopedHandle() {
        if (handle != nullptr) {
            WinHttpCloseHandle(handle);
        }
    }
};

struct ScopedFile {
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~ScopedFile() {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
    }
};

bool is_allowed_url(std::string_view url) {
    return url.rfind("https://", 0) == 0 || url.rfind("http://127.0.0.1:", 0) == 0;
}

bool parse_url(std::string_view url, bool& secure, std::wstring& host, std::wstring& path,
               INTERNET_PORT& port) {
    constexpr std::string_view kHttpsPrefix = "https://";
    if (url.rfind(kHttpsPrefix, 0) == 0) {
        secure = true;
    } else if (url.rfind("http://127.0.0.1:", 0) == 0) {
        secure = false;
    } else {
        return false;
    }
    const std::string_view rest = url.substr(secure ? kHttpsPrefix.size() : 7);
    const std::size_t slash = rest.find('/');
    const std::string_view authority =
        slash == std::string_view::npos ? rest : rest.substr(0, slash);
    path = slash == std::string_view::npos
               ? std::wstring{L"/"}
               : std::wstring(rest.substr(slash).begin(), rest.substr(slash).end());
    if (authority.empty()) {
        return false;
    }
    const std::size_t colon = authority.find(':');
    const std::string_view host_part =
        colon == std::string_view::npos ? authority : authority.substr(0, colon);
    if (host_part.empty()) {
        return false;
    }
    host = std::wstring(host_part.begin(), host_part.end());
    port = secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    if (colon != std::string_view::npos) {
        const std::string_view port_part = authority.substr(colon + 1);
        if (port_part.empty() || port_part.size() > 5) {
            return false;
        }
        unsigned long parsed = 0;
        for (const char character : port_part) {
            if (character < '0' || character > '9') {
                return false;
            }
            parsed = parsed * 10 + static_cast<unsigned long>(character - '0');
            if (parsed > 65535) {
                return false;
            }
        }
        port = static_cast<INTERNET_PORT>(parsed);
    }
    return true;
}

std::string winhttp_error(DWORD code) {
    if (code == ERROR_WINHTTP_OPERATION_CANCELLED) {
        return "WinHTTP request cancelled";
    }
    if (code == ERROR_WINHTTP_TIMEOUT) {
        return "WinHTTP request timed out";
    }
    return "WinHTTP error " + std::to_string(code);
}

std::string hash_file(const std::filesystem::path& path) {
    std::ifstream input(extended_path(path), std::ios::binary);
    if (!input) {
        return {};
    }
    HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 ||
        algorithm == nullptr) {
        return {};
    }
    HANDLE hash = nullptr;
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) != 0 ||
        hash == nullptr) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return {};
    }
    char buffer[65536];
    bool ok = true;
    while (ok && input) {
        input.read(buffer, sizeof(buffer));
        const std::streamsize count = input.gcount();
        if (count > 0 &&
            BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer),
                           static_cast<ULONG>(count), 0) != 0) {
            ok = false;
        }
    }
    ok = ok && input.eof();
    std::uint8_t digest[32] = {};
    const bool finalized = ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!finalized) {
        return {};
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string result;
    result.reserve(sizeof(digest) * 2);
    for (const std::uint8_t byte : digest) {
        result.push_back(kHex[byte >> 4]);
        result.push_back(kHex[byte & 0x0f]);
    }
    return result;
}

DownloadResult fail(DownloadFailure error, std::string detail) {
    DownloadResult result;
    result.error = error;
    result.detail = std::move(detail);
    return result;
}

// 取响应声明的内容长度；取不到时视为未知长度。
bool query_content_length(HINTERNET request, DWORD& out) {
    DWORD size = sizeof(out);
    return WinHttpQueryHeaders(request,
                               WINHTTP_QUERY_CONTENT_LENGTH |
                                   WINHTTP_QUERY_FLAG_NUMBER,
                               L"Content-Length", &out, &size,
                               WINHTTP_NO_HEADER_INDEX) != FALSE;
}

// Streams the release file to disk in bounded chunks and reports the running
// byte count through on_progress so the caller can show live progress.
DownloadResult fetch_release_file(
    const std::string& url,
    const std::filesystem::path& target_path,
    const DownloadCancellation& cancellation,
    const std::function<void(const DownloadProgress&)>& on_progress) {
    if (!is_allowed_url(url) || target_path.empty()) {
        return fail(DownloadFailure::invalid_input,
                    "HTTPS or local loopback URL and target path are required");
    }
    bool secure = false;
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTP_PORT;
    if (!parse_url(url, secure, host, path, port)) {
        return fail(DownloadFailure::invalid_input, "invalid release URL");
    }
    if (cancellation.is_cancelled()) {
        return fail(DownloadFailure::cancelled, "download cancelled");
    }

    ScopedHandle session(WinHttpOpen(
        L"LeonidaRadio/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (session.handle == nullptr) {
        return fail(DownloadFailure::network_failed, winhttp_error(GetLastError()));
    }
    DWORD timeout_ms = 30000;
    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(session.handle, WINHTTP_OPTION_CONNECT_TIMEOUT, &timeout_ms,
                     sizeof(timeout_ms));
    WinHttpSetOption(session.handle, WINHTTP_OPTION_RECEIVE_TIMEOUT, &timeout_ms,
                     sizeof(timeout_ms));
    WinHttpSetOption(session.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy,
                     sizeof(redirect_policy));

    ScopedHandle connect(WinHttpConnect(session.handle, host.c_str(), port, 0));
    if (connect.handle == nullptr) {
        return fail(DownloadFailure::network_failed, winhttp_error(GetLastError()));
    }
    ScopedHandle request(WinHttpOpenRequest(
        connect.handle, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0));
    if (request.handle == nullptr) {
        return fail(DownloadFailure::network_failed, winhttp_error(GetLastError()));
    }
    WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy,
                     sizeof(redirect_policy));

    if (!WinHttpSendRequest(request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        const DWORD code = GetLastError();
        return fail(cancellation.is_cancelled() ? DownloadFailure::cancelled
                                                : DownloadFailure::network_failed,
                    winhttp_error(code));
    }
    if (!WinHttpReceiveResponse(request.handle, nullptr)) {
        const DWORD code = GetLastError();
        return fail(cancellation.is_cancelled() ? DownloadFailure::cancelled
                                                : DownloadFailure::network_failed,
                    winhttp_error(code));
    }
    DWORD status = 0;
    DWORD status_size = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE |
                                                 WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
        return fail(DownloadFailure::network_failed, winhttp_error(GetLastError()));
    }
    if (status != 200) {
        DownloadResult result = fail(DownloadFailure::http_status,
                                     "HTTP " + std::to_string(status));
        result.status_code = static_cast<int>(status);
        return result;
    }
    DWORD content_length = 0;
    const bool has_content_length = query_content_length(request.handle, content_length);

    DownloadResult result;
    result.status_code = 200;
    result.expected_bytes = has_content_length ? content_length : 0;
    if (on_progress) {
        on_progress(DownloadProgress{0, result.expected_bytes});
    }
    std::error_code error;
    std::filesystem::create_directories(extended_path(target_path.parent_path()), error);
    ScopedFile file;
    file.handle = CreateFileW(extended_path(target_path).c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file.handle == INVALID_HANDLE_VALUE) {
        return fail(DownloadFailure::write_failed, "cannot create download target");
    }

    std::uint8_t buffer[65536];
    for (;;) {
        if (cancellation.is_cancelled()) {
            result.error = DownloadFailure::cancelled;
            result.detail = "download cancelled";
            return result;
        }
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.handle, &available)) {
            const DWORD code = GetLastError();
            result.error = cancellation.is_cancelled() ? DownloadFailure::cancelled
                                                       : DownloadFailure::network_failed;
            result.detail = winhttp_error(code);
            return result;
        }
        if (available == 0) {
            break;
        }
        DWORD to_read = std::min<DWORD>(available, sizeof(buffer));
        DWORD read_bytes = 0;
        if (!WinHttpReadData(request.handle, buffer, to_read, &read_bytes)) {
            const DWORD code = GetLastError();
            result.error = cancellation.is_cancelled() ? DownloadFailure::cancelled
                                                       : DownloadFailure::network_failed;
            result.detail = winhttp_error(code);
            return result;
        }
        if (read_bytes == 0) {
            break;
        }
        DWORD written = 0;
        if (!WriteFile(file.handle, buffer, read_bytes, &written, nullptr) ||
            written != read_bytes) {
            result.error = DownloadFailure::write_failed;
            result.detail = "cannot write download target";
            return result;
        }
        result.bytes_received += written;
        if (on_progress) {
            on_progress(DownloadProgress{result.bytes_received, result.expected_bytes});
            if (cancellation.is_cancelled()) {
                result.error = DownloadFailure::cancelled;
                result.detail = "download cancelled";
                return result;
            }
        }
    }
    result.error = DownloadFailure::none;
    return result;
}

void remove_quietly(const std::filesystem::path& path) {
    std::error_code error;
    std::filesystem::remove(extended_path(path), error);
}

bool replace_file(const std::filesystem::path& source,
                  const std::filesystem::path& destination) {
    return MoveFileExW(extended_path(source).c_str(),
                       extended_path(destination).c_str(),
                       MOVEFILE_REPLACE_EXISTING) != FALSE;
}

DownloadFailure map_import_error(OfflinePackImportError error) {
    switch (error) {
        case OfflinePackImportError::none:
            return DownloadFailure::none;
        case OfflinePackImportError::version_mismatch:
            return DownloadFailure::version_mismatch;
        case OfflinePackImportError::invalid_input:
            return DownloadFailure::invalid_input;
        default:
            return DownloadFailure::install_failed;
    }
}

}  // namespace

DownloadResult download_release_catalog(
    const std::string& url,
    const std::filesystem::path& target_path,
    const DownloadCancellation& cancellation,
    const std::function<void(const DownloadProgress&)>& on_progress) {
    return fetch_release_file(url, target_path, cancellation, on_progress);
}

DownloadResult download_and_install_pack(
    const ReleasePack& pack,
    const std::filesystem::path& download_path,
    const std::filesystem::path& managed_resources_root,
    const DownloadCancellation& cancellation,
    const std::function<void(const DownloadProgress&)>& on_progress) {
    if (download_path.empty() || managed_resources_root.empty() ||
        pack.expected_by_resource.empty() || pack.bundle.bytes == 0 ||
        pack.bundle.sha256.empty() || pack.subtitle_revision.empty()) {
        return fail(DownloadFailure::invalid_input,
                    "download target, managed root, independent expected identities, "
                    "bundle size, bundle digest and subtitle revision are required");
    }
    const std::filesystem::path partial_path = download_path;  // replaced below
    std::filesystem::path staging_path = partial_path;
    staging_path += L".partial";
    remove_quietly(staging_path);

    const DownloadResult download =
        fetch_release_file(pack.bundle.url, staging_path, cancellation, on_progress);
    if (download.error != DownloadFailure::none) {
        remove_quietly(staging_path);
        return download;
    }
    if (download.bytes_received != pack.bundle.bytes) {
        remove_quietly(staging_path);
        DownloadResult result = fail(DownloadFailure::size_mismatch,
                                     "downloaded bytes " +
                                         std::to_string(download.bytes_received) +
                                         " disagree with release index " +
                                         std::to_string(pack.bundle.bytes));
        result.status_code = download.status_code;
        result.bytes_received = download.bytes_received;
        result.expected_bytes = pack.bundle.bytes;
        return result;
    }
    const std::string actual_sha256 = hash_file(staging_path);
    if (actual_sha256 != pack.bundle.sha256) {
        remove_quietly(staging_path);
        DownloadResult result = fail(DownloadFailure::hash_mismatch,
                                     "downloaded ZIP SHA-256 disagrees with release index");
        result.status_code = download.status_code;
        result.bytes_received = download.bytes_received;
        result.expected_bytes = pack.bundle.bytes;
        return result;
    }
    if (!replace_file(staging_path, download_path)) {
        remove_quietly(staging_path);
        return fail(DownloadFailure::write_failed,
                    "cannot publish the verified download to the target path");
    }

    OfflinePackImportRequest request;
    request.archive_path = download_path;
    request.managed_resources_root = managed_resources_root;
    request.expected_by_resource = pack.expected_by_resource;
    request.expected_subtitle_revision = pack.subtitle_revision;
    const OfflinePackImportResult imported = import_offline_pack(request);
    if (imported.error != OfflinePackImportError::none) {
        DownloadResult result = fail(map_import_error(imported.error),
                                     "verified ZIP import failed: " + imported.detail);
        result.status_code = download.status_code;
        result.bytes_received = download.bytes_received;
        result.expected_bytes = pack.bundle.bytes;
        return result;
    }
    DownloadResult result;
    result.error = DownloadFailure::none;
    result.status_code = download.status_code;
    result.bytes_received = download.bytes_received;
    result.expected_bytes = pack.bundle.bytes;
    result.installed.archive_sha256 = imported.archive_sha256;
    result.installed.snapshot_path = imported.snapshot_path;
    result.installed.pack = std::move(imported.pack);
    result.installed.already_installed = imported.already_installed;
    return result;
}

}  // namespace leonidaradio::resources
