#include "leonidaradio/resources/offline_archive.hpp"

#include "leonidaradio/resources/windows_path.hpp"

#include <Windows.h>

#include <io.h>
#include <cstdio>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <miniz.h>

namespace leonidaradio::resources {
namespace {

constexpr std::uint64_t kMaxEntrySize = 1ull << 40;

struct ArchiveFile {
    std::FILE* stream = nullptr;

    ~ArchiveFile() {
        if (stream != nullptr) {
            std::fclose(stream);
        }
    }
};

struct ZipReader {
    mz_zip_archive archive{};
    bool active = false;

    ZipReader() {
        mz_zip_zero_struct(&archive);
    }

    ~ZipReader() {
        if (active) {
            mz_zip_reader_end(&archive);
        }
    }

    bool init_cfile(std::FILE* stream) {
        std::rewind(stream);
        if (!mz_zip_reader_init_cfile(&archive, stream, 0, 0)) {
            return false;
        }
        active = true;
        return true;
    }
};

struct ExtractionContext {
    HANDLE file = INVALID_HANDLE_VALUE;
};

struct MemberPlan {
    std::string name;
    bool is_directory = false;
};

std::string normalize_member_name(const char* raw_name, bool is_directory) {
    if (raw_name == nullptr) {
        return {};
    }
    std::string name(raw_name);
    if (is_directory && !name.empty() && name.back() == '/') {
        name.pop_back();
    }
    return name;
}

bool is_allowed_member(std::string_view name) {
    if (name.empty()) {
        return false;
    }
    if (name.find('\\') != std::string_view::npos) {
        return false;
    }
    if (name.find(':') != std::string_view::npos) {
        return false;
    }
    if (name.front() == '/') {
        return false;
    }
    std::size_t start = 0;
    while (start <= name.size()) {
        const std::size_t separator = name.find('/', start);
        const std::string_view part = separator == std::string_view::npos
            ? name.substr(start)
            : name.substr(start, separator - start);
        if ((part.empty() && separator != std::string_view::npos) || part == ".") {
            return false;
        }
        if (part == "..") {
            return false;
        }
        if (separator == std::string_view::npos) {
            break;
        }
        start = separator + 1;
    }
    return true;
}

bool is_allowed_language(const std::string& language) {
    if (language.empty()) {
        return false;
    }
    for (const char character : language) {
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

std::optional<std::string> member_resource_id(const std::string& name) {
    const std::size_t first_separator = name.find('/');
    const std::size_t last_separator = name.rfind('/');
    if (first_separator == std::string::npos || first_separator != last_separator) {
        return std::nullopt;
    }
    const std::string filename = name.substr(first_separator + 1);
    if (filename.size() < 7 || !filename.ends_with(".sqlite")) {
        return std::nullopt;
    }
    return filename.substr(0, filename.size() - 7);
}

size_t write_extracted(void* opaque, mz_uint64, const void* buffer, size_t size) {
    auto* context = static_cast<ExtractionContext*>(opaque);
    if (size > static_cast<std::size_t>(std::numeric_limits<DWORD>::max())) {
        return 0;
    }
    DWORD written = 0;
    if (!WriteFile(context->file, buffer, static_cast<DWORD>(size), &written, nullptr)) {
        return 0;
    }
    return static_cast<std::size_t>(written);
}

std::filesystem::path member_path(const std::filesystem::path& staging_directory, std::string_view name) {
    std::filesystem::path result = staging_directory;
    std::size_t start = 0;
    while (start <= name.size()) {
        const std::size_t separator = name.find('/', start);
        const std::size_t count = separator == std::string_view::npos ? name.size() - start : separator - start;
        const std::string_view part = name.substr(start, count);
        result /= std::filesystem::path(std::u8string(part.begin(), part.end()));
        if (separator == std::string_view::npos) {
            break;
        }
        start = separator + 1;
    }
    return result;
}

bool is_symlink_entry(const mz_zip_archive_file_stat& stat) {
    constexpr std::uint32_t file_type_mask = 0170000u;
    constexpr std::uint32_t symlink_file_type = 0120000u;
    return ((stat.m_external_attr >> 16) & file_type_mask) == symlink_file_type;
}

bool open_archive_file(const std::filesystem::path& path, ArchiveFile& archive) {
    const std::wstring text = extended_path(path).wstring();
    return _wfopen_s(&archive.stream, text.c_str(), L"rb") == 0 && archive.stream != nullptr;
}

OfflineArchiveError remove_staging(const std::filesystem::path& staging_directory) {
    std::error_code error;
    std::filesystem::remove_all(extended_path(staging_directory), error);
    std::error_code exists_error;
    if (std::filesystem::exists(extended_path(staging_directory), exists_error) ||
        exists_error) {
        return OfflineArchiveError::cleanup_failed;
    }
    return OfflineArchiveError::none;
}

}  // namespace

OfflineArchiveError extract_official_pack(
    const std::filesystem::path& archive_path,
    const std::filesystem::path& staging_directory,
    OfflineArchiveResult& result) {
    const auto finish = [&](OfflineArchiveError error) {
        result.error = error;
        return error;
    };
    result = OfflineArchiveResult{};
    if (archive_path.empty() || staging_directory.empty()) {
        return finish(OfflineArchiveError::archive_open_failed);
    }

    std::error_code exists_error;
    if (std::filesystem::exists(extended_path(staging_directory), exists_error) ||
        exists_error) {
        return finish(OfflineArchiveError::staging_exists);
    }

    ArchiveFile archive;
    if (!open_archive_file(archive_path, archive)) {
        return finish(OfflineArchiveError::archive_open_failed);
    }

    ZipReader validation_reader;
    if (!validation_reader.init_cfile(archive.stream)) {
        return finish(OfflineArchiveError::archive_open_failed);
    }

    std::vector<MemberPlan> member_plans;
    std::set<std::string> member_names;
    std::optional<std::string> language;
    bool has_pack_json = false;
    std::vector<std::string> resource_ids;

    for (mz_uint index = 0; index < mz_zip_reader_get_num_files(&validation_reader.archive); ++index) {
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&validation_reader.archive, index, &stat)) {
            return finish(OfflineArchiveError::entry_read_failed);
        }
        const std::string name = normalize_member_name(stat.m_filename, stat.m_is_directory != 0);
        if (name.empty() || !is_allowed_member(name)) {
            return finish(OfflineArchiveError::invalid_entry_name);
        }
        if (!member_names.insert(name).second) {
            return finish(OfflineArchiveError::duplicate_entry_name);
        }
        if (stat.m_is_encrypted || !stat.m_is_supported || is_symlink_entry(stat)) {
            return finish(OfflineArchiveError::unsupported_entry);
        }
        if (stat.m_uncomp_size > kMaxEntrySize) {
            return finish(OfflineArchiveError::unsupported_entry);
        }
        const std::size_t first_separator = name.find('/');
        if (first_separator == std::string::npos && stat.m_is_directory == 0) {
            return finish(OfflineArchiveError::unexpected_locale);
        }
        const std::string member_language = first_separator == std::string::npos
            ? name
            : name.substr(0, first_separator);
        if (!is_allowed_language(member_language)) {
            return finish(OfflineArchiveError::unexpected_locale);
        }
        if (language.has_value() && *language != member_language) {
            return finish(OfflineArchiveError::unexpected_locale);
        }
        language = member_language;

        MemberPlan plan{name, stat.m_is_directory != 0};
        if (!plan.is_directory && name.size() > first_separator + 1 &&
            name.substr(first_separator + 1) == "pack.json") {
            has_pack_json = true;
        } else if (!plan.is_directory) {
            const std::optional<std::string> resource_id = member_resource_id(name);
            if (!resource_id.has_value()) {
                return finish(OfflineArchiveError::unexpected_locale);
            }
            resource_ids.push_back(*resource_id);
        }
        member_plans.push_back(std::move(plan));
    }

    if (!language.has_value() || !has_pack_json) {
        return finish(OfflineArchiveError::missing_pack_json);
    }

    std::error_code staging_error;
    const bool created_staging =
        std::filesystem::create_directories(extended_path(staging_directory),
                                            staging_error);
    if (staging_error || !created_staging) {
        return finish(OfflineArchiveError::output_create_failed);
    }

    const auto finish_with_cleanup = [&](OfflineArchiveError error) {
        const OfflineArchiveError cleanup_error = remove_staging(staging_directory);
        return finish(cleanup_error == OfflineArchiveError::none ? error : cleanup_error);
    };

    for (const MemberPlan& plan : member_plans) {
        if (!plan.is_directory) {
            continue;
        }
        std::error_code error;
        std::filesystem::create_directories(
            extended_path(member_path(staging_directory, plan.name)), error);
        if (error) {
            return finish_with_cleanup(OfflineArchiveError::output_create_failed);
        }
    }

    ZipReader extraction_reader;
    if (!extraction_reader.init_cfile(archive.stream)) {
        return finish_with_cleanup(OfflineArchiveError::archive_open_failed);
    }

    const auto extract_member = [&extraction_reader](
        mz_uint member_index,
        const std::filesystem::path& destination,
        const mz_zip_archive_file_stat& stat) -> OfflineArchiveError {
        std::error_code error;
        std::filesystem::create_directories(
            extended_path(destination.parent_path()), error);
        if (error) {
            return OfflineArchiveError::output_create_failed;
        }

        ArchiveFile output;
        const std::wstring output_text = extended_path(destination).wstring();
        if (_wfopen_s(&output.stream, output_text.c_str(), L"wb") != 0 || output.stream == nullptr) {
            return OfflineArchiveError::output_create_failed;
        }
        const int output_descriptor = _fileno(output.stream);
        const intptr_t output_handle = _get_osfhandle(output_descriptor);
        if (output_descriptor < 0 || output_handle == -1) {
            return OfflineArchiveError::output_create_failed;
        }
        ExtractionContext context;
        context.file = reinterpret_cast<HANDLE>(output_handle);
        if (!mz_zip_reader_extract_to_callback(
                &extraction_reader.archive, member_index, write_extracted, &context, 0)) {
            return OfflineArchiveError::entry_read_failed;
        }
        const HANDLE output_handle_value = reinterpret_cast<HANDLE>(output_handle);
        if (!FlushFileBuffers(output_handle_value)) {
            return OfflineArchiveError::entry_read_failed;
        }
        LARGE_INTEGER output_size{};
        if (!GetFileSizeEx(output_handle_value, &output_size) || output_size.QuadPart < 0 ||
            static_cast<mz_uint64>(output_size.QuadPart) != stat.m_uncomp_size) {
            return OfflineArchiveError::entry_read_failed;
        }
        return OfflineArchiveError::none;
    };

    for (std::size_t plan_index = 0; plan_index < member_plans.size(); ++plan_index) {
        const MemberPlan& plan = member_plans[plan_index];
        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(
                &extraction_reader.archive, static_cast<mz_uint>(plan_index), &stat)) {
            return finish_with_cleanup(OfflineArchiveError::entry_read_failed);
        }
        if (plan.is_directory) {
            continue;
        }

        const std::filesystem::path destination = member_path(staging_directory, plan.name);
        const OfflineArchiveError extract_error = extract_member(
            static_cast<mz_uint>(plan_index),
            destination,
            stat);
        if (extract_error != OfflineArchiveError::none) {
            return finish_with_cleanup(extract_error);
        }
    }

    result.language = *language;
    result.language_directory =
        plain_path(member_path(staging_directory, *language));
    result.resource_ids = std::move(resource_ids);
    std::sort(result.resource_ids.begin(), result.resource_ids.end());
    return OfflineArchiveError::none;
}

}  // namespace leonidaradio::resources
