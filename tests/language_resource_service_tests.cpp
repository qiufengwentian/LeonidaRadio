#include "language_resource_service.hpp"

#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/resources/language_pack_catalog.hpp"
#include "leonidaradio/resources/offline_archive.hpp"
#include "leonidaradio/resources/offline_pack_import.hpp"
#include "leonidaradio/resources/subtitle_pack.hpp"
#include "leonidaradio/settings/resource_service_port.hpp"
#include "leonidaradio/settings/settings.hpp"

#include <miniz.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::resources::LanguagePackManager;
using leonidaradio::resources::ManagerError;
using leonidaradio::resources::ManagerSnapshot;
using leonidaradio::runtime::LanguageResourceService;
using leonidaradio::runtime::LanguageResourceServiceOptions;
using leonidaradio::settings::ResourcePackSnapshot;
using leonidaradio::settings::ResourceDownloadStage;
using leonidaradio::settings::ResourceObserverLease;
using leonidaradio::settings::ResourceRequest;
using leonidaradio::settings::ResourceRequestKind;
using leonidaradio::settings::ResourceServiceAvailability;
using leonidaradio::settings::ResourceServicePort;
using leonidaradio::settings::ResourceSnapshot;
using leonidaradio::settings::SettingsController;
using leonidaradio::settings::SettingsOptions;
using leonidaradio::settings::SettingsState;

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

#define CHECK(expression) expect((expression), #expression)

std::filesystem::path source_root() {
#ifdef LEONIDARADIO_RUNTIME_SERVICE_SOURCE_DIR
    return std::filesystem::path(LEONIDARADIO_RUNTIME_SERVICE_SOURCE_DIR);
#else
    return std::filesystem::path{};
#endif
}

std::filesystem::path repo_root() {
#ifdef LEONIDARADIO_RUNTIME_SERVICE_REPO_ROOT
    const std::filesystem::path root(LEONIDARADIO_RUNTIME_SERVICE_REPO_ROOT);
    expect(root.is_absolute(), "LEONIDARADIO_RUNTIME_SERVICE_REPO_ROOT must be absolute");
    return root;
#else
    expect(false, "LEONIDARADIO_RUNTIME_SERVICE_REPO_ROOT is required");
    return {};
#endif
}

std::filesystem::path worktree_root() {
#ifdef LEONIDARADIO_RUNTIME_SERVICE_WORKTREE_ROOT
    const std::filesystem::path root(LEONIDARADIO_RUNTIME_SERVICE_WORKTREE_ROOT);
    expect(root.is_absolute(), "LEONIDARADIO_RUNTIME_SERVICE_WORKTREE_ROOT must be absolute");
    return root;
#else
    expect(false, "LEONIDARADIO_RUNTIME_SERVICE_WORKTREE_ROOT is required");
    return {};
#endif
}

std::filesystem::path output_root() {
#ifdef LEONIDARADIO_RUNTIME_SERVICE_OUTPUT_DIR
    const std::filesystem::path path(LEONIDARADIO_RUNTIME_SERVICE_OUTPUT_DIR);
    expect(path.is_absolute(), "LEONIDARADIO_RUNTIME_SERVICE_OUTPUT_DIR must be absolute");
    return path;
#else
    expect(false, "LEONIDARADIO_RUNTIME_SERVICE_OUTPUT_DIR is required");
    return {};
#endif
}

std::filesystem::path fixture_dll_path() {
#ifdef LEONIDARADIO_RUNTIME_SERVICE_FIXTURE_DLL
    const std::filesystem::path path(LEONIDARADIO_RUNTIME_SERVICE_FIXTURE_DLL);
    expect(path.is_absolute(), "LEONIDARADIO_RUNTIME_SERVICE_FIXTURE_DLL must be absolute");
    return path;
#else
    expect(false, "LEONIDARADIO_RUNTIME_SERVICE_FIXTURE_DLL is required");
    return {};
#endif
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input),
                       std::istreambuf_iterator<char>());
}

std::string sha256_file_hex(const std::filesystem::path& path) {
    HANDLE file = CreateFileW(path.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0;
    if (ok) {
        ok = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    }
    std::vector<unsigned char> buffer(65536);
    DWORD read_bytes = 0;
    while (ok && ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()),
                          &read_bytes, nullptr) != 0 &&
           read_bytes > 0) {
        ok = BCryptHashData(hash, buffer.data(), read_bytes, 0) == 0;
    }
    unsigned char digest[32]{};
    if (ok) {
        ok = BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    }
    if (hash != nullptr) {
        BCryptDestroyHash(hash);
    }
    if (algorithm != nullptr) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    CloseHandle(file);
    if (!ok) {
        return {};
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(sizeof(digest) * 2);
    for (const unsigned char byte : digest) {
        hex.push_back(kHex[byte >> 4]);
        hex.push_back(kHex[byte & 0x0f]);
    }
    return hex;
}

std::string sha256_string_hex(const std::string& bytes) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(
                  &algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0;
    if (ok) {
        ok = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    }
    if (ok) {
        ok = BCryptHashData(
                 hash,
                 reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                 static_cast<ULONG>(bytes.size()), 0) == 0;
    }
    unsigned char digest[32]{};
    if (ok) {
        ok = BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    }
    if (hash != nullptr) {
        BCryptDestroyHash(hash);
    }
    if (algorithm != nullptr) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    if (!ok) {
        return {};
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(sizeof(digest) * 2);
    for (const unsigned char byte : digest) {
        hex.push_back(kHex[byte >> 4]);
        hex.push_back(kHex[byte & 0x0f]);
    }
    return hex;
}

std::wstring pack_download_target_lock_name(
    const std::filesystem::path& target) {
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
    std::wstring key = normalized.native();
    const int lowered_size = LCMapStringEx(
        LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, key.data(),
        static_cast<int>(key.size()), nullptr, 0, nullptr, nullptr, 0);
    if (lowered_size > 0) {
        std::wstring lowered(static_cast<std::size_t>(lowered_size), L'\0');
        if (LCMapStringEx(
                LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, key.data(),
                static_cast<int>(key.size()), lowered.data(), lowered_size,
                nullptr, nullptr, 0) > 0) {
            key = std::move(lowered);
        }
    }
    const std::string key_bytes(
        reinterpret_cast<const char*>(key.data()),
        key.size() * sizeof(wchar_t));
    const std::string digest = sha256_string_hex(key_bytes);
    std::wstring name = L"Local\\LeonidaRadio.PackDownload.";
    name.reserve(name.size() + digest.size());
    for (const char character : digest) {
        name.push_back(static_cast<wchar_t>(character));
    }
    return name;
}

class ScopedNamedMutex {
public:
    explicit ScopedNamedMutex(const std::wstring& name) {
        handle_ = CreateMutexW(nullptr, FALSE, name.c_str());
        if (handle_ == nullptr) {
            return;
        }
        const DWORD wait = WaitForSingleObject(handle_, INFINITE);
        owned_ = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
    }

    ScopedNamedMutex(const ScopedNamedMutex&) = delete;
    ScopedNamedMutex& operator=(const ScopedNamedMutex&) = delete;

    ~ScopedNamedMutex() {
        release();
        if (handle_ != nullptr) {
            CloseHandle(handle_);
        }
    }

    void release() noexcept {
        if (owned_ && handle_ != nullptr) {
            ReleaseMutex(handle_);
            owned_ = false;
        }
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return owned_;
    }

private:
    HANDLE handle_ = nullptr;
    bool owned_ = false;
};

void write_file(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    expect(static_cast<bool>(output), "fixture is written: " + path.string());
}

bool official_v142_opt_in_enabled() {
    const char* value =
        std::getenv("LEONIDARADIO_RUNTIME_SERVICE_OFFICIAL_V142");
    return value != nullptr && std::string(value) == "1";
}

bool copy_fixture_file(const std::filesystem::path& from,
                       const std::filesystem::path& to) {
    std::error_code error;
    std::filesystem::copy_file(
        from, to, std::filesystem::copy_options::overwrite_existing, error);
    expect(!error, "fixture file is restored: " + to.string());
    return !error;
}

void pump_messages(std::uint32_t milliseconds = 0) {
    const ULONGLONG start = GetTickCount64();
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (milliseconds == 0) {
            break;
        }
        Sleep(2);
    } while (GetTickCount64() - start < milliseconds);
}

template <typename Predicate>
bool wait_until(std::uint32_t timeout_ms, Predicate&& predicate) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        pump_messages();
        if (predicate()) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            return false;
        }
        Sleep(4);
    }
}

std::filesystem::path fixture_directory(const std::string& name) {
    const std::filesystem::path directory = output_root() / name;
    std::filesystem::remove_all(directory);
    const std::filesystem::path fixtures =
        worktree_root() / "native" / "resources" / "tests" / "fixtures";
    std::filesystem::create_directories(directory);
    std::filesystem::copy_file(
        fixtures / "official_demo_native_identity.sqlite",
        directory / "radio.sqlite",
        std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(
        fixtures / "official_demo_music_identity.sqlite",
        directory / "music.sqlite",
        std::filesystem::copy_options::overwrite_existing);
    write_file(
        directory / "pack.json",
        "{\"schema_version\":1,\"locale\":\"es-419\",\"native_name\":\"Espa" "\xC3\xB1" "ol\","
        "\"pack_tier\":\"approved\",\"subtitle_revision\":\"1.4.2\","
        "\"updated_at\":\"2026-12-27T00:00:00Z\"}\n");
    return directory;
}

std::map<std::string, ExpectedIdentity> fixture_expected() {
    return {
        {"radio", ExpectedIdentity{"radio", "demo-audio-rev-v1"}},
        {"music", ExpectedIdentity{"music", "demo-audio-rev-v1"}},
    };
}

// 资源快照里当前被选中的语言包；没有选中项时返回空指针。
const ResourcePackSnapshot* selected_pack(const ResourceSnapshot& view) {
    for (const auto& pack : view.packs) {
        if (pack.selected) {
            return &pack;
        }
    }
    return nullptr;
}

std::filesystem::path v142_external_directory() {
    return repo_root() / ".tmp" / "upstream-v1.4.2-bundle-check" / "allowed" / "zh-Hans";
}

std::map<std::string, ExpectedIdentity> v142_expected() {
    return {
        {"music", ExpectedIdentity{"music", "9b01fa1d9e953562a1a4ae23781e4aef63c2fef4512b3164ccfd41fd130b7821"}},
        {"npc", ExpectedIdentity{"npc", "b3b6ed3954e3468a8e6184146488c3f056aecf55449cd9a16cf178ec9823e6f8"}},
        {"police_unified", ExpectedIdentity{"police_unified", "c9c53ff4116304484ac0b9423e689e4d6f33e620f801a46ae5db6e66f5bf2d25"}},
        {"radio", ExpectedIdentity{"radio", "e7501f3622d07935732d6fb06067d975eab410ca4851ff2672329b38d91024e7"}},
    };
}

std::size_t find_json_string_field(
    const std::string& text,
    std::size_t start,
    const std::string& key,
    std::string& out) {
    const std::size_t key_pos = text.find("\"" + key + "\"", start);
    if (key_pos == std::string::npos) {
        return std::string::npos;
    }
    const std::size_t colon = text.find(0x3a, key_pos + key.size() + 2);
    if (colon == std::string::npos) {
        return std::string::npos;
    }
    const std::size_t quote = text.find(0x22, colon);
    if (quote == std::string::npos || quote - colon > 8) {
        return std::string::npos;
    }
    const std::size_t end = text.find(0x22, quote + 1);
    if (end == std::string::npos) {
        return std::string::npos;
    }
    out = text.substr(quote + 1, end - quote - 1);
    return end + 1;
}

std::map<std::string, ExpectedIdentity> expected_from_official_index() {
    const std::filesystem::path index_path =
        repo_root() / ".tmp" / "upstream-v1.4.2-check" / "index.json";
    std::ifstream input(index_path, std::ios::binary);
    std::ostringstream buffer; buffer << input.rdbuf();
    const std::string text = buffer.str();
    expect(!text.empty(), "official v1.4.2 index.json is readable");
    std::map<std::string, ExpectedIdentity> expected;
    std::size_t cursor = 0;
    while ((cursor = text.find("\"resource_id\"", cursor)) != std::string::npos) {
        std::string resource_id;
        std::string audio_revision;
        const std::size_t after_id = find_json_string_field(text, cursor, "resource_id", resource_id);
        if (after_id == std::string::npos) {
            break;
        }
        if (find_json_string_field(text, after_id, "audio_revision", audio_revision) !=
                std::string::npos &&
            !resource_id.empty() && !audio_revision.empty()) {
            expected.emplace(resource_id, ExpectedIdentity{resource_id, audio_revision});
        }
        cursor = after_id;
    }
    expect(expected.size() == 4, "official index provides four independent identities");
    return expected;
}
std::wstring relative_to(const std::filesystem::path& root, const std::filesystem::path& path) {
    const std::wstring base = root.wstring();
    std::wstring full = path.wstring();
    for (wchar_t& ch : full) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    if (full.size() <= base.size() || full.compare(0, base.size(), base) != 0) {
        return full;
    }
    return full.substr(base.size() + 1);
}

std::filesystem::path make_zip_from_directory(
    const std::filesystem::path& pack_root,
    const std::filesystem::path& zip_path) {
    std::filesystem::create_directories(zip_path.parent_path());
    std::filesystem::remove(zip_path);
    HANDLE file = CreateFileW(zip_path.wstring().c_str(), GENERIC_WRITE | GENERIC_READ,
                              FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    expect(file != INVALID_HANDLE_VALUE, "fixture ZIP file created");
    const auto write_callback = [](void* opaque, mz_uint64 offset, const void* buffer,
                                   size_t length) -> size_t {
        HANDLE handle = *static_cast<HANDLE*>(opaque);
        LARGE_INTEGER position{};
        position.QuadPart = static_cast<LONGLONG>(offset);
        if (SetFilePointerEx(handle, position, nullptr, FILE_BEGIN) == 0) {
            return 0;
        }
        DWORD written = 0;
        if (WriteFile(handle, buffer, static_cast<DWORD>(length), &written, nullptr) == 0) {
            return 0;
        }
        return written;
    };
    mz_zip_archive archive{};
    archive.m_pWrite = write_callback;
    archive.m_pIO_opaque = &file;
    if (file == INVALID_HANDLE_VALUE || !mz_zip_writer_init_v2(&archive, 0, 0)) {
        CloseHandle(file);
        return {};
    }
    for (const auto& entry : std::filesystem::directory_iterator(pack_root)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string member_name =
            (std::filesystem::path("es-419") / entry.path().filename()).generic_string();
        std::ifstream input(entry.path(), std::ios::binary);
        std::ostringstream buffer; buffer << input.rdbuf();
        const std::string bytes = buffer.str();
        const int ok = mz_zip_writer_add_mem(&archive, member_name.c_str(),
                                             bytes.data(), bytes.size(),
                                             static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION));
        expect(ok != 0, "fixture ZIP member added: " + member_name);
    }
    mz_zip_writer_finalize_archive(&archive);
    mz_zip_writer_end(&archive);
    CloseHandle(file);
    return zip_path;
}

std::filesystem::path companion_directory(const std::string& name) {
    return output_root() / name / "LeonidaRadio";
}

const ResourcePackSnapshot* find_pack(const ResourceSnapshot& snapshot,
                                      const std::filesystem::path& path) {
    const std::wstring expected = relative_to(output_root(), path);
    for (const auto& pack : snapshot.packs) {
        if (relative_to(output_root(), std::filesystem::path(pack.path)) == expected) {
            return &pack;
        }
    }
    return nullptr;
}

void test_first_slice_create_port_and_snapshot() {
    LanguageResourceServiceOptions options;
    options.companion_directory = companion_directory("first-slice");
    options.expected_by_resource = fixture_expected();
    LanguageResourceService service(options);
    ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
    CHECK(static_cast<bool>(port.submit));
    CHECK(static_cast<bool>(port.snapshot));
    const ResourceSnapshot initial = port.snapshot();
    CHECK(initial.availability == ResourceServiceAvailability::ready);
    CHECK(initial.packs.empty());
    CHECK(!initial.selected_locale.has_value());
    CHECK(port.module_pin.handle != nullptr);
}

void test_relative_and_empty_companion_directory_rejected_without_cwd_writes() {
    const std::filesystem::path cwd = std::filesystem::current_path();
    const std::filesystem::path relative_name =
        L"i13-relative-companion-must-not-exist";
    const std::filesystem::path cwd_relative = cwd / relative_name;
    const std::filesystem::path state_in_cwd = cwd / "language_pack_state.json";
    const bool state_existed_before = std::filesystem::exists(state_in_cwd);
    CHECK(!std::filesystem::exists(cwd_relative));

    auto exercise = [&](const std::filesystem::path& companion) {
        LanguageResourceServiceOptions options;
        options.companion_directory = companion;
        options.expected_by_resource = fixture_expected();
        LanguageResourceService service(options);
        const ResourceSnapshot initial = service.snapshot();
        CHECK(initial.availability == ResourceServiceAvailability::failed);
        CHECK(initial.packs.empty());
        CHECK(initial.status_message.find(L"companion_directory") != std::wstring::npos);
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        port.submit({ResourceRequestKind::refresh, L"", ""});
        const ResourceSnapshot after = port.snapshot();
        CHECK(after.availability == ResourceServiceAvailability::failed);
        CHECK(after.packs.empty());
        CHECK(after.task.failed_count == 1);
        leonidaradio::resources::QueryResult query;
        CHECK(service.query_selected_at_time("radio", "fictional_demo_radio_01", 1.0, query) ==
              ManagerError::invalid_state);
        CHECK(!query.ok());
    };

    exercise(relative_name);
    exercise({});
    exercise(std::filesystem::path(L"C:relative-companion-must-not-exist"));
    exercise(std::filesystem::path(L"\\relative-root-companion-must-not-exist"));

    CHECK(!std::filesystem::exists(cwd_relative));
    CHECK(std::filesystem::exists(state_in_cwd) == state_existed_before);
}

void test_directory_association_selection_unlink_and_persistence() {
    const std::filesystem::path companion = companion_directory("directory-lifecycle");
    const std::filesystem::path asi_parent = companion.parent_path();
    const std::filesystem::path external = fixture_directory("directory-external");
    const std::string radio_hash_before = read_file(external / "radio.sqlite");
    const std::string manifest_hash_before = read_file(external / "pack.json");

    {
        LanguageResourceServiceOptions options;
        options.companion_directory = companion;
        options.expected_by_resource = fixture_expected();
        LanguageResourceService service(options);
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(port.snapshot().availability == ResourceServiceAvailability::ready);

        port.submit({ResourceRequestKind::select_directory,
                     external.wstring(), "es-419"});
        const ResourceSnapshot associated = port.snapshot();
        CHECK(associated.availability == ResourceServiceAvailability::ready);
        CHECK(associated.packs.size() == 1);
        const ResourcePackSnapshot* pack = find_pack(associated, external);
        const std::wstring external_snapshot_path =
            pack != nullptr ? pack->path : std::wstring{};
        CHECK(pack != nullptr);
        if (pack != nullptr) {
            CHECK(pack->locale == "es-419");
            CHECK(pack->version == "1.4.2");
            CHECK(pack->size_bytes > 0);
            CHECK(pack->external_readonly);
            CHECK(pack->selected);
            CHECK(pack->coverage.find(L"cues ") == 0);
        }
        CHECK(associated.selected_locale.has_value() && *associated.selected_locale == "es-419");
        CHECK(associated.task.accepted_count == 1);
        CHECK(associated.task.completed_count == 1);
        CHECK(associated.task.failed_count == 0);
        leonidaradio::resources::QueryResult service_by_cue;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
                  service_by_cue) == ManagerError::none);
        CHECK(service_by_cue.ok() &&
              service_by_cue.cue->translated_text ==
                  "Estás escuchando el turno nocturno.");
        leonidaradio::resources::QueryResult service_at_time;
        CHECK(service.query_selected_at_time(
                  "radio", "fictional_demo_radio_01", 1.0, service_at_time) ==
              ManagerError::none);
        CHECK(service_at_time.ok() &&
              service_at_time.cue->cue_id == "demo_radio_01_c001");

        const std::filesystem::path second_pack = fixture_directory("directory-explicit");
        port.submit({ResourceRequestKind::select_directory,
                     second_pack.wstring(), "es-419"});
        const ResourceSnapshot second_snapshot = port.snapshot();
        CHECK(second_snapshot.packs.size() == 2);
        const ResourcePackSnapshot* initially_selected = find_pack(second_snapshot, second_pack);
        CHECK(initially_selected != nullptr && initially_selected->selected &&
              initially_selected->selectable);
        const std::string state_before = read_file(companion / "language_pack_state.json");
        const std::string selected_locale_before =
            *port.snapshot().selected_locale;

        leonidaradio::resources::QueryResult locale_time;
        CHECK(service.query_at_time_by_locale(
                  "es-419", "radio", "fictional_demo_radio_01", 1.0,
                  locale_time) == ManagerError::none);
        CHECK(locale_time.ok() &&
              locale_time.cue->translated_text ==
                  "Estás escuchando el turno nocturno.");
        leonidaradio::resources::QueryResult locale_cue;
        CHECK(service.query_by_cue_id_by_locale(
                  "es-419", "radio", "fictional_demo_radio_01",
                  "demo_radio_01_c001", locale_cue) == ManagerError::none);
        CHECK(locale_cue.ok() &&
              locale_cue.cue->cue_id == "demo_radio_01_c001");
        leonidaradio::resources::QueryResult path_time;
        CHECK(service.query_at_time_by_path(
                  second_pack, "radio", "fictional_demo_radio_01", 1.0,
                  path_time) == ManagerError::none);
        CHECK(path_time.ok() &&
              path_time.cue->translated_text == locale_time.cue->translated_text);
        leonidaradio::resources::QueryResult path_cue;
        CHECK(service.query_by_cue_id_by_path(
                  second_pack, "radio", "fictional_demo_radio_01",
                  "demo_radio_01_c001", path_cue) == ManagerError::none);
        CHECK(path_cue.ok() &&
              path_cue.cue->cue_id == locale_cue.cue->cue_id);
        leonidaradio::resources::QueryResult missing_locale;
        CHECK(service.query_at_time_by_locale(
                  "zh-Hans", "radio", "fictional_demo_radio_01", 1.0,
                  missing_locale) == ManagerError::pack_not_found &&
              !missing_locale.cue.has_value());
        leonidaradio::resources::QueryResult missing_path;
        CHECK(service.query_by_cue_id_by_path(
                  output_root() / "never-associated", "radio",
                  "fictional_demo_radio_01", "demo_radio_01_c001",
                  missing_path) == ManagerError::pack_not_found &&
              !missing_path.cue.has_value());
        CHECK(read_file(companion / "language_pack_state.json") == state_before);
        CHECK(port.snapshot().selected_locale.has_value() &&
              *port.snapshot().selected_locale == selected_locale_before);
        CHECK(read_file(second_pack / "radio.sqlite") == radio_hash_before);

        port.submit({ResourceRequestKind::select_directory, 
                     external.wstring(), "es-419"});
        const ResourceSnapshot selected_a = port.snapshot();
        const ResourcePackSnapshot* selected_a_pack = find_pack(selected_a, external);
        CHECK(selected_a_pack != nullptr && selected_a_pack->selected &&
              selected_a_pack->selectable);
        CHECK(selected_a_pack != nullptr &&
              selected_a_pack->path == external_snapshot_path);
        const ResourcePackSnapshot* selectable_b = find_pack(selected_a, second_pack);
        CHECK(selectable_b != nullptr && !selectable_b->selected &&
              selectable_b->selectable);
        const std::string state_before_disappearance =
            read_file(companion / "language_pack_state.json");

        std::error_code remove_error;
        std::filesystem::remove(external / "radio.sqlite", remove_error);
        expect(!remove_error, "selected external resource disappears");
        port.submit({ResourceRequestKind::refresh, L"", ""});
        const ResourceSnapshot partial = port.snapshot();
        const ResourcePackSnapshot* partial_pack = find_pack(partial, external);
        CHECK(partial_pack != nullptr && partial_pack->selected &&
              partial_pack->selectable && partial_pack->external_readonly);
        CHECK(partial_pack != nullptr &&
              partial_pack->path == external_snapshot_path);
        CHECK(partial.selected_locale.has_value() &&
              *partial.selected_locale == selected_locale_before);
        CHECK(read_file(companion / "language_pack_state.json") ==
              state_before_disappearance);
        const ResourcePackSnapshot* partial_selectable_b =
            find_pack(partial, second_pack);
        CHECK(partial_selectable_b != nullptr &&
              !partial_selectable_b->selected &&
              partial_selectable_b->selectable);
        leonidaradio::resources::QueryResult partial_missing_radio;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "fictional_demo_radio_01",
                  "demo_radio_01_c001", partial_missing_radio) ==
              ManagerError::pack_incomplete &&
              !partial_missing_radio.ok());

        write_file(external / "pack.json", "not-json");
        port.submit({ResourceRequestKind::refresh, L"", ""});
        const ResourceSnapshot missing = port.snapshot();
        const ResourcePackSnapshot* preserved = find_pack(missing, external);
        CHECK(preserved != nullptr && preserved->selected &&
              preserved->external_readonly && !preserved->selectable);
        CHECK(preserved != nullptr &&
              preserved->path == external_snapshot_path);
        CHECK(missing.selected_locale.has_value() &&
              *missing.selected_locale == selected_locale_before);
        CHECK(read_file(companion / "language_pack_state.json") ==
              state_before_disappearance);
        const ResourcePackSnapshot* still_selectable = find_pack(missing, second_pack);
        CHECK(still_selectable != nullptr && !still_selectable->selected &&
              still_selectable->selectable);
        CHECK(missing.task.failed_count == 0);
        leonidaradio::resources::QueryResult disappeared;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
                  disappeared) == ManagerError::pack_not_found &&
              !disappeared.cue.has_value());
        copy_fixture_file(
            worktree_root() / "native" / "resources" / "tests" / "fixtures" /
                "official_demo_native_identity.sqlite",
            external / "radio.sqlite");
        copy_fixture_file(second_pack / "pack.json",
                          external / "pack.json");
        port.submit({ResourceRequestKind::unlink_external,
                     second_pack.wstring(), "es-419"});
        CHECK(port.snapshot().packs.size() == 1);
        CHECK(port.snapshot().task.failed_count == 0);
        port.submit({ResourceRequestKind::select_directory,
                     external.wstring(), "es-419"});
        CHECK(port.snapshot().packs.size() == 1);
        CHECK(port.snapshot().task.failed_count == 0);
        leonidaradio::resources::QueryResult repeated_directory_query;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
                  repeated_directory_query) == ManagerError::none);
        CHECK(repeated_directory_query.ok() &&
              repeated_directory_query.cue->translated_text ==
                  "Estás escuchando el turno nocturno.");

        const auto manager = LanguagePackManager(companion, fixture_expected());
        CHECK(manager.snapshot().selected_path.has_value() &&
              *manager.snapshot().selected_path == external);
    }

    {
        LanguageResourceServiceOptions options;
        options.companion_directory = companion;
        options.expected_by_resource = fixture_expected();
        LanguageResourceService restored(options);
        ResourceServicePort port = restored.create_port(GetModuleHandleW(nullptr));
        const ResourceSnapshot reopened = port.snapshot();
        CHECK(reopened.packs.size() == 1);
        const ResourcePackSnapshot* pack = find_pack(reopened, external);
        CHECK(pack != nullptr && pack->selected && pack->external_readonly);
        CHECK(pack != nullptr && pack->selectable);
        CHECK(reopened.selected_locale.has_value() && *reopened.selected_locale == "es-419");

        port.submit({ResourceRequestKind::unlink_external, external.wstring(), ""});
        const ResourceSnapshot unlinked = port.snapshot();
        CHECK(unlinked.packs.empty());
        CHECK(!unlinked.selected_locale.has_value());
        CHECK(unlinked.task.last_action == L"unlink_external");
        CHECK(unlinked.task.failed_count == 0);
        leonidaradio::resources::QueryResult after_unlink;
        CHECK(restored.query_selected_at_time(
                  "radio", "fictional_demo_radio_01", 1.0, after_unlink) ==
              ManagerError::pack_not_found);
    }

    CHECK(std::filesystem::is_regular_file(companion / "language_pack_state.json"));
    CHECK(!std::filesystem::exists(asi_parent / "language_pack_state.json"));
    CHECK(!std::filesystem::exists(asi_parent / "resources"));
    CHECK(read_file(external / "radio.sqlite") == radio_hash_before);
    CHECK(read_file(external / "pack.json") == manifest_hash_before);
}

void test_missing_identity_diagnoses_without_self_fill() {
    const std::filesystem::path companion = companion_directory("missing-identity");
    const std::filesystem::path external = fixture_directory("missing-identity-external");
    LanguageResourceServiceOptions options;
    options.companion_directory = companion;
    LanguageResourceService service(options);
    ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
    CHECK(port.snapshot().availability == ResourceServiceAvailability::failed);
    port.submit({ResourceRequestKind::select_directory,
                 external.wstring(), "zh-Hans"});
    const ResourceSnapshot snapshot = port.snapshot();
    CHECK(snapshot.availability == ResourceServiceAvailability::failed);
    CHECK(snapshot.packs.empty());
    CHECK(snapshot.status_message.find(L"ExpectedIdentity") != std::wstring::npos);
    CHECK(snapshot.task.failed_count == 1);
    CHECK(!std::filesystem::exists(companion / "resources"));
    CHECK(!std::filesystem::exists(companion.parent_path() / "language_pack_state.json"));
    leonidaradio::resources::QueryResult missing_identity_query;
    CHECK(service.query_selected_at_time(
              "radio", "fictional_demo_radio_01", 1.0, missing_identity_query) ==
          ManagerError::invalid_state);
    CHECK(!missing_identity_query.ok());
}

void test_official_v142_external_and_offline_zip_import() {
    const std::filesystem::path companion = companion_directory("official-v142");
    const std::filesystem::path external = v142_external_directory();
    const std::map<std::string, ExpectedIdentity> expected = expected_from_official_index();
    std::filesystem::remove_all(companion);
    CHECK(std::filesystem::is_directory(external));
    if (!std::filesystem::is_directory(external)) {
        return;
    }

    const std::string external_radio_before = read_file(external / "radio.sqlite");
    const std::string external_manifest_before = read_file(external / "pack.json");
    const std::filesystem::path zip_source =
        v142_external_directory().parent_path().parent_path() / "pack.zh-Hans.zip";
    CHECK(std::filesystem::is_regular_file(zip_source));
    if (!std::filesystem::is_regular_file(zip_source)) {
        return;
    }
    const std::string archive_sha256 = sha256_file_hex(zip_source);
    CHECK(archive_sha256 ==
          "01bf60dc66a1b78335cf7f2ce26a161d2141403252ea1d03ee1e20b107c2ca58");
    const std::filesystem::path snapshot_language_directory =
        companion / "resources" / "languages" / "snapshots" / archive_sha256 / "zh-Hans";
    std::size_t longest_target_length = 0;
    for (const wchar_t* name : {L"pack.json", L"music.sqlite", L"npc.sqlite",
                                L"police_unified.sqlite", L"radio.sqlite"}) {
        const std::wstring candidate = (snapshot_language_directory / name).wstring();
        if (candidate.size() > longest_target_length) {
            longest_target_length = candidate.size();
        }
    }
#ifdef _WIN32
    // Win32 常规路径上限 MAX_PATH 为 260（含终止符）。若测试输出根过长，
    // 先把真实目标长度暴露出来，避免误归因为产品快照校验。
    CHECK(longest_target_length < 260);
#endif

    std::filesystem::path imported_path;
    {
        LanguageResourceServiceOptions options;
        options.companion_directory = companion;
        options.expected_by_resource = expected;
        LanguageResourceService service(options);
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        port.submit({ResourceRequestKind::select_directory,
                     external.wstring(), "zh-Hans"});
        const ResourceSnapshot external_view = port.snapshot();
        const ResourcePackSnapshot* external_pack =
            find_pack(external_view, external);
        CHECK(external_pack != nullptr);
        if (external_pack != nullptr) {
            CHECK(external_pack->locale == "zh-Hans");
            CHECK(external_pack->version == "1.4.2");
            CHECK(external_pack->external_readonly);
            CHECK(external_pack->selected);
            CHECK(external_pack->size_bytes > 0);
            CHECK(!external_pack->updated_at.empty());
            CHECK(external_pack->coverage.find(L"cues 1266723/1266723") == 0);
        }
        CHECK(external_view.selected_locale.has_value() &&
              *external_view.selected_locale == "zh-Hans");
        CHECK(external_view.task.failed_count == 0);

        const LanguagePackManager manager(companion, expected);
        leonidaradio::resources::QueryResult manager_query;
        CHECK(manager.query_by_cue_id(
                  "radio", "audio_1141c7000_00000000_007e6f88",
                  "radio_audio_1141c7000_00000000_007e6f88_c0001",
                  manager_query) == ManagerError::none);
        CHECK(manager_query.ok() && !manager_query.cue->translated_text.empty());
        leonidaradio::resources::QueryResult service_external_query;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "audio_1141c7000_00000000_007e6f88",
                  "radio_audio_1141c7000_00000000_007e6f88_c0001",
                  service_external_query) == ManagerError::none);
        CHECK(service_external_query.ok() &&
              !service_external_query.cue->translated_text.empty());
        leonidaradio::resources::QueryResult service_external_time;
        const double external_midpoint =
            (service_external_query.cue->start_seconds + service_external_query.cue->end_seconds) /
            2.0;
        CHECK(service.query_selected_at_time(
                  "radio", "audio_1141c7000_00000000_007e6f88",
                  external_midpoint, service_external_time) == ManagerError::none);
        CHECK(service_external_time.ok());

        port.submit({ResourceRequestKind::import_archive, zip_source.wstring(), "zh-Hans"});
        const ResourceSnapshot imported_view = port.snapshot();
        CHECK(imported_view.task.failed_count == 0);
        CHECK(imported_view.task.last_error.empty());
        CHECK(imported_view.packs.size() == 2);
        for (const auto& pack : imported_view.packs) {
            if (std::filesystem::path(pack.path) != external) {
                imported_path = pack.path;
                CHECK(!pack.external_readonly);
                CHECK(pack.selected);
                CHECK(pack.locale == "zh-Hans");
                CHECK(pack.version == "1.4.2");
                CHECK(pack.size_bytes > 0);
                CHECK(!pack.updated_at.empty());
                CHECK(pack.coverage.find(L"cues 1266723/1266723") == 0);
            }
        }
        CHECK(!imported_path.empty());
        CHECK(imported_view.selected_locale.has_value() &&
              *imported_view.selected_locale == "zh-Hans");
        leonidaradio::resources::QueryResult service_imported_query;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "audio_1141c7000_00000000_007e6f88",
                  "radio_audio_1141c7000_00000000_007e6f88_c0001",
                  service_imported_query) == ManagerError::none);
        CHECK(service_imported_query.ok() &&
              !service_imported_query.cue->translated_text.empty());

        port.submit({ResourceRequestKind::import_archive, zip_source.wstring(), "zh-Hans"});
        CHECK(port.snapshot().packs.size() == 2);
        CHECK(port.snapshot().task.failed_count == 0);
        leonidaradio::resources::QueryResult repeated_import_query;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "audio_1141c7000_00000000_007e6f88",
                  "radio_audio_1141c7000_00000000_007e6f88_c0001",
                  repeated_import_query) == ManagerError::none);
        CHECK(repeated_import_query.ok() &&
              !repeated_import_query.cue->translated_text.empty());

        const LanguagePackManager after_import(companion, expected);
        leonidaradio::resources::QueryResult imported_query;
        CHECK(after_import.query_by_cue_id(
                  "radio", "audio_1141c7000_00000000_007e6f88",
                  "radio_audio_1141c7000_00000000_007e6f88_c0001",
                  imported_query) == ManagerError::none);
        CHECK(imported_query.ok() && !imported_query.cue->translated_text.empty());
    }

    CHECK(!imported_path.empty());
    if (!imported_path.empty()) {
        LanguageResourceServiceOptions options;
        options.companion_directory = companion;
        options.expected_by_resource = expected;
        LanguageResourceService restored(options);
        ResourceServicePort port = restored.create_port(GetModuleHandleW(nullptr));
        const ResourceSnapshot reopened = port.snapshot();
        CHECK(reopened.packs.size() == 2);
        const ResourcePackSnapshot* managed = find_pack(reopened, imported_path);
        CHECK(managed != nullptr && managed->selected && !managed->external_readonly);
        CHECK(reopened.selected_locale.has_value() && *reopened.selected_locale == "zh-Hans");
    }
    CHECK(read_file(external / "radio.sqlite") == external_radio_before);
    CHECK(read_file(external / "pack.json") == external_manifest_before);
    CHECK(std::filesystem::is_regular_file(companion / "language_pack_state.json"));
    CHECK(!std::filesystem::exists(companion.parent_path() / "language_pack_state.json"));
    CHECK(!std::filesystem::exists(companion.parent_path() / "resources"));
}

void test_invalid_corrupt_and_partial_packages_preserve_selection() {
    const std::filesystem::path companion = companion_directory("invalid-packages");
    const std::filesystem::path good = fixture_directory("invalid-good");
    const std::filesystem::path corrupt = fixture_directory("invalid-corrupt");
    const std::filesystem::path partial = fixture_directory("invalid-partial");
    const std::filesystem::path zip_dir = output_root() / "invalid-zips";
    std::filesystem::remove_all(zip_dir);
    std::filesystem::remove_all(companion);
    write_file(corrupt / "radio.sqlite", "not a sqlite database");
    std::filesystem::remove(partial / "music.sqlite");
    write_file(partial / "pack.json",
        "{\"schema_version\":1,\"locale\":\"es-419\",\"native_name\":\"Espa" "\xC3\xB1" "ol\","
        "\"pack_tier\":\"approved\",\"subtitle_revision\":\"1.4.2\","
        "\"updated_at\":\"2026-12-27T00:00:00Z\"}\n");
    const std::filesystem::path good_zip = make_zip_from_directory(good, zip_dir / "pack.es-419.zip");
    const std::filesystem::path corrupt_zip = make_zip_from_directory(corrupt, zip_dir / "pack.corrupt.zip");
    const std::filesystem::path partial_zip = make_zip_from_directory(partial, zip_dir / "pack.partial.zip");
    write_file(zip_dir / "truncated.zip", "PK\x03\x04broken");

    LanguageResourceServiceOptions options;
    options.companion_directory = companion;
    options.expected_by_resource = fixture_expected();
    LanguageResourceService service(options);
    ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
    port.submit({ResourceRequestKind::select_directory, good.wstring(), "es-419"});
    CHECK(port.snapshot().selected_locale.has_value() && *port.snapshot().selected_locale == "es-419");
    const std::filesystem::path selected = std::filesystem::path(port.snapshot().packs.front().path);
    leonidaradio::resources::QueryResult retained_query;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              retained_query) == ManagerError::none);
    CHECK(retained_query.ok() &&
          retained_query.cue->translated_text == "Estás escuchando el turno nocturno.");

    port.submit({ResourceRequestKind::select_directory, corrupt.wstring(), "es-419"});
    CHECK(port.snapshot().packs.size() == 1);
    CHECK(std::filesystem::path(port.snapshot().packs.front().path) == selected);
    CHECK(port.snapshot().selected_locale.has_value() && *port.snapshot().selected_locale == "es-419");
    CHECK(port.snapshot().task.failed_count == 1);

    port.submit({ResourceRequestKind::import_archive, corrupt_zip.wstring(), "es-419"});
    CHECK(port.snapshot().packs.size() == 1);
    CHECK(std::filesystem::path(port.snapshot().packs.front().path) == selected);
    CHECK(port.snapshot().task.failed_count == 2);

    port.submit({ResourceRequestKind::import_archive, zip_dir / "truncated.zip", "es-419"});
    CHECK(port.snapshot().packs.size() == 1);
    CHECK(port.snapshot().task.failed_count == 3);

    // 合法部分资源包允许导入并激活，已含资源可真实查询，缺失资源明确不可用。
    port.submit({ResourceRequestKind::import_archive, partial_zip.wstring(), "es-419"});
    CHECK(port.snapshot().task.failed_count == 3);
    CHECK(port.snapshot().packs.size() == 2);
    const ResourceSnapshot partial_view = port.snapshot();
    std::optional<ResourcePackSnapshot> partial_pack_holder;
    for (const auto& pack : partial_view.packs) {
        if (std::filesystem::path(pack.path) != selected) {
            partial_pack_holder = pack;
        }
    }
    const ResourcePackSnapshot* partial_pack =
        partial_pack_holder.has_value() ? &*partial_pack_holder : nullptr;
    CHECK(partial_pack != nullptr);
    if (partial_pack != nullptr) {
        CHECK(!partial_pack->external_readonly);
        CHECK(partial_pack->selected);
        // fixture radio.sqlite 实际 5 条 cue、4 条已译、1 条未译，manager 按真实行聚合。
        CHECK(partial_pack->coverage.find(L"cues 4/5") == 0);
        const LanguagePackManager manager(companion, fixture_expected());
        leonidaradio::resources::QueryResult radio_query;
        CHECK(manager.query_by_cue_id("radio", "fictional_demo_radio_01",
                                      "demo_radio_01_c001", radio_query) == ManagerError::none);
        CHECK(radio_query.ok() &&
              radio_query.cue->translated_text == "Estás escuchando el turno nocturno.");
        leonidaradio::resources::QueryResult music_query;
        CHECK(manager.query_by_cue_id("music", "fictional_demo_music_01",
                                      "demo_music_01_c001", music_query) ==
              ManagerError::pack_incomplete);
        leonidaradio::resources::QueryResult service_radio_query;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
                  service_radio_query) == ManagerError::none);
        CHECK(service_radio_query.ok() &&
              service_radio_query.cue->translated_text ==
                  "Estás escuchando el turno nocturno.");
        leonidaradio::resources::QueryResult service_missing_query;
        CHECK(service.query_selected_by_cue_id(
                  "music", "fictional_demo_music_01", "demo_music_01_c001",
                  service_missing_query) == ManagerError::pack_incomplete);
        CHECK(!service_missing_query.ok());
    }

    port.submit({ResourceRequestKind::import_archive, good_zip.wstring(), "es-419"});
    CHECK(port.snapshot().packs.size() == 3);
    const ResourceSnapshot imported_view = port.snapshot();
    std::optional<ResourcePackSnapshot> imported_holder;
    for (const auto& pack : imported_view.packs) {
        const std::filesystem::path pack_path(pack.path);
        if (pack_path != selected &&
            (partial_pack == nullptr || pack_path != std::filesystem::path(partial_pack->path))) {
            imported_holder = pack;
        }
    }
    const ResourcePackSnapshot* imported =
        imported_holder.has_value() ? &*imported_holder : nullptr;
    CHECK(imported != nullptr);
    if (imported != nullptr) {
        CHECK(!imported->external_readonly);
        CHECK(imported->selected);
        CHECK(imported->locale == "es-419");
        CHECK(imported->version == "1.4.2");
    }
    CHECK(port.snapshot().selected_locale.has_value() && *port.snapshot().selected_locale == "es-419");

    port.submit({ResourceRequestKind::import_archive, good_zip.wstring(), "es-419"});
    CHECK(port.snapshot().packs.size() == 3);
    CHECK(port.snapshot().task.failed_count == 3);
    leonidaradio::resources::QueryResult repeated_import_query;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              repeated_import_query) == ManagerError::none);
    CHECK(repeated_import_query.ok() &&
          repeated_import_query.cue->translated_text ==
              "Estás escuchando el turno nocturno.");

    const std::filesystem::path imported_path =
        imported != nullptr ? std::filesystem::path(imported->path) : std::filesystem::path{};
    const std::string managed_radio_before = read_file(imported_path / "radio.sqlite");
    const std::string external_radio_before = read_file(good / "radio.sqlite");
    port.submit({ResourceRequestKind::select_pack, selected.wstring(), "es-419"});
    CHECK(port.snapshot().task.failed_count == 3);
    const ResourceSnapshot selected_snapshot = port.snapshot();
    const auto* selected_view = find_pack(selected_snapshot, selected);
    CHECK(selected_view != nullptr && selected_view->selected);
    port.submit({ResourceRequestKind::select_pack, L"", "es-419"});
    CHECK(port.snapshot().task.failed_count == 4);
    CHECK(port.snapshot().status_message.find(L"ambiguous") != std::wstring::npos);
    port.submit({ResourceRequestKind::select_pack, imported_path.wstring(), "es-419"});
    CHECK(port.snapshot().task.failed_count == 4);
    const ResourceSnapshot switched_snapshot = port.snapshot();
    const auto* switched = find_pack(switched_snapshot, imported_path);
    CHECK(switched != nullptr && switched->selected);
    port.submit({ResourceRequestKind::unlink_external, L"", "es-419"});
    CHECK(port.snapshot().task.failed_count == 5);
    CHECK(port.snapshot().status_message.find(L"path is required") != std::wstring::npos);
    // 托管包位于伴随目录内，公开语义明确拒绝解除关联：拒绝必须保留列表、选择与文件。
    port.submit({ResourceRequestKind::unlink_external, imported_path.wstring(), ""});
    CHECK(port.snapshot().task.failed_count == 6);
    CHECK(port.snapshot().status_message.find(L"仅支持解除外部目录关联") != std::wstring::npos);
    CHECK(port.snapshot().packs.size() == 3);
    const ResourceSnapshot rejected_unlink = port.snapshot();
    const auto* still_selected = find_pack(rejected_unlink, imported_path);
    CHECK(still_selected != nullptr && still_selected->selected);
    CHECK(read_file(imported_path / "radio.sqlite") == managed_radio_before);
    port.submit({ResourceRequestKind::unlink_external, good.wstring(), ""});
    CHECK(port.snapshot().packs.size() == 2);
    const ResourceSnapshot after_unlink = port.snapshot();
    CHECK(find_pack(after_unlink, good) == nullptr);
    CHECK(port.snapshot().task.failed_count == 6);
    CHECK(read_file(good / "radio.sqlite") == external_radio_before);
}

void test_stop_nonblocking_rejects_new_tasks_and_port_lifetime() {
    const std::filesystem::path companion = companion_directory("stop-concurrency");
    const std::filesystem::path good = fixture_directory("stop-good");
    LanguageResourceServiceOptions options;
    options.companion_directory = companion;
    options.expected_by_resource = fixture_expected();
    fixture_directory("stop-good");
    std::unique_ptr<LanguageResourceService> service =
        std::make_unique<LanguageResourceService>(options);
    ResourceServicePort port = service->create_port(GetModuleHandleW(nullptr));
    port.submit({ResourceRequestKind::select_directory, good.wstring(), "es-419"});
    CHECK(port.snapshot().packs.size() == 1);
    {
        ResourceServicePort scoped = service->create_port(GetModuleHandleW(nullptr));
        scoped.submit({ResourceRequestKind::refresh, L"", ""});
        CHECK(scoped.snapshot().packs.size() == 1);
    }
    CHECK(port.snapshot().availability == ResourceServiceAvailability::ready);
    CHECK(port.snapshot().packs.size() == 1);

    std::atomic<bool> go{false};
    std::atomic<bool> submitted{false};
    std::thread caller([&]() {
        go.wait(false);
        for (int attempt = 0; attempt < 40; ++attempt) {
            if (!port.submit) {
                break;
            }
            port.submit({ResourceRequestKind::refresh, L"", ""});
        }
        submitted.store(true);
    });
    go.store(true);
    go.notify_all();
    const auto start = std::chrono::steady_clock::now();
    service->request_stop();
    bool stop_failed = false;
    try {
        port.submit({ResourceRequestKind::refresh, L"", ""});
    } catch (...) {
        stop_failed = true;
    }
    CHECK(!stop_failed);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    CHECK(elapsed.count() < 1000);
    CHECK(service->stopped());
    leonidaradio::resources::QueryResult stopped_query;
    CHECK(service->query_selected_at_time(
              "radio", "fictional_demo_radio_01", 1.0, stopped_query) ==
          ManagerError::invalid_state);
    CHECK(!stopped_query.ok());
    service.reset();
    caller.join();
    CHECK(submitted.load());

    const std::uint64_t stop_rejections_before = port.snapshot().task.stop_rejected_count;
    CHECK(stop_rejections_before >= 1);
    port.submit({ResourceRequestKind::refresh, L"", ""});
    CHECK(port.snapshot().task.stop_rejected_count == stop_rejections_before + 1);
    CHECK(port.snapshot().task.last_error.find(L"stopped") != std::wstring::npos);
    CHECK(port.snapshot().packs.size() == 1);
    const std::uint64_t accepted = port.snapshot().task.accepted_count;
    port.submit({ResourceRequestKind::refresh, L"", ""});
    CHECK(port.snapshot().task.accepted_count == accepted);
    CHECK(port.snapshot().task.stop_rejected_count == stop_rejections_before + 2);
}

void test_port_module_pin_keeps_dll_loaded_until_callbacks_destroyed() {
    const std::filesystem::path built_dll = fixture_dll_path();
    CHECK(std::filesystem::is_regular_file(built_dll));
    if (!std::filesystem::is_regular_file(built_dll)) {
        return;
    }
    const std::filesystem::path dll_root = output_root() / "module-pin";
    std::filesystem::remove_all(dll_root);
    std::filesystem::create_directories(dll_root);
    const std::filesystem::path dll = dll_root / built_dll.filename();
    std::error_code copy_error;
    std::filesystem::copy_file(built_dll, dll,
                               std::filesystem::copy_options::overwrite_existing,
                               copy_error);
    CHECK(!copy_error && std::filesystem::is_regular_file(dll));
    if (copy_error || !std::filesystem::is_regular_file(dll)) {
        return;
    }
    HMODULE loaded = LoadLibraryW(dll.wstring().c_str());
    CHECK(loaded != nullptr);
    if (loaded == nullptr) {
        return;
    }
    using ModuleFn = HMODULE(*)() noexcept;
    const auto module_fn = reinterpret_cast<ModuleFn>(
        GetProcAddress(loaded, "service_fixture_module"));
    CHECK(module_fn != nullptr);
    if (module_fn == nullptr) {
        FreeLibrary(loaded);
        return;
    }
    HMODULE module_address = module_fn();
    CHECK(module_address != nullptr);
    CHECK(loaded == module_address);

    const std::filesystem::path companion = companion_directory("module-pin");
    LanguageResourceServiceOptions options;
    options.companion_directory = companion;
    options.expected_by_resource = fixture_expected();
    LanguageResourceService service(options);
    ResourceServicePort port = service.create_port(module_address);
    CHECK(port.module_pin.handle != nullptr);
    CHECK(port.module_pin.handle == module_address);
    CHECK(FreeLibrary(module_address) != 0);
    CHECK(FreeLibrary(module_address) != 0);

    // 初始加载引用释放后，端口模块 pin 仍保活 DLL。
    CHECK(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCWSTR>(module_address),
                             &loaded) != FALSE);
    CHECK(port.snapshot().availability == ResourceServiceAvailability::ready);
    port.submit({ResourceRequestKind::refresh, L"", ""});
    CHECK(port.snapshot().task.completed_count == 1);

    {
        ResourceServicePort copy = port;
        CHECK(static_cast<bool>(copy.submit));
        CHECK(static_cast<bool>(copy.snapshot));
        CHECK(copy.module_pin.handle == module_address);
        copy.submit = {};
        copy.snapshot = {};
        CHECK(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                     GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 reinterpret_cast<LPCWSTR>(module_address),
                                 &loaded) != FALSE);
    }
    port.submit = {};
    port.snapshot = {};
    port.module_pin.release_handle();
    CHECK(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCWSTR>(module_address),
                             &loaded) == FALSE);
    std::error_code remove_error;
    CHECK(std::filesystem::remove(dll, remove_error) && !remove_error);
}

void test_controller_failure_preserves_snapshot_and_recovers() {
    const std::filesystem::path work = output_root() / "controller-failure";
    const std::filesystem::path companion = companion_directory("controller-failure");
    const std::filesystem::path good = fixture_directory("controller-good");
    const std::filesystem::path corrupt = fixture_directory("controller-corrupt");
    std::filesystem::create_directories(work);
    std::filesystem::remove_all(companion);
    write_file(corrupt / "radio.sqlite", "not a sqlite database");
    const std::filesystem::path bad_zip = work / "controller-corrupt.zip";
    write_file(bad_zip, "PK\x03\x04broken");

    LanguageResourceServiceOptions service_options;
    service_options.companion_directory = companion;
    service_options.expected_by_resource = fixture_expected();
    LanguageResourceService service(service_options);

    SettingsOptions options;
    options.config_path = work / "settings.json";
    options.font_path = worktree_root() / "demos" / "hud" / "Maple.ttf";
    options.register_hotkey = false;
    options.hud_port.apply = [](const SettingsState&, leonidaradio::hud::HudScene&) {
        return true;
    };
    options.resource_port = service.create_port(GetModuleHandleW(nullptr));
    CHECK(std::filesystem::is_regular_file(options.font_path));
    CHECK(static_cast<bool>(options.resource_port.submit));
    CHECK(static_cast<bool>(options.resource_port.snapshot));
    CHECK(options.resource_port.module_pin.handle != nullptr);

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (controller == nullptr) {
        service.request_stop();
        return;
    }
    CHECK(wait_until(5000, [&]() {
        const auto diag = controller->diagnostics();
        return diag.running &&
               diag.resources.availability == ResourceServiceAvailability::ready &&
               !diag.resources.task.running;
    }));

    CHECK(controller->request_resource(
        {ResourceRequestKind::select_directory, good.wstring(), "es-419"}));
    CHECK(wait_until(5000, [&]() {
        const auto resources = controller->diagnostics().resources;
        return !resources.task.running &&
               resources.availability == ResourceServiceAvailability::ready &&
               resources.packs.size() == 1 &&
               resources.task.accepted_count == 1 &&
               resources.task.completed_count == 1 &&
               resources.task.failed_count == 0;
    }));
    const ResourceSnapshot good_snapshot = controller->resource_snapshot();
    CHECK(good_snapshot.packs.size() == 1);
    CHECK(good_snapshot.selected_locale.has_value() &&
          *good_snapshot.selected_locale == "es-419");
    const std::wstring selected_path =
        good_snapshot.packs.empty() ? std::wstring{} : good_snapshot.packs.front().path;
    CHECK(!selected_path.empty());
    leonidaradio::resources::QueryResult good_query;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              good_query) == ManagerError::none);
    CHECK(good_query.ok() &&
          good_query.cue->translated_text ==
              "Estás escuchando el turno nocturno.");

    CHECK(controller->request_resource(
        {ResourceRequestKind::select_directory, corrupt.wstring(), "es-419"}));
    CHECK(wait_until(5000, [&]() {
        const auto resources = controller->diagnostics().resources;
        return !resources.task.running &&
               resources.availability == ResourceServiceAvailability::failed &&
               resources.task.accepted_count == 2 &&
               resources.task.completed_count == 2 &&
               resources.task.failed_count == 1;
    }));
    const ResourceSnapshot failed_directory = controller->resource_snapshot();
    CHECK(failed_directory.availability == ResourceServiceAvailability::failed);
    CHECK(failed_directory.packs.size() == 1);
    if (!failed_directory.packs.empty()) {
        CHECK(failed_directory.packs.front().path == selected_path);
    }
    CHECK(failed_directory.selected_locale.has_value() &&
          *failed_directory.selected_locale == "es-419");
    CHECK(!failed_directory.task.last_error.empty());
    CHECK(failed_directory.task.failed_count == 1);
    leonidaradio::resources::QueryResult retained_after_directory;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              retained_after_directory) == ManagerError::none);
    CHECK(retained_after_directory.ok() &&
          retained_after_directory.cue->translated_text ==
              "Estás escuchando el turno nocturno.");

    CHECK(controller->request_resource(
        {ResourceRequestKind::import_archive, bad_zip.wstring(), "es-419"}));
    CHECK(wait_until(5000, [&]() {
        const auto resources = controller->diagnostics().resources;
        return !resources.task.running &&
               resources.availability == ResourceServiceAvailability::failed &&
               resources.task.accepted_count == 3 &&
               resources.task.completed_count == 3 &&
               resources.task.failed_count == 2;
    }));
    const ResourceSnapshot failed_import = controller->resource_snapshot();
    CHECK(failed_import.availability == ResourceServiceAvailability::failed);
    CHECK(failed_import.packs.size() == 1);
    if (!failed_import.packs.empty()) {
        CHECK(failed_import.packs.front().path == selected_path);
    }
    CHECK(failed_import.selected_locale.has_value() &&
          *failed_import.selected_locale == "es-419");
    CHECK(!failed_import.task.last_error.empty());
    CHECK(failed_import.task.failed_count == 2);
    leonidaradio::resources::QueryResult retained_after_import;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              retained_after_import) == ManagerError::none);
    CHECK(retained_after_import.ok() &&
          retained_after_import.cue->translated_text ==
              "Estás escuchando el turno nocturno.");

    CHECK(controller->request_resource({ResourceRequestKind::refresh, L"", ""}));
    CHECK(wait_until(5000, [&]() {
        const auto resources = controller->diagnostics().resources;
        return !resources.task.running &&
               resources.availability == ResourceServiceAvailability::ready &&
               resources.task.accepted_count == 4 &&
               resources.task.completed_count == 4 &&
               resources.task.failed_count == 2 &&
               resources.task.last_error.empty();
    }));
    const ResourceSnapshot recovered = controller->resource_snapshot();
    CHECK(recovered.availability == ResourceServiceAvailability::ready);
    CHECK(recovered.packs.size() == 1);
    if (!recovered.packs.empty()) {
        CHECK(recovered.packs.front().path == selected_path);
    }
    CHECK(recovered.selected_locale.has_value() &&
          *recovered.selected_locale == "es-419");
    CHECK(recovered.task.last_error.empty());
    CHECK(recovered.task.failed_count == 2);
    leonidaradio::resources::QueryResult recovered_query;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              recovered_query) == ManagerError::none);
    CHECK(recovered_query.ok() &&
          recovered_query.cue->translated_text ==
              "Estás escuchando el turno nocturno.");

    CHECK(controller->request_resource(
        {ResourceRequestKind::select_directory, good.wstring(), "es-419"}));
    CHECK(wait_until(5000, [&]() {
        const auto resources = controller->diagnostics().resources;
        return !resources.task.running &&
               resources.availability == ResourceServiceAvailability::ready &&
               resources.task.accepted_count == 5 &&
               resources.task.completed_count == 5 &&
               resources.task.failed_count == 2;
    }));
    CHECK(controller->resource_snapshot().packs.size() == 1);

    controller->request_stop();
    CHECK(controller->wait_until_exited(5000));
    pump_messages(60);
    service.request_stop();
}

void test_port_creation_rejects_missing_module_pin() {
    LanguageResourceServiceOptions options;
    options.companion_directory = companion_directory("port-pin-reject");
    options.expected_by_resource = fixture_expected();
    LanguageResourceService service(options);

    ResourceServicePort null_port = service.create_port(nullptr);
    CHECK(!null_port.submit);
    CHECK(!null_port.snapshot);
    CHECK(null_port.module_pin.handle == nullptr);

    int local_value = 0;
    HMODULE invalid_module = reinterpret_cast<HMODULE>(&local_value);
    ResourceServicePort invalid_port = service.create_port(invalid_module);
    CHECK(!invalid_port.submit);
    CHECK(!invalid_port.snapshot);
    CHECK(invalid_port.module_pin.handle == nullptr);

    HMODULE host_module = GetModuleHandleW(nullptr);
    CHECK(host_module != nullptr);
    if (host_module != nullptr) {
        ResourceServicePort valid_port = service.create_port(host_module);
        CHECK(static_cast<bool>(valid_port.submit));
        CHECK(static_cast<bool>(valid_port.snapshot));
        CHECK(valid_port.module_pin.handle == host_module);
        HMODULE queried = nullptr;
        CHECK(GetModuleHandleExW(
                  GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                      GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                  reinterpret_cast<LPCWSTR>(valid_port.module_pin.handle),
                  &queried) != FALSE);
        CHECK(queried == host_module);
        ResourceServicePort copied = valid_port;
        CHECK(copied.module_pin.handle == host_module);
        CHECK(static_cast<bool>(copied.submit));
        copied.submit = {};
        copied.snapshot = {};
        CHECK(static_cast<bool>(valid_port.submit));
        CHECK(valid_port.snapshot().availability == ResourceServiceAvailability::ready);
        valid_port.submit({ResourceRequestKind::refresh, L"", ""});
        CHECK(valid_port.snapshot().task.completed_count == 1);
    }
}
}  // namespace

// 受控发行源：本机 loopback HTTP 服务。真实 socket、真实 HTTP 响应，
// 索引与完整包都真的从网络上取回，不在内存里伪造“已下载”。
struct ReleaseBody {
    std::string bytes;
    bool from_bytes = true;
};

class LocalReleaseServer {
public:
    LocalReleaseServer() {
        WSADATA winsock = {};
        if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) {
            return;
        }
        winsock_ready_ = true;
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == INVALID_SOCKET) {
            return;
        }
        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (bind(listener_, reinterpret_cast<sockaddr*>(&address),
                 sizeof(address)) == SOCKET_ERROR ||
            listen(listener_, 8) == SOCKET_ERROR) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
            return;
        }
        int address_length = sizeof(address);
        if (getsockname(listener_, reinterpret_cast<sockaddr*>(&address),
                        &address_length) != 0) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
            return;
        }
        port_ = ntohs(address.sin_port);
        const SOCKET listener = listener_;
        worker_ = std::thread([this, listener] { serve_loop(listener); });
    }

    ~LocalReleaseServer() {
        stop_.store(true, std::memory_order_release);
        // 客户端被取消后可能留下一个不再发送数据的连接：析构时只做
        // shutdown 唤醒阻塞调用，SOCKET 句柄始终由工作线程唯一关闭。
        // 析构线程若同时 closesocket，会与工作线程并发关闭同一句柄并
        // 触发 ntdll STATUS_INVALID_HANDLE (0xC0000008)。
        {
            std::lock_guard<std::mutex> guard(mutex_);
            if (client_ != INVALID_SOCKET) {
                shutdown(client_, SD_BOTH);
            }
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        // listener 同样等工作线程停止使用后再关闭，避免与 accept/select 并发。
        if (listener_ != INVALID_SOCKET) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
        }
        if (winsock_ready_) {
            WSACleanup();
        }
    }

    LocalReleaseServer(const LocalReleaseServer&) = delete;
    LocalReleaseServer& operator=(const LocalReleaseServer&) = delete;

    [[nodiscard]] int port() const noexcept { return port_; }

    void publish(const std::string& path, ReleaseBody body) {
        std::lock_guard<std::mutex> guard(mutex_);
        bodies_[path] = std::move(body);
    }

    void fail_first(const std::string& path, int count) {
        std::lock_guard<std::mutex> guard(mutex_);
        failures_[path] = count;
    }

    void set_chunk_delay(std::chrono::milliseconds delay) {
        std::lock_guard<std::mutex> guard(mutex_);
        chunk_delay_ = delay;
    }

    [[nodiscard]] int request_count(const std::string& path) const {
        std::lock_guard<std::mutex> guard(mutex_);
        const auto located = requests_.find(path);
        return located == requests_.end() ? 0 : located->second;
    }

private:
    void serve_loop(SOCKET listener) {
        while (!stop_.load(std::memory_order_acquire)) {
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(listener, &readable);
            timeval timeout = {};
            timeout.tv_usec = 50 * 1000;
            const int ready =
                select(0, &readable, nullptr, nullptr, &timeout);
            if (ready == SOCKET_ERROR) {
                return;
            }
            if (ready == 0) {
                continue;
            }
            SOCKET client = accept(listener, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                return;
            }
            {
                std::lock_guard<std::mutex> guard(mutex_);
                client_ = client;
            }
            if (stop_.load(std::memory_order_acquire)) {
                close_client(client);
                return;
            }
            std::string request;
            char buffer[4096];
            while (request.find("\r\n\r\n") == std::string::npos) {
                const int received = recv(client, buffer, sizeof(buffer), 0);
                if (received <= 0) {
                    break;
                }
                request.append(buffer, static_cast<std::size_t>(received));
            }
            const std::size_t header_end = request.find("\r\n\r\n");
            std::string path;
            if (header_end != std::string::npos) {
                std::istringstream lines(request.substr(0, header_end));
                std::string method;
                std::getline(lines, method, ' ');
                std::getline(lines, path, ' ');
            }
            ReleaseBody body;
            bool known = false;
            int status = 200;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                requests_[path] += 1;
                const auto located = bodies_.find(path);
                if (located != bodies_.end()) {
                    body = located->second;
                    known = true;
                }
                const auto failing = failures_.find(path);
                if (failing != failures_.end() && failing->second > 0) {
                    --failing->second;
                    status = 503;
                }
            }
            if (status != 200 || !known) {
                const std::string header =
                    "HTTP/1.1 " + std::to_string(status) + " " +
                    (status == 503 ? "Service Unavailable" : "Not Found") +
                    "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                send_all(client, header);
                close_client(client);
                continue;
            }
            const std::string header =
                "HTTP/1.1 200 OK\r\nContent-Length: " +
                std::to_string(body.bytes.size()) +
                "\r\nConnection: close\r\n\r\n";
            send_all(client, header);
            constexpr std::size_t kChunkSize = 512;
            for (std::size_t offset = 0; offset < body.bytes.size();
                 offset += kChunkSize) {
                // 客户端取消后不再需要把剩余内容发完：停止标志必须能打断发送。
                if (stop_.load(std::memory_order_acquire)) {
                    break;
                }
                const std::chrono::milliseconds delay = [&]() {
                    std::lock_guard<std::mutex> guard(mutex_);
                    return chunk_delay_;
                }();
                if (delay.count() > 0) {
                    std::this_thread::sleep_for(delay);
                }
                send_all(client, body.bytes.substr(offset, kChunkSize));
            }
            close_client(client);
        }
    }

    void close_client(SOCKET client) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (client_ == client) {
            client_ = INVALID_SOCKET;
        }
        closesocket(client);
    }

    static void send_all(SOCKET client, const std::string& bytes) {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const int sent = send(client, bytes.data() + offset,
                                  static_cast<int>(bytes.size() - offset), 0);
            if (sent <= 0) {
                return;
            }
            offset += static_cast<std::size_t>(sent);
        }
    }

    std::map<std::string, ReleaseBody> bodies_;
    std::map<std::string, int> failures_;
    std::map<std::string, int> requests_;
    mutable std::mutex mutex_;
    std::chrono::milliseconds chunk_delay_{30};
    SOCKET listener_ = INVALID_SOCKET;
    SOCKET client_ = INVALID_SOCKET;
    int port_ = 0;
    bool winsock_ready_ = false;
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

struct ControlledRelease {
    std::filesystem::path companion;
    std::filesystem::path zip_path;
    std::uint64_t zip_bytes = 0;
    std::string zip_sha256;
    std::string index_url;
    std::string repository = "leonidaradio/controlled-release";
    std::string release_tag = "v9.9.9";
    std::string bundle_prefix;
    std::string index_path;
    std::string bundle_path;
    std::string index_text;
};

// 受控发行源索引：仓库、标签与完整包地址都指向同一个 loopback 来源，
// 完整包的字节数与 SHA-256 由测试自己产出的 ZIP 决定。
ControlledRelease make_controlled_release(
    const std::string& name,
    const std::filesystem::path& external_pack) {
    ControlledRelease release;
    release.companion = companion_directory(name);
    std::filesystem::remove_all(release.companion);
    const std::filesystem::path zip_dir = output_root() / (name + "-zips");
    std::filesystem::remove_all(zip_dir);
    release.zip_path = make_zip_from_directory(external_pack, zip_dir / "pack.es-419.zip");
    release.zip_bytes = static_cast<std::uint64_t>(
        std::filesystem::file_size(release.zip_path));
    release.zip_sha256 = sha256_file_hex(release.zip_path);
    release.index_path = "/" + release.release_tag + "/index.json";
    release.bundle_path = "/" + release.release_tag + "/pack.es-419.zip";
    return release;
}

std::string controlled_index_text(const ControlledRelease& release,
                                  const std::string& bundle_url) {
    std::ostringstream json;
    json << "{\n  \"schema_version\": 1,\n"
         << "  \"generated_at\": \"2026-12-29T00:00:00Z\",\n"
         << "  \"repository\": \"" << release.repository << "\",\n"
         << "  \"release_tag\": \"" << release.release_tag << "\",\n"
         << "  \"packs\": [\n";
    const char* resources[] = {"radio", "music"};
    for (std::size_t index = 0; index < 2; ++index) {
        json << "    {\n      \"locale\": \"es-419\",\n"
             << "      \"native_name\": \"Espanol\",\n"
             << "      \"resource_id\": \"" << resources[index] << "\",\n"
             << "      \"audio_revision\": \"demo-audio-rev-v1\",\n"
             << "      \"subtitle_revision\": \"1.4.2\",\n"
             << "      \"tier\": \"approved\",\n"
             << "      \"bundle_zip\": {\n"
             << "        \"filename\": \"pack.es-419.zip\",\n"
             << "        \"url\": \"" << bundle_url << "\",\n"
             << "        \"sha256\": \"" << release.zip_sha256 << "\",\n"
             << "        \"bytes\": " << release.zip_bytes << "\n"
             << "      },\n"
             << "      \"sqlite\": null,\n      \"srt_zip\": null,\n"
             << "      \"resource_revision\": 1\n    }"
             << (index == 0 ? ",\n" : "\n");
    }
    json << "  ]\n}\n";
    return json.str();
}

// 在线发行纵切：真实取索引 → 真实下载（含中间进度）→ 校验安装 → 关联启用
// → 真实 cue 查询。
void test_online_release_source_end_to_end() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::filesystem::path external = fixture_directory("online-release-external");
    ControlledRelease release = make_controlled_release("online-release", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text = controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    server.publish(release.bundle_path, ReleaseBody{read_file(release.zip_path), true});

    LanguageResourceServiceOptions options;
    options.companion_directory = release.companion;
    options.expected_by_resource = fixture_expected();
    options.preferred_locale = "es-419";
    options.release_source.index_url = release.index_url;
    options.release_source.repository = release.repository;
    options.release_source.release_tag = release.release_tag;
    options.release_source.bundle_url_prefix = release.bundle_prefix;
    LanguageResourceService service(options);
    ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
    std::atomic<int> wake_count{0};
    std::atomic<bool> full_bytes_as_downloading{false};
    std::atomic<bool> full_bytes_as_installing{false};
    // 观察者租约必须被持有：租约释放后服务侧的弱注册失效，不再唤醒。
    ResourceObserverLease observer_lease =
        port.observe([&]() {
            wake_count.fetch_add(1);
            const ResourceSnapshot observed = port.snapshot();
            if (observed.download.running &&
                observed.download.expected_bytes > 0 &&
                observed.download.received_bytes ==
                    observed.download.expected_bytes) {
                if (observed.download.stage ==
                    ResourceDownloadStage::downloading_pack) {
                    full_bytes_as_downloading.store(true);
                }
                if (observed.download.stage ==
                    ResourceDownloadStage::installing) {
                    full_bytes_as_installing.store(true);
                }
            }
        });
    CHECK(static_cast<bool>(observer_lease));

    // 取索引：服务端必须真的收到索引请求。
    port.submit({ResourceRequestKind::fetch_release_catalog, L"", ""});
    CHECK(wait_until(10000, [&]() {
        return !port.snapshot().release_packs.empty();
    }));
    CHECK(server.request_count(release.index_path) >= 1);
    CHECK(port.snapshot().release_packs.size() == 1);
    if (!port.snapshot().release_packs.empty()) {
        CHECK(port.snapshot().release_packs.front().locale == "es-419");
        CHECK(port.snapshot().release_packs.front().bundle_bytes ==
              release.zip_bytes);
        CHECK(port.snapshot().release_packs.front().subtitle_revision == "1.4.2");
    }

    // 下载：中间进度必须真的发布出来，观察者必须被唤醒。
    std::uint64_t intermediate = 0;
    port.submit({ResourceRequestKind::download_release, L"", "es-419"});
    const bool finished = wait_until(30000, [&]() {
        const ResourceSnapshot view = port.snapshot();
        if (view.download.running &&
            view.download.received_bytes > 0 &&
            view.download.received_bytes < view.download.expected_bytes &&
            view.download.expected_bytes > 0) {
            intermediate = std::max(intermediate, view.download.received_bytes);
        }
        return !view.download.running &&
               view.download.stage != ResourceDownloadStage::idle;
    });
    CHECK(finished);
    CHECK(intermediate > 0);
    CHECK(wake_count.load() > 0);
    CHECK(!full_bytes_as_downloading.load());
    CHECK(full_bytes_as_installing.load());
    CHECK(server.request_count(release.bundle_path) >= 1);

    // 安装后关联并启用，真实 cue 可查。
    const ResourceSnapshot view = port.snapshot();
    CHECK(view.download.stage == ResourceDownloadStage::succeeded);
    CHECK(view.download.failure_reason.empty());
    CHECK(view.packs.size() == 1);
    CHECK(view.selected_locale.has_value() && *view.selected_locale == "es-419");
    leonidaradio::resources::QueryResult query;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              query) == ManagerError::none);
    CHECK(query.ok() &&
          query.cue->translated_text ==
              "Estás escuchando el turno nocturno.");
}

// #16 手动/启动检查：默认启动不联网、不后台下载；显式 check_updates 只取
// 官方发行索引；持久化 startup_update_check 后重启也只取索引。
void test_issue16_update_check_only() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::filesystem::path external = fixture_directory("i16-check-external");
    ControlledRelease release = make_controlled_release("i16-check", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text = controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    server.publish(release.bundle_path, ReleaseBody{read_file(release.zip_path), true});

    const auto options = [&]() {
        LanguageResourceServiceOptions value;
        value.companion_directory = release.companion;
        value.expected_by_resource = fixture_expected();
        value.preferred_locale = "es-419";
        value.release_source.index_url = release.index_url;
        value.release_source.repository = release.repository;
        value.release_source.release_tag = release.release_tag;
        value.release_source.bundle_url_prefix = release.bundle_prefix;
        return value;
    };

    {
        LanguageResourceService service(options());
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(wait_until(10000, [&]() {
            return port.snapshot().discovery_completed;
        }));
        CHECK(server.request_count(release.index_path) == 0);
        CHECK(server.request_count(release.bundle_path) == 0);
        CHECK(!port.snapshot().download.running);

        // 手动检查更新只取索引，不下载 ZIP。
        port.submit({ResourceRequestKind::check_updates, L"", ""});
        CHECK(wait_until(10000, [&]() {
            return !port.snapshot().download.running &&
                   !port.snapshot().release_packs.empty();
        }));
        CHECK(server.request_count(release.index_path) == 1);
        CHECK(server.request_count(release.bundle_path) == 0);
        CHECK(port.snapshot().download.stage == ResourceDownloadStage::idle);
        CHECK(port.snapshot().packs.empty());
    }

    {
        LanguageResourceServiceOptions enabled = options();
        enabled.startup_update_check = true;
        LanguageResourceService service(enabled);
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(wait_until(10000, [&]() {
            return !port.snapshot().release_packs.empty();
        }));
        CHECK(server.request_count(release.index_path) == 2);
        CHECK(server.request_count(release.bundle_path) == 0);
        CHECK(!port.snapshot().download.running);
        CHECK(port.snapshot().packs.empty());
    }
}

// #16 手动更新：新发行包下载、校验、关联并启用；重启后新 revision 可查询。
void test_issue16_update_pack_survives_restart() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::filesystem::path external = fixture_directory("i16-update-external");
    ControlledRelease release = make_controlled_release("i16-update", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text = controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    server.publish(release.bundle_path, ReleaseBody{read_file(release.zip_path), true});

    const auto options = [&]() {
        LanguageResourceServiceOptions value;
        value.companion_directory = release.companion;
        value.expected_by_resource = fixture_expected();
        value.preferred_locale = "es-419";
        value.release_source.index_url = release.index_url;
        value.release_source.repository = release.repository;
        value.release_source.release_tag = release.release_tag;
        value.release_source.bundle_url_prefix = release.bundle_prefix;
        return value;
    };

    {
        LanguageResourceService service(options());
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        port.submit({ResourceRequestKind::update_pack, L"", "es-419"});
        CHECK(wait_until(30000, [&]() {
            const ResourceSnapshot view = port.snapshot();
            return !view.download.running &&
                   view.download.stage != ResourceDownloadStage::idle;
        }));
        CHECK(port.snapshot().download.stage == ResourceDownloadStage::succeeded);
        CHECK(server.request_count(release.bundle_path) == 1);
        CHECK(port.snapshot().packs.size() == 1);
    }
    {
        LanguageResourceService service(options());
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(wait_until(10000, [&]() {
            return port.snapshot().discovery_completed;
        }));
        CHECK(port.snapshot().packs.size() == 1);
        CHECK(port.snapshot().selected_locale.has_value() &&
              *port.snapshot().selected_locale == "es-419");
        leonidaradio::resources::QueryResult query;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
                  query) == ManagerError::none);
        CHECK(query.ok() &&
              query.cue->translated_text ==
                  "Estás escuchando el turno nocturno.");
    }
}

// #16 下载中途中断与持久切换前中断：下载阶段用真实进度停止，切换阶段
// 用公开的 before_release_commit 边界停在【已验证安装快照、尚未持久切换】
// 上；两次中断后重建服务，旧 path、audio_revision 与 cue 仍可查。
void test_issue16_real_interruption_restart_keeps_old_revision() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    server.set_chunk_delay(std::chrono::milliseconds(50));
    const std::filesystem::path external = fixture_directory("i16-interrupt-external");
    const std::filesystem::path good_external =
        fixture_directory("i16-interrupt-good-external");
    ControlledRelease release = make_controlled_release("i16-interrupt", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text = controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    server.publish(release.bundle_path, ReleaseBody{read_file(release.zip_path), true});

    const auto options = [&]() {
        LanguageResourceServiceOptions value;
        value.companion_directory = release.companion;
        value.expected_by_resource = fixture_expected();
        value.preferred_locale = "es-419";
        value.release_source.index_url = release.index_url;
        value.release_source.repository = release.repository;
        value.release_source.release_tag = release.release_tag;
        value.release_source.bundle_url_prefix = release.bundle_prefix;
        return value;
    };

    std::wstring old_path;
    std::string old_version;
    {
        LanguageResourceService service(options());
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        port.submit({ResourceRequestKind::select_directory,
                     good_external.wstring(), "es-419"});
        CHECK(port.snapshot().packs.size() == 1);
        const ResourceSnapshot baseline = port.snapshot();
        const ResourcePackSnapshot* selected = selected_pack(baseline);
        CHECK(selected != nullptr);
        if (selected != nullptr) {
            old_path = selected->path;
            old_version = selected->version;
        }
        // 第一中断：真实在途下载期间（received>0 且 <expected）停止。
        port.submit({ResourceRequestKind::update_pack, L"", "es-419"});
        CHECK(wait_until(30000, [&]() {
            const ResourceSnapshot view = port.snapshot();
            return view.download.running &&
                   view.download.stage == ResourceDownloadStage::downloading_pack &&
                   view.download.received_bytes > 0 &&
                   view.download.received_bytes < view.download.expected_bytes;
        }));
        service.request_stop();
        CHECK(wait_until(30000, [&]() {
            const ResourceSnapshot view = port.snapshot();
            return !view.download.running &&
                   view.download.stage == ResourceDownloadStage::failed;
        }));
        CHECK(port.snapshot().download.failure_reason == L"下载已取消。");
        const ResourceSnapshot view = port.snapshot();
        const ResourcePackSnapshot* kept_pack = selected_pack(view);
        CHECK(kept_pack != nullptr);
        CHECK(kept_pack != nullptr && kept_pack->path == old_path);
        CHECK(kept_pack != nullptr && kept_pack->version == old_version);
    }

    // 第二中断在新服务实例中执行：整包已校验并装入受管快照，持久切换
    // 尚未开始。公开的 before_release_commit 边界在这里停住提交，此刻
    // request_stop 使关联/选择的 CAS 不能进入 committing。
    {
        std::mutex gate_mutex;
        std::condition_variable gate_signal;
        bool gate_reached = false;
        bool gate_released = false;
        LanguageResourceServiceOptions gated = options();
        gated.before_release_commit = [&]() {
            std::unique_lock lock(gate_mutex);
            gate_reached = true;
            gate_signal.notify_all();
            gate_signal.wait(lock, [&]() { return gate_released; });
        };
        LanguageResourceService service(gated);
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(wait_until(10000, [&]() {
            return port.snapshot().discovery_completed;
        }));
        port.submit({ResourceRequestKind::update_pack, L"", "es-419"});
        // 等到提交边界被停住：此时整包已经过校验并装入受管快照。
        CHECK(wait_until(30000, [&]() {
            std::lock_guard lock(gate_mutex);
            return gate_reached;
        }));
        service.request_stop();
        {
            std::lock_guard lock(gate_mutex);
            gate_released = true;
        }
        gate_signal.notify_all();
        CHECK(wait_until(30000, [&]() {
            const ResourceSnapshot view = port.snapshot();
            return !view.download.running &&
                   view.download.failure_reason == L"下载已取消。";
        }));
        // 旧关联与旧选择保持：已装入受管根的新包没有接管当前选择。
        const ResourceSnapshot view = port.snapshot();
        const ResourcePackSnapshot* kept_pack = selected_pack(view);
        CHECK(kept_pack != nullptr);
        CHECK(kept_pack != nullptr && kept_pack->path == old_path);
        CHECK(kept_pack != nullptr && kept_pack->version == old_version);
    }
    {
        LanguageResourceService service(options());
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(wait_until(10000, [&]() {
            return port.snapshot().discovery_completed;
        }));
        // 重启后旧库仍是当前选择：受管快照没有抢走旧外部包的选中状态。
        const ResourceSnapshot view = port.snapshot();
        const ResourcePackSnapshot* kept_pack = selected_pack(view);
        CHECK(kept_pack != nullptr);
        CHECK(kept_pack != nullptr && kept_pack->path == old_path);
        CHECK(kept_pack != nullptr && kept_pack->version == old_version);
        CHECK(kept_pack != nullptr && kept_pack->external_readonly);
        // 重启后受管快照被发现并关联：整包确实经过校验并安装过，但选择
        // 仍落在旧外部包上，切换没有发生。
        bool managed_snapshot_associated = false;
        for (const auto& pack : view.packs) {
            if (!pack.external_readonly) {
                managed_snapshot_associated = true;
            }
        }
        CHECK(managed_snapshot_associated);
        CHECK(port.snapshot().selected_locale.has_value() &&
              *port.snapshot().selected_locale == "es-419");
        leonidaradio::resources::QueryResult retained;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
                  retained) == ManagerError::none);
        CHECK(retained.ok() &&
              retained.cue->audio_id == "fictional_demo_radio_01" &&
              retained.cue->translated_text ==
                  "Estás escuchando el turno nocturno.");
    }
}

// #16 校验拒绝准确命名：损坏包 SHA-256 失败与合法 ZIP 的字幕版本不符，
// 均不得替换旧持久选择；这是校验失败，不冒充下载/切换中断。
void test_issue16_corrupt_and_version_rejection_keeps_old_revision() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::filesystem::path external = fixture_directory("i16-reject-external");
    const std::filesystem::path good_external =
        fixture_directory("i16-reject-good-external");
    ControlledRelease release = make_controlled_release("i16-reject", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text = controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    write_file(
        external / "pack.json",
        "{\"schema_version\":1,\"locale\":\"es-419\",\"native_name\":\"Espa" "\xC3\xB1" "ol\","
        "\"pack_tier\":\"approved\",\"subtitle_revision\":\"1.4.1\","
        "\"updated_at\":\"2026-12-27T00:00:00Z\"}\n");
    release.zip_path = make_zip_from_directory(
        external, release.zip_path.parent_path() / "pack.rev141.zip");
    release.zip_bytes = static_cast<std::uint64_t>(
        std::filesystem::file_size(release.zip_path));
    release.zip_sha256 = sha256_file_hex(release.zip_path);
    release.index_text = controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    server.publish(release.bundle_path, ReleaseBody{read_file(release.zip_path), true});

    LanguageResourceServiceOptions options;
    options.companion_directory = release.companion;
    options.expected_by_resource = fixture_expected();
    options.preferred_locale = "es-419";
    options.release_source.index_url = release.index_url;
    options.release_source.repository = release.repository;
    options.release_source.release_tag = release.release_tag;
    options.release_source.bundle_url_prefix = release.bundle_prefix;

    std::wstring old_path;
    {
        LanguageResourceService service(options);
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        port.submit({ResourceRequestKind::select_directory,
                     good_external.wstring(), "es-419"});
        CHECK(port.snapshot().packs.size() == 1);
        if (!port.snapshot().packs.empty()) {
            old_path = port.snapshot().packs.front().path;
        }
        server.publish(release.bundle_path,
                       ReleaseBody{std::string(1024, 'X'), true});
        port.submit({ResourceRequestKind::update_pack, L"", "es-419"});
        CHECK(wait_until(30000, [&]() {
            const ResourceSnapshot view = port.snapshot();
            return !view.download.running &&
                   view.download.stage == ResourceDownloadStage::failed &&
                   view.download.failure_reason == L"语言包大小校验失败。";
        }));
        CHECK(port.snapshot().packs.size() == 1);
        CHECK(port.snapshot().packs.front().path == old_path);

        server.publish(release.bundle_path,
                       ReleaseBody{read_file(release.zip_path), true});
        port.submit({ResourceRequestKind::update_pack, L"", "es-419"});
        CHECK(wait_until(30000, [&]() {
            return !port.snapshot().download.running &&
                   port.snapshot().download.failure_reason == L"字幕版本不兼容。";
        }));
        CHECK(port.snapshot().packs.size() == 1);
        CHECK(port.snapshot().packs.front().path == old_path);
    }
    {
        LanguageResourceService service(options);
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(wait_until(10000, [&]() {
            return port.snapshot().discovery_completed;
        }));
        CHECK(port.snapshot().packs.size() == 1);
        CHECK(port.snapshot().packs.front().path == old_path);
        leonidaradio::resources::QueryResult retained;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
                  retained) == ManagerError::none);
        CHECK(retained.ok());
    }
}

// #16 重装与移除：ZIP 重装后重启仍可查；外部包只读解除关联；受管包移除后
// 重启不可查，且共享 snapshots 父目录中的其它修订不受影响。
void test_issue16_reinstall_and_remove() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::filesystem::path external = fixture_directory("i16-remove-external");
    ControlledRelease release = make_controlled_release("i16-remove", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text = controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    server.publish(release.bundle_path, ReleaseBody{read_file(release.zip_path), true});

    const auto options = [&]() {
        LanguageResourceServiceOptions value;
        value.companion_directory = release.companion;
        value.expected_by_resource = fixture_expected();
        value.preferred_locale = "es-419";
        value.release_source.index_url = release.index_url;
        value.release_source.repository = release.repository;
        value.release_source.release_tag = release.release_tag;
        value.release_source.bundle_url_prefix = release.bundle_prefix;
        return value;
    };

    {
        LanguageResourceService service(options());
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        port.submit({ResourceRequestKind::update_pack, L"", "es-419"});
        CHECK(wait_until(30000, [&]() {
            const ResourceSnapshot view = port.snapshot();
            return !view.download.running &&
                   view.download.stage == ResourceDownloadStage::succeeded;
        }));
        port.submit({ResourceRequestKind::reinstall_pack,
                     release.zip_path.wstring(), ""});
        CHECK(wait_until(10000, [&]() {
            return !port.snapshot().task.running &&
                   port.snapshot().status_message == L"已重装并切换语言包";
        }));
        CHECK(port.snapshot().packs.size() == 1);
    }
    {
        LanguageResourceService service(options());
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(wait_until(10000, [&]() {
            return port.snapshot().discovery_completed;
        }));
        CHECK(port.snapshot().packs.size() == 1);
        leonidaradio::resources::QueryResult reinstalled;
        CHECK(service.query_selected_by_cue_id(
                  "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
                  reinstalled) == ManagerError::none);
        CHECK(reinstalled.ok());

        std::wstring managed_path;
        if (port.snapshot().packs.size() == 1) {
            managed_path = port.snapshot().packs.front().path;
        }
        port.submit({ResourceRequestKind::remove_pack, managed_path, ""});
        CHECK(wait_until(10000, [&]() {
            return !port.snapshot().task.running &&
                   port.snapshot().status_message == L"已移除受管理语言包";
        }));
        CHECK(port.snapshot().packs.empty());

        // 外部包只读解除关联：remove_pack 明确拒绝，unlink_external 不改字节。
        port.submit({ResourceRequestKind::select_directory,
                     external.wstring(), "es-419"});
        CHECK(port.snapshot().packs.size() == 1);
        const std::string before = read_file(external / "pack.json");
        std::wstring external_path;
        if (port.snapshot().packs.size() == 1) {
            external_path = port.snapshot().packs.front().path;
        }
        port.submit({ResourceRequestKind::remove_pack, external_path, ""});
        CHECK(wait_until(10000, [&]() {
            return !port.snapshot().task.running &&
                   port.snapshot().task.last_error ==
                       L"该包位于外部目录，仅支持解除关联。";
        }));
        port.submit({ResourceRequestKind::unlink_external,
                     external_path, ""});
        CHECK(wait_until(10000, [&]() {
            return !port.snapshot().task.running &&
                   port.snapshot().packs.empty();
        }));
        CHECK(read_file(external / "pack.json") == before);
    }
    {
        LanguageResourceService service(options());
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(wait_until(10000, [&]() {
            return port.snapshot().discovery_completed;
        }));
        CHECK(port.snapshot().packs.empty());
        CHECK(!port.snapshot().selected_locale.has_value());
    }
}

// 失败同入口重试：同一个 download_release 请求先失败，失败可见且不破坏
// 既有选择；再次提交同一请求成功并启用。
void test_online_release_retry_after_failure() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::filesystem::path external = fixture_directory("online-retry-external");
    ControlledRelease release = make_controlled_release("online-retry", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text = controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    server.publish(release.bundle_path, ReleaseBody{read_file(release.zip_path), true});
    server.fail_first(release.bundle_path, 1);

    LanguageResourceServiceOptions options;
    options.companion_directory = release.companion;
    options.expected_by_resource = fixture_expected();
    options.preferred_locale = "es-419";
    options.release_source.index_url = release.index_url;
    options.release_source.repository = release.repository;
    options.release_source.release_tag = release.release_tag;
    options.release_source.bundle_url_prefix = release.bundle_prefix;
    LanguageResourceService service(options);
    ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));

    // 先关联一个外部目录，既有选择必须在下载失败后保持不变。
    port.submit({ResourceRequestKind::select_directory, external.wstring(), "es-419"});
    CHECK(port.snapshot().selected_locale.has_value() &&
          *port.snapshot().selected_locale == "es-419");
    const std::wstring selected_before = port.snapshot().packs.front().path;

    // 第一次下载：受控源对完整包返回 503。
    port.submit({ResourceRequestKind::download_release, L"", "es-419"});
    CHECK(wait_until(30000, [&]() {
        const ResourceSnapshot view = port.snapshot();
        return !view.download.running &&
               view.download.stage == ResourceDownloadStage::failed;
    }));
    const ResourceSnapshot failed = port.snapshot();
    CHECK(!failed.download.failure_reason.empty());
    CHECK(failed.download.retry_available);
    CHECK(failed.packs.size() == 1);
    CHECK(failed.selected_locale.has_value() &&
          *failed.selected_locale == "es-419");
    CHECK(failed.packs.front().path == selected_before);
    leonidaradio::resources::QueryResult retained;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              retained) == ManagerError::none);
    CHECK(retained.ok());

    // 同一入口重试：同一个请求再次提交即成功。
    port.submit({ResourceRequestKind::download_release, L"", "es-419"});
    CHECK(wait_until(30000, [&]() {
        const ResourceSnapshot view = port.snapshot();
        return !view.download.running &&
               view.download.stage == ResourceDownloadStage::succeeded;
    }));
    const ResourceSnapshot retried = port.snapshot();
    CHECK(retried.download.failure_reason.empty());
    CHECK(retried.packs.size() == 2);
    CHECK(retried.selected_locale.has_value() &&
          *retried.selected_locale == "es-419");
    leonidaradio::resources::QueryResult query;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              query) == ManagerError::none);
    CHECK(query.ok() &&
          query.cue->translated_text ==
              "Estás escuchando el turno nocturno.");
}

// 在线纵切（损坏包）：受控源返回与发行索引声明不一致的完整包字节，
// 服务必须通过公开请求显露“语言包校验失败”，保留既有选择，旧 cue 仍可查。
void test_online_release_corrupt_bundle_keeps_selection() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::filesystem::path external =
        fixture_directory("online-corrupt-external");
    ControlledRelease release = make_controlled_release("online-corrupt", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text =
        controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});

    // 字节数与发行索引一致，只有内容被破坏：失败必须落在完整性校验上。
    std::string corrupt_bytes = read_file(release.zip_path);
    CHECK(!corrupt_bytes.empty());
    corrupt_bytes[corrupt_bytes.size() / 2] =
        static_cast<char>(corrupt_bytes[corrupt_bytes.size() / 2] ^ 0xff);
    server.publish(release.bundle_path, ReleaseBody{corrupt_bytes, true});

    LanguageResourceServiceOptions options;
    options.companion_directory = release.companion;
    options.expected_by_resource = fixture_expected();
    options.preferred_locale = "es-419";
    options.release_source.index_url = release.index_url;
    options.release_source.repository = release.repository;
    options.release_source.release_tag = release.release_tag;
    options.release_source.bundle_url_prefix = release.bundle_prefix;
    LanguageResourceService service(options);
    ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));

    // 先关联外部目录，既有选择必须在下载失败后保持不变。
    port.submit({ResourceRequestKind::select_directory, external.wstring(), "es-419"});
    CHECK(port.snapshot().selected_locale.has_value() &&
          *port.snapshot().selected_locale == "es-419");
    CHECK(port.snapshot().packs.size() == 1);
    if (port.snapshot().packs.empty()) {
        return;
    }
    const std::wstring selected_before = port.snapshot().packs.front().path;

    port.submit({ResourceRequestKind::download_release, L"", "es-419"});
    CHECK(wait_until(30000, [&]() {
        const ResourceSnapshot view = port.snapshot();
        return !view.download.running &&
               view.download.stage == ResourceDownloadStage::failed;
    }));
    const ResourceSnapshot failed = port.snapshot();
    CHECK(failed.download.failure_reason == L"语言包校验失败。");
    CHECK(failed.download.retry_available);
    CHECK(failed.packs.size() == 1);
    CHECK(failed.selected_locale.has_value() &&
          *failed.selected_locale == "es-419");
    CHECK(failed.packs.front().path == selected_before);
    leonidaradio::resources::QueryResult retained;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              retained) == ManagerError::none);
    CHECK(retained.ok());
}

// 在线纵切（版本不符）：完整包本身的清单版本与发行索引声明的字幕版本
// 不一致，服务必须显露“字幕版本不兼容”，保留既有选择，旧 cue 仍可查。
void test_online_release_version_mismatch_keeps_selection() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::filesystem::path external =
        fixture_directory("online-version-external");
    // 旧选择来自正常版本的外部目录：下载失败后必须保持它不变。
    const std::filesystem::path good_external =
        fixture_directory("online-version-good-external");
    // 完整包清单声明的字幕版本与索引里的 1.4.2 不同。
    write_file(
        external / "pack.json",
        "{\"schema_version\":1,\"locale\":\"es-419\",\"native_name\":\"Espa" "\xC3\xB1" "ol\","
        "\"pack_tier\":\"approved\",\"subtitle_revision\":\"1.4.1\","
        "\"updated_at\":\"2026-12-27T00:00:00Z\"}\n");
    ControlledRelease release =
        make_controlled_release("online-version", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text =
        controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    // 字节与摘要都与索引一致，失败只能来自导入阶段的版本核对。
    server.publish(release.bundle_path, ReleaseBody{read_file(release.zip_path), true});

    LanguageResourceServiceOptions options;
    options.companion_directory = release.companion;
    options.expected_by_resource = fixture_expected();
    options.preferred_locale = "es-419";
    options.release_source.index_url = release.index_url;
    options.release_source.repository = release.repository;
    options.release_source.release_tag = release.release_tag;
    options.release_source.bundle_url_prefix = release.bundle_prefix;
    LanguageResourceService service(options);
    ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));

    port.submit({ResourceRequestKind::select_directory, good_external.wstring(), "es-419"});
    CHECK(port.snapshot().selected_locale.has_value() &&
          *port.snapshot().selected_locale == "es-419");
    CHECK(port.snapshot().packs.size() == 1);
    if (port.snapshot().packs.empty()) {
        return;
    }
    const std::wstring selected_before = port.snapshot().packs.front().path;

    port.submit({ResourceRequestKind::download_release, L"", "es-419"});
    CHECK(wait_until(30000, [&]() {
        const ResourceSnapshot view = port.snapshot();
        return !view.download.running &&
               view.download.stage == ResourceDownloadStage::failed;
    }));
    const ResourceSnapshot failed = port.snapshot();
    CHECK(failed.download.failure_reason == L"字幕版本不兼容。");
    CHECK(failed.download.retry_available);
    CHECK(failed.packs.size() == 1);
    CHECK(failed.selected_locale.has_value() &&
          *failed.selected_locale == "es-419");
    CHECK(failed.packs.front().path == selected_before);
    leonidaradio::resources::QueryResult retained;
    CHECK(service.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              retained) == ManagerError::none);
    CHECK(retained.ok());
}

// 在途网络请求上停止：request_stop() 只置停，在途下载必须在既有 WinHTTP
// 约 30 秒界限内收尾；端口与服务一起析构不得挂住，析构后不得再有观察唤醒。
void test_online_stop_during_inflight_download() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    server.set_chunk_delay(std::chrono::milliseconds(30));
    const std::filesystem::path external =
        fixture_directory("online-stop-external");
    ControlledRelease release = make_controlled_release("online-stop", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text =
        controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});

    // 大体积在途传输：确认停止确实发生在网络请求进行中。
    const std::filesystem::path large_path =
        output_root() / "online-stop-large.bin";
    write_file(large_path, std::string(512 * 1024, 'x'));
    release.zip_bytes = static_cast<std::uint64_t>(
        std::filesystem::file_size(large_path));
    release.zip_sha256 = sha256_file_hex(large_path);
    release.index_text =
        controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    server.publish(release.bundle_path, ReleaseBody{read_file(large_path), true});

    std::atomic<int> wake_count{0};
    const ULONGLONG started_at = GetTickCount64();
    {
        LanguageResourceServiceOptions options;
        options.companion_directory = release.companion;
        options.expected_by_resource = fixture_expected();
        options.preferred_locale = "es-419";
        options.release_source.index_url = release.index_url;
        options.release_source.repository = release.repository;
        options.release_source.release_tag = release.release_tag;
        options.release_source.bundle_url_prefix = release.bundle_prefix;
        LanguageResourceService service(options);
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        ResourceObserverLease observer_lease =
            port.observe([&wake_count]() { wake_count.fetch_add(1); });
        CHECK(static_cast<bool>(observer_lease));

        port.submit({ResourceRequestKind::fetch_release_catalog, L"", ""});
        CHECK(wait_until(10000, [&]() {
            return !port.snapshot().release_packs.empty();
        }));
        port.submit({ResourceRequestKind::download_release, L"", "es-419"});
        // 先确认下载真的在途：已经收到中间字节但尚未结束。
        CHECK(wait_until(30000, [&]() {
            const ResourceSnapshot view = port.snapshot();
            return view.download.running && view.download.received_bytes > 0;
        }));
        service.request_stop();
        // 停止后在途请求必须在既有约 30 秒界限内收尾。
        CHECK(wait_until(30000, [&]() {
            return !port.snapshot().download.running;
        }));
        const ResourceSnapshot stopped = port.snapshot();
        CHECK(stopped.download.stage == ResourceDownloadStage::failed);
        // 停止必须落在取消上：失败原因是固定的取消文案，既有选择不受影响。
        CHECK(stopped.download.failure_reason == L"下载已取消。");
    }
    // 端口与服务在这里析构：必须等到在途线程收尾，不能挂住。
    CHECK(GetTickCount64() - started_at < 30000);
    const int wakes_after_destroy = wake_count.load();
    Sleep(300);
    CHECK(wake_count.load() == wakes_after_destroy);
}

// 停止穿入第二次在线提交的启动窗口：前一个后台线程停在收尾观察回调里，
// 新提交已通过入口停止检查并等待旧线程 join；此时停止不得被随后的启动
// 清零覆盖，也不得发起整包请求或替换既有持久选择。
void test_online_stop_race_before_release_job_start() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::filesystem::path external =
        fixture_directory("online-start-stop-external");
    ControlledRelease release =
        make_controlled_release("online-start-stop", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text =
        controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    server.publish(release.bundle_path, ReleaseBody{read_file(release.zip_path), true});

    LanguageResourceServiceOptions options;
    options.companion_directory = release.companion;
    options.expected_by_resource = fixture_expected();
    options.release_source.index_url = release.index_url;
    options.release_source.repository = release.repository;
    options.release_source.release_tag = release.release_tag;
    options.release_source.bundle_url_prefix = release.bundle_prefix;

    std::wstring selected_before;
    {
        LanguageResourceService service(options);
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(wait_until(10000, [&]() {
            return port.snapshot().discovery_completed;
        }));
        port.submit({ResourceRequestKind::select_directory,
                     external.wstring(), "es-419"});
        CHECK(port.snapshot().selected_locale.has_value() &&
              *port.snapshot().selected_locale == "es-419");
        CHECK(port.snapshot().packs.size() == 1);
        if (port.snapshot().packs.empty()) {
            return;
        }
        selected_before = port.snapshot().packs.front().path;

        std::atomic<bool> gate_enabled{false};
        std::atomic<bool> callback_entered{false};
        std::atomic<bool> callback_released{false};
        ResourceObserverLease observer_lease = port.observe([&]() {
            if (!gate_enabled.load(std::memory_order_acquire)) {
                return;
            }
            const ResourceSnapshot observed = port.snapshot();
            if (observed.task.last_action != L"fetch_release_catalog" ||
                observed.task.running ||
                observed.download.stage != ResourceDownloadStage::succeeded) {
                return;
            }
            if (!gate_enabled.exchange(false, std::memory_order_acq_rel)) {
                return;
            }
            callback_entered.store(true, std::memory_order_release);
            const ULONGLONG deadline = GetTickCount64() + 10000;
            while (!callback_released.load(std::memory_order_acquire) &&
                   GetTickCount64() < deadline) {
                Sleep(1);
            }
        });
        CHECK(static_cast<bool>(observer_lease));

        gate_enabled.store(true, std::memory_order_release);
        port.submit({ResourceRequestKind::fetch_release_catalog, L"", ""});
        CHECK(wait_until(10000, [&]() {
            return callback_entered.load(std::memory_order_acquire);
        }));
        const std::uint64_t accepted_before =
            port.snapshot().task.accepted_count;

        std::thread second_submit([&]() {
            port.submit({ResourceRequestKind::download_release, L"", "es-419"});
        });
        CHECK(wait_until(10000, [&]() {
            return port.snapshot().task.accepted_count > accepted_before;
        }));

        const ULONGLONG stop_started = GetTickCount64();
        service.request_stop();
        CHECK(GetTickCount64() - stop_started < 1000);

        callback_released.store(true, std::memory_order_release);
        second_submit.join();

        const bool settled = wait_until(30000, [&]() {
            const ResourceSnapshot observed = port.snapshot();
            if (server.request_count(release.bundle_path) > 0) {
                return !observed.download.running &&
                       (observed.download.stage ==
                            ResourceDownloadStage::succeeded ||
                        observed.download.stage ==
                            ResourceDownloadStage::failed);
            }
            return !observed.task.running && !observed.download.running;
        });
        CHECK(settled);
        CHECK(server.request_count(release.bundle_path) == 0);
        CHECK(port.snapshot().packs.size() == 1);
        CHECK(port.snapshot().selected_locale.has_value() &&
              *port.snapshot().selected_locale == "es-419");
        if (!port.snapshot().packs.empty()) {
            CHECK(port.snapshot().packs.front().path == selected_before);
        }
    }

    LanguageResourceService reopened(options);
    ResourceServicePort reopened_port =
        reopened.create_port(GetModuleHandleW(nullptr));
    CHECK(wait_until(10000, [&]() {
        return reopened_port.snapshot().discovery_completed;
    }));
    CHECK(reopened_port.snapshot().packs.size() == 1);
    CHECK(reopened_port.snapshot().selected_locale.has_value() &&
          *reopened_port.snapshot().selected_locale == "es-419");
    if (!reopened_port.snapshot().packs.empty()) {
        CHECK(reopened_port.snapshot().packs.front().path == selected_before);
    }
    leonidaradio::resources::QueryResult retained;
    CHECK(reopened.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              retained) == ManagerError::none);
    CHECK(retained.ok());
}

// 停止发生在完整包取得成功后、持久关联/选择提交前：合并底层调用可以完成
// 内部快照安装，但服务不得再向管理器提交新的关联与选择；重开服务后旧选择
// 与旧 cue 仍保持一致。
void test_online_stop_race_before_persistent_commit() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::filesystem::path external =
        fixture_directory("online-commit-stop-external");
    ControlledRelease release =
        make_controlled_release("online-commit-stop", external);
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    release.index_text =
        controlled_index_text(release, release.bundle_prefix + "pack.es-419.zip");
    server.publish(release.index_path, ReleaseBody{release.index_text, true});
    server.publish(release.bundle_path, ReleaseBody{read_file(release.zip_path), true});

    LanguageResourceServiceOptions options;
    options.companion_directory = release.companion;
    options.expected_by_resource = fixture_expected();
    options.release_source.index_url = release.index_url;
    options.release_source.repository = release.repository;
    options.release_source.release_tag = release.release_tag;
    options.release_source.bundle_url_prefix = release.bundle_prefix;

    std::wstring selected_before;
    {
        LanguageResourceService service(options);
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(wait_until(10000, [&]() {
            return port.snapshot().discovery_completed;
        }));
        port.submit({ResourceRequestKind::select_directory,
                     external.wstring(), "es-419"});
        CHECK(port.snapshot().selected_locale.has_value() &&
              *port.snapshot().selected_locale == "es-419");
        CHECK(port.snapshot().packs.size() == 1);
        if (port.snapshot().packs.empty()) {
            return;
        }
        selected_before = port.snapshot().packs.front().path;

        port.submit({ResourceRequestKind::fetch_release_catalog, L"", ""});
        CHECK(wait_until(10000, [&]() {
            const ResourceSnapshot observed = port.snapshot();
            return !observed.release_packs.empty() &&
                   !observed.task.running;
        }));

        const std::filesystem::path target =
            release.companion / L"cache" / L"downloads" /
            L"pack.es-419.zip";
        std::error_code directory_error;
        std::filesystem::create_directories(target.parent_path(),
                                             directory_error);
        CHECK(!directory_error);
        ScopedNamedMutex target_latch(
            pack_download_target_lock_name(target));
        CHECK(static_cast<bool>(target_latch));
        if (!target_latch) {
            return;
        }

        port.submit({ResourceRequestKind::download_release, L"", "es-419"});
        CHECK(wait_until(30000, [&]() {
            const ResourceSnapshot observed = port.snapshot();
            return observed.download.running &&
                   observed.download.expected_bytes > 0 &&
                   observed.download.received_bytes >=
                       observed.download.expected_bytes;
        }));
        // 最终进度回调已返回；短暂等待确保下载线程越过回调后的取消检查，
        // 到达测试持有的公开下载目标互斥门闩。
        Sleep(250);

        const ULONGLONG stop_started = GetTickCount64();
        service.request_stop();
        CHECK(GetTickCount64() - stop_started < 1000);
        Sleep(100);
        CHECK(port.snapshot().download.running);
        CHECK(port.snapshot().download.stage ==
              ResourceDownloadStage::installing);

        target_latch.release();
        CHECK(wait_until(30000, [&]() {
            const ResourceSnapshot observed = port.snapshot();
            return !observed.download.running &&
                   (observed.download.stage ==
                        ResourceDownloadStage::succeeded ||
                    observed.download.stage ==
                        ResourceDownloadStage::failed);
        }));
        const ResourceSnapshot stopped = port.snapshot();
        CHECK(stopped.download.stage == ResourceDownloadStage::failed);
        CHECK(stopped.download.failure_reason == L"下载已取消。");
        CHECK(stopped.packs.size() == 1);
        CHECK(stopped.selected_locale.has_value() &&
              *stopped.selected_locale == "es-419");
        if (!stopped.packs.empty()) {
            CHECK(stopped.packs.front().path == selected_before);
        }
    }

    LanguageResourceService reopened(options);
    ResourceServicePort reopened_port =
        reopened.create_port(GetModuleHandleW(nullptr));
    CHECK(wait_until(10000, [&]() {
        return reopened_port.snapshot().discovery_completed;
    }));
    CHECK(reopened_port.snapshot().selected_locale.has_value() &&
          *reopened_port.snapshot().selected_locale == "es-419");
    bool old_selection_retained = false;
    for (const ResourcePackSnapshot& pack : reopened_port.snapshot().packs) {
        if (pack.selected && pack.path == selected_before) {
            old_selection_retained = true;
        }
    }
    CHECK(old_selection_retained);
    leonidaradio::resources::QueryResult retained;
    CHECK(reopened.query_selected_by_cue_id(
              "radio", "fictional_demo_radio_01", "demo_radio_01_c001",
              retained) == ManagerError::none);
    CHECK(retained.ok());
}

int main(int argc, char** argv) {
    if (argc > 1) {
        const std::string scenario = argv[1];
        if (scenario == "i16-check") {
            test_issue16_update_check_only();
            return failures != 0 ? 1 : 0;
        }
        if (scenario == "i16-update") {
            test_issue16_update_pack_survives_restart();
            return failures != 0 ? 1 : 0;
        }
        if (scenario == "i16-interrupt") {
            test_issue16_real_interruption_restart_keeps_old_revision();
            return failures != 0 ? 1 : 0;
        }
        if (scenario == "i16-reject") {
            test_issue16_corrupt_and_version_rejection_keeps_old_revision();
            return failures != 0 ? 1 : 0;
        }
        if (scenario == "i16-remove") {
            test_issue16_reinstall_and_remove();
            return failures != 0 ? 1 : 0;
        }
        if (scenario == "first-slice") {
            test_first_slice_create_port_and_snapshot();
        } else if (scenario == "directory") {
            test_directory_association_selection_unlink_and_persistence();
        } else if (scenario == "companion-path") {
            test_relative_and_empty_companion_directory_rejected_without_cwd_writes();
        } else if (scenario == "missing-identity") {
            test_missing_identity_diagnoses_without_self_fill();
        } else if (scenario == "official-v142") {
            if (!official_v142_opt_in_enabled()) {
                std::cout << "SKIP official-v142: set "
                             "LEONIDARADIO_RUNTIME_SERVICE_OFFICIAL_V142=1 to run "
                             "the real official v1.4.2 pack check\n";
                return 77;
            }
            test_official_v142_external_and_offline_zip_import();
        } else if (scenario == "invalid-packages") {
            test_invalid_corrupt_and_partial_packages_preserve_selection();
        } else if (scenario == "stop-concurrency") {
            test_stop_nonblocking_rejects_new_tasks_and_port_lifetime();
        } else if (scenario == "module-pin") {
            test_port_module_pin_keeps_dll_loaded_until_callbacks_destroyed();
        } else if (scenario == "controller-failure") {
            test_controller_failure_preserves_snapshot_and_recovers();
        } else if (scenario == "port-pin-reject") {
            test_port_creation_rejects_missing_module_pin();
        } else if (scenario == "online-release") {
            test_online_release_source_end_to_end();
        } else if (scenario == "online-retry") {
            test_online_release_retry_after_failure();
        } else if (scenario == "online-corrupt") {
            test_online_release_corrupt_bundle_keeps_selection();
        } else if (scenario == "online-version-mismatch") {
            test_online_release_version_mismatch_keeps_selection();
        } else if (scenario == "online-stop") {
            test_online_stop_during_inflight_download();
        } else if (scenario == "online-stop-before-start") {
            test_online_stop_race_before_release_job_start();
        } else if (scenario == "online-stop-before-commit") {
            test_online_stop_race_before_persistent_commit();
        } else {
            std::cerr << "unknown scenario " << scenario << '\n';
            return 2;
        }
    } else {
        const bool run_official_v142 = official_v142_opt_in_enabled();
        test_first_slice_create_port_and_snapshot();
        test_directory_association_selection_unlink_and_persistence();
        test_relative_and_empty_companion_directory_rejected_without_cwd_writes();
        test_missing_identity_diagnoses_without_self_fill();
        if (run_official_v142) {
            test_official_v142_external_and_offline_zip_import();
        } else {
            std::cout << "SKIP official-v142: set "
                         "LEONIDARADIO_RUNTIME_SERVICE_OFFICIAL_V142=1 to run "
                         "the real official v1.4.2 pack check\n";
        }
        test_invalid_corrupt_and_partial_packages_preserve_selection();
        test_stop_nonblocking_rejects_new_tasks_and_port_lifetime();
        test_port_module_pin_keeps_dll_loaded_until_callbacks_destroyed();
        test_controller_failure_preserves_snapshot_and_recovers();
        test_port_creation_rejects_missing_module_pin();
        test_online_release_source_end_to_end();
        test_online_release_retry_after_failure();
        test_online_release_corrupt_bundle_keeps_selection();
        test_online_release_version_mismatch_keeps_selection();
        test_online_stop_during_inflight_download();
        test_online_stop_race_before_release_job_start();
        test_online_stop_race_before_persistent_commit();
        test_issue16_update_check_only();
        test_issue16_update_pack_survives_restart();
        test_issue16_real_interruption_restart_keeps_old_revision();
        test_issue16_corrupt_and_version_rejection_keeps_old_revision();
        test_issue16_reinstall_and_remove();
        if (!run_official_v142) {
            std::cout << "PASS language_resource_service_tests "
                         "(official-v142 skipped: opt-in env not set)\n";
            return failures != 0 ? 1 : 0;
        }
    }
    if (failures != 0) {
        std::cerr << "FAILED " << failures << " checks\n";
        return 1;
    }
    std::cout << "PASS language_resource_service_tests\n";
    return 0;
}

