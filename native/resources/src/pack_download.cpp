#include "leonidaradio/resources/pack_download.hpp"

#include "leonidaradio/resources/offline_pack_import.hpp"
#include "leonidaradio/resources/windows_path.hpp"

#include "release_url.hpp"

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

struct ScopedKernelHandle {
    HANDLE handle = nullptr;
    ~ScopedKernelHandle() {
        if (handle != nullptr) {
            CloseHandle(handle);
        }
    }
};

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

std::string hex_digest(const std::uint8_t* digest, std::size_t size) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (std::size_t index = 0; index < size; ++index) {
        result.push_back(kHex[digest[index] >> 4]);
        result.push_back(kHex[digest[index] & 0x0f]);
    }
    return result;
}

std::string sha256_bytes(std::string_view bytes) {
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
    const bool hashed =
        BCryptHashData(hash,
                       reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                       static_cast<ULONG>(bytes.size()), 0) == 0;
    std::uint8_t digest[32] = {};
    const bool finalized =
        hashed && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return finalized ? hex_digest(digest, sizeof(digest)) : std::string{};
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
    return hex_digest(digest, sizeof(digest));
}

std::wstring random_token() {
    std::vector<unsigned char> random(16);
    if (BCryptGenRandom(nullptr, random.data(),
                        static_cast<ULONG>(random.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return {};
    }
    static constexpr wchar_t kHex[] = L"0123456789abcdef";
    std::wstring result;
    result.reserve(random.size() * 2);
    for (const unsigned char byte : random) {
        result.push_back(kHex[byte >> 4]);
        result.push_back(kHex[byte & 0x0f]);
    }
    return result;
}

std::filesystem::path unique_side_path(const std::filesystem::path& target,
                                       std::wstring_view suffix) {
    for (int attempt = 0; attempt < 32; ++attempt) {
        const std::wstring token = random_token();
        if (token.empty()) {
            return {};
        }
        std::filesystem::path candidate = target;
        candidate += suffix;
        candidate += L".";
        candidate += std::to_wstring(GetCurrentProcessId());
        candidate += L".";
        candidate += token;
        std::error_code error;
        const bool exists = std::filesystem::exists(extended_path(candidate), error);
        if (!error && !exists) {
            return candidate;
        }
    }
    return {};
}

std::wstring normalized_lock_key(const std::filesystem::path& target) {
    std::error_code error;
    std::filesystem::path normalized =
        std::filesystem::weakly_canonical(target, error);
    if (error) {
        normalized = std::filesystem::absolute(target, error);
    }
    if (error) {
        normalized = target;
    }
    normalized = normalized.make_preferred().lexically_normal();
    std::wstring text = normalized.native();
    const int lowered_size = LCMapStringEx(
        LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(),
        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr, 0);
    if (lowered_size > 0) {
        std::wstring lowered(static_cast<std::size_t>(lowered_size), L'\0');
        if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(),
                          static_cast<int>(text.size()), lowered.data(),
                          lowered_size, nullptr, nullptr, 0) > 0) {
            return lowered;
        }
    }
    return text;
}

class ScopedTargetLock {
public:
    explicit ScopedTargetLock(const std::filesystem::path& target) {
        const std::wstring key = normalized_lock_key(target);
        const std::string key_bytes(
            reinterpret_cast<const char*>(key.data()),
            key.size() * sizeof(wchar_t));
        const std::string digest = sha256_bytes(key_bytes);
        if (digest.empty()) {
            return;
        }
        std::wstring name = L"Local\\LeonidaRadio.PackDownload.";
        name.reserve(name.size() + digest.size());
        for (const char character : digest) {
            name.push_back(static_cast<wchar_t>(character));
        }
        handle_.handle = CreateMutexW(nullptr, FALSE, name.c_str());
        if (handle_.handle == nullptr) {
            return;
        }
        const DWORD wait = WaitForSingleObject(handle_.handle, INFINITE);
        owned_ = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
    }

    ScopedTargetLock(const ScopedTargetLock&) = delete;
    ScopedTargetLock& operator=(const ScopedTargetLock&) = delete;

    ~ScopedTargetLock() {
        if (owned_ && handle_.handle != nullptr) {
            ReleaseMutex(handle_.handle);
        }
    }

    [[nodiscard]] bool acquired() const noexcept { return owned_; }

private:
    ScopedKernelHandle handle_;
    bool owned_ = false;
};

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
                               WINHTTP_HEADER_NAME_BY_INDEX, &out, &size,
                               WINHTTP_NO_HEADER_INDEX) != FALSE;
}

enum class FetchTargetMode {
    replace_existing,
    create_unique_staging,
};

// Streams the release file to disk in bounded chunks and reports the running
// byte count through on_progress so the caller can show live progress.
DownloadResult fetch_release_file(
    const std::string& url,
    const std::filesystem::path& target_path,
    const DownloadCancellation& cancellation,
    const std::function<void(const DownloadProgress&)>& on_progress,
    FetchTargetMode target_mode = FetchTargetMode::replace_existing,
    std::filesystem::path* actual_target = nullptr) {
    if (actual_target != nullptr) {
        actual_target->clear();
    }
    if (!detail::is_allowed_release_url(url) || target_path.empty()) {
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
    std::filesystem::path output_path = target_path;
    ScopedFile file;
    if (target_mode == FetchTargetMode::create_unique_staging) {
        for (int attempt = 0; attempt < 32; ++attempt) {
            const std::wstring token = random_token();
            if (token.empty()) {
                break;
            }
            output_path = target_path;
            output_path += L".partial.";
            output_path += std::to_wstring(GetCurrentProcessId());
            output_path += L".";
            output_path += token;
            file.handle = CreateFileW(
                extended_path(output_path).c_str(), GENERIC_WRITE, 0, nullptr,
                CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file.handle != INVALID_HANDLE_VALUE) {
                break;
            }
            const DWORD create_error = GetLastError();
            if (create_error != ERROR_FILE_EXISTS &&
                create_error != ERROR_ALREADY_EXISTS) {
                return fail(DownloadFailure::write_failed,
                            "cannot create a unique download staging file");
            }
        }
    } else {
        file.handle = CreateFileW(
            extended_path(output_path).c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (file.handle == INVALID_HANDLE_VALUE) {
        return fail(DownloadFailure::write_failed,
                    target_mode == FetchTargetMode::create_unique_staging
                        ? "cannot allocate a unique download staging file"
                        : "cannot create download target");
    }
    if (actual_target != nullptr) {
        *actual_target = output_path;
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

bool move_file(const std::filesystem::path& source,
               const std::filesystem::path& destination) {
    return MoveFileExW(extended_path(source).c_str(),
                       extended_path(destination).c_str(), 0) != FALSE;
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
    std::filesystem::path staging_path;
    const DownloadResult download =
        fetch_release_file(pack.bundle.url, download_path, cancellation, on_progress,
                           FetchTargetMode::create_unique_staging, &staging_path);
    if (download.error != DownloadFailure::none) {
        if (!staging_path.empty()) {
            remove_quietly(staging_path);
        }
        return download;
    }

    ScopedTargetLock target_lock(download_path);
    if (!target_lock.acquired()) {
        remove_quietly(staging_path);
        return fail(DownloadFailure::write_failed,
                    "cannot serialize commits to the download target");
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

    std::error_code target_error;
    const bool target_exists =
        std::filesystem::exists(extended_path(download_path), target_error);
    if (target_error) {
        remove_quietly(staging_path);
        return fail(DownloadFailure::write_failed,
                    "cannot inspect the existing download target");
    }
    if (target_exists) {
        const bool is_regular =
            std::filesystem::is_regular_file(extended_path(download_path),
                                             target_error);
        if (target_error || !is_regular) {
            remove_quietly(staging_path);
            return fail(DownloadFailure::write_failed,
                        "existing download target is not a regular file");
        }
    }

    std::filesystem::path backup_path;
    if (target_exists) {
        backup_path = unique_side_path(download_path, L".backup");
        if (backup_path.empty() || !move_file(download_path, backup_path)) {
            remove_quietly(staging_path);
            return fail(DownloadFailure::write_failed,
                        "cannot preserve the existing download target");
        }
    }
    if (!move_file(staging_path, download_path)) {
        const bool restored =
            !target_exists || move_file(backup_path, download_path);
        remove_quietly(staging_path);
        return fail(DownloadFailure::write_failed,
                    restored
                        ? "cannot publish the verified download to the target path"
                        : "cannot publish the verified download and cannot restore "
                          "the previous download target");
    }

    OfflinePackImportRequest request;
    request.archive_path = download_path;
    request.managed_resources_root = managed_resources_root;
    request.expected_by_resource = pack.expected_by_resource;
    request.expected_subtitle_revision = pack.subtitle_revision;
    const OfflinePackImportResult imported = import_offline_pack(request);
    if (imported.error != OfflinePackImportError::none) {
        bool rolled_back = false;
        if (target_exists) {
            rolled_back = replace_file(backup_path, download_path);
        } else {
            std::error_code rollback_error;
            rolled_back =
                std::filesystem::remove(extended_path(download_path), rollback_error) &&
                !rollback_error;
        }
        DownloadResult result = fail(map_import_error(imported.error),
                                     "verified ZIP import failed: " + imported.detail +
                                         (rolled_back
                                              ? std::string{}
                                              : "; download target rollback failed"));
        result.status_code = download.status_code;
        result.bytes_received = download.bytes_received;
        result.expected_bytes = pack.bundle.bytes;
        return result;
    }
    if (target_exists) {
        remove_quietly(backup_path);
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
