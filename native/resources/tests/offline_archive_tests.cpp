#include "leonidaradio/resources/offline_archive.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include <miniz.h>

namespace {

using leonidaradio::resources::OfflineArchiveError;
using leonidaradio::resources::OfflineArchiveResult;

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

class TempDirectory {
public:
    TempDirectory() {
        const std::filesystem::path root =
            std::filesystem::path(LEONIDARADIO_TEST_OUTPUT_DIR) / "offline-archive";
        std::filesystem::create_directories(root);
        std::error_code error;
        const std::filesystem::path candidate =
            root / std::filesystem::path("case-" + std::to_string(case_index_++));
        std::filesystem::remove_all(candidate, error);
        std::filesystem::create_directories(candidate, error);
        if (!error) {
            path_ = candidate;
        }
    }

    ~TempDirectory() {
        if (!path_.empty()) {
            std::error_code ignored;
            std::filesystem::remove_all(path_, ignored);
        }
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept {
        return path_;
    }

private:
    inline static int case_index_ = 0;
    std::filesystem::path path_;
};

struct ZipMember {
    std::string name;
    std::string content;
    std::optional<std::uint32_t> crc;
    std::optional<std::uint64_t> uncompressed_size;
};

void append_u16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xff));
    bytes.push_back(static_cast<std::uint8_t>(value >> 8));
}

void append_u32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    append_u16(bytes, static_cast<std::uint16_t>(value & 0xffff));
    append_u16(bytes, static_cast<std::uint16_t>(value >> 16));
}

std::uint32_t stored_crc32(const std::string& content) {
    std::uint32_t crc = 0xffffffff;
    for (const std::uint8_t byte : content) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = ~(crc & 1) + 1;
            crc = (crc >> 1) ^ (0xedb88320 & mask);
        }
    }
    return ~crc;
}

std::vector<std::uint8_t> build_zip(
    const std::vector<ZipMember>& members,
    bool truncate_after_central_directory = false) {
    struct CentralEntry {
        std::string name;
        std::uint32_t crc = 0;
        std::uint64_t compressed_size = 0;
        std::uint64_t uncompressed_size = 0;
        std::uint64_t local_header_offset = 0;
    };
    std::vector<CentralEntry> central;
    std::vector<std::uint8_t> bytes;
    for (const ZipMember& member : members) {
        CentralEntry entry;
        entry.name = member.name;
        entry.compressed_size = member.content.size();
        entry.uncompressed_size = member.uncompressed_size.value_or(member.content.size());
        entry.crc = member.crc.value_or(stored_crc32(member.content));
        entry.local_header_offset = bytes.size();
        append_u32(bytes, 0x04034b50);
        append_u16(bytes, 20);
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u32(bytes, static_cast<std::uint32_t>(entry.crc));
        append_u32(bytes, static_cast<std::uint32_t>(entry.compressed_size));
        append_u32(bytes, static_cast<std::uint32_t>(entry.uncompressed_size));
        append_u16(bytes, static_cast<std::uint16_t>(member.name.size()));
        append_u16(bytes, 0);
        for (const std::uint8_t byte : member.name) {
            bytes.push_back(byte);
        }
        for (const std::uint8_t byte : member.content) {
            bytes.push_back(byte);
        }
        central.push_back(entry);
    }
    const std::uint64_t central_directory_offset = bytes.size();
    for (const CentralEntry& entry : central) {
        append_u32(bytes, 0x02014b50);
        append_u16(bytes, 20);
        append_u16(bytes, 20);
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u32(bytes, static_cast<std::uint32_t>(entry.crc));
        append_u32(bytes, static_cast<std::uint32_t>(entry.compressed_size));
        append_u32(bytes, static_cast<std::uint32_t>(entry.uncompressed_size));
        append_u16(bytes, static_cast<std::uint16_t>(entry.name.size()));
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u32(bytes, 0);
        append_u32(bytes, static_cast<std::uint32_t>(entry.local_header_offset));
        for (const std::uint8_t byte : entry.name) {
            bytes.push_back(byte);
        }
    }
    const std::uint64_t central_directory_size = bytes.size() - central_directory_offset;
    if (!truncate_after_central_directory) {
        append_u32(bytes, 0x06054b50);
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u16(bytes, static_cast<std::uint16_t>(central.size()));
        append_u16(bytes, static_cast<std::uint16_t>(central.size()));
        append_u32(bytes, static_cast<std::uint32_t>(central_directory_size));
        append_u32(bytes, static_cast<std::uint32_t>(central_directory_offset));
        append_u16(bytes, 0);
    }
    return bytes;
}

void write_zip(const std::filesystem::path& path, const std::vector<ZipMember>& members) {
    const std::vector<std::uint8_t> bytes = build_zip(members);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    expect(static_cast<bool>(stream), "zip fixture is written");
}

void write_deflate_zip(
    const std::filesystem::path& path,
    const std::vector<ZipMember>& members) {
    std::filesystem::create_directories(path.parent_path());
    mz_zip_archive zip{};
    mz_zip_zero_struct(&zip);
    expect(mz_zip_writer_init_heap(&zip, 0, 4096), "deflate zip writer initialized");
    for (const ZipMember& member : members) {
        expect(mz_zip_writer_add_mem(
            &zip,
            member.name.c_str(),
            member.content.data(),
            member.content.size(),
            MZ_DEFAULT_LEVEL),
            "deflate zip member added");
    }
    void* buffer = nullptr;
    std::size_t size = 0;
    expect(mz_zip_writer_finalize_heap_archive(&zip, &buffer, &size), "deflate zip finalized");
    expect(mz_zip_writer_end(&zip), "deflate zip writer closed");
    const std::string bytes(static_cast<const char*>(buffer), size);
    mz_free(buffer);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    expect(static_cast<bool>(stream), "deflate zip fixture is written");
}

void write_truncated_zip(
    const std::filesystem::path& path,
    const std::vector<ZipMember>& members) {
    std::vector<std::uint8_t> bytes = build_zip(members, true);
    bytes.resize(bytes.size() - 4);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    expect(static_cast<bool>(stream), "truncated zip fixture is written");
}

std::string read_text(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    std::string contents;
    std::string line;
    while (std::getline(stream, line)) {
        if (!contents.empty()) {
            contents += '\n';
        }
        contents += line;
    }
    return contents;
}

const std::string kPackJson =
    R"({"schema_version":1,"locale":"zh-Hans","native_name":"简体中文",")"
    R"(pack_tier":"approved","subtitle_revision":"1.4.2"})";

}  // namespace

int main() {
    const std::vector<ZipMember> valid_members = {
        {"zh-Hans/", ""},
        {"zh-Hans/pack.json", kPackJson},
        {"zh-Hans/radio.sqlite", "radio-content"},
        {"zh-Hans/npc.sqlite", "npc-content"},
    };

    {
        TempDirectory staging;
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_zip(archive, valid_members);
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging.path() / "staging", result);
        expect(error == OfflineArchiveError::none, "valid archive extracts");
        expect(result.language == "zh-Hans", "valid archive reports language");
        expect(result.resource_ids.size() == 2, "valid archive reports two resources");
        expect(result.language_directory.filename() == "zh-Hans", "valid archive reports language directory");
        expect(read_text(staging.path() / "staging" / "zh-Hans" / "pack.json") == kPackJson,
            "valid archive extracts pack.json");
        expect(read_text(staging.path() / "staging" / "zh-Hans" / "radio.sqlite") == "radio-content",
            "valid archive extracts resource database");
        expect(std::filesystem::exists(staging.path() / "staging" / "zh-Hans" / "npc.sqlite"),
            "valid archive preserves resource names");
    }

    {
        TempDirectory staging;
        const std::filesystem::path archive = staging.path() / "pack-deflate.zip";
        write_deflate_zip(archive, {
            {"zh-Hans/pack.json", kPackJson},
            {"zh-Hans/radio.sqlite", "radio-content"},
            {"zh-Hans/npc.sqlite", "npc-content"},
        });
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging.path() / "staging", result);
        expect(error == OfflineArchiveError::none, "deflate archive extracts");
        expect(result.language == "zh-Hans", "deflate archive reports language");
        expect(result.resource_ids.size() == 2, "deflate archive reports two resources");
    }

    {
        TempDirectory staging;
        const std::filesystem::path archive =
            staging.path() / std::filesystem::path(u8"官方包.zip");
        write_zip(archive, valid_members);
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging.path() / u8"暂存", result);
        expect(error == OfflineArchiveError::none, "Chinese archive and staging paths extract");
        expect(result.language == "zh-Hans", "Chinese path archive reports language");
    }

    {
        TempDirectory staging;
        const std::filesystem::path staging_path = staging.path() / "staging";
        const std::filesystem::path existing = staging_path / "zh-Hans" / "pack.json";
        std::filesystem::create_directories(existing.parent_path());
        std::ofstream(existing, std::ios::binary | std::ios::trunc) << "existing";
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_zip(archive, valid_members);
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging_path, result);
        expect(error == OfflineArchiveError::staging_exists, "existing staging directory is protected");
        expect(read_text(existing) == "existing", "existing staged file is unchanged");
    }

    {
        TempDirectory staging;
        const std::filesystem::path staging_path = staging.path() / "staging";
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_truncated_zip(archive, valid_members);
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging_path, result);
        expect(error == OfflineArchiveError::archive_open_failed, "truncated archive is rejected");
        expect(!std::filesystem::exists(staging_path), "failed extraction cleans staging");
    }

    {
        TempDirectory staging;
        const std::filesystem::path staging_path = staging.path() / "staging";
        const std::filesystem::path archive = staging.path() / "pack.zip";
        std::vector<ZipMember> corrupted = valid_members;
        corrupted[2].crc = 0x12345678;
        write_zip(archive, corrupted);
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging_path, result);
        expect(error == OfflineArchiveError::entry_read_failed, "corrupted CRC is rejected");
        expect(!std::filesystem::exists(staging_path), "CRC failure cleans staging");
    }

    {
        TempDirectory staging;
        const std::filesystem::path staging_path = staging.path() / "staging";
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_zip(archive, {
            {"zh-Hans/pack.json", kPackJson},
            {"zh-Hans/radio.sqlite", "radio-content"},
            {"zh-Hans/radio.sqlite", "duplicate-content"},
        });
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging_path, result);
        expect(error == OfflineArchiveError::duplicate_entry_name, "duplicate member name is rejected");
        expect(!std::filesystem::exists(staging_path), "duplicate member cleans staging");
    }

    {
        TempDirectory staging;
        const std::filesystem::path staging_path = staging.path() / "staging";
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_zip(archive, {
            {"zh-Hans/pack.json", kPackJson},
            {"zh-Hans/../escape.sqlite", "escape-content"},
        });
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging_path, result);
        expect(error == OfflineArchiveError::invalid_entry_name, "path traversal is rejected");
        expect(!std::filesystem::exists(staging_path), "path traversal cleans staging");
    }

    {
        TempDirectory staging;
        const std::filesystem::path staging_path = staging.path() / "staging";
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_zip(archive, {
            {"zh-Hans/pack.json", kPackJson},
            {"C:/escape.sqlite", "escape-content"},
        });
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging_path, result);
        expect(error == OfflineArchiveError::invalid_entry_name, "drive path is rejected");
        expect(!std::filesystem::exists(staging_path), "drive path cleans staging");
    }

    {
        TempDirectory staging;
        const std::filesystem::path staging_path = staging.path() / "staging";
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_zip(archive, {
            {"zh-Hans/pack.json", kPackJson},
            {"zh-Hans\\radio.sqlite", "radio-content"},
        });
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging_path, result);
        expect(error == OfflineArchiveError::invalid_entry_name, "backslash path is rejected");
        expect(!std::filesystem::exists(staging_path), "backslash path cleans staging");
    }

    {
        TempDirectory staging;
        const std::filesystem::path staging_path = staging.path() / "staging";
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_zip(archive, {
            {"zh-Hans/pack.json", kPackJson},
            {"/absolute/radio.sqlite", "radio-content"},
        });
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging_path, result);
        expect(error == OfflineArchiveError::invalid_entry_name, "absolute path is rejected");
        expect(!std::filesystem::exists(staging_path), "absolute path cleans staging");
    }

    {
        TempDirectory staging;
        const std::filesystem::path staging_path = staging.path() / "staging";
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_zip(archive, {
            {"zh-Hans/pack.json", kPackJson},
            {"zh-Hans/radio.sqlite", "radio-content"},
            {"zh-Hant/pack.json", kPackJson},
        });
        OfflineArchiveResult result;
        const OfflineArchiveError error =
            leonidaradio::resources::extract_official_pack(archive, staging_path, result);
        expect(error == OfflineArchiveError::unexpected_locale, "mixed languages are rejected");
        expect(!std::filesystem::exists(staging_path), "mixed language cleans staging");
    }

    {
        TempDirectory staging;
        const std::filesystem::path parent_file = staging.path() / "regular-file";
        {
            std::ofstream stream(parent_file, std::ios::binary | std::ios::trunc);
            stream << "existing";
        }
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_zip(archive, valid_members);
        OfflineArchiveResult result;
        const OfflineArchiveError error = leonidaradio::resources::extract_official_pack(
            archive, parent_file / "staging", result);
        expect(error == OfflineArchiveError::output_create_failed,
            "regular file as staging parent returns a public error");
        expect(result.error == error, "regular file failure sets result.error consistently");
        expect(!std::filesystem::exists(parent_file / "staging"),
            "regular file staging failure leaves no staging path");
        expect(read_text(parent_file) == "existing", "regular file parent is preserved");
    }

    {
        TempDirectory staging;
        const std::filesystem::path parent = staging.path() / "parent";
        std::filesystem::create_directories(parent);
        const std::filesystem::path archive = staging.path() / "pack.zip";
        write_zip(archive, valid_members);
        for (int index = 0; index < 12; ++index) {
            const std::filesystem::path staging_path = parent / ("staging-" + std::to_string(index));
            OfflineArchiveResult result;
            const OfflineArchiveError error =
                leonidaradio::resources::extract_official_pack(archive, staging_path, result);
            expect(error == OfflineArchiveError::none, "repeated extraction succeeds");
            expect(result.error == OfflineArchiveError::none, "successful result carries no error");
            std::error_code ignored;
            std::filesystem::remove_all(staging_path, ignored);
        }
    }

    return failures == 0 ? 0 : 1;
}
