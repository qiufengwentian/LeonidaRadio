#include "leonidaradio/resources/language_pack_manager.hpp"

#include "json.hpp"

#include "leonidaradio/resources/windows_path.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace leonidaradio::resources {

namespace {

constexpr std::string_view kStateFileName = "language_pack_state.json";
constexpr std::string_view kLocalOverridesDirectory = "overrides";
constexpr std::int64_t kStateSchemaVersion = 1;

std::string path_to_utf8(const std::filesystem::path& path) {
#ifdef _WIN32
    const std::wstring wide = path.wstring();
    if (wide.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
        result.data(), size, nullptr, nullptr);
    return result;
#else
    const std::u8string utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
#endif
}

bool is_safe_name_token(const std::string& value) {
    if (value.empty() || value == "." || value == "..") {
        return false;
    }
    for (const char character : value) {
        const bool allowed =
            (character >= 'a' && character <= 'z') ||
            (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') ||
            character == '-' || character == '_';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

std::filesystem::path path_from_utf8(const std::string& text) {
#ifdef _WIN32
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
        nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
        wide.data(), size);
    return std::filesystem::path(wide);
#else
    return std::filesystem::path(reinterpret_cast<const char8_t*>(text.data()), text.size());
#endif
}

std::string json_string(std::string_view text) {
    std::string escaped;
    escaped.reserve(text.size() + 2);
    escaped.push_back('"');
    for (const char ch : text) {
        switch (ch) {
            case '"': escaped += "\\\""; break;
            case '\\': escaped += "\\\\"; break;
            case '\b': escaped += "\\b"; break;
            case '\f': escaped += "\\f"; break;
            case '\n': escaped += "\\n"; break;
            case '\r': escaped += "\\r"; break;
            case '\t': escaped += "\\t"; break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    escaped += "\\u00";
                    escaped.push_back(kHex[(static_cast<unsigned char>(ch) >> 4) & 0xF]);
                    escaped.push_back(kHex[static_cast<unsigned char>(ch) & 0xF]);
                } else {
                    escaped.push_back(ch);
                }
        }
    }
    escaped.push_back('"');
    return escaped;
}

bool read_text_file(const std::filesystem::path& path, std::string& out) {
    std::ifstream stream(extended_path(path), std::ios::binary);
    if (!stream) {
        return false;
    }
    std::ostringstream contents;
    contents << stream.rdbuf();
    if (stream.bad()) {
        return false;
    }
    out = contents.str();
    return true;
}

struct PersistedState {
    std::vector<std::filesystem::path> associated_paths;
    std::optional<std::filesystem::path> selected_path;
};

bool parse_state(const std::string& text, PersistedState& out) {
    JsonValue root;
    if (!JsonParser(text).parse(root) || root.kind != JsonKind::object) {
        return false;
    }
    std::int64_t schema_version = 0;
    if (!parse_integer_field(root, "schema_version", schema_version) ||
        schema_version != kStateSchemaVersion) {
        return false;
    }
    const auto associations = root.object.find("associated_paths");
    if (associations == root.object.end() ||
        associations->second.kind != JsonKind::array) {
        return false;
    }
    std::set<std::string> seen;
    for (const JsonValue& item : associations->second.array) {
        if (item.kind != JsonKind::string || item.string.empty()) {
            return false;
        }
        const std::filesystem::path path = path_from_utf8(item.string);
        if (path.empty() || !seen.insert(item.string).second) {
            return false;
        }
        out.associated_paths.push_back(path);
    }
    const auto selected = root.object.find("selected_path");
    if (selected == root.object.end()) {
        return false;
    }
    if (selected->second.kind == JsonKind::string) {
        if (selected->second.string.empty()) {
            return false;
        }
        out.selected_path = path_from_utf8(selected->second.string);
        if (out.selected_path->empty()) {
            return false;
        }
    } else if (selected->second.kind != JsonKind::null_value) {
        return false;
    }
    return true;
}

std::optional<std::string> serialize_state(const PersistedState& state) {
    std::string text = "{\"schema_version\":1,\"associated_paths\":[";
    for (std::size_t index = 0; index < state.associated_paths.size(); ++index) {
        if (index != 0) {
            text.push_back(',');
        }
        const std::string path = path_to_utf8(state.associated_paths[index]);
        if (path.empty()) {
            return std::nullopt;
        }
        text += json_string(path);
    }
    text += "],\"selected_path\":";
    if (state.selected_path.has_value()) {
        const std::string path = path_to_utf8(*state.selected_path);
        if (path.empty()) {
            return std::nullopt;
        }
        text += json_string(path);
    } else {
        text += "null";
    }
    text += "}\n";
    return text;
}

#ifdef _WIN32
bool write_all_bytes(HANDLE file, std::string_view text) {
    std::size_t offset = 0;
    while (offset < text.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(
            text.size() - offset, 1024u * 1024u));
        DWORD written = 0;
        if (WriteFile(file, text.data() + offset, chunk, &written, nullptr) == 0 ||
            written == 0) {
            return false;
        }
        offset += written;
    }
    return FlushFileBuffers(file) != 0;
}

bool remove_stale_temp_file(const std::filesystem::path& temp_path) {
    const std::wstring wide = extended_path(temp_path).wstring();
    const DWORD attributes = GetFileAttributesW(wide.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    if ((attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        return false;
    }
    if (DeleteFileW(wide.c_str()) != 0) {
        return true;
    }
    return GetLastError() == ERROR_FILE_NOT_FOUND;
}
#else
bool write_all_bytes(int file, std::string_view text) {
    std::size_t offset = 0;
    while (offset < text.size()) {
        const ssize_t written =
            ::write(file, text.data() + offset, text.size() - offset);
        if (written <= 0) {
            if (written < 0 && errno == EINTR) {
                continue;
            }
            return false;
        }
        offset += static_cast<std::size_t>(written);
    }
    return ::fsync(file) == 0;
}

bool remove_stale_temp_file(const std::filesystem::path& temp_path) {
    struct stat info {};
    if (::lstat(temp_path.c_str(), &info) != 0) {
        return errno == ENOENT;
    }
    if (!S_ISREG(info.st_mode)) {
        return false;
    }
    return ::unlink(temp_path.c_str()) == 0 || errno == ENOENT;
}
#endif

bool commit_state(
    const std::filesystem::path& companion_directory,
    const PersistedState& state) {
    const std::optional<std::string> serialized = serialize_state(state);
    if (!serialized.has_value()) {
        return false;
    }
    const std::string& text = *serialized;
    std::error_code error;
    std::filesystem::create_directories(extended_path(companion_directory), error);
    if (error) {
        return false;
    }
    const std::filesystem::path state_path = companion_directory / kStateFileName;
    const std::filesystem::path temp_path =
        companion_directory / ("." + std::string(kStateFileName) + ".tmp");
#ifdef _WIN32
    const std::wstring state_wide = extended_path(state_path).wstring();
    const DWORD existing_attributes = GetFileAttributesW(state_wide.c_str());
    if (existing_attributes != INVALID_FILE_ATTRIBUTES &&
        (existing_attributes &
         (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        return false;
    }
    const std::wstring temp_wide = extended_path(temp_path).wstring();
    if (!remove_stale_temp_file(temp_path)) {
        return false;
    }
    const HANDLE file = CreateFileW(
        temp_wide.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    const bool written = write_all_bytes(file, text);
    CloseHandle(file);
    if (!written) {
        DeleteFileW(temp_wide.c_str());
        return false;
    }
    if (MoveFileExW(
            temp_wide.c_str(), state_wide.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
        DeleteFileW(temp_wide.c_str());
        return false;
    }
    return true;
#else
    struct stat state_info {};
    if (::lstat(state_path.c_str(), &state_info) == 0 &&
        !S_ISREG(state_info.st_mode)) {
        return false;
    }
    if (!remove_stale_temp_file(temp_path)) {
        return false;
    }
    const int file = ::open(
        temp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (file < 0) {
        return false;
    }
    const bool written = write_all_bytes(file, text);
    if (::close(file) != 0 || !written) {
        ::unlink(temp_path.c_str());
        return false;
    }
    if (::rename(temp_path.c_str(), state_path.c_str()) != 0) {
        ::unlink(temp_path.c_str());
        return false;
    }
    return true;
#endif
}

std::filesystem::path canonical_key(const std::filesystem::path& path) {
    if (path.empty()) {
        return {};
    }
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(path, error);
    if (error) {
        return path.lexically_normal();
    }
    const std::filesystem::path normalized_absolute = absolute.lexically_normal();
    const std::filesystem::path canonical =
        std::filesystem::weakly_canonical(normalized_absolute, error);
    return error ? normalized_absolute : canonical.lexically_normal();
}

bool same_path_component(
    const std::filesystem::path& left,
    const std::filesystem::path& right) {
#ifdef _WIN32
    const std::wstring left_text = left.native();
    const std::wstring right_text = right.native();
    return CompareStringOrdinal(
               left_text.data(), static_cast<int>(left_text.size()),
               right_text.data(), static_cast<int>(right_text.size()), TRUE) ==
           CSTR_EQUAL;
#else
    return left == right;
#endif
}

bool same_path(const std::filesystem::path& left, const std::filesystem::path& right) {
    const std::filesystem::path left_key = canonical_key(left);
    const std::filesystem::path right_key = canonical_key(right);
    auto left_part = left_key.begin();
    auto right_part = right_key.begin();
    for (; left_part != left_key.end() && right_part != right_key.end();
         ++left_part, ++right_part) {
        if (!same_path_component(*left_part, *right_part)) {
            return false;
        }
    }
    return left_part == left_key.end() && right_part == right_key.end();
}

bool is_inside(const std::filesystem::path& path, const std::filesystem::path& root) {
    const std::filesystem::path candidate = canonical_key(path);
    const std::filesystem::path parent = canonical_key(root);
    auto candidate_part = candidate.begin();
    auto parent_part = parent.begin();
    for (; parent_part != parent.end(); ++parent_part, ++candidate_part) {
        if (candidate_part == candidate.end() ||
            !same_path_component(*candidate_part, *parent_part)) {
            return false;
        }
    }
    return candidate_part != candidate.end();
}

bool has_reparse_component(const std::filesystem::path& path) {
#ifdef _WIN32
    std::filesystem::path current = path.root_path();
    for (const auto& part : path.relative_path()) {
        current /= part;
        const DWORD attributes = GetFileAttributesW(extended_path(current).c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                return true;
            }
            continue;
        }
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return true;
        }
    }
    return false;
#else
    (void)path;
    return false;
#endif
}

bool remove_plain_file(const std::filesystem::path& path) {
#ifdef _WIN32
    const std::wstring wide = extended_path(path).wstring();
    const DWORD attributes = GetFileAttributesW(wide.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return GetLastError() == ERROR_FILE_NOT_FOUND;
    }
    if ((attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        return false;
    }
    if (DeleteFileW(wide.c_str()) != FALSE) {
        return true;
    }
    return GetLastError() == ERROR_FILE_NOT_FOUND;
#else
    std::error_code error;
    std::filesystem::remove(extended_path(path), error);
    return !error;
#endif
}

bool remove_empty_directory(const std::filesystem::path& path) {
    if (has_reparse_component(path)) {
        return false;
    }
    std::error_code error;
    if (!std::filesystem::exists(extended_path(path), error)) {
        return !error;
    }
    if (error || !std::filesystem::is_directory(extended_path(path), error) || error) {
        return false;
    }
    return std::filesystem::remove(extended_path(path), error) && !error;
}

bool rename_plain_directory(const std::filesystem::path& from,
                            const std::filesystem::path& to) {
#ifdef _WIN32
    return MoveFileExW(extended_path(from).c_str(),
                       extended_path(to).c_str(), 0) != FALSE;
#else
    std::error_code error;
    std::filesystem::rename(extended_path(from), extended_path(to), error);
    return !error;
#endif
}

std::filesystem::path managed_snapshots_root(
    const std::filesystem::path& companion_directory) {
    return companion_directory / "resources" / "languages" / "snapshots";
}

bool is_managed_snapshot_directory(
    const std::filesystem::path& directory,
    const std::filesystem::path& companion_directory) {
    const std::filesystem::path snapshots_root = managed_snapshots_root(companion_directory);
    const std::filesystem::path canonical_snapshots = canonical_key(snapshots_root);
    const std::filesystem::path canonical_directory = canonical_key(directory);
    if (!is_inside(directory, snapshots_root) || canonical_directory == canonical_snapshots) {
        return false;
    }
    // 实际关联单位是 <snapshots>/<sha256>/<locale>；sha 目录可被多个语言共享。
    const std::filesystem::path sha_directory = canonical_directory.parent_path();
    if (sha_directory.parent_path() != canonical_snapshots) {
        return false;
    }
    const std::string sha = sha_directory.filename().string();
    if (sha.size() != 64) {
        return false;
    }
    for (const char character : sha) {
        const bool hex = (character >= '0' && character <= '9') ||
            (character >= 'a' && character <= 'f');
        if (!hex) {
            return false;
        }
    }
    if (canonical_directory.filename().empty() ||
        has_reparse_component(canonical_directory)) {
        return false;
    }
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(
             extended_path(canonical_directory), error)) {
        if (error) {
            return false;
        }
        if (!entry.is_regular_file(error) || error) {
            return false;
        }
    }
    return true;
}

#ifdef _WIN32
std::wstring fold_windows_path_case(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int source_length = static_cast<int>(text.size());
    const int required = LCMapStringEx(
        LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, text.data(), source_length,
        nullptr, 0, nullptr, nullptr, 0);
    if (required <= 0) {
        return std::wstring(text);
    }
    std::wstring folded(static_cast<std::size_t>(required), L'\0');
    const int mapped = LCMapStringEx(
        LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, text.data(), source_length,
        folded.data(), required, nullptr, nullptr, 0);
    if (mapped <= 0) {
        return std::wstring(text);
    }
    folded.resize(static_cast<std::size_t>(mapped));
    return folded;
}
#endif

class CompanionCommitLock {
public:
    explicit CompanionCommitLock(const std::filesystem::path& companion_directory) {
#ifdef _WIN32
        const std::wstring key =
            fold_windows_path_case(canonical_key(companion_directory).native());
        std::uint64_t hash = 14695981039346656037ULL;
        for (const wchar_t character : key) {
            hash ^= static_cast<std::uint16_t>(character);
            hash *= 1099511628211ULL;
        }
        static constexpr wchar_t kHex[] = L"0123456789abcdef";
        std::wstring name = L"Local\\LeonidaRadio.LanguagePackState.";
        name.reserve(name.size() + 16);
        for (int shift = 60; shift >= 0; shift -= 4) {
            name.push_back(kHex[(hash >> shift) & 0xF]);
        }
        handle_ = CreateMutexW(nullptr, FALSE, name.c_str());
        if (handle_ == nullptr) {
            return;
        }
        const DWORD wait = WaitForSingleObject(handle_, INFINITE);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
            acquired_ = true;
            return;
        }
        CloseHandle(handle_);
        handle_ = nullptr;
#else
        mutex().lock();
        acquired_ = true;
#endif
    }

    CompanionCommitLock(const CompanionCommitLock&) = delete;
    CompanionCommitLock& operator=(const CompanionCommitLock&) = delete;

    ~CompanionCommitLock() {
#ifdef _WIN32
        if (handle_ != nullptr) {
            if (acquired_) {
                ReleaseMutex(handle_);
            }
            CloseHandle(handle_);
        }
#else
        if (acquired_) {
            mutex().unlock();
        }
#endif
    }

    [[nodiscard]] bool acquired() const noexcept {
        return acquired_;
    }

private:
#ifndef _WIN32
    static std::mutex& mutex() {
        static std::mutex value;
        return value;
    }
#endif

#ifdef _WIN32
    HANDLE handle_ = nullptr;
#endif
    bool acquired_ = false;
};

ManagedPack to_managed_pack(const LanguagePackEntry& entry, bool external) {
    ManagedPack pack;
    pack.path = entry.path;
    pack.locale = entry.locale;
    pack.subtitle_revision = entry.subtitle_revision;
    pack.size_bytes = entry.size_bytes;
    pack.updated_at = entry.updated_at;
    pack.external = external;
    pack.selectable = entry.active;
    pack.resources = entry.resources;
    pack.rejected_resources = entry.rejected_resources;
    pack.total_cues = entry.total_cues;
    pack.translated_cues = entry.translated_cues;
    pack.untranslated_cues = entry.untranslated_cues;
    return pack;
}

}  // namespace

struct LanguagePackManager::Impl {
    std::filesystem::path companion_directory;
    std::map<std::string, ExpectedIdentity> expected_by_resource;
    mutable std::mutex mutex;
    PersistedState state;
    std::vector<ManagedPack> packs;

    Impl(std::filesystem::path companion,
         std::map<std::string, ExpectedIdentity> expected)
        : companion_directory(std::move(companion)),
          expected_by_resource(std::move(expected)) {
        load();
    }

    void load() {
        reload_state_locked();
    }

    void reload_state_locked() {
        PersistedState loaded;
        std::string text;
        if (read_text_file(companion_directory / kStateFileName, text) &&
            parse_state(text, loaded)) {
            for (auto& path : loaded.associated_paths) {
                path = canonical_key(path);
            }
            if (loaded.selected_path.has_value()) {
                *loaded.selected_path = canonical_key(*loaded.selected_path);
            }
            state = std::move(loaded);
        } else {
            state = PersistedState{};
        }
        refresh_locked();
    }

    void refresh_locked() {
        packs.clear();
        std::vector<std::filesystem::path> seen;
        for (const auto& path : state.associated_paths) {
            if (std::any_of(seen.begin(), seen.end(), [&](const auto& existing) {
                    return same_path(existing, path);
                })) {
                continue;
            }
            seen.push_back(path);
            LanguagePackCatalog catalog;
            const LanguagePackStatus status =
                list_language_pack_directory(path, expected_by_resource, catalog);
            (void)status;
            const bool external = !is_inside(path, companion_directory);
            if (catalog.packs.empty()) {
                ManagedPack pack;
                pack.path = path;
                pack.external = external;
                packs.push_back(std::move(pack));
                continue;
            }
            for (const auto& entry : catalog.packs) {
                packs.push_back(to_managed_pack(entry, external));
            }
        }
        if (state.selected_path.has_value() &&
            std::none_of(packs.begin(), packs.end(), [&](const ManagedPack& pack) {
                return pack.selectable && same_path(pack.path, *state.selected_path);
            })) {
            state.selected_path.reset();
        }
    }

    bool validate_selected_locked() const {
        if (!state.selected_path.has_value()) {
            return true;
        }
        return std::any_of(packs.begin(), packs.end(), [&](const ManagedPack& pack) {
            return pack.selectable && same_path(pack.path, *state.selected_path);
        });
    }

    ManagerError save_locked(PersistedState candidate) {
        if (!commit_state(companion_directory, candidate)) {
            return ManagerError::persistence_failed;
        }
        state = std::move(candidate);
        refresh_locked();
        return ManagerError::none;
    }

    template <typename Operation>
    ManagerError with_latest_state(Operation&& operation) {
        std::lock_guard<std::mutex> guard(mutex);
        CompanionCommitLock companion_lock(companion_directory);
        if (!companion_lock.acquired()) {
            return ManagerError::persistence_failed;
        }
        reload_state_locked();
        return operation();
    }

    const ManagedPack* find_explicit_pack_locked(
        const std::string& locale,
        const std::filesystem::path& path) const {
        const ManagedPack* match = nullptr;
        const ManagedPack* selected_match = nullptr;
        std::size_t matches = 0;
        for (const ManagedPack& pack : packs) {
            if (!pack.selectable) {
                continue;
            }
            const bool locale_matches = !locale.empty() && pack.locale == locale;
            const bool path_matches = !path.empty() && same_path(pack.path, path);
            if (!locale_matches && !path_matches) {
                continue;
            }
            if (match == nullptr || pack.path < match->path) {
                match = &pack;
            }
            if (state.selected_path.has_value() &&
                same_path(pack.path, *state.selected_path)) {
                selected_match = &pack;
            }
            ++matches;
        }
        if (matches == 0) {
            return nullptr;
        }
        return selected_match != nullptr ? selected_match : match;
    }

    ManagerError associate(const std::filesystem::path& directory) {
        return with_latest_state([&] {
            LanguagePackCatalog catalog;
            const LanguagePackStatus status =
                list_language_pack_directory(directory, expected_by_resource, catalog);
            if (status == LanguagePackStatus::rejected ||
                catalog.packs.size() != 1 || !catalog.packs.front().active) {
                return ManagerError::association_rejected;
            }
            const auto existing = std::find_if(
                state.associated_paths.begin(), state.associated_paths.end(),
                [&](const std::filesystem::path& path) {
                    return same_path(path, directory);
                });
            if (existing != state.associated_paths.end()) {
                return ManagerError::none;
            }
            PersistedState candidate = state;
            candidate.associated_paths.push_back(directory);
            return save_locked(std::move(candidate));
        });
    }

    ManagerError unassociate(const std::filesystem::path& directory) {
        return with_latest_state([&] {
            const std::size_t index = static_cast<std::size_t>(
                std::find_if(
                    state.associated_paths.begin(), state.associated_paths.end(),
                    [&](const std::filesystem::path& path) {
                        return same_path(path, directory);
                    }) -
                state.associated_paths.begin());
            if (index == state.associated_paths.size()) {
                return ManagerError::pack_not_found;
            }
            PersistedState candidate = state;
            candidate.associated_paths.erase(
                candidate.associated_paths.begin() +
                static_cast<std::ptrdiff_t>(index));
            if (candidate.selected_path.has_value() &&
                same_path(*candidate.selected_path, directory)) {
                candidate.selected_path.reset();
            }
            return save_locked(std::move(candidate));
        });
    }

    ManagerError select(const std::filesystem::path& directory) {
        return with_latest_state([&] {
            const auto existing = std::find_if(
                state.associated_paths.begin(), state.associated_paths.end(),
                [&](const std::filesystem::path& path) {
                    return same_path(path, directory);
                });
            if (existing == state.associated_paths.end()) {
                return ManagerError::pack_not_found;
            }
            LanguagePackCatalog catalog;
            const LanguagePackStatus status =
                list_language_pack_directory(*existing, expected_by_resource, catalog);
            if (status == LanguagePackStatus::rejected || catalog.packs.size() != 1 ||
                !catalog.packs.front().active) {
                return ManagerError::pack_incomplete;
            }
            PersistedState candidate = state;
            candidate.selected_path = *existing;
            return save_locked(std::move(candidate));
        });
    }

    ManagerError remove_managed(const std::filesystem::path& directory) {
        return with_latest_state([&] {
            const auto existing = std::find_if(
                state.associated_paths.begin(), state.associated_paths.end(),
                [&](const std::filesystem::path& path) {
                    return same_path(path, directory);
                });
            if (existing == state.associated_paths.end()) {
                return ManagerError::pack_not_found;
            }
            if (!is_managed_snapshot_directory(*existing, companion_directory)) {
                return ManagerError::association_rejected;
            }
            const std::filesystem::path snapshots_root =
                managed_snapshots_root(companion_directory).lexically_normal();
            const std::filesystem::path language_directory = canonical_key(*existing);
            const std::filesystem::path sha_directory = language_directory.parent_path();
            std::error_code error;
            bool sqlite_open = false;
            for (const auto& entry : std::filesystem::directory_iterator(
                     extended_path(language_directory), error)) {
                if (error) {
                    return ManagerError::persistence_failed;
                }
                if (!entry.is_regular_file(error) || error) {
                    return ManagerError::association_rejected;
                }
                const std::wstring wide = extended_path(entry.path()).wstring();
                const DWORD attributes = GetFileAttributesW(wide.c_str());
                if (attributes == INVALID_FILE_ATTRIBUTES) {
                    return ManagerError::persistence_failed;
                }
                if ((attributes & FILE_ATTRIBUTE_READONLY) != 0) {
                    return ManagerError::persistence_failed;
                }
                const HANDLE handle = CreateFileW(
                    wide.c_str(), 0, 0, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
                if (handle == INVALID_HANDLE_VALUE) {
                    return ManagerError::persistence_failed;
                }
                CloseHandle(handle);
                sqlite_open = true;
            }
            if (!sqlite_open) {
                return ManagerError::pack_incomplete;
            }
            PersistedState candidate = state;
            candidate.associated_paths.erase(
                candidate.associated_paths.begin() +
                static_cast<std::ptrdiff_t>(
                    existing - state.associated_paths.begin()));
            if (candidate.selected_path.has_value() &&
                same_path(*candidate.selected_path, *existing)) {
                candidate.selected_path.reset();
            }
            // 先原子隔离整个 locale，再提交关联移除。删除旧文件发生在状态
            // 提交之后，因此中途删除失败最多留下隔离垃圾，不会让“返回失败”
            // 与旧库完整性、关联和选择分叉。
            const std::filesystem::path removal_root =
                companion_directory / ".language-pack-removed";
            std::error_code removal_root_error;
            std::filesystem::create_directories(
                extended_path(removal_root), removal_root_error);
            if (removal_root_error || has_reparse_component(removal_root)) {
                return ManagerError::persistence_failed;
            }
            std::filesystem::path isolated;
            for (int attempt = 0; attempt < 1000; ++attempt) {
                const std::filesystem::path candidate_isolation =
                    removal_root /
                    (language_directory.filename().string() + "-" +
                     sha_directory.filename().string().substr(0, 12) + "-" +
                     std::to_string(attempt));
                std::error_code exists_error;
                const bool exists = std::filesystem::exists(
                    extended_path(candidate_isolation), exists_error);
                if (exists_error) {
                    (void)remove_empty_directory(removal_root);
                    return ManagerError::persistence_failed;
                }
                if (!exists) {
                    isolated = candidate_isolation;
                    break;
                }
            }
            if (isolated.empty() ||
                !rename_plain_directory(language_directory, isolated)) {
                (void)remove_empty_directory(removal_root);
                return ManagerError::persistence_failed;
            }
            const ManagerError committed = save_locked(std::move(candidate));
            if (committed != ManagerError::none) {
                (void)rename_plain_directory(isolated, language_directory);
                (void)remove_empty_directory(removal_root);
                return committed;
            }
            for (const auto& entry : std::filesystem::directory_iterator(
                     extended_path(isolated), error)) {
                if (error) {
                    break;
                }
                (void)remove_plain_file(entry.path());
            }
            // 逻辑移除已提交；隔离目录的物理清理是尽力而为。残留不影响
            // 关联、查询或重启结果；共享 sha 父和 snapshots 根仍可能有其它
            // 语言或修订，非空是正常状态，不作为失败条件。
            (void)remove_empty_directory(isolated);
            (void)remove_empty_directory(removal_root);
            (void)remove_empty_directory(sha_directory);
            (void)remove_empty_directory(snapshots_root);
            return ManagerError::none;
        });
    }

    ManagerError query_at_time_impl(
        const std::string& resource_id,
        const std::string& audio_id,
        double seconds,
        QueryResult& result) const {
        result = QueryResult{};
        std::lock_guard<std::mutex> guard(mutex);
        if (!validate_selected_locked() || !state.selected_path.has_value()) {
            return ManagerError::pack_not_found;
        }
        const auto expected = expected_by_resource.find(resource_id);
        if (expected == expected_by_resource.end()) {
            return ManagerError::pack_incomplete;
        }
        std::optional<SubtitlePack> pack;
        if (SubtitlePack::open(*state.selected_path / (resource_id + ".sqlite"),
                               expected->second, pack) != ResourceError::none) {
            return ManagerError::pack_incomplete;
        }
        const ManagedPack* selected_pack = find_selected_pack_locked();
        if (selected_pack != nullptr) {
            attach_personal_overrides(*pack, resource_id, selected_pack->locale);
        }
        const ResourceError error = pack->query_at_time(audio_id, seconds, result);
        return error == ResourceError::none ? ManagerError::none
                                            : ManagerError::query_failed;
    }

    ManagerError query_by_cue_id_impl(
        const std::string& resource_id,
        const std::string& audio_id,
        const std::string& cue_id,
        QueryResult& result) const {
        result = QueryResult{};
        std::lock_guard<std::mutex> guard(mutex);
        if (!validate_selected_locked() || !state.selected_path.has_value()) {
            return ManagerError::pack_not_found;
        }
        const auto expected = expected_by_resource.find(resource_id);
        if (expected == expected_by_resource.end()) {
            return ManagerError::pack_incomplete;
        }
        std::optional<SubtitlePack> pack;
        if (SubtitlePack::open(*state.selected_path / (resource_id + ".sqlite"),
                               expected->second, pack) != ResourceError::none) {
            return ManagerError::pack_incomplete;
        }
        const ManagedPack* selected_pack = find_selected_pack_locked();
        if (selected_pack != nullptr) {
            attach_personal_overrides(*pack, resource_id, selected_pack->locale);
        }
        const ResourceError error = pack->query_by_cue_id(audio_id, cue_id, result);
        return error == ResourceError::none ? ManagerError::none
                                            : ManagerError::query_failed;
    }

    ManagerError query_at_time_explicit_impl(
        const std::string& locale,
        const std::filesystem::path& path,
        const std::string& resource_id,
        const std::string& audio_id,
        double seconds,
        QueryResult& result) const {
        result = QueryResult{};
        std::lock_guard<std::mutex> guard(mutex);
        const ManagedPack* selected = find_explicit_pack_locked(locale, path);
        if (selected == nullptr) {
            return ManagerError::pack_not_found;
        }
        const auto expected = expected_by_resource.find(resource_id);
        if (expected == expected_by_resource.end()) {
            return ManagerError::pack_incomplete;
        }
        std::optional<SubtitlePack> pack;
        if (SubtitlePack::open(selected->path / (resource_id + ".sqlite"),
                               expected->second, pack) != ResourceError::none) {
            return ManagerError::pack_incomplete;
        }
        attach_personal_overrides(*pack, resource_id, selected->locale);
        const ResourceError error = pack->query_at_time(audio_id, seconds, result);
        return error == ResourceError::none ? ManagerError::none
                                            : ManagerError::query_failed;
    }

    ManagerError query_by_cue_id_explicit_impl(
        const std::string& locale,
        const std::filesystem::path& path,
        const std::string& resource_id,
        const std::string& audio_id,
        const std::string& cue_id,
        QueryResult& result) const {
        result = QueryResult{};
        std::lock_guard<std::mutex> guard(mutex);
        const ManagedPack* selected = find_explicit_pack_locked(locale, path);
        if (selected == nullptr) {
            return ManagerError::pack_not_found;
        }
        const auto expected = expected_by_resource.find(resource_id);
        if (expected == expected_by_resource.end()) {
            return ManagerError::pack_incomplete;
        }
        std::optional<SubtitlePack> pack;
        if (SubtitlePack::open(selected->path / (resource_id + ".sqlite"),
                               expected->second, pack) != ResourceError::none) {
            return ManagerError::pack_incomplete;
        }
        attach_personal_overrides(*pack, resource_id, selected->locale);
        const ResourceError error = pack->query_by_cue_id(audio_id, cue_id, result);
        return error == ResourceError::none ? ManagerError::none
                                            : ManagerError::query_failed;
    }

    ManagerSnapshot snapshot_locked() const {
        ManagerSnapshot view;
        view.packs = packs;
        if (validate_selected_locked()) {
            view.selected_path = state.selected_path;
        }
        return view;
    }

    const ManagedPack* find_selected_pack_locked() const {
        if (!state.selected_path.has_value()) {
            return nullptr;
        }
        for (const ManagedPack& pack : packs) {
            if (pack.selectable && same_path(pack.path, *state.selected_path)) {
                return &pack;
            }
        }
        return nullptr;
    }

    // 个人覆盖文件按 resource_id + locale 联合选择：文件顶层 resource_id 必须
    // 与查询资源一致，且至少含一条该 locale 的条目。绑定其它资源的文件、
    // 非法 JSON 与缺少必填字段的文件都不参与选择。
    bool overrides_file_matches(const std::filesystem::path& path,
                                const std::string& resource_id,
                                const std::string& locale) const {
        std::string text;
        if (!read_text_file(path, text)) {
            return false;
        }
        JsonValue parsed;
        if (!JsonParser(text).parse(parsed) ||
            parsed.kind != JsonKind::object) {
            return false;
        }
        std::string file_resource;
        if (!parse_string_field(parsed, "resource_id", file_resource) ||
            file_resource != resource_id) {
            return false;
        }
        const auto entries = parsed.object.find("overrides");
        if (entries == parsed.object.end() ||
            entries->second.kind != JsonKind::array) {
            return false;
        }
        for (const JsonValue& item : entries->second.array) {
            std::string entry_language;
            if (item.kind == JsonKind::object &&
                parse_string_field(item, "language", entry_language) &&
                entry_language == locale) {
                return true;
            }
        }
        return false;
    }

    std::vector<std::filesystem::path> local_overrides_candidates(
        const std::string& resource_id, const std::string& locale) const {
        std::vector<std::filesystem::path> candidates;
        if (resource_id.empty() || !is_safe_name_token(locale)) {
            return candidates;
        }
        const std::filesystem::path root =
            companion_directory / kLocalOverridesDirectory;
        const std::filesystem::path localized = root / (locale + ".json");
        if (std::filesystem::is_regular_file(extended_path(localized)) &&
            overrides_file_matches(localized, resource_id, locale)) {
            candidates.push_back(localized);
        }
        std::error_code error;
        for (const auto& entry :
             std::filesystem::directory_iterator(extended_path(root), error)) {
            if (error) {
                return candidates;
            }
            if (entry.path().filename().string() ==
                localized.filename().string()) {
                continue;
            }
            std::error_code entry_error;
            if (!entry.is_regular_file(entry_error) || entry_error) {
                continue;
            }
            if (overrides_file_matches(entry.path(), resource_id, locale)) {
                candidates.push_back(entry.path());
            }
        }
        return candidates;
    }

    // 依次尝试候选覆盖文件：加载失败的文件不遮挡后续有效文件，全部失败时
    // 保留官方译文回退。
    void attach_personal_overrides(SubtitlePack& pack,
                                   const std::string& resource_id,
                                   const std::string& locale) const {
        for (const auto& candidate :
             local_overrides_candidates(resource_id, locale)) {
            if (pack.attach_local_overrides(candidate, locale) ==
                ResourceError::none) {
                return;
            }
        }
    }
};

LanguagePackManager::LanguagePackManager(
    std::filesystem::path companion_directory,
    std::map<std::string, ExpectedIdentity> expected_by_resource)
    : impl_(std::make_unique<Impl>(canonical_key(companion_directory),
                                   std::move(expected_by_resource))) {}

LanguagePackManager::LanguagePackManager(LanguagePackManager&&) noexcept = default;
LanguagePackManager& LanguagePackManager::operator=(LanguagePackManager&&) noexcept = default;
LanguagePackManager::~LanguagePackManager() = default;

ManagerError LanguagePackManager::associate_directory(const std::filesystem::path& directory) {
    return impl_->associate(canonical_key(directory));
}

ManagerError LanguagePackManager::unassociate_directory(const std::filesystem::path& directory) {
    return impl_->unassociate(canonical_key(directory));
}

ManagerError LanguagePackManager::select_pack(const std::filesystem::path& directory) {
    return impl_->select(canonical_key(directory));
}

ManagerError LanguagePackManager::remove_managed_pack(const std::filesystem::path& directory) {
    return impl_->remove_managed(canonical_key(directory));
}

ManagerError LanguagePackManager::refresh() {
    return impl_->with_latest_state([] { return ManagerError::none; });
}

ManagerError LanguagePackManager::query_at_time(
    const std::string& resource_id,
    const std::string& audio_id,
    double seconds,
    QueryResult& result) const {
    return impl_->query_at_time_impl(resource_id, audio_id, seconds, result);
}

ManagerError LanguagePackManager::query_by_cue_id(
    const std::string& resource_id,
    const std::string& audio_id,
    const std::string& cue_id,
    QueryResult& result) const {
    return impl_->query_by_cue_id_impl(resource_id, audio_id, cue_id, result);
}

ManagerError LanguagePackManager::query_at_time_by_locale(
    const std::string& locale,
    const std::string& resource_id,
    const std::string& audio_id,
    double seconds,
    QueryResult& result) const {
    return impl_->query_at_time_explicit_impl(
        locale, {}, resource_id, audio_id, seconds, result);
}

ManagerError LanguagePackManager::query_by_cue_id_by_locale(
    const std::string& locale,
    const std::string& resource_id,
    const std::string& audio_id,
    const std::string& cue_id,
    QueryResult& result) const {
    return impl_->query_by_cue_id_explicit_impl(
        locale, {}, resource_id, audio_id, cue_id, result);
}

ManagerError LanguagePackManager::query_at_time_by_path(
    const std::filesystem::path& path,
    const std::string& resource_id,
    const std::string& audio_id,
    double seconds,
    QueryResult& result) const {
    return impl_->query_at_time_explicit_impl(
        {}, canonical_key(path), resource_id, audio_id, seconds, result);
}

ManagerError LanguagePackManager::query_by_cue_id_by_path(
    const std::filesystem::path& path,
    const std::string& resource_id,
    const std::string& audio_id,
    const std::string& cue_id,
    QueryResult& result) const {
    return impl_->query_by_cue_id_explicit_impl(
        {}, canonical_key(path), resource_id, audio_id, cue_id, result);
}

ManagerSnapshot LanguagePackManager::snapshot() const {
    std::lock_guard<std::mutex> guard(impl_->mutex);
    return impl_->snapshot_locked();
}

}  // namespace leonidaradio::resources
