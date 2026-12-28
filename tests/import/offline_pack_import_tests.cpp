#include "leonidaradio/resources/offline_pack_import.hpp"

#include "json.hpp"

#include "leonidaradio/resources/offline_archive.hpp"
#include "leonidaradio/resources/subtitle_pack.hpp"
#include "leonidaradio/resources/windows_path.hpp"

#include <Windows.h>
#include <bcrypt.h>
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <latch>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <miniz.h>

namespace {

using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::resources::extended_path;
using leonidaradio::resources::JsonKind;
using leonidaradio::resources::JsonValue;
using leonidaradio::resources::LanguagePackCatalog;
using leonidaradio::resources::LanguagePackStatus;
using leonidaradio::resources::OfflinePackImportError;
using leonidaradio::resources::OfflinePackImportRequest;
using leonidaradio::resources::OfflinePackImportResult;
using leonidaradio::resources::plain_path;
using leonidaradio::resources::QueryResult;
using leonidaradio::resources::ResourceError;
using leonidaradio::resources::SubtitlePack;
using leonidaradio::resources::list_language_pack_directory;

int failures = 0;
std::filesystem::path g_run_root;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

std::filesystem::path resources_root() {
    return std::filesystem::canonical(std::filesystem::path(LEONIDARADIO_RESOURCES_ROOT));
}

std::filesystem::path test_output() {
    return std::filesystem::path(LEONIDARADIO_TEST_OUTPUT_DIR);
}

std::filesystem::path run_root() {
    return g_run_root;
}

bool is_under_root(const std::filesystem::path& candidate,
                   const std::filesystem::path& root) {
    const std::wstring candidate_key = candidate.lexically_normal().wstring();
    const std::wstring root_key = root.lexically_normal().wstring();
    if (candidate_key.size() <= root_key.size() ||
        candidate_key.compare(0, root_key.size(), root_key) != 0) {
        return false;
    }
    const wchar_t separator = candidate_key[root_key.size()];
    return separator == L'\\' || separator == L'/';
}

std::wstring random_hex(std::size_t bytes) {
    std::vector<unsigned char> random(bytes);
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return {};
    }
    static constexpr wchar_t kHex[] = L"0123456789abcdef";
    std::wstring result;
    result.reserve(bytes * 2);
    for (const unsigned char value : random) {
        result.push_back(kHex[value >> 4]);
        result.push_back(kHex[value & 0x0f]);
    }
    return result;
}

std::filesystem::path make_unique_run_root() {
    std::error_code error;
    const std::filesystem::path base = std::filesystem::weakly_canonical(
        std::filesystem::absolute(test_output()), error);
    if (error || base.empty()) {
        return {};
    }
    std::filesystem::create_directories(extended_path(base), error);
    if (error) {
        return {};
    }
    for (int attempt = 0; attempt < 16; ++attempt) {
        const std::wstring token = random_hex(8);
        if (token.empty()) {
            return {};
        }
        const std::filesystem::path candidate =
            base / (L"r" + std::to_wstring(GetCurrentProcessId()) + L"-" + token);
        if (std::filesystem::create_directory(extended_path(candidate), error) &&
            !error) {
            return candidate;
        }
        error.clear();
    }
    return {};
}

bool remove_owned_run_root() {
    if (g_run_root.empty()) {
        return false;
    }
    const std::filesystem::path base = std::filesystem::weakly_canonical(
        std::filesystem::absolute(test_output()));
    const std::filesystem::path candidate =
        std::filesystem::weakly_canonical(g_run_root);
    if (!is_under_root(candidate, base)) {
        return false;
    }
    std::error_code error;
    std::filesystem::remove_all(extended_path(candidate), error);
    std::error_code exists_error;
    return !error &&
           !std::filesystem::exists(extended_path(candidate), exists_error) &&
           !exists_error;
}

std::string sha256_file(const std::filesystem::path& path) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 ||
        algorithm == nullptr ||
        BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) != 0 ||
        hash == nullptr) {
        if (algorithm != nullptr) {
            BCryptCloseAlgorithmProvider(algorithm, 0);
        }
        return {};
    }
    HANDLE file = CreateFileW(extended_path(path).wstring().c_str(), GENERIC_READ,
                              FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    bool ok = file != INVALID_HANDLE_VALUE;
    std::array<std::uint8_t, 65536> buffer{};
    while (ok) {
        DWORD read_bytes = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read_bytes,
                      nullptr)) {
            ok = false;
            break;
        }
        if (read_bytes == 0) {
            break;
        }
        if (BCryptHashData(hash, buffer.data(), read_bytes, 0) != 0) {
            ok = false;
        }
    }
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    std::array<std::uint8_t, 32> digest{};
    const bool finalized = ok && BCryptFinishHash(hash, digest.data(),
                                                   static_cast<ULONG>(digest.size()), 0) == 0;
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!finalized) {
        return {};
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string result;
    result.reserve(digest.size() * 2);
    for (const std::uint8_t value : digest) {
        result.push_back(kHex[value >> 4]);
        result.push_back(kHex[value & 0x0f]);
    }
    return result;
}

using TreeSnapshot = std::map<std::string, std::string>;

TreeSnapshot capture_tree(const std::filesystem::path& root) {
    TreeSnapshot result;
    std::error_code error;
    if (!std::filesystem::is_directory(extended_path(root), error) || error) {
        return result;
    }
    std::filesystem::recursive_directory_iterator iterator(
        extended_path(root), std::filesystem::directory_options::skip_permission_denied,
        error);
    const std::filesystem::recursive_directory_iterator end;
    while (!error && iterator != end) {
        const auto& entry = *iterator;
        const std::filesystem::path entry_path = plain_path(entry.path());
        const std::string relative =
            entry_path.lexically_relative(plain_path(root)).generic_string();
        std::error_code entry_error;
        if (std::filesystem::is_directory(extended_path(entry_path), entry_error) &&
            !entry_error) {
            result.emplace(relative, "directory");
        } else if (std::filesystem::is_regular_file(extended_path(entry_path),
                                                    entry_error) &&
                   !entry_error) {
            const std::uintmax_t size =
                std::filesystem::file_size(extended_path(entry_path), entry_error);
            if (!entry_error) {
                result.emplace(relative,
                               std::to_string(size) + ":" +
                                   sha256_file(entry_path));
            } else {
                result.emplace(relative, "other");
            }
        } else {
            result.emplace(relative, "other");
        }
        iterator.increment(error);
    }
    expect(!error, "test fixture captures tree: " + root.string());
    return result;
}

std::string read_bytes(const std::filesystem::path& path) {
    std::ifstream input(extended_path(path), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input),
                       std::istreambuf_iterator<char>());
}

void write_bytes(const std::filesystem::path& path, const std::string& bytes) {
    std::error_code error;
    std::filesystem::create_directories(extended_path(path.parent_path()), error);
    expect(!error, "test fixture parent directory is created: " + path.string());
    if (error) {
        return;
    }
    std::ofstream output(extended_path(path),
                         std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    expect(static_cast<bool>(output), "test fixture is written: " + path.string());
}

bool create_directory_junction(const std::filesystem::path& link,
                               const std::filesystem::path& target) {
    std::error_code error;
    std::filesystem::create_directories(extended_path(link.parent_path()), error);
    if (error ||
        !std::filesystem::create_directory(extended_path(link), error) ||
        error) {
        return false;
    }
    const std::filesystem::path resolved_target =
        std::filesystem::weakly_canonical(std::filesystem::absolute(target), error);
    if (error || resolved_target.empty()) {
        RemoveDirectoryW(extended_path(link).wstring().c_str());
        return false;
    }

    const std::wstring link_wide = extended_path(link).wstring();
    HANDLE directory = CreateFileW(
        link_wide.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (directory == INVALID_HANDLE_VALUE) {
        RemoveDirectoryW(link_wide.c_str());
        return false;
    }

    const std::wstring substitute = L"\\??\\" + resolved_target.wstring();
    const std::wstring print = resolved_target.wstring();
    const std::uint16_t substitute_length =
        static_cast<std::uint16_t>(substitute.size() * sizeof(wchar_t));
    const std::uint16_t print_length =
        static_cast<std::uint16_t>(print.size() * sizeof(wchar_t));
    const std::uint16_t print_offset =
        static_cast<std::uint16_t>(substitute_length + sizeof(wchar_t));
    const std::uint16_t data_length = static_cast<std::uint16_t>(
        8 + substitute_length + sizeof(wchar_t) + print_length + sizeof(wchar_t));
    std::vector<std::uint8_t> buffer(
        static_cast<std::size_t>(8 + data_length), 0);
    const auto put_u16 = [&buffer](std::size_t offset, std::uint16_t value) {
        buffer[offset] = static_cast<std::uint8_t>(value & 0xff);
        buffer[offset + 1] =
            static_cast<std::uint8_t>((value >> 8) & 0xff);
    };
    const auto put_u32 = [&buffer](std::size_t offset, std::uint32_t value) {
        for (int index = 0; index < 4; ++index) {
            buffer[offset + index] =
                static_cast<std::uint8_t>((value >> (index * 8)) & 0xff);
        }
    };
    put_u32(0, IO_REPARSE_TAG_MOUNT_POINT);
    put_u16(4, data_length);
    put_u16(6, 0);
    put_u16(8, 0);
    put_u16(10, substitute_length);
    put_u16(12, print_offset);
    put_u16(14, print_length);
    std::memcpy(buffer.data() + 16, substitute.data(), substitute_length);
    std::memcpy(buffer.data() + 16 + print_offset, print.data(), print_length);

    DWORD returned = 0;
    const BOOL applied = DeviceIoControl(
        directory, FSCTL_SET_REPARSE_POINT, buffer.data(),
        static_cast<DWORD>(buffer.size()), nullptr, 0, &returned, nullptr);
    CloseHandle(directory);
    if (applied == FALSE) {
        RemoveDirectoryW(link_wide.c_str());
        return false;
    }
    return true;
}

class DirectoryJunctionGuard {
public:
    DirectoryJunctionGuard(std::filesystem::path link,
                           const std::filesystem::path& target)
        : link_(std::move(link)),
          created_(create_directory_junction(link_, target)) {}

    ~DirectoryJunctionGuard() {
        if (created_) {
            RemoveDirectoryW(extended_path(link_).wstring().c_str());
        }
    }

    DirectoryJunctionGuard(const DirectoryJunctionGuard&) = delete;
    DirectoryJunctionGuard& operator=(const DirectoryJunctionGuard&) = delete;

    [[nodiscard]] bool created() const {
        return created_;
    }

private:
    std::filesystem::path link_;
    bool created_ = false;
};

void append_u16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xff));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
}

void append_u32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    append_u16(bytes, static_cast<std::uint16_t>(value & 0xffff));
    append_u16(bytes, static_cast<std::uint16_t>((value >> 16) & 0xffff));
}

std::uint32_t crc32(const std::string& content) {
    return static_cast<std::uint32_t>(mz_crc32(
        0,
        reinterpret_cast<const mz_uint8*>(content.data()),
        content.size()));
}

std::string deflate(const std::string& content) {
    mz_ulong size = mz_compressBound(static_cast<mz_ulong>(content.size()));
    std::string compressed(size, '\0');
    const int result = mz_compress2(
        reinterpret_cast<mz_uint8*>(compressed.data()),
        &size,
        reinterpret_cast<const mz_uint8*>(content.data()),
        static_cast<mz_ulong>(content.size()),
        MZ_DEFAULT_LEVEL);
    expect(result == MZ_OK, "deflate fixture succeeds");
    compressed.resize(size);
    return compressed;
}

std::map<std::string, ExpectedIdentity> demo_expected() {
    return {
        {"radio", ExpectedIdentity{"radio", "demo-audio-rev-v1"}},
        {"music", ExpectedIdentity{"music", "demo-audio-rev-v1"}},
    };
}

std::string demo_manifest(const std::string& locale, const std::string& revision = "1.4.2") {
    return "{\"schema_version\":1,\"locale\":\"" + locale +
           "\",\"native_name\":\"Demo Espa\xC3\xB1ol\",\"pack_tier\":\"approved\"," +
           "\"subtitle_revision\":\"" + revision +
           "\",\"updated_at\":\"2026-12-27T00:00:00Z\"}\n";
}

struct PackFixture {
    std::filesystem::path root;
    std::filesystem::path managed_root;
    std::filesystem::path zip_path;
    std::string zip_bytes;
    std::string radio_bytes;
    std::string music_bytes;

    std::string build_zip(const std::vector<std::pair<std::string, std::string>>& members,
                         bool deflate = true) const {
        if (deflate) {
            mz_zip_archive writer{};
            mz_zip_zero_struct(&writer);
            expect(mz_zip_writer_init_heap(&writer, 0, 4096),
                   "deflate zip writer initialized");
            for (const auto& member : members) {
                expect(mz_zip_writer_add_mem(&writer, member.first.c_str(),
                                             member.second.data(), member.second.size(),
                                             MZ_DEFAULT_LEVEL),
                       "deflate zip member added");
            }
            void* buffer = nullptr;
            std::size_t size = 0;
            expect(mz_zip_writer_finalize_heap_archive(&writer, &buffer, &size),
                   "deflate zip finalized");
            expect(mz_zip_writer_end(&writer), "deflate zip writer closed");
            std::string bytes(static_cast<const char*>(buffer), size);
            mz_free(buffer);
            return bytes;
        }

        struct CentralEntry {
            std::string name;
            std::uint32_t crc = 0;
            std::uint32_t size = 0;
            std::uint32_t offset = 0;
        };
        std::vector<CentralEntry> central;
        std::vector<std::uint8_t> bytes;
        for (const auto& member : members) {
            CentralEntry entry;
            entry.name = member.first;
            entry.crc = crc32(member.second);
            entry.size = static_cast<std::uint32_t>(member.second.size());
            entry.offset = static_cast<std::uint32_t>(bytes.size());
            append_u32(bytes, 0x04034b50u);
            append_u16(bytes, 20);
            append_u16(bytes, 0);
            append_u16(bytes, 0);
            append_u16(bytes, 0);
            append_u16(bytes, 0);
            append_u32(bytes, entry.crc);
            append_u32(bytes, entry.size);
            append_u32(bytes, entry.size);
            append_u16(bytes, static_cast<std::uint16_t>(entry.name.size()));
            append_u16(bytes, 0);
            bytes.insert(bytes.end(), entry.name.begin(), entry.name.end());
            bytes.insert(bytes.end(), member.second.begin(), member.second.end());
            central.push_back(entry);
        }
        const std::uint32_t central_offset = static_cast<std::uint32_t>(bytes.size());
        for (const CentralEntry& entry : central) {
            append_u32(bytes, 0x02014b50u);
            append_u16(bytes, 20);
            append_u16(bytes, 20);
            append_u16(bytes, 0);
            append_u16(bytes, 0);
            append_u16(bytes, 0);
            append_u16(bytes, 0);
            append_u32(bytes, entry.crc);
            append_u32(bytes, entry.size);
            append_u32(bytes, entry.size);
            append_u16(bytes, static_cast<std::uint16_t>(entry.name.size()));
            append_u16(bytes, 0);
            append_u16(bytes, 0);
            append_u16(bytes, 0);
            append_u16(bytes, 0);
            append_u32(bytes, 0);
            append_u32(bytes, entry.offset);
            bytes.insert(bytes.end(), entry.name.begin(), entry.name.end());
        }
        const std::uint32_t central_size =
            static_cast<std::uint32_t>(bytes.size() - central_offset);
        append_u32(bytes, 0x06054b50u);
        append_u16(bytes, 0);
        append_u16(bytes, 0);
        append_u16(bytes, static_cast<std::uint16_t>(central.size()));
        append_u16(bytes, static_cast<std::uint16_t>(central.size()));
        append_u32(bytes, central_size);
        append_u32(bytes, central_offset);
        append_u16(bytes, 0);
        return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
};

PackFixture make_fixture(const std::filesystem::path& case_name,
                         const std::string& locale = "es-419",
                         bool include_music = true,
                         std::size_t sqlite_padding = 0) {
    PackFixture fixture;
    fixture.root = run_root() / case_name;
    std::filesystem::create_directories(extended_path(fixture.root));
    fixture.managed_root = fixture.root / "managed" / "resources";
    std::filesystem::create_directories(extended_path(fixture.managed_root));
    fixture.radio_bytes = read_bytes(
        resources_root() / "tests" / "fixtures" / "official_demo_native_identity.sqlite");
    fixture.music_bytes = read_bytes(
        resources_root() / "tests" / "fixtures" / "official_demo_music_identity.sqlite");
    if (sqlite_padding > 0) {
        fixture.radio_bytes.append(sqlite_padding, '\0');
        fixture.music_bytes.append(sqlite_padding, '\0');
    }
    std::vector<std::pair<std::string, std::string>> members{
        {locale + "/pack.json", demo_manifest(locale)},
        {locale + "/radio.sqlite", fixture.radio_bytes},
    };
    if (include_music) {
        members.push_back({locale + "/music.sqlite", fixture.music_bytes});
    }
    fixture.zip_bytes = fixture.build_zip(members);
    fixture.zip_path = fixture.root / ("pack." + locale + ".zip");
    write_bytes(fixture.zip_path, fixture.zip_bytes);
    return fixture;
}

void test_windows_path_io_forms() {
#ifdef _WIN32
    const std::filesystem::path drive_path = L"C:\\字幕资源\\pack.json";
    const std::filesystem::path drive_io = extended_path(drive_path);
    expect(drive_io == std::filesystem::path(L"\\\\?\\C:\\字幕资源\\pack.json"),
           "absolute Chinese path converts to a drive extended path");
    expect(plain_path(drive_io) == drive_path,
           "drive extended path round-trips to the plain public path");

    const std::filesystem::path unc_path =
        L"\\\\server\\share\\字幕资源\\pack.json";
    const std::filesystem::path unc_io = extended_path(unc_path);
    expect(unc_io ==
               std::filesystem::path(
                   L"\\\\?\\UNC\\server\\share\\字幕资源\\pack.json"),
           "UNC path converts to the UNC extended form");
    expect(plain_path(unc_io) == unc_path,
           "UNC extended path round-trips to the plain UNC path");

    const std::filesystem::path volume_io =
        L"\\\\?\\Volume{659caa00-eced-408b-9b2f-6b2f5aaafb04}\\"
        L"Porject\\LeonidaRadio\\.tmp\\implement-spec";
    const std::filesystem::path globalroot_io =
        L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolume7\\"
        L"Porject\\LeonidaRadio\\.tmp\\implement-spec";
    expect(plain_path(volume_io) == volume_io && plain_path(volume_io).is_absolute(),
           "volume GUID extended path stays an accessible absolute path");
    expect(plain_path(globalroot_io) == globalroot_io &&
               plain_path(globalroot_io).is_absolute(),
           "GLOBALROOT device extended path stays an accessible absolute path");

    const std::filesystem::path slash_unc_path =
        L"//server/share/music/pack.sqlite";
    expect(extended_path(slash_unc_path) ==
               std::filesystem::path(
                   L"\\\\?\\UNC\\server\\share\\music\\pack.sqlite"),
           "forward-slash UNC path converts to the UNC extended form");

    const std::filesystem::path mixed_unc_paths[] = {
        LR"(\/server/share/music/pack.sqlite)",
        LR"(/\server/share/music/pack.sqlite)",
    };
    const std::wstring mixed_first = mixed_unc_paths[0].wstring();
    const std::wstring mixed_second = mixed_unc_paths[1].wstring();
    expect(mixed_first[0] == 92 && mixed_first[1] == 47 && mixed_first[2] == 115,
           "backslash then slash UNC test input starts with two separators");
    expect(mixed_second[0] == 47 && mixed_second[1] == 92 && mixed_second[2] == 115,
           "slash then backslash UNC test input starts with two separators");
    expect(extended_path(mixed_unc_paths[0]) ==
               std::filesystem::path(
                   L"\\\\?\\UNC\\server\\share\\music\\pack.sqlite"),
           "backslash then slash UNC path converts to the UNC extended form");
    expect(extended_path(mixed_unc_paths[1]) ==
               std::filesystem::path(
                   L"\\\\?\\UNC\\server\\share\\music\\pack.sqlite"),
           "slash then backslash UNC path converts to the UNC extended form");
    const std::filesystem::path existing_extended =
        L"\\\\?\\C:\\already-extended\\pack.json";
    const std::filesystem::path device_path = L"\\\\.\\pipe\\pack";
    expect(extended_path(existing_extended) == existing_extended,
           "existing extended path is not prefixed twice");
    expect(extended_path(device_path) == device_path,
           "device path is preserved");
    expect(plain_path(device_path) == device_path,
           "device path is not mistaken for an extended path");

    const std::filesystem::path relative_io =
        extended_path(std::filesystem::path(L"relative") / L"pack.sqlite");
    const std::filesystem::path relative_plain = plain_path(relative_io);
    expect(relative_plain.is_absolute() &&
               relative_plain.parent_path().filename() == "relative" &&
               relative_plain.filename() == "pack.sqlite",
           "relative path is resolved for Win32 I/O without changing its tail");
#endif
}

void test_import_real_official_shape_and_query() {
    const PackFixture fixture = make_fixture("shape");
    const std::filesystem::path zip_before = fixture.zip_path;
    const std::string zip_bytes_before = fixture.zip_bytes;

    const OfflinePackImportResult result = leonidaradio::resources::import_offline_pack(
        OfflinePackImportRequest{zip_before, fixture.managed_root, demo_expected()});

    expect(result.error == OfflinePackImportError::none,
           "official Deflate ZIP is imported: " + result.detail);
    if (result.error != OfflinePackImportError::none) {
        return;
    }
    expect(!result.already_installed, "first import creates a snapshot");
    expect(result.archive_sha256.size() == 64, "stable archive digest is returned");
    expect(result.snapshot_path.parent_path().parent_path() ==
               fixture.managed_root / "languages" / "snapshots",
           "snapshot lives inside managed resources root");
    expect(result.pack.path == result.snapshot_path, "verified pack points at immutable snapshot");
    expect(result.pack.locale == "es-419", "verified pack locale comes from manifest");
    expect(result.pack.subtitle_revision == "1.4.2", "verified pack revision comes from manifest");
    expect(!result.pack.active,
           "import returns verified pack entry without claiming selection state");
    expect(result.pack.rejected_resources.empty(),
           "no resource is rejected");
    expect(result.pack.expected_by_resource.size() == 2,
           "verified pack retains independent expected identities");
    expect(read_bytes(result.snapshot_path / "pack.json") ==
               demo_manifest("es-419"),
           "manifest bytes survive extraction");
    expect(read_bytes(result.snapshot_path / "radio.sqlite") == fixture.radio_bytes &&
               read_bytes(result.snapshot_path / "music.sqlite") == fixture.music_bytes,
           "imported SQLite bytes match ZIP contents");
    expect(read_bytes(zip_before) == zip_bytes_before, "source ZIP is unchanged");

    LanguagePackCatalog catalog;
    expect(list_language_pack_directory(result.snapshot_path, demo_expected(), catalog) ==
               LanguagePackStatus::listed &&
               catalog.packs.size() == 1 && catalog.packs.front().active,
           "existing catalog verifies installed snapshot independently");

    std::optional<SubtitlePack> subtitle;
    expect(SubtitlePack::open(result.snapshot_path / "radio.sqlite",
                              demo_expected().at("radio"), subtitle) == ResourceError::none &&
               subtitle.has_value(),
           "SubtitlePack opens imported radio database with independent identity");
    if (subtitle.has_value()) {
        QueryResult query;
        expect(subtitle->query_by_cue_id(
                   "fictional_demo_radio_01", "demo_radio_01_c001", query) == ResourceError::none &&
                   query.ok() &&
                   query.cue->source_text == "You're listening to the night shift." &&
                   query.cue->translated_text == "Estás escuchando el turno nocturno.",
               "actual SubtitlePack query reads imported official demo translation");
    }
}

void test_first_import_returns_final_queryable_resource_paths() {
    const PackFixture fixture = make_fixture("final-resource-paths");
    const OfflinePackImportRequest request{
        fixture.zip_path, fixture.managed_root, demo_expected()};
    const OfflinePackImportResult first =
        leonidaradio::resources::import_offline_pack(request);
    expect(first.error == OfflinePackImportError::none,
           "first import for resource path test succeeds: " + first.detail);
    if (first.error != OfflinePackImportError::none) {
        return;
    }

    const std::filesystem::path snapshot_root =
        fixture.managed_root / "languages" / "snapshots" /
        first.archive_sha256;
    expect(first.snapshot_path == snapshot_root / "es-419" &&
               first.pack.path == snapshot_root / "es-419",
           "first import pack paths point at the final snapshot");
    expect(first.pack.resources.size() == 2,
           "first import returns both resource paths");

    const auto expected = demo_expected();
    for (const auto& resource : first.pack.resources) {
        const std::filesystem::path expected_path =
            snapshot_root / "es-419" /
            (resource.resource_id + ".sqlite");
        expect(resource.path == expected_path,
               "first import resource path is final for " +
                   resource.resource_id + ": " + resource.path.string());
        expect(std::filesystem::is_regular_file(extended_path(resource.path)),
               "first import resource path exists for " +
                   resource.resource_id);

        const auto identity = expected.find(resource.resource_id);
        expect(identity != expected.end(),
               "resource identity exists for " + resource.resource_id);
        if (identity == expected.end()) {
            continue;
        }
        std::optional<SubtitlePack> subtitle;
        expect(SubtitlePack::open(resource.path, identity->second, subtitle) ==
                   ResourceError::none &&
                   subtitle.has_value(),
               "public SubtitlePack opens returned resource path for " +
                   resource.resource_id);
        if (!subtitle.has_value()) {
            continue;
        }
        QueryResult query;
        if (resource.resource_id == "radio") {
            expect(subtitle->query_by_cue_id(
                       "fictional_demo_radio_01", "demo_radio_01_c001",
                       query) == ResourceError::none &&
                       query.ok() && !query.cue->translated_text.empty(),
                   "public query succeeds from returned radio resource path");
        } else if (resource.resource_id == "music") {
            expect(subtitle->query_by_cue_id(
                       "fictional_demo_music_01", "demo_music_01_c001",
                       query) == ResourceError::none &&
                       query.ok() && !query.cue->translated_text.empty(),
                   "public query succeeds from returned music resource path");
        }
    }

    const OfflinePackImportResult repeated =
        leonidaradio::resources::import_offline_pack(request);
    expect(repeated.error == OfflinePackImportError::none &&
               repeated.already_installed,
           "repeated import for resource path test succeeds: " +
               repeated.detail);
    expect(repeated.snapshot_path == first.snapshot_path &&
               repeated.pack.path == first.pack.path,
           "first and repeated imports return identical pack paths");
    expect(repeated.pack.resources.size() ==
               first.pack.resources.size(),
           "first and repeated imports return the same resource count");
    for (std::size_t index = 0;
         index < std::min<std::size_t>(first.pack.resources.size(),
                                       repeated.pack.resources.size());
         ++index) {
        expect(repeated.pack.resources[index].resource_id ==
                   first.pack.resources[index].resource_id &&
                   repeated.pack.resources[index].path ==
                       first.pack.resources[index].path,
               "first and repeated imports return identical resource path " +
                   first.pack.resources[index].resource_id);
    }
}

// 构造一个让资源文件路径刚刚越过 Win32 MAX_PATH 的受管根。嵌套深度按当前
// 运行根长度计算，因此与构建目录位于何处无关。
std::filesystem::path make_long_path_managed_root() {
    const std::wstring resource_suffix =
        L"languages\\snapshots\\" + std::wstring(64, L'0') +
        L"\\es-419\\radio.sqlite";
    for (std::size_t filler = 1; filler < 240; ++filler) {
        const std::filesystem::path candidate =
            run_root() / "long-path" / std::wstring(filler, L'x') /
            "managed" / "resources";
        if (candidate.wstring().size() + 1 + resource_suffix.size() >= 260) {
            return candidate;
        }
    }
    return {};
}

void test_import_into_long_path_managed_root() {
    const std::filesystem::path managed_root = make_long_path_managed_root();
    expect(!managed_root.empty(),
           "long path managed root is constructed past the Win32 MAX_PATH limit");
    if (managed_root.empty()) {
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(extended_path(managed_root), error);
    expect(!error, "long path managed root directory is created");

    PackFixture fixture;
    fixture.root = run_root() / "long-path";
    fixture.managed_root = managed_root;
    fixture.radio_bytes = read_bytes(
        resources_root() / "tests" / "fixtures" / "official_demo_native_identity.sqlite");
    fixture.music_bytes = read_bytes(
        resources_root() / "tests" / "fixtures" / "official_demo_music_identity.sqlite");
    fixture.zip_bytes = fixture.build_zip({
        {"es-419/pack.json", demo_manifest("es-419")},
        {"es-419/radio.sqlite", fixture.radio_bytes},
        {"es-419/music.sqlite", fixture.music_bytes},
    });
    fixture.zip_path = fixture.root / "pack.es-419.zip";
    write_bytes(fixture.zip_path, fixture.zip_bytes);

    const OfflinePackImportRequest request{
        fixture.zip_path, managed_root, demo_expected()};
    const OfflinePackImportResult result =
        leonidaradio::resources::import_offline_pack(request);
    expect(result.error == OfflinePackImportError::none,
           "official pack imports into a long managed root: " + result.detail);
    if (result.error != OfflinePackImportError::none) {
        return;
    }

    const auto expected = demo_expected();
    for (const auto& resource : result.pack.resources) {
        const std::size_t length = resource.path.wstring().size();
        expect(length > 259,
               "imported resource path really exceeds the Win32 MAX_PATH limit (" +
                   std::to_string(length) + " characters)");
        expect(std::filesystem::is_regular_file(extended_path(resource.path)),
               "imported resource file is reachable at its long path for " +
                   resource.resource_id);

        const auto identity = expected.find(resource.resource_id);
        expect(identity != expected.end(),
               "resource identity exists for " + resource.resource_id);
        if (identity == expected.end()) {
            continue;
        }
        std::optional<SubtitlePack> subtitle;
        expect(SubtitlePack::open(resource.path, identity->second, subtitle) ==
                   ResourceError::none &&
                   subtitle.has_value(),
               "public SubtitlePack opens the imported resource at its long path for " +
                   resource.resource_id);
        if (!subtitle.has_value()) {
            continue;
        }
        QueryResult query;
        const std::string audio_id = resource.resource_id == "music"
                                         ? "fictional_demo_music_01"
                                         : "fictional_demo_radio_01";
        const std::string cue_id = resource.resource_id == "music"
                                       ? "demo_music_01_c001"
                                       : "demo_radio_01_c001";
        expect(subtitle->query_by_cue_id(audio_id, cue_id, query) ==
                   ResourceError::none &&
                   query.ok() && !query.cue->translated_text.empty(),
               "actual query answers from the long path resource for " +
                   resource.resource_id);
    }

    const OfflinePackImportResult repeated =
        leonidaradio::resources::import_offline_pack(request);
    expect(repeated.error == OfflinePackImportError::none && repeated.already_installed,
           "repeated import verifies the existing long path snapshot: " + repeated.detail);
}

std::size_t count_snapshots(const std::filesystem::path& managed_root) {
    const std::filesystem::path snapshots = managed_root / "languages" / "snapshots";
    std::error_code error;
    if (!std::filesystem::is_directory(extended_path(snapshots), error)) {
        return 0;
    }
    std::size_t count = 0;
    std::filesystem::directory_iterator iterator(extended_path(snapshots), error);
    const std::filesystem::directory_iterator end;
    while (!error && iterator != end) {
        ++count;
        iterator.increment(error);
    }
    return count;
}

std::vector<std::filesystem::path> list_staging(const std::filesystem::path& managed_root) {
    const std::filesystem::path staging = managed_root / "languages" / ".staging";
    std::vector<std::filesystem::path> result;
    std::error_code error;
    if (!std::filesystem::is_directory(extended_path(staging), error)) {
        return result;
    }
    std::filesystem::directory_iterator iterator(extended_path(staging), error);
    const std::filesystem::directory_iterator end;
    while (!error && iterator != end) {
        result.push_back(plain_path(iterator->path()));
        iterator.increment(error);
    }
    return result;
}

class CurrentDirectoryGuard {
public:
    explicit CurrentDirectoryGuard(const std::filesystem::path& directory) {
        const DWORD required = GetCurrentDirectoryW(0, nullptr);
        if (required > 0) {
            previous_.resize(required);
            const DWORD written =
                GetCurrentDirectoryW(required, previous_.data());
            if (written > 0 && written < required) {
                previous_.resize(written);
                active_ = SetCurrentDirectoryW(directory.c_str()) != FALSE;
            }
        }
    }

    ~CurrentDirectoryGuard() {
        if (active_ && !previous_.empty()) {
            SetCurrentDirectoryW(previous_.c_str());
        }
    }

    [[nodiscard]] bool active() const {
        return active_;
    }

private:
    std::wstring previous_;
    bool active_ = false;
};

std::filesystem::path copy_snapshot_for_protection_test(
    const OfflinePackImportResult& seed,
    const std::filesystem::path& managed_root,
    const std::string& label) {
    const std::filesystem::path snapshot_root =
        managed_root / "languages" / "snapshots" / seed.archive_sha256;
    std::error_code error;
    std::filesystem::create_directories(extended_path(snapshot_root.parent_path()),
                                        error);
    if (!error) {
        std::filesystem::copy(extended_path(seed.snapshot_path.parent_path()),
                              extended_path(snapshot_root),
                              std::filesystem::copy_options::recursive, error);
    }
    expect(!error, label + " protection snapshot copied: " + error.message());
    return snapshot_root;
}

void test_partial_import_and_query() {
    const PackFixture fixture = make_fixture("partial", "es-419", false);
    const std::string source_before = read_bytes(fixture.zip_path);
    const OfflinePackImportResult result = leonidaradio::resources::import_offline_pack(
        OfflinePackImportRequest{fixture.zip_path, fixture.managed_root, demo_expected()});
    expect(result.error == OfflinePackImportError::none,
           "partial official pack with one resource imports: " + result.detail);
    if (result.error != OfflinePackImportError::none) {
        return;
    }
    expect(result.pack.resources.size() == 1 &&
               result.pack.resources.front().resource_id == "radio" &&
               result.pack.rejected_resources.empty(),
           "partial resource pack keeps only its valid resource");
    expect(result.pack.expected_by_resource.size() == 2,
           "caller may supply expected identities beyond the partial pack");
    expect(std::filesystem::exists(
               extended_path(result.snapshot_path / "radio.sqlite")) &&
               !std::filesystem::exists(
                   extended_path(result.snapshot_path / "music.sqlite")),
           "partial snapshot contains only members from the ZIP");
    expect(read_bytes(fixture.zip_path) == source_before,
           "partial import leaves source ZIP unchanged");

    LanguagePackCatalog catalog;
    expect(list_language_pack_directory(result.snapshot_path, demo_expected(), catalog) ==
               LanguagePackStatus::listed &&
               catalog.packs.size() == 1 && catalog.packs.front().active &&
               catalog.packs.front().resources.size() == 1,
           "catalog accepts a partial resource set");

    std::optional<SubtitlePack> subtitle;
    expect(SubtitlePack::open(result.snapshot_path / "radio.sqlite",
                              demo_expected().at("radio"), subtitle) ==
               ResourceError::none &&
               subtitle.has_value(),
           "partial imported radio database opens with independent identity");
    if (subtitle.has_value()) {
        QueryResult query;
        expect(subtitle->query_by_cue_id(
                   "fictional_demo_radio_01", "demo_radio_01_c001", query) ==
                   ResourceError::none &&
                   query.ok() && !query.cue->translated_text.empty(),
               "partial imported snapshot answers an actual query");
    }
}

void test_chinese_paths_and_no_cwd_dependency() {
    const std::filesystem::path chinese_case =
        std::filesystem::path(L"中文路径 测试") / L"语言包";
    const PackFixture fixture = make_fixture(chinese_case);
    expect(fixture.root.wstring().find(L"中文路径") != std::wstring::npos,
           "Chinese fixture path is represented as UTF-16 on Windows");
    const std::string source_before = read_bytes(fixture.zip_path);
    const std::filesystem::path working_directory =
        fixture.root / L"empty 工作目录";
    std::filesystem::create_directories(extended_path(working_directory));
    const TreeSnapshot cwd_before = capture_tree(working_directory);

    OfflinePackImportResult result;
    {
        CurrentDirectoryGuard guard(working_directory);
        expect(guard.active(), "test can switch to an unrelated empty CWD");
        result = leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{fixture.zip_path, fixture.managed_root,
                                     demo_expected()});
    }
    expect(result.error == OfflinePackImportError::none,
           "Chinese source and managed paths import without CWD dependency: " +
               result.detail);
    expect(capture_tree(working_directory) == cwd_before,
           "import creates nothing in the unrelated CWD");
    expect(read_bytes(fixture.zip_path) == source_before,
           "Chinese-path import leaves source ZIP unchanged");
    if (result.error != OfflinePackImportError::none) {
        return;
    }

    std::optional<SubtitlePack> subtitle;
    expect(SubtitlePack::open(result.snapshot_path / "radio.sqlite",
                              demo_expected().at("radio"), subtitle) ==
               ResourceError::none &&
               subtitle.has_value(),
           "Chinese snapshot path opens SQLite with independent identity");
    if (subtitle.has_value()) {
        QueryResult query;
        expect(subtitle->query_by_cue_id(
                   "fictional_demo_radio_01", "demo_radio_01_c001", query) ==
                   ResourceError::none &&
                   query.ok() && !query.cue->translated_text.empty(),
               "Chinese snapshot path supports actual cue query");
    }
}

void test_failure_cleanup_preserves_other_staging() {
    const PackFixture fixture = make_fixture("fail");
    const std::filesystem::path sentinel =
        fixture.managed_root / "languages" / ".staging" / "pre-existing";
    write_bytes(sentinel / "keep.txt", "keep this staging");
    const std::string source_before = read_bytes(fixture.zip_path);

    auto wrong_expected = demo_expected();
    wrong_expected["radio"].audio_revision = "caller-supplied-wrong-revision";
    const OfflinePackImportResult wrong_identity =
        leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{fixture.zip_path, fixture.managed_root,
                                     wrong_expected});
    expect(wrong_identity.error == OfflinePackImportError::identity_unavailable,
           "caller independent ExpectedIdentity mismatch rejects the pack: " +
               wrong_identity.detail);
    expect(wrong_identity.detail.find("radio") != std::string::npos,
           "identity failure names the rejected resource");
    expect(count_snapshots(fixture.managed_root) == 0,
           "identity failure installs no snapshot");
    expect(list_staging(fixture.managed_root).size() == 1 &&
               std::filesystem::exists(extended_path(sentinel / "keep.txt")) &&
               read_bytes(sentinel / "keep.txt") == "keep this staging",
           "failure cleanup removes only this call's staging");
    expect(read_bytes(fixture.zip_path) == source_before,
           "identity failure leaves source ZIP unchanged");

    const PackFixture mismatch_fixture = make_fixture("meta");
    const std::string mismatch_zip = mismatch_fixture.build_zip({
        {"es-419/pack.json", demo_manifest("es-419", "9.9.9")},
        {"es-419/radio.sqlite", mismatch_fixture.radio_bytes},
        {"es-419/music.sqlite", mismatch_fixture.music_bytes},
    });
    write_bytes(mismatch_fixture.zip_path, mismatch_zip);
    const std::filesystem::path mismatch_sentinel =
        mismatch_fixture.managed_root / "languages" / ".staging" / "keep-me";
    write_bytes(mismatch_sentinel / "marker.bin", "unchanged");
    const OfflinePackImportResult mismatch =
        leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{mismatch_fixture.zip_path,
                                     mismatch_fixture.managed_root,
                                     demo_expected()});
    expect(mismatch.error == OfflinePackImportError::metadata_mismatch,
           "manifest/SQLite metadata mismatch rejects the pack: " + mismatch.detail);
    expect(count_snapshots(mismatch_fixture.managed_root) == 0 &&
               list_staging(mismatch_fixture.managed_root).size() == 1 &&
               read_bytes(mismatch_sentinel / "marker.bin") == "unchanged",
           "metadata failure preserves unrelated staging and installs nothing");
    expect(read_bytes(mismatch_fixture.zip_path) == mismatch_zip,
           "metadata failure leaves modified source ZIP byte-identical");
}

void test_manifest_only_pack_is_rejected_before_install() {
    const PackFixture fixture = make_fixture("manifest");
    const std::string only_manifest = fixture.build_zip({
        {"es-419/pack.json", demo_manifest("es-419")},
    });
    write_bytes(fixture.zip_path, only_manifest);
    const OfflinePackImportResult result =
        leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{fixture.zip_path, fixture.managed_root,
                                     demo_expected()});
    expect(result.error == OfflinePackImportError::catalog_rejected,
           "manifest-only pack is rejected by catalogue validation before install: " +
               result.detail);
    expect(count_snapshots(fixture.managed_root) == 0,
           "catalogue rejection leaves no half-installed snapshot");
    expect(list_staging(fixture.managed_root).empty(),
           "catalogue rejection cleans its own staging");
    expect(read_bytes(fixture.zip_path) == only_manifest,
           "manifest-only rejection leaves source ZIP unchanged");
}

void test_corrupt_archives_and_databases_fail_without_install() {
    const PackFixture truncated_fixture = make_fixture("bad-zip");
    const std::filesystem::path truncated_sentinel =
        truncated_fixture.managed_root / "languages" / ".staging" / "keep-bad-zip";
    write_bytes(truncated_sentinel / "marker.txt", "preserve me");
    const std::string truncated_zip =
        truncated_fixture.zip_bytes.substr(0, truncated_fixture.zip_bytes.size() / 2);
    write_bytes(truncated_fixture.zip_path, truncated_zip);
    const OfflinePackImportResult truncated = leonidaradio::resources::import_offline_pack(
        OfflinePackImportRequest{truncated_fixture.zip_path,
                                 truncated_fixture.managed_root, demo_expected()});
    expect(truncated.error == OfflinePackImportError::archive_failed,
           "truncated ZIP is rejected as an archive failure: " + truncated.detail);
    expect(count_snapshots(truncated_fixture.managed_root) == 0 &&
               list_staging(truncated_fixture.managed_root).size() == 1 &&
               read_bytes(truncated_sentinel / "marker.txt") == "preserve me",
           "corrupt ZIP leaves no snapshot and preserves unrelated staging");
    expect(read_bytes(truncated_fixture.zip_path) == truncated_zip,
           "corrupt ZIP rejection leaves source bytes unchanged");

    const PackFixture corrupt_fixture = make_fixture("bad-sqlite");
    const std::filesystem::path corrupt_sentinel =
        corrupt_fixture.managed_root / "languages" / ".staging" / "keep-bad-sqlite";
    write_bytes(corrupt_sentinel / "marker.txt", "still here");
    std::string corrupt_radio = corrupt_fixture.radio_bytes;
    const std::size_t corrupt_bytes =
        std::min<std::size_t>(corrupt_radio.size(), 32);
    std::fill_n(corrupt_radio.begin(), corrupt_bytes, '\x7f');
    const std::string corrupt_zip = corrupt_fixture.build_zip({
        {"es-419/pack.json", demo_manifest("es-419")},
        {"es-419/radio.sqlite", corrupt_radio},
    });
    write_bytes(corrupt_fixture.zip_path, corrupt_zip);
    const OfflinePackImportResult corrupt = leonidaradio::resources::import_offline_pack(
        OfflinePackImportRequest{corrupt_fixture.zip_path,
                                 corrupt_fixture.managed_root, demo_expected()});
    expect(corrupt.error == OfflinePackImportError::identity_unavailable,
           "corrupt SQLite member is rejected by identity/schema verification: " +
               corrupt.detail);
    expect(corrupt.detail.find("radio") != std::string::npos,
           "corrupt SQLite rejection names the rejected resource: " + corrupt.detail);
    expect(count_snapshots(corrupt_fixture.managed_root) == 0 &&
               list_staging(corrupt_fixture.managed_root).size() == 1 &&
               read_bytes(corrupt_sentinel / "marker.txt") == "still here",
           "corrupt SQLite leaves no snapshot and preserves unrelated staging");
    expect(read_bytes(corrupt_fixture.zip_path) == corrupt_zip,
           "corrupt SQLite rejection leaves source ZIP byte-identical");
}

void test_existing_bad_snapshots_are_preserved() {
    const PackFixture fixture = make_fixture("protect");
    const OfflinePackImportResult seed =
        leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{fixture.zip_path, fixture.managed_root,
                                     demo_expected()});
    expect(seed.error == OfflinePackImportError::none &&
               seed.snapshot_path.filename() == "es-419",
           "seed snapshot for protection test is installed");
    if (seed.error != OfflinePackImportError::none) {
        return;
    }
    const std::string source_before = read_bytes(fixture.zip_path);

    const std::filesystem::path missing_manifest_managed =
        fixture.root / "m" / "resources";
    std::filesystem::create_directories(extended_path(missing_manifest_managed));
    const std::filesystem::path missing_root =
        copy_snapshot_for_protection_test(seed, missing_manifest_managed,
                                          "missing manifest");
    const std::filesystem::path missing_language = missing_root / "es-419";
    std::error_code remove_error;
    std::filesystem::remove(extended_path(missing_language / "pack.json"),
                            remove_error);
    std::filesystem::remove(extended_path(missing_language / "music.sqlite"),
                            remove_error);
    const TreeSnapshot missing_before = capture_tree(missing_root);
    const OfflinePackImportResult missing_result =
        leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{fixture.zip_path, missing_manifest_managed,
                                     demo_expected()});
    expect(missing_result.error == OfflinePackImportError::snapshot_exists,
           "existing incomplete snapshot is refused instead of overwritten: " +
               missing_result.detail);
    expect(missing_result.detail.find("pack.json") != std::string::npos,
           "snapshot refusal identifies missing manifest instead of generic failure: " +
               missing_result.detail);
    expect(capture_tree(missing_root) == missing_before,
           "incomplete existing snapshot is preserved byte-for-byte");
    expect(count_snapshots(missing_manifest_managed) == 1 &&
               list_staging(missing_manifest_managed).empty(),
           "snapshot refusal creates no replacement and leaves no staging");

    const std::filesystem::path stray_managed =
        fixture.root / "s" / "resources";
    std::filesystem::create_directories(extended_path(stray_managed));
    const std::filesystem::path stray_root =
        copy_snapshot_for_protection_test(seed, stray_managed, "stray root entry");
    write_bytes(stray_root / "unexpected.txt", "must not be ignored");
    const TreeSnapshot stray_before = capture_tree(stray_root);
    const OfflinePackImportResult stray_result =
        leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{fixture.zip_path, stray_managed,
                                     demo_expected()});
    expect(stray_result.error == OfflinePackImportError::snapshot_exists,
           "snapshot root with unexpected entries is refused as a whole: " +
               stray_result.detail);
    expect(capture_tree(stray_root) == stray_before,
           "malformed snapshot root is preserved byte-for-byte");
    expect(list_staging(stray_managed).empty(),
           "malformed snapshot refusal leaves no staging");

    const std::filesystem::path corrupt_managed =
        fixture.root / "c" / "resources";
    std::filesystem::create_directories(extended_path(corrupt_managed));
    const std::filesystem::path corrupt_root =
        copy_snapshot_for_protection_test(seed, corrupt_managed,
                                          "corrupt SQLite snapshot");
    write_bytes(corrupt_root / "es-419" / "radio.sqlite",
                "this is not a SQLite database");
    const TreeSnapshot corrupt_before = capture_tree(corrupt_root);
    const OfflinePackImportResult corrupt_result =
        leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{fixture.zip_path, corrupt_managed,
                                     demo_expected()});
    expect(corrupt_result.error == OfflinePackImportError::snapshot_exists,
           "existing snapshot with corrupt SQLite is refused: " +
               corrupt_result.detail);
    expect(corrupt_result.detail.find("radio") != std::string::npos,
           "corrupt existing snapshot failure names the rejected resource: " +
               corrupt_result.detail);
    expect(capture_tree(corrupt_root) == corrupt_before,
           "corrupt existing snapshot is preserved byte-for-byte");
    expect(list_staging(corrupt_managed).empty(),
           "corrupt snapshot refusal creates no staging");

    expect(read_bytes(fixture.zip_path) == source_before,
           "snapshot protection checks do not modify source ZIP");
}

void test_junction_paths_are_rejected_without_touching_outside() {
    struct JunctionCase {
        std::string name;
        std::filesystem::path relative_link;
    };
    const std::array<JunctionCase, 3> cases{{
        {"languages", std::filesystem::path("languages")},
        {"staging", std::filesystem::path("languages") / ".staging"},
        {"snapshots", std::filesystem::path("languages") / "snapshots"},
    }};

    for (const JunctionCase& test_case : cases) {
        const PackFixture fixture =
            make_fixture("junction-" + test_case.name);
        if (test_case.name != "languages") {
            std::filesystem::create_directories(extended_path(
                fixture.managed_root / "languages"));
        }
        const std::filesystem::path outside = fixture.root / "outside";
        write_bytes(outside / "unknown.txt", "outside content must survive");
        const std::filesystem::path link =
            fixture.managed_root / test_case.relative_link;
        DirectoryJunctionGuard junction(link, outside);
        expect(junction.created(),
               "junction fixture is created for " + test_case.name);
        if (!junction.created()) {
            continue;
        }
        const TreeSnapshot outside_before = capture_tree(outside);

        const OfflinePackImportResult result =
            leonidaradio::resources::import_offline_pack(
                OfflinePackImportRequest{fixture.zip_path,
                                         fixture.managed_root,
                                         demo_expected()});
        expect(result.error == OfflinePackImportError::invalid_input,
               "junction in managed " + test_case.name +
                   " path is rejected before writes: " + result.detail);
        expect(capture_tree(outside) == outside_before,
               "junction in managed " + test_case.name +
                   " path leaves outside tree unchanged");
        expect(read_bytes(outside / "unknown.txt") ==
                   "outside content must survive",
               "junction refusal preserves unknown outside content for " +
                   test_case.name);
    }
}

void test_thread_concurrency_converges() {
    constexpr std::size_t kThreads = 8;
    constexpr std::size_t kPaddingBytes = 4 * 1024 * 1024;
    const PackFixture fixture =
        make_fixture("threads", "es-419", true, kPaddingBytes);
    const std::string expected_sha = sha256_file(fixture.zip_path);
    const std::string source_before = read_bytes(fixture.zip_path);

    for (int round = 0; round < 2; ++round) {
        const std::filesystem::path managed_root =
            fixture.root / ("shared-managed-" + std::to_string(round)) / "resources";
        std::filesystem::create_directories(extended_path(managed_root));
        const OfflinePackImportRequest request{
            fixture.zip_path, managed_root, demo_expected()};
        std::latch start(static_cast<std::ptrdiff_t>(kThreads));
        std::vector<OfflinePackImportResult> results(kThreads);
        std::vector<std::thread> threads;
        threads.reserve(kThreads);
        for (std::size_t index = 0; index < kThreads; ++index) {
            threads.emplace_back([&, index]() {
                start.arrive_and_wait();
                results[index] =
                    leonidaradio::resources::import_offline_pack(request);
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }

        std::size_t creators = 0;
        for (std::size_t index = 0; index < kThreads; ++index) {
            expect(results[index].error == OfflinePackImportError::none,
                   "concurrent thread import succeeds round " +
                       std::to_string(round) + " index " + std::to_string(index) +
                       ": " + results[index].detail);
            expect(!results[index].pack.active,
                   "concurrent thread result never claims activation");
            expect(results[index].archive_sha256 == expected_sha,
                   "concurrent thread returns the same archive digest");
            if (results[index].error == OfflinePackImportError::none &&
                !results[index].already_installed) {
                ++creators;
            }
        }
        expect(creators == 1,
               "exactly one concurrent thread creates the immutable snapshot");
        expect(count_snapshots(managed_root) == 1 &&
                   list_staging(managed_root).empty(),
               "thread concurrency leaves one snapshot and no staging");
    }
    expect(read_bytes(fixture.zip_path) == source_before,
           "concurrent thread imports leave source ZIP unchanged");
}

std::wstring quote_windows_argument(const std::wstring& argument) {
    if (!argument.empty() &&
        argument.find_first_of(L" \t\n\r\"") == std::wstring::npos) {
        return argument;
    }
    std::wstring quoted = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t character : argument) {
        if (character == L'\\') {
            ++backslashes;
            continue;
        }
        if (character == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
            backslashes = 0;
            continue;
        }
        quoted.append(backslashes, L'\\');
        backslashes = 0;
        quoted.push_back(character);
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

std::optional<std::filesystem::path> current_executable_path() {
    std::vector<wchar_t> buffer(32768);
    const DWORD length =
        GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        return std::nullopt;
    }
    return std::filesystem::path(std::wstring(buffer.data(), length));
}

int run_import_worker(const std::filesystem::path& zip_path,
                      const std::filesystem::path& managed_root,
                      const std::wstring& start_event_name) {
    if (!start_event_name.empty()) {
        HANDLE start_event =
            OpenEventW(SYNCHRONIZE, FALSE, start_event_name.c_str());
        if (start_event == nullptr) {
            std::cerr << "worker cannot open start event\n";
            return 20;
        }
        const DWORD wait_result = WaitForSingleObject(start_event, INFINITE);
        CloseHandle(start_event);
        if (wait_result != WAIT_OBJECT_0) {
            std::cerr << "worker start event wait failed\n";
            return 21;
        }
    }
    const OfflinePackImportResult result =
        leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{zip_path, managed_root, demo_expected()});
    if (result.error != OfflinePackImportError::none) {
        std::cerr << "worker import failed: " << result.detail << '\n';
        return 1;
    }
    if (result.pack.active || result.pack.locale != "es-419" ||
        result.snapshot_path.empty()) {
        std::cerr << "worker import returned invalid pack state\n";
        return 2;
    }
    return result.already_installed ? 10 : 0;
}

void test_process_concurrency_converges() {
    constexpr std::size_t kProcesses = 4;
    const PackFixture fixture =
        make_fixture("processes", "es-419", true, 4 * 1024 * 1024);
    const std::filesystem::path managed_root =
        fixture.root / "shared-managed" / "resources";
    std::filesystem::create_directories(extended_path(managed_root));
    const std::filesystem::path worker_cwd = fixture.root / "worker-cwd";
    std::filesystem::create_directories(extended_path(worker_cwd));
    const std::string source_before = read_bytes(fixture.zip_path);
    const auto executable = current_executable_path();
    expect(executable.has_value(), "test can locate its own executable");
    if (!executable.has_value()) {
        return;
    }

    const std::wstring event_name =
        L"Local\\LeonidaRadioImportTest-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + random_hex(8);
    HANDLE start_event = CreateEventW(nullptr, TRUE, FALSE, event_name.c_str());
    expect(start_event != nullptr, "process concurrency start event is created");
    if (start_event == nullptr) {
        return;
    }

    std::vector<HANDLE> processes;
    processes.reserve(kProcesses);
    for (std::size_t index = 0; index < kProcesses; ++index) {
        std::wstring command_line =
            quote_windows_argument(executable->wstring()) +
            L" --worker-import " +
            quote_windows_argument(fixture.zip_path.wstring()) + L" " +
            quote_windows_argument(managed_root.wstring()) + L" " +
            quote_windows_argument(event_name);
        std::vector<wchar_t> mutable_command(command_line.begin(), command_line.end());
        mutable_command.push_back(L'\0');
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        const BOOL created = CreateProcessW(
            executable->c_str(), mutable_command.data(), nullptr, nullptr, FALSE, 0,
            nullptr, worker_cwd.c_str(), &startup, &process);
        expect(created != FALSE,
               "process concurrency worker is created: " + std::to_string(index));
        if (created != FALSE) {
            CloseHandle(process.hThread);
            processes.push_back(process.hProcess);
        }
    }
    SetEvent(start_event);

    if (!processes.empty()) {
        const DWORD wait_result =
            WaitForMultipleObjects(static_cast<DWORD>(processes.size()),
                                   processes.data(), TRUE, INFINITE);
        expect(wait_result != WAIT_FAILED, "all worker processes finish");
        std::size_t process_creators = 0;
        for (std::size_t index = 0; index < processes.size(); ++index) {
            DWORD exit_code = 1;
            const BOOL got_exit = GetExitCodeProcess(processes[index], &exit_code);
            expect(got_exit != FALSE && (exit_code == 0 || exit_code == 10),
                   "concurrent process worker succeeds with creator/verifier result: "
                       "index=" + std::to_string(index) +
                       " exit=" + std::to_string(exit_code));
            if (got_exit != FALSE && exit_code == 0) {
                ++process_creators;
            }
            CloseHandle(processes[index]);
        }
        expect(process_creators == 1,
               "exactly one concurrent process creates the immutable snapshot");
    }
    CloseHandle(start_event);

    expect(processes.size() == kProcesses,
           "all concurrent worker processes started");
    expect(count_snapshots(managed_root) == 1 &&
               list_staging(managed_root).empty(),
           "process concurrency leaves one snapshot and no staging");
    expect(capture_tree(worker_cwd).empty(),
           "worker imports with unrelated CWD create no CWD artifacts");
    const OfflinePackImportResult repeated =
        leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{fixture.zip_path, managed_root,
                                     demo_expected()});
    expect(repeated.error == OfflinePackImportError::none &&
               repeated.already_installed && !repeated.pack.active,
           "in-process retry verifies the snapshot created by child processes: " +
               repeated.detail);
    expect(read_bytes(fixture.zip_path) == source_before,
           "concurrent process imports leave source ZIP unchanged");
}

void test_source_replacement_during_import_keeps_digest_and_content_stable() {
    constexpr std::size_t kPaddingBytes = 32 * 1024 * 1024;
    const PackFixture fixture =
        make_fixture("stable-source", "es-419", false, kPaddingBytes);
    const std::string manifest_a = demo_manifest("es-419");
    std::string manifest_b = manifest_a;
    const std::string old_time = "2026-12-27T00:00:00Z";
    const std::string new_time = "2099-12-31T23:59:59Z";
    const std::size_t time_position = manifest_b.find(old_time);
    expect(time_position != std::string::npos,
           "stable source fixture contains replaceable manifest timestamp");
    if (time_position == std::string::npos) {
        return;
    }
    manifest_b.replace(time_position, old_time.size(), new_time);

    const std::string zip_a = fixture.build_zip(
        {{"es-419/pack.json", manifest_a},
         {"es-419/radio.sqlite", fixture.radio_bytes}},
        false);
    const std::string zip_b = fixture.build_zip(
        {{"es-419/pack.json", manifest_b},
         {"es-419/radio.sqlite", fixture.radio_bytes}},
        false);
    expect(zip_a.size() == zip_b.size() && zip_a != zip_b,
           "stable source A/B archives have equal size and distinct content");

    write_bytes(fixture.zip_path, zip_a);
    const std::string hash_a = sha256_file(fixture.zip_path);
    write_bytes(fixture.zip_path, zip_b);
    const std::string hash_b = sha256_file(fixture.zip_path);
    write_bytes(fixture.zip_path, zip_a);
    const std::filesystem::path replacement_path =
        fixture.root / "replacement.zip";
    write_bytes(replacement_path, zip_b);
    expect(hash_a.size() == 64 && hash_b.size() == 64 &&
               hash_a != hash_b,
           "stable source A/B archives have distinct SHA-256 digests");

    std::atomic<bool> started{false};
    std::atomic<bool> import_done{false};
    OfflinePackImportResult result;
    std::thread import_thread([&]() {
        started.store(true, std::memory_order_release);
        result = leonidaradio::resources::import_offline_pack(
            OfflinePackImportRequest{fixture.zip_path,
                                     fixture.managed_root,
                                     demo_expected()});
        import_done.store(true, std::memory_order_release);
    });
    while (!started.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    Sleep(2);

    bool replaced = false;
    while (!import_done.load(std::memory_order_acquire)) {
        if (MoveFileExW(replacement_path.c_str(), fixture.zip_path.c_str(),
                        MOVEFILE_REPLACE_EXISTING) != FALSE) {
            replaced = true;
            break;
        }
        SwitchToThread();
    }
    import_thread.join();

    expect(result.error == OfflinePackImportError::none,
           "source replacement test import either completes from one stable "
           "input: " + result.detail);
    if (result.error != OfflinePackImportError::none) {
        return;
    }
    expect(result.archive_sha256 == hash_a ||
               result.archive_sha256 == hash_b,
           "returned digest belongs to one of the two source candidates");
    const std::string expected_manifest =
        result.archive_sha256 == hash_a ? manifest_a : manifest_b;
    const std::string actual_manifest =
        read_bytes(result.snapshot_path / "pack.json");
    expect(actual_manifest == expected_manifest,
           std::string("snapshot content matches returned source digest "
                       "(replacement ") +
               (replaced ? "completed" : "was blocked") + ")");
}

std::optional<std::string> env_text(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return std::nullopt;
    }
    return std::string(value);
}

void test_repeated_import_is_idempotent() {
    const PackFixture fixture = make_fixture("repeat");
    const OfflinePackImportRequest request{
        fixture.zip_path, fixture.managed_root, demo_expected()};
    const OfflinePackImportResult first = leonidaradio::resources::import_offline_pack(request);
    expect(first.error == OfflinePackImportError::none && !first.already_installed,
           "first import succeeds");
    if (first.error != OfflinePackImportError::none) {
        return;
    }
    const std::string radio_before = read_bytes(first.snapshot_path / "radio.sqlite");
    const OfflinePackImportResult again = leonidaradio::resources::import_offline_pack(request);
    expect(again.error == OfflinePackImportError::none && again.already_installed,
           "same ZIP content returns already installed snapshot: " + again.detail);
    expect(again.snapshot_path == first.snapshot_path &&
               again.archive_sha256 == first.archive_sha256 &&
               again.pack.locale == first.pack.locale,
           "repeated import returns same verified snapshot path and digest");
    expect(count_snapshots(fixture.managed_root) == 1 &&
               list_staging(fixture.managed_root).empty(),
           "repeated import adds no snapshot and leaves no staging");
    expect(read_bytes(first.snapshot_path / "radio.sqlite") == radio_before,
           "repeated import does not rewrite snapshot bytes");
}

void test_repeated_import_rejects_changed_snapshot_content() {
    const PackFixture fixture = make_fixture("tampered-repeat");
    const OfflinePackImportRequest request{
        fixture.zip_path, fixture.managed_root, demo_expected()};
    const OfflinePackImportResult first =
        leonidaradio::resources::import_offline_pack(request);
    expect(first.error == OfflinePackImportError::none &&
               !first.already_installed,
           "seed import for changed snapshot test succeeds: " + first.detail);
    if (first.error != OfflinePackImportError::none) {
        return;
    }
    const std::filesystem::path snapshot_root =
        first.snapshot_path.parent_path();
    const std::filesystem::path manifest_path =
        first.snapshot_path / "pack.json";
    std::string tampered = read_bytes(manifest_path);
    const std::string old_time = "2026-12-27T00:00:00Z";
    const std::string new_time = "2099-12-31T23:59:59Z";
    const std::size_t time_position = tampered.find(old_time);
    expect(time_position != std::string::npos,
           "seed manifest contains mutable timestamp fixture");
    if (time_position != std::string::npos) {
        tampered.replace(time_position, old_time.size(), new_time);
    }
    write_bytes(manifest_path, tampered);
    const TreeSnapshot tampered_before = capture_tree(snapshot_root);

    const OfflinePackImportResult repeated =
        leonidaradio::resources::import_offline_pack(request);
    expect(repeated.error == OfflinePackImportError::snapshot_exists,
           "existing snapshot with changed valid manifest is rejected: " +
               repeated.detail);
    expect(!repeated.already_installed,
           "changed snapshot is not reported as already installed");
    expect(repeated.detail.find("pack.json") != std::string::npos,
           "changed snapshot refusal identifies changed pack.json: " +
               repeated.detail);
    expect(capture_tree(snapshot_root) == tampered_before,
           "changed snapshot content is preserved byte-for-byte");
    expect(count_snapshots(fixture.managed_root) == 1 &&
               list_staging(fixture.managed_root).empty(),
           "changed snapshot refusal creates no replacement or staging");

    const PackFixture unknown_fixture = make_fixture("unknown-repeat");
    const OfflinePackImportRequest unknown_request{
        unknown_fixture.zip_path, unknown_fixture.managed_root,
        demo_expected()};
    const OfflinePackImportResult unknown_seed =
        leonidaradio::resources::import_offline_pack(unknown_request);
    expect(unknown_seed.error == OfflinePackImportError::none,
           "seed import for unknown snapshot content succeeds: " +
               unknown_seed.detail);
    if (unknown_seed.error != OfflinePackImportError::none) {
        return;
    }
    const std::filesystem::path unknown_root =
        unknown_seed.snapshot_path.parent_path();
    write_bytes(unknown_seed.snapshot_path / "unknown.bin",
                "must be preserved");
    const TreeSnapshot unknown_before = capture_tree(unknown_root);
    const OfflinePackImportResult unknown_repeated =
        leonidaradio::resources::import_offline_pack(unknown_request);
    expect(unknown_repeated.error == OfflinePackImportError::snapshot_exists,
           "existing snapshot with unknown content is rejected: " +
               unknown_repeated.detail);
    expect(unknown_repeated.detail.find("unknown.bin") != std::string::npos,
           "unknown snapshot refusal identifies unexpected content: " +
               unknown_repeated.detail);
    expect(capture_tree(unknown_root) == unknown_before,
           "unknown snapshot content is preserved byte-for-byte");
    expect(list_staging(unknown_fixture.managed_root).empty(),
           "unknown snapshot refusal cleans only its own staging");
}

bool read_json_file(const std::filesystem::path& path,
                    std::string& out,
                    leonidaradio::resources::JsonValue& root) {
    out = read_bytes(path);
    return leonidaradio::resources::JsonParser(out).parse(root);
}

std::map<std::string, ExpectedIdentity> expected_from_official_index(
    const std::filesystem::path& index_path,
    const std::string& locale,
    std::uint64_t& approved_cues) {
    std::map<std::string, ExpectedIdentity> expected;
    approved_cues = 0;
    std::string text;
    JsonValue root;
    if (!read_json_file(index_path, text, root) || root.kind != JsonKind::object) {
        return expected;
    }
    const auto packs_it = root.object.find("packs");
    if (packs_it == root.object.end() || packs_it->second.kind != JsonKind::array) {
        return expected;
    }
    for (const JsonValue& row : packs_it->second.array) {
        std::string row_locale;
        std::string resource_id;
        std::string audio_revision;
        if (row.kind != JsonKind::object ||
            !parse_string_field(row, "locale", row_locale) ||
            row_locale != locale ||
            !parse_string_field(row, "resource_id", resource_id) ||
            !parse_string_field(row, "audio_revision", audio_revision) ||
            row.object.find("coverage") == row.object.end()) {
            continue;
        }
        std::int64_t approved = 0;
        if (!parse_integer_field(row.object.at("coverage"), "approved", approved)) {
            continue;
        }
        expected.emplace(resource_id, ExpectedIdentity{resource_id, audio_revision});
        approved_cues += static_cast<std::uint64_t>(approved);
    }
    return expected;
}

void test_real_upstream_v142_zip_read_only() {
    const auto zip_argument = env_text("LEONIDARADIO_IMPORT_REAL_ZIP");
    const auto index_argument = env_text("LEONIDARADIO_IMPORT_REAL_INDEX");
    const auto expected_sha = env_text("LEONIDARADIO_IMPORT_REAL_SHA256");
    const bool any_real_argument =
        zip_argument.has_value() || index_argument.has_value() ||
        expected_sha.has_value();
    const bool all_real_arguments =
        zip_argument.has_value() && index_argument.has_value() &&
        expected_sha.has_value();
    if (!any_real_argument) {
        return;
    }
    expect(all_real_arguments,
           "real official v1.4.2 test requires all three environment variables");
    if (!all_real_arguments) {
        return;
    }
    const std::filesystem::path zip_path = std::filesystem::path(*zip_argument);
    const std::filesystem::path index_path = std::filesystem::path(*index_argument);
    const std::filesystem::path managed_root =
        run_root() / L"r142" / "resources";
    std::filesystem::create_directories(extended_path(managed_root));

    constexpr std::string_view kExpectedIndexSha256 =
        "408958f4f9f8945d91608278428fa3662b774b8689a1c6d1f72a28374acb0bfb";
    constexpr std::uintmax_t kExpectedIndexSize = 21651;
    const std::uintmax_t index_size =
        std::filesystem::file_size(extended_path(index_path));
    const std::string index_sha_before = sha256_file(index_path);
    expect(index_size == kExpectedIndexSize,
           "fixed independent index size is unchanged");
    expect(index_sha_before == kExpectedIndexSha256,
           "fixed independent index SHA256 is unchanged");

    std::uint64_t approved_cues = 0;
    const auto expected = expected_from_official_index(index_path, "zh-Hans", approved_cues);
    expect(expected.size() == 4, "independent ExpectedIdentity comes from official index.json");
    expect(approved_cues == 1266723,
           "fixed index reports the expected approved cue total");
    if (expected.size() != 4) {
        return;
    }
    const std::uintmax_t zip_size =
        std::filesystem::file_size(extended_path(zip_path));
    expect(zip_size == 133460581, "real official ZIP size matches fixed release index");
    expect(expected_sha->size() == 64, "real official expected SHA256 has exact length 64");
    const std::string zip_sha_before = sha256_file(zip_path);
    expect(zip_sha_before == *expected_sha,
           "real official ZIP hash before import matches fixed release index");

    const OfflinePackImportRequest request{zip_path, managed_root, expected};
    const OfflinePackImportResult result = leonidaradio::resources::import_offline_pack(
        request);
    expect(result.error == OfflinePackImportError::none,
           "real official v1.4.2 ZIP imports: " + result.detail);
    if (result.error != OfflinePackImportError::none) {
        return;
    }
    expect(result.archive_sha256 == *expected_sha &&
               result.snapshot_path.parent_path().filename() == *expected_sha,
           "stable snapshot ID equals fixed official ZIP SHA256: actual=" +
               result.archive_sha256 + " expected=" + *expected_sha);
    expect(!result.already_installed && !result.pack.active &&
               result.pack.path == result.snapshot_path,
           "real first import creates a verified snapshot without claiming activation");
    expect(result.pack.locale == "zh-Hans" &&
               result.pack.subtitle_revision == "1.4.2" &&
               result.pack.resources.size() == 4 &&
               result.pack.rejected_resources.empty(),
           "real official manifest, resources and versions verify");
    expect(result.pack.total_cues == approved_cues &&
               result.pack.translated_cues == approved_cues &&
               result.pack.untranslated_cues == 0,
           "real official coverage totals match index approved counts");
    expect(list_staging(managed_root).empty(),
           "real import leaves no staging directory");
    expect(std::filesystem::file_size(extended_path(zip_path)) == zip_size,
           "real official ZIP source is unchanged");
    expect(sha256_file(zip_path) == *expected_sha,
           "real official ZIP SHA256 is unchanged after import");

    LanguagePackCatalog catalog;
    expect(list_language_pack_directory(result.snapshot_path, expected, catalog) ==
               LanguagePackStatus::listed &&
               catalog.packs.size() == 1 && catalog.packs.front().active &&
               catalog.packs.front().resources.size() == 4 &&
               catalog.packs.front().rejected_resources.empty(),
           "real imported snapshot passes catalogue with all four resources");

    const OfflinePackImportResult repeated =
        leonidaradio::resources::import_offline_pack(request);
    expect(repeated.error == OfflinePackImportError::none &&
               repeated.already_installed && !repeated.pack.active &&
               repeated.pack.path == repeated.snapshot_path,
           "real repeated import verifies existing snapshot without activation: " +
               repeated.detail);
    expect(repeated.snapshot_path == result.snapshot_path &&
               repeated.archive_sha256 == result.archive_sha256 &&
               count_snapshots(managed_root) == 1 &&
               list_staging(managed_root).empty(),
           "real repeated import is idempotent and leaves one verified snapshot");
    expect(sha256_file(zip_path) == *expected_sha,
           "real official ZIP SHA256 is unchanged after repeated import");

    struct RealQuerySample {
        std::string resource_id;
        std::string audio_id;
        std::string cue_id;
        double midpoint_seconds = 0.0;
    };
    const std::array<RealQuerySample, 4> samples{{
        {"music", "019de834", "music_019de834_c0001", 16.069},
        {"npc", "audio_306966000_008ad557",
         "npc_audio_306966000_008ad557_c000001", 1.44},
        {"police_unified", "audio_100417000_0000963b",
         "police_unified_audio_100417000_0000963b_c000001", 1.52},
        {"radio", "audio_1141c7000_00000000_007e6f88",
         "radio_audio_1141c7000_00000000_007e6f88_c0001", 3.4},
    }};
    for (const RealQuerySample& sample : samples) {
        std::optional<SubtitlePack> subtitle;
        const ResourceError open_error = SubtitlePack::open(
            result.snapshot_path / (sample.resource_id + ".sqlite"),
            expected.at(sample.resource_id), subtitle);
        expect(open_error == ResourceError::none && subtitle.has_value() &&
                   subtitle->has_native_identity(),
               "SubtitlePack opens real official " + sample.resource_id +
                   " database with independent index identity");
        if (!subtitle.has_value()) {
            continue;
        }
        QueryResult by_id;
        const ResourceError by_id_error = subtitle->query_by_cue_id(
            sample.audio_id, sample.cue_id, by_id);
        expect(by_id_error == ResourceError::none && by_id.ok() &&
                   by_id.cue->cue_id == sample.cue_id &&
                   by_id.cue->audio_id == sample.audio_id &&
                   by_id.cue->source_rev.has_value() &&
                   *by_id.cue->source_rev == 1 &&
                   !by_id.cue->translated_text.empty(),
               "actual cue-id query reads real official translated cue for " +
                   sample.resource_id);
        QueryResult by_time;
        const ResourceError by_time_error = subtitle->query_at_time(
            sample.audio_id, sample.midpoint_seconds, by_time);
        expect(by_time_error == ResourceError::none && by_time.ok() &&
                   by_time.cue->cue_id == sample.cue_id &&
                   by_id.ok() &&
                   by_time.cue->translated_text == by_id.cue->translated_text &&
                   !by_time.cue->translated_text.empty(),
               "actual time query returns the same official cue for " +
                   sample.resource_id);
    }
    expect(std::filesystem::file_size(extended_path(zip_path)) == zip_size &&
               sha256_file(zip_path) == *expected_sha,
           "real official ZIP remains read-only through all queries");
    expect(std::filesystem::file_size(extended_path(index_path)) ==
                   kExpectedIndexSize &&
               sha256_file(index_path) == index_sha_before,
           "fixed official index remains read-only through import and queries");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 4 && std::wcscmp(argv[1], L"--worker-import") == 0) {
        const std::wstring event_name = argc >= 5 ? argv[4] : L"";
        return run_import_worker(argv[2], argv[3], event_name);
    }
    g_run_root = make_unique_run_root();
    if (g_run_root.empty()) {
        std::cerr << "FAIL: cannot create isolated per-run test output root\n";
        return 2;
    }
    test_windows_path_io_forms();
    test_import_real_official_shape_and_query();
    test_first_import_returns_final_queryable_resource_paths();
    test_import_into_long_path_managed_root();
    test_repeated_import_is_idempotent();
    test_repeated_import_rejects_changed_snapshot_content();
    test_partial_import_and_query();
    test_chinese_paths_and_no_cwd_dependency();
    test_failure_cleanup_preserves_other_staging();
    test_manifest_only_pack_is_rejected_before_install();
    test_corrupt_archives_and_databases_fail_without_install();
    test_existing_bad_snapshots_are_preserved();
    test_junction_paths_are_rejected_without_touching_outside();
    test_thread_concurrency_converges();
    test_process_concurrency_converges();
    test_source_replacement_during_import_keeps_digest_and_content_stable();
    test_real_upstream_v142_zip_read_only();
    if (failures == 0) {
        if (!remove_owned_run_root()) {
            std::cerr << "FAIL: isolated test output cleanup failed\n";
            return 1;
        }
        std::cout << "all offline pack import tests passed\n";
        return 0;
    }
    std::cerr << failures << " offline pack import test failure(s)\n";
    std::cerr << "preserved isolated test output: " << g_run_root.string() << '\n';
    return 1;
}
