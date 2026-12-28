#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/resources/pack_download.hpp"
#include "leonidaradio/resources/release_catalog.hpp"
#include "leonidaradio/resources/subtitle_pack.hpp"
#include "leonidaradio/resources/windows_path.hpp"

#include "json.hpp"

#include <winsqlite/winsqlite3.h>

#include <Windows.h>
#include <bcrypt.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <miniz.h>

namespace {

using namespace leonidaradio::resources;

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

std::filesystem::path fixtures_dir() {
    return std::filesystem::canonical(
        std::filesystem::path(LEONIDARADIO_RESOURCES_FIXTURES_DIR));
}

std::string read_file_bytes(const std::filesystem::path& path) {
    std::ifstream input(extended_path(path), std::ios::binary);
    std::ostringstream contents;
    contents << input.rdbuf();
    return contents.str();
}

bool write_file_bytes(const std::filesystem::path& path,
                      const std::string& bytes) {
    std::error_code error;
    std::filesystem::create_directories(extended_path(path.parent_path()), error);
    std::ofstream output(extended_path(path),
                         std::ios::binary | std::ios::trunc);
    if (!output) {
        return false;
    }
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return output.good();
}

std::wstring random_hex(std::size_t bytes) {
    std::vector<unsigned char> random(bytes);
    if (BCryptGenRandom(nullptr, random.data(),
                        static_cast<ULONG>(random.size()),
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

std::filesystem::path make_run_root() {
    std::error_code error;
    const std::filesystem::path base = std::filesystem::weakly_canonical(
        std::filesystem::absolute(
            std::filesystem::path(LEONIDARADIO_TEST_OUTPUT_DIR)),
        error);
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

std::string sha256_bytes(std::string_view bytes) {
    HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                    nullptr, 0) != 0 ||
        algorithm == nullptr) {
        return {};
    }
    HANDLE hash = nullptr;
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) != 0 ||
        hash == nullptr) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return {};
    }
    const bool ok =
        BCryptHashData(hash,
                       reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                       static_cast<ULONG>(bytes.size()), 0) == 0;
    std::uint8_t digest[32] = {};
    const bool finalized =
        ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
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

// Official pack.<locale>.zip shape: one language directory holding pack.json
// and one SQLite file per resource.
std::string build_pack_zip(const std::filesystem::path& zip_path,
                            const std::string& locale,
                            const std::string& subtitle_revision,
                            const std::map<std::string, std::string>& resource_bytes) {
    std::map<std::string, std::string> entries;
    entries[locale + "/pack.json"] =
        "{\"schema_version\":1,\"locale\":\"" + locale +
        "\",\"native_name\":\"Demo Es\xC3\xB1ol\",\"pack_tier\":\"approved\"," +
        "\"subtitle_revision\":\"" + subtitle_revision +
        "\",\"updated_at\":\"2026-12-27T00:00:00Z\"}\n";
    for (const auto& [resource_id, bytes] : resource_bytes) {
        entries[locale + "/" + resource_id + ".sqlite"] = bytes;
    }

    mz_zip_archive archive = {};
    if (!mz_zip_writer_init_heap(&archive, 0, 4096)) {
        return {};
    }
    for (const auto& [name, contents] : entries) {
        if (!mz_zip_writer_add_mem(&archive, name.c_str(), contents.data(),
                                   contents.size(),
                                   static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION))) {
            mz_zip_writer_end(&archive);
            return {};
        }
    }
    void* buffer = nullptr;
    std::size_t size = 0;
    if (!mz_zip_writer_finalize_heap_archive(&archive, &buffer, &size)) {
        mz_zip_writer_end(&archive);
        return {};
    }
    mz_zip_writer_end(&archive);
    std::string bytes(static_cast<const char*>(buffer), size);
    mz_free(buffer);
    if (!write_file_bytes(zip_path, bytes)) {
        return {};
    }
    return bytes;
}

bool set_database_meta(const std::filesystem::path& database_path,
                       const std::string& key,
                       const std::string& value) {
    const std::string utf8_path = extended_path_utf8(database_path);
    if (utf8_path.empty()) {
        return false;
    }
    sqlite3* database = nullptr;
    if (sqlite3_open_v2(utf8_path.c_str(), &database,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX,
                        nullptr) != SQLITE_OK ||
        database == nullptr) {
        if (database != nullptr) {
            sqlite3_close_v2(database);
        }
        return false;
    }
    sqlite3_stmt* statement = nullptr;
    bool ok = sqlite3_prepare_v2(database,
                                 "UPDATE meta SET value = ? WHERE key = ?", -1,
                                 &statement, nullptr) == SQLITE_OK &&
              statement != nullptr;
    if (ok) {
        ok = sqlite3_bind_text(statement, 1, value.c_str(),
                               static_cast<int>(value.size()),
                               SQLITE_TRANSIENT) == SQLITE_OK &&
             sqlite3_bind_text(statement, 2, key.c_str(),
                               static_cast<int>(key.size()),
                               SQLITE_TRANSIENT) == SQLITE_OK &&
             sqlite3_step(statement) == SQLITE_DONE;
    }
    sqlite3_finalize(statement);
    sqlite3_close_v2(database);
    return ok;
}

constexpr const char* kDemoLocale = "es-419";
constexpr const char* kDemoAudioRevision = "demo-audio-rev-v1";
constexpr const char* kDemoSubtitleRevision = "1.4.2";
constexpr const char* kDemoTranslatedText =
    "Est\xC3\xA1s escuchando el turno nocturno.";

std::map<std::string, ExpectedIdentity> demo_expected_identities(
    bool include_music) {
    std::map<std::string, ExpectedIdentity> expected;
    expected.emplace("radio",
                     ExpectedIdentity{"radio", kDemoAudioRevision});
    if (include_music) {
        expected.emplace("music",
                         ExpectedIdentity{"music", kDemoAudioRevision});
    }
    return expected;
}

// Same shape as the official v1.4.2 index.json: schema_version, repository,
// release_tag and one pack row per resource, each row carrying null fields,
// coverage, bundle_zip and baseline.
std::string build_release_index(const std::string& locale,
                                 const std::string& bundle_url,
                                 const std::string& bundle_sha256,
                                 std::uintmax_t bundle_bytes,
                                 const std::string& subtitle_revision,
                                 const std::map<std::string, std::string>&
                                     audio_revisions) {
    std::string json =
        "{\"schema_version\":1,\"generated_at\":\"2026-12-24T00:00:00Z\","
        "\"repository\":\"liusihang/GTAVI-LocalizationPlus-Translations\","
        "\"release_tag\":\"v1.4.2\",\"packs\":[";
    bool first = true;
    for (const auto& [resource_id, audio_revision] : audio_revisions) {
        if (!first) {
            json += ",";
        }
        first = false;
        json += "{\"locale\":\"" + locale +
                "\",\"native_name\":\"Demo Es\xC3\xB1ol\",\"resource_id\":\"" +
                resource_id + "\",\"audio_revision\":\"" + audio_revision +
                "\",\"subtitle_revision\":\"" + subtitle_revision +
                "\",\"tier\":\"approved\",\"coverage\":{\"approved\":2,\"draft\":0,"
                "\"outdated\":0,\"untranslated\":0,\"total\":2},"
                "\"sqlite\":null,"
                "\"bundle_zip\":{\"filename\":\"pack." + locale +
                ".zip\",\"url\":\"" + bundle_url + "\",\"sha256\":\"" +
                bundle_sha256 + "\",\"bytes\":" +
                std::to_string(bundle_bytes) + "},"
                "\"srt_zip\":null,\"resource_revision\":1,"
                "\"structure_sha256\":\"" + std::string(64, 'a') +
                "\",\"baseline\":null,\"patches\":[]}";
    }
    json += "],\"update_format\":\"semver\",\"minimum_player_api\":\"1.0.0\","
            "\"locale_fallbacks\":[],\"locales\":[{\"locale\":\"" + locale +
            "\"}]}";
    return json;
}
struct ServeBody {
    std::string bytes;
    std::filesystem::path file;
    bool from_file = false;
};

// Controlled local release source: a real HTTP responder that can answer with
// in-memory bytes or with a file read from disk.
class LocalHttpServer {
public:
    LocalHttpServer(std::map<std::string, ServeBody> bodies,
                    std::chrono::milliseconds chunk_delay =
                        std::chrono::milliseconds{0},
                    int fail_first_requests = 0,
                    int http_status = 200)
        : bodies_(std::move(bodies)),
          chunk_delay_(chunk_delay),
          fail_first_requests_(fail_first_requests),
          http_status_(http_status) {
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
        thread_ = std::thread([this] { serve_loop(); });
    }

    ~LocalHttpServer() {
        stop_.store(true, std::memory_order_release);
        if (listener_ != INVALID_SOCKET) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        if (winsock_ready_) {
            WSACleanup();
        }
    }

    LocalHttpServer(const LocalHttpServer&) = delete;
    LocalHttpServer& operator=(const LocalHttpServer&) = delete;

    [[nodiscard]] int port() const noexcept { return port_; }
    [[nodiscard]] int request_count() const noexcept {
        return requests_.load(std::memory_order_acquire);
    }
    void set_body(const std::string& path, ServeBody body) {
        std::lock_guard<std::mutex> guard(bodies_mutex_);
        bodies_[path] = std::move(body);
    }

private:
    void serve_loop() {
        while (!stop_.load(std::memory_order_acquire)) {
            SOCKET client = accept(listener_, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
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
            ServeBody body;
            bool known = false;
            {
                std::lock_guard<std::mutex> guard(bodies_mutex_);
                const auto located = bodies_.find(path);
                if (located != bodies_.end()) {
                    body = located->second;
                    known = true;
                }
            }
            const int status = requests_.fetch_add(1, std::memory_order_acq_rel) <
                                       fail_first_requests_
                                   ? 503
                                   : http_status_;
            if (status != 200 || !known) {
                const std::string header =
                    "HTTP/1.1 " + std::to_string(status) + " " +
                    (status == 503 ? "Service Unavailable" : "Not Found") +
                    "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                send_all(client, header);
                closesocket(client);
                continue;
            }
            std::uintmax_t content_length = 0;
            std::string file_bytes;
            if (body.from_file) {
                std::error_code error;
                content_length =
                    std::filesystem::file_size(extended_path(body.file), error);
                if (error) {
                    closesocket(client);
                    continue;
                }
            } else {
                file_bytes = body.bytes;
                content_length = file_bytes.size();
            }
            const std::string header =
                "HTTP/1.1 200 OK\r\nContent-Length: " +
                std::to_string(content_length) +
                "\r\nConnection: close\r\n\r\n";
            send_all(client, header);
            if (body.from_file) {
                std::ifstream input(extended_path(body.file), std::ios::binary);
                std::vector<char> chunk(65536);
                while (input) {
                    input.read(chunk.data(),
                               static_cast<std::streamsize>(chunk.size()));
                    const std::streamsize count = input.gcount();
                    if (count <= 0) {
                        break;
                    }
                    send_all(client,
                             std::string(chunk.data(),
                                         static_cast<std::size_t>(count)));
                    if (chunk_delay_.count() > 0) {
                        std::this_thread::sleep_for(chunk_delay_);
                    }
                }
            } else {
                constexpr std::size_t kChunkSize = 512;
                for (std::size_t offset = 0; offset < file_bytes.size();
                     offset += kChunkSize) {
                    if (chunk_delay_.count() > 0) {
                        std::this_thread::sleep_for(chunk_delay_);
                    }
                    send_all(client, file_bytes.substr(offset, kChunkSize));
                }
            }
            closesocket(client);
        }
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

    std::map<std::string, ServeBody> bodies_;
    std::mutex bodies_mutex_;
    std::chrono::milliseconds chunk_delay_;
    int fail_first_requests_ = 0;
    int http_status_ = 200;
    std::atomic<int> requests_{0};
    SOCKET listener_ = INVALID_SOCKET;
    int port_ = 0;
    bool winsock_ready_ = false;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

struct FixtureCase {
    std::filesystem::path root;
    std::filesystem::path managed;
    std::filesystem::path companion;
    std::filesystem::path download_path;
};

FixtureCase make_case(const std::filesystem::path& run, const std::string& name) {
    FixtureCase fixture;
    fixture.root = run / name;
    fixture.managed = fixture.root / "managed" / "resources";
    fixture.companion = fixture.root / "companion";
    fixture.download_path = fixture.root / "downloads" / "pack.zip";
    std::error_code error;
    std::filesystem::create_directories(extended_path(fixture.managed), error);
    std::filesystem::create_directories(extended_path(fixture.companion), error);
    return fixture;
}

std::map<std::string, std::string> demo_resource_bytes(bool include_music) {
    std::map<std::string, std::string> bytes;
    bytes.emplace("radio",
                  read_file_bytes(fixtures_dir() /
                                  "official_demo_native_identity.sqlite"));
    if (include_music) {
        bytes.emplace("music",
                      read_file_bytes(fixtures_dir() /
                                      "official_demo_music_identity.sqlite"));
    }
    return bytes;
}

std::size_t count_snapshots(const std::filesystem::path& managed_root) {
    const std::filesystem::path snapshots =
        managed_root / "languages" / "snapshots";
    std::error_code error;
    if (!std::filesystem::is_directory(extended_path(snapshots), error) ||
        error) {
        return 0;
    }
    std::size_t count = 0;
    for (std::filesystem::directory_iterator iterator(
             extended_path(snapshots), error),
         end;
         !error && iterator != end; iterator.increment(error)) {
        ++count;
    }
    return count;
}

std::size_t count_staging(const std::filesystem::path& managed_root) {
    const std::filesystem::path staging = managed_root / "languages" / ".staging";
    std::error_code error;
    if (!std::filesystem::is_directory(extended_path(staging), error) || error) {
        return 0;
    }
    std::size_t count = 0;
    for (std::filesystem::directory_iterator iterator(extended_path(staging), error),
         end;
         !error && iterator != end; iterator.increment(error)) {
        ++count;
    }
    return count;
}

ReleasePack parse_pack_from_index(const std::string& index_json,
                                   const std::string& locale) {
    ReleaseCatalog catalog;
    expect(parse_release_catalog(index_json, catalog) == ReleaseCatalogError::none,
           "catalog: release index parses");
    const auto pack = find_release_pack(catalog, locale);
    expect(pack.has_value(), "catalog: locale pack found");
    return pack.value_or(ReleasePack{});
}
void test_release_catalog_matches_official_index_shape() {
    const std::map<std::string, std::string> audio_revisions{
        {"radio", "radio-rev-a"}, {"music", "music-rev-b"}};
    const std::string index_json = build_release_index(
        "zh-Hans",
        "https://github.com/example/releases/download/v1.4.2/pack.zh-Hans.zip",
        std::string(64, 'b'), 133460581, "1.4.2", audio_revisions);

    ReleaseCatalog catalog;
    expect(parse_release_catalog(index_json, catalog) == ReleaseCatalogError::none,
           "official shape: index parses");
    expect(catalog.repository == "liusihang/GTAVI-LocalizationPlus-Translations",
           "official shape: repository comes from index");
    expect(catalog.release_tag == "v1.4.2",
           "official shape: release tag comes from index");
    expect(catalog.packs.size() == 2,
           "official shape: one pack row per resource");

    const auto pack = find_release_pack(catalog, "zh-Hans");
    expect(pack.has_value(), "official shape: locale pack found");
    if (!pack.has_value()) {
        return;
    }
    expect(pack->subtitle_revision == "1.4.2",
           "official shape: independent subtitle revision comes from index");
    expect(pack->bundle.sha256 == std::string(64, 'b'),
           "official shape: independent bundle SHA-256 comes from index");
    expect(pack->bundle.bytes == 133460581,
           "official shape: independent bundle byte count comes from index");
    expect(pack->expected_by_resource.size() == 2,
           "official shape: every resource contributes an independent identity");
    expect(pack->expected_by_resource.at("radio").audio_revision == "radio-rev-a",
           "official shape: radio audio revision comes from index");

    ReleaseCatalog rejected;
    expect(parse_release_catalog("{\"schema_version\":2}", rejected) ==
               ReleaseCatalogError::invalid_schema,
           "official shape: unsupported schema version is rejected");
    expect(parse_release_catalog("not json", rejected) ==
               ReleaseCatalogError::invalid_json,
           "official shape: malformed index is rejected");
}

void test_download_install_progress_and_query() {
    const std::filesystem::path run = make_run_root();
    expect(!run.empty(), "success: unique run root");
    const FixtureCase fixture = make_case(run, "success");
    const std::map<std::string, std::string> resources = demo_resource_bytes(true);
    const std::string zip_bytes =
        build_pack_zip(fixture.root / "pack.es-419.zip", kDemoLocale,
                       kDemoSubtitleRevision, resources);
    expect(!zip_bytes.empty(), "success: fixture pack ZIP built");
    const std::string zip_sha256 = sha256_bytes(zip_bytes);

    LocalHttpServer server(
        {{"/v1.4.2/pack.es-419.zip", ServeBody{zip_bytes, {}, false}}},
        std::chrono::milliseconds{20});
    expect(server.port() > 0, "success: controlled release source listens");
    const std::string bundle_url =
        "http://127.0.0.1:" + std::to_string(server.port()) +
        "/v1.4.2/pack.es-419.zip";
    const std::string index_json = build_release_index(
        kDemoLocale, bundle_url, zip_sha256, zip_bytes.size(),
        kDemoSubtitleRevision,
        {{"radio", kDemoAudioRevision}, {"music", kDemoAudioRevision}});
    const ReleasePack pack = parse_pack_from_index(index_json, kDemoLocale);

    std::vector<DownloadProgress> progress_log;
    const DownloadResult result = download_and_install_pack(
        pack, fixture.download_path, fixture.managed, DownloadCancellation{},
        [&](const DownloadProgress& progress) {
            progress_log.push_back(progress);
        });

    expect(result.error == DownloadFailure::none,
           "success: production download and install: " + result.detail);
    expect(result.status_code == 200, "success: HTTP status reported");
    expect(result.bytes_received == zip_bytes.size(),
           "success: streamed byte count matches the release bundle");
    expect(result.installed.archive_sha256 == zip_sha256,
           "success: independent SHA-256 verified against the release index");
    expect(result.installed.snapshot_path ==
               fixture.managed / "languages" / "snapshots" / zip_sha256 /
                   kDemoLocale,
           "success: atomic snapshot lives under the managed resources root");
    expect(read_file_bytes(fixture.download_path) == zip_bytes,
           "success: downloaded file content equals the released bundle");

    bool saw_in_flight = false;
    for (const DownloadProgress& progress : progress_log) {
        if (progress.received_bytes > 0 &&
            progress.received_bytes < zip_bytes.size() &&
            progress.expected_bytes == zip_bytes.size()) {
            saw_in_flight = true;
            break;
        }
    }
    expect(saw_in_flight,
           "success: in-flight byte progress is observable before completion");
    expect(!progress_log.empty() &&
               progress_log.back().received_bytes == zip_bytes.size(),
           "success: final progress reaches the full byte count");
    expect(count_staging(fixture.managed) == 0,
           "success: no staging directory is left behind");

    LanguagePackManager manager(fixture.companion, demo_expected_identities(true));
    expect(manager.associate_directory(result.installed.snapshot_path) ==
               ManagerError::none,
           "success: manager associates the installed snapshot");
    expect(manager.select_pack(result.installed.snapshot_path) == ManagerError::none,
           "success: manager selects the installed snapshot");
    QueryResult query;
    expect(manager.query_by_cue_id("radio", "fictional_demo_radio_01",
                                   "demo_radio_01_c001", query) == ManagerError::none &&
               query.ok() &&
               query.cue->translated_text == kDemoTranslatedText,
           "success: actual subtitle query returns the translated cue");
}

void test_corrupt_bundle_is_rejected_without_install() {
    const std::filesystem::path run = make_run_root();
    expect(!run.empty(), "corrupt: unique run root");
    const FixtureCase fixture = make_case(run, "corrupt");
    const std::map<std::string, std::string> resources = demo_resource_bytes(false);
    const std::string zip_bytes =
        build_pack_zip(fixture.root / "pack.es-419.zip", kDemoLocale,
                       kDemoSubtitleRevision, resources);
    const std::string zip_sha256 = sha256_bytes(zip_bytes);

    std::string corrupted = zip_bytes;
    corrupted[corrupted.size() / 2] ^= 0x5a;
    LocalHttpServer server(
        {{"/v1.4.2/pack.es-419.zip", ServeBody{corrupted, {}, false}}});
    const std::string bundle_url =
        "http://127.0.0.1:" + std::to_string(server.port()) +
        "/v1.4.2/pack.es-419.zip";
    const std::string index_json = build_release_index(
        kDemoLocale, bundle_url, zip_sha256, zip_bytes.size(),
        kDemoSubtitleRevision, {{"radio", kDemoAudioRevision}});
    const ReleasePack pack = parse_pack_from_index(index_json, kDemoLocale);

    const DownloadResult result = download_and_install_pack(
        pack, fixture.download_path, fixture.managed);
    expect(result.error == DownloadFailure::hash_mismatch,
           "corrupt: damaged bundle is rejected by the independent SHA-256 check");
    expect(!result.detail.empty(),
           "corrupt: failure reason is observable by the player");
    expect(count_snapshots(fixture.managed) == 0,
           "corrupt: no snapshot is installed");
    expect(count_staging(fixture.managed) == 0,
           "corrupt: no staging directory is left behind");
}

void test_version_mismatch_is_rejected_without_install() {
    const std::filesystem::path run = make_run_root();
    expect(!run.empty(), "version: unique run root");
    const FixtureCase fixture = make_case(run, "version");

    const std::map<std::string, std::string> valid_resources =
        demo_resource_bytes(false);
    const std::string valid_zip_bytes =
        build_pack_zip(fixture.root / "valid-pack.es-419.zip", kDemoLocale,
                       kDemoSubtitleRevision, valid_resources);
    const std::string valid_zip_sha256 = sha256_bytes(valid_zip_bytes);
    LocalHttpServer valid_server(
        {{"/v1.4.2/pack.es-419.zip", ServeBody{valid_zip_bytes, {}, false}}});
    const std::string valid_url =
        "http://127.0.0.1:" + std::to_string(valid_server.port()) +
        "/v1.4.2/pack.es-419.zip";
    const ReleasePack valid_pack = parse_pack_from_index(
        build_release_index(kDemoLocale, valid_url, valid_zip_sha256,
                            valid_zip_bytes.size(), kDemoSubtitleRevision,
                            {{"radio", kDemoAudioRevision}}),
        kDemoLocale);
    const DownloadResult installed = download_and_install_pack(
        valid_pack, fixture.download_path, fixture.managed);
    expect(installed.error == DownloadFailure::none,
           "version: baseline pack installs before the rejected attempt: " +
               installed.detail);
    if (installed.error != DownloadFailure::none) {
        return;
    }

    LanguagePackManager manager(fixture.companion, demo_expected_identities(false));
    expect(manager.associate_directory(installed.installed.snapshot_path) ==
               ManagerError::none &&
               manager.select_pack(installed.installed.snapshot_path) ==
                   ManagerError::none,
           "version: baseline snapshot is selected before the rejected attempt");
    const auto selected_before = manager.snapshot().selected_path;
    expect(selected_before.has_value(),
           "version: baseline selection is observable");

    std::map<std::string, std::string> resources = valid_resources;
    const std::filesystem::path versioned_db = fixture.root / "radio-9.9.9.sqlite";
    expect(write_file_bytes(versioned_db, resources.at("radio")),
           "version: fixture database copy written");
    expect(set_database_meta(versioned_db, "subtitle_revision", "9.9.9"),
           "version: fixture database revision rewritten");
    resources["radio"] = read_file_bytes(versioned_db);

    const std::string zip_bytes =
        build_pack_zip(fixture.root / "pack.es-419.zip", kDemoLocale, "9.9.9",
                       resources);
    const std::string zip_sha256 = sha256_bytes(zip_bytes);
    LocalHttpServer server(
        {{"/v1.4.2/pack.es-419.zip", ServeBody{zip_bytes, {}, false}}});
    const std::string bundle_url =
        "http://127.0.0.1:" + std::to_string(server.port()) +
        "/v1.4.2/pack.es-419.zip";
    const std::string index_json = build_release_index(
        kDemoLocale, bundle_url, zip_sha256, zip_bytes.size(),
        kDemoSubtitleRevision, {{"radio", kDemoAudioRevision}});
    const ReleasePack pack = parse_pack_from_index(index_json, kDemoLocale);
    expect(pack.subtitle_revision == "1.4.2",
           "version: index declares the expected subtitle revision");

    const DownloadResult result = download_and_install_pack(
        pack, fixture.download_path, fixture.managed);
    expect(result.error == DownloadFailure::version_mismatch,
           "version: bundle revision disagreeing with the release index is rejected");
    expect(result.detail.find("subtitle_revision") != std::string::npos,
           "version: failure reason names the disagreeing revision field");
    expect(read_file_bytes(fixture.download_path) == valid_zip_bytes,
           "version: a failed install keeps the previous download target");
    expect(count_snapshots(fixture.managed) == 1,
           "version: a failed install keeps the existing snapshot");
    const auto selected_after = manager.snapshot().selected_path;
    expect(selected_after.has_value() && selected_before.has_value() &&
               *selected_after == *selected_before,
           "version: a failed install keeps the selected pack");
    QueryResult query;
    expect(manager.query_by_cue_id("radio", "fictional_demo_radio_01",
                                   "demo_radio_01_c001", query) ==
               ManagerError::none &&
               query.ok() &&
               query.cue->translated_text == kDemoTranslatedText,
           "version: the previous selection still answers subtitle queries");

    const std::filesystem::path fresh_target =
        fixture.root / "downloads" / "fresh.zip";
    const DownloadResult fresh_result = download_and_install_pack(
        pack, fresh_target, fixture.managed);
    expect(fresh_result.error == DownloadFailure::version_mismatch,
           "version: a mismatched pack is also rejected without an old target");
    expect(!std::filesystem::exists(extended_path(fresh_target)),
           "version: rollback removes a newly published file when no old target existed");
    expect(count_snapshots(fixture.managed) == 1,
           "version: the rollback attempt still keeps only the baseline snapshot");
}

void test_retry_after_transient_failure_keeps_previous_selection() {
    const std::filesystem::path run = make_run_root();
    expect(!run.empty(), "retry: unique run root");
    const FixtureCase fixture = make_case(run, "retry");
    const std::map<std::string, std::string> resources = demo_resource_bytes(false);
    const std::string zip_bytes =
        build_pack_zip(fixture.root / "pack.es-419.zip", kDemoLocale,
                       kDemoSubtitleRevision, resources);
    const std::string zip_sha256 = sha256_bytes(zip_bytes);

    LocalHttpServer server(
        {{"/v1.4.2/pack.es-419.zip", ServeBody{zip_bytes, {}, false}}},
        std::chrono::milliseconds{0}, 1);
    const std::string bundle_url =
        "http://127.0.0.1:" + std::to_string(server.port()) +
        "/v1.4.2/pack.es-419.zip";
    const std::string index_json = build_release_index(
        kDemoLocale, bundle_url, zip_sha256, zip_bytes.size(),
        kDemoSubtitleRevision, {{"radio", kDemoAudioRevision}});
    const ReleasePack pack = parse_pack_from_index(index_json, kDemoLocale);

    const DownloadResult first =
        download_and_install_pack(pack, fixture.download_path, fixture.managed);
    expect(first.error == DownloadFailure::http_status && first.status_code == 503,
           "retry: first attempt reports the HTTP failure");
    expect(first.detail.find("503") != std::string::npos,
           "retry: failure reason names the HTTP status");
    expect(server.request_count() == 1,
           "retry: first attempt reached the controlled release source");
    expect(count_snapshots(fixture.managed) == 0,
           "retry: failed attempt installs nothing");

    const DownloadResult second =
        download_and_install_pack(pack, fixture.download_path, fixture.managed);
    expect(second.error == DownloadFailure::none,
           "retry: second attempt succeeds through the same public entry: " +
               second.detail);
    expect(server.request_count() == 2,
           "retry: second attempt reached the controlled release source");
    expect(second.installed.archive_sha256 == zip_sha256,
           "retry: installed snapshot matches the independent expected hash");

    LanguagePackManager manager(fixture.companion, demo_expected_identities(false));
    expect(manager.associate_directory(second.installed.snapshot_path) ==
               ManagerError::none &&
               manager.select_pack(second.installed.snapshot_path) ==
                   ManagerError::none,
           "retry: installed snapshot becomes the selected pack");
    const auto selected_before = manager.snapshot().selected_path;
    expect(selected_before.has_value() &&
               *selected_before == second.installed.snapshot_path,
           "retry: manager reports the selected pack");

    const std::filesystem::path external_file =
        fixture.root / "external" / "keep.txt";
    expect(write_file_bytes(external_file, "player-owned"),
           "retry: external file written");

    std::string corrupted = zip_bytes;
    corrupted[corrupted.size() / 2] ^= 0x5a;
    LocalHttpServer broken_server(
        {{"/v1.4.2/pack.es-419.zip", ServeBody{corrupted, {}, false}}});
    ReleasePack broken_pack = pack;
    broken_pack.bundle.url =
        "http://127.0.0.1:" + std::to_string(broken_server.port()) +
        "/v1.4.2/pack.es-419.zip";
    const DownloadResult broken =
        download_and_install_pack(broken_pack, fixture.download_path, fixture.managed);
    expect(broken.error == DownloadFailure::hash_mismatch,
           "retry: a later failing attempt still reports its failure");

    const auto selected_after = manager.snapshot().selected_path;
    expect(selected_after.has_value() && selected_before.has_value() &&
               *selected_after == *selected_before,
           "retry: a failing attempt keeps the previously selected pack");
    expect(read_file_bytes(external_file) == "player-owned",
           "retry: a failing attempt keeps external files untouched");
    expect(count_snapshots(fixture.managed) == 1,
           "retry: a failing attempt keeps the installed snapshot");
    QueryResult query;
    expect(manager.query_by_cue_id("radio", "fictional_demo_radio_01",
                                   "demo_radio_01_c001", query) ==
               ManagerError::none &&
               query.ok(),
           "retry: the selected pack still answers subtitle queries");
}

void test_in_flight_cancellation_stops_the_download() {
    const std::filesystem::path run = make_run_root();
    expect(!run.empty(), "cancel: unique run root");
    const FixtureCase fixture = make_case(run, "cancel");
    const std::map<std::string, std::string> resources = demo_resource_bytes(false);
    const std::string zip_bytes =
        build_pack_zip(fixture.root / "pack.es-419.zip", kDemoLocale,
                       kDemoSubtitleRevision, resources);
    const std::string zip_sha256 = sha256_bytes(zip_bytes);

    LocalHttpServer server(
        {{"/v1.4.2/pack.es-419.zip", ServeBody{zip_bytes, {}, false}}},
        std::chrono::milliseconds{25});
    const std::string bundle_url =
        "http://127.0.0.1:" + std::to_string(server.port()) +
        "/v1.4.2/pack.es-419.zip";
    const std::string index_json = build_release_index(
        kDemoLocale, bundle_url, zip_sha256, zip_bytes.size(),
        kDemoSubtitleRevision, {{"radio", kDemoAudioRevision}});
    const ReleasePack pack = parse_pack_from_index(index_json, kDemoLocale);

    std::atomic<bool> cancel{false};
    std::atomic<bool> saw_in_flight{false};
    std::atomic<std::uintmax_t> observed_bytes{0};
    const DownloadResult aborted = download_and_install_pack(
        pack, fixture.download_path, fixture.managed, DownloadCancellation{&cancel},
        [&](const DownloadProgress& progress) {
            observed_bytes.store(progress.received_bytes, std::memory_order_release);
            if (progress.received_bytes > 0 &&
                progress.received_bytes < zip_bytes.size() &&
                progress.expected_bytes == zip_bytes.size()) {
                saw_in_flight.store(true, std::memory_order_release);
                cancel.store(true, std::memory_order_release);
            }
        });
    expect(aborted.error == DownloadFailure::cancelled,
           "cancel: in-flight cancellation stops the production download");
    expect(saw_in_flight.load(std::memory_order_acquire),
           "cancel: in-flight progress is observed before the cancellation");
    expect(observed_bytes.load(std::memory_order_acquire) < zip_bytes.size(),
           "cancel: the observed byte count stays below the full bundle size");
    expect(count_snapshots(fixture.managed) == 0,
           "cancel: a cancelled download installs nothing");
}

void test_concurrent_requests_to_same_target_use_independent_files() {
    const std::filesystem::path run = make_run_root();
    expect(!run.empty(), "concurrent: unique run root");
    const FixtureCase fixture = make_case(run, "concurrent");

    const std::string first_zip = build_pack_zip(
        fixture.root / "first-pack.es-419.zip", kDemoLocale,
        kDemoSubtitleRevision, demo_resource_bytes(false));
    const std::string second_zip = build_pack_zip(
        fixture.root / "second-pack.es-419.zip", kDemoLocale,
        kDemoSubtitleRevision, demo_resource_bytes(true));
    expect(!first_zip.empty() && !second_zip.empty(),
           "concurrent: two valid pack fixtures built");
    const std::string first_sha256 = sha256_bytes(first_zip);
    const std::string second_sha256 = sha256_bytes(second_zip);
    expect(first_sha256 != second_sha256,
           "concurrent: requests carry distinct independently verified archives");

    LocalHttpServer server(
        {{"/first.zip", ServeBody{first_zip, {}, false}},
         {"/second.zip", ServeBody{second_zip, {}, false}}});
    expect(server.port() > 0, "concurrent: controlled source listens");
    const std::string base_url =
        "http://127.0.0.1:" + std::to_string(server.port());
    const ReleasePack first_pack = parse_pack_from_index(
        build_release_index(kDemoLocale, base_url + "/first.zip", first_sha256,
                            first_zip.size(), kDemoSubtitleRevision,
                            {{"radio", kDemoAudioRevision}}),
        kDemoLocale);
    const ReleasePack second_pack = parse_pack_from_index(
        build_release_index(
            kDemoLocale, base_url + "/second.zip", second_sha256,
            second_zip.size(), kDemoSubtitleRevision,
            {{"radio", kDemoAudioRevision}, {"music", kDemoAudioRevision}}),
        kDemoLocale);

    std::mutex gate_mutex;
    std::condition_variable gate_changed;
    bool first_has_open_download = false;
    bool first_finished = false;
    bool release_first = false;
    bool second_finished = false;
    DownloadResult first_result;
    DownloadResult second_result;

    std::thread first([&] {
        first_result = download_and_install_pack(
            first_pack, fixture.download_path, fixture.managed,
            DownloadCancellation{},
            [&](const DownloadProgress& progress) {
                if (progress.received_bytes == 0) {
                    return;
                }
                std::unique_lock<std::mutex> lock(gate_mutex);
                first_has_open_download = true;
                gate_changed.notify_all();
                gate_changed.wait(lock, [&] { return release_first; });
            });
        std::lock_guard<std::mutex> lock(gate_mutex);
        first_finished = true;
        gate_changed.notify_all();
    });

    bool first_reached_gate = false;
    {
        std::unique_lock<std::mutex> lock(gate_mutex);
        first_reached_gate = gate_changed.wait_for(
            lock, std::chrono::seconds(10),
            [&] { return first_has_open_download || first_finished; });
        first_reached_gate =
            first_reached_gate && first_has_open_download;
        if (!first_has_open_download) {
            release_first = true;
            gate_changed.notify_all();
        }
    }
    expect(first_reached_gate,
           "concurrent: the first request reaches the open-file progress gate");
    if (!first_reached_gate) {
        first.join();
        return;
    }

    std::thread second([&] {
        second_result = download_and_install_pack(
            second_pack, fixture.download_path, fixture.managed);
        std::lock_guard<std::mutex> lock(gate_mutex);
        second_finished = true;
        gate_changed.notify_all();
    });

    bool second_completed_while_first_open = false;
    {
        std::unique_lock<std::mutex> lock(gate_mutex);
        second_completed_while_first_open = gate_changed.wait_for(
            lock, std::chrono::seconds(10),
            [&] { return second_finished; });
        release_first = true;
        gate_changed.notify_all();
    }
    first.join();
    second.join();

    expect(second_completed_while_first_open,
           "concurrent: the second request completes independently of the first open file");
    expect(first_result.error == DownloadFailure::none,
           "concurrent: the first request succeeds: " + first_result.detail);
    expect(second_result.error == DownloadFailure::none,
           "concurrent: the second request succeeds: " + second_result.detail);
    expect(first_result.installed.archive_sha256 == first_sha256,
           "concurrent: the first request installs its own verified archive");
    expect(second_result.installed.archive_sha256 == second_sha256,
           "concurrent: the second request installs its own verified archive");
    expect(count_snapshots(fixture.managed) == 2,
           "concurrent: both independently verified snapshots are installed");
    const std::string published = read_file_bytes(fixture.download_path);
    expect(published == first_zip || published == second_zip,
           "concurrent: the shared target is one complete verified archive");
    std::size_t download_entry_count = 0;
    std::error_code directory_error;
    for (std::filesystem::directory_iterator iterator(
             extended_path(fixture.download_path.parent_path()),
             directory_error),
         end;
         !directory_error && iterator != end; iterator.increment(directory_error)) {
        ++download_entry_count;
    }
    expect(!directory_error && download_entry_count == 1,
           "concurrent: no staging or backup file remains beside the final target");
}

std::optional<std::string> env_text(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return std::nullopt;
    }
    return std::string(value);
}
// Real read-only inputs: the official v1.4.2 index.json and pack.zh-Hans.zip.
// The controlled release source serves those exact files over loopback and the
// production entry point performs the download, verification and installation.
void test_real_official_v142_index_and_bundle() {
    const auto index_argument = env_text("LEONIDARADIO_DOWNLOAD_REAL_INDEX");
    const auto zip_argument = env_text("LEONIDARADIO_DOWNLOAD_REAL_ZIP");
    const auto sha_argument = env_text("LEONIDARADIO_DOWNLOAD_REAL_SHA256");
    if (!index_argument.has_value() && !zip_argument.has_value() &&
        !sha_argument.has_value()) {
        return;
    }
    expect(index_argument.has_value() && zip_argument.has_value() &&
               sha_argument.has_value(),
           "real official v1.4.2 test requires all three environment variables");
    if (!index_argument.has_value() || !zip_argument.has_value() ||
        !sha_argument.has_value()) {
        return;
    }

    const std::filesystem::path index_path(*index_argument);
    const std::filesystem::path zip_path(*zip_argument);
    constexpr std::string_view kExpectedIndexSha256 =
        "408958f4f9f8945d91608278428fa3662b774b8689a1c6d1f72a28374acb0bfb";
    constexpr std::uintmax_t kExpectedIndexSize = 21651;
    constexpr std::string_view kExpectedBundleSha256 =
        "01bf60dc66a1b78335cf7f2ce26a161d2141403252ea1d03ee1e20b107c2ca58";
    constexpr std::uintmax_t kExpectedBundleSize = 133460581;

    const std::string index_bytes = read_file_bytes(index_path);
    expect(index_bytes.size() == kExpectedIndexSize,
           "real official: index size matches the fixed release artifact");
    expect(sha256_bytes(index_bytes) == kExpectedIndexSha256,
           "real official: index SHA-256 matches the fixed release artifact");

    ReleaseCatalog catalog;
    expect(parse_release_catalog(index_bytes, catalog) == ReleaseCatalogError::none,
           "real official: the production parser accepts the real v1.4.2 index");
    expect(catalog.release_tag == "v1.4.2",
           "real official: release tag comes from the real index");
    expect(catalog.packs.size() == 15,
           "real official: the real index carries every released resource row");
    const auto real_pack = find_release_pack(catalog, "zh-Hans");
    expect(real_pack.has_value(), "real official: zh-Hans pack found");
    if (!real_pack.has_value()) {
        return;
    }
    expect(real_pack->bundle.sha256 == kExpectedBundleSha256,
           "real official: index declares the fixed bundle SHA-256");
    expect(real_pack->bundle.bytes == kExpectedBundleSize,
           "real official: index declares the fixed bundle byte count");
    expect(real_pack->expected_by_resource.size() == 4,
           "real official: index declares four independent resource identities");
    expect(real_pack->subtitle_revision == "1.4.2",
           "real official: index declares the subtitle revision");

    const std::filesystem::path run = make_run_root();
    expect(!run.empty(), "real official: unique run root");
    const FixtureCase fixture = make_case(run, "real-v142");

    LocalHttpServer server(
        {{"/v1.4.2/pack.zh-Hans.zip", ServeBody{{}, zip_path, true}}});
    expect(server.port() > 0, "real official: controlled source listens");
    const std::string bundle_url =
        "http://127.0.0.1:" + std::to_string(server.port()) +
        "/v1.4.2/pack.zh-Hans.zip";
    const std::string upstream_url =
        "https://github.com/liusihang/GTAVI-LocalizationPlus-Translations/"
        "releases/download/v1.4.2/pack.zh-Hans.zip";
    std::string served_index = index_bytes;
    const std::size_t url_position = served_index.find(upstream_url);
    expect(url_position != std::string::npos,
           "real official: the real index carries the upstream bundle URL");
    if (url_position == std::string::npos) {
        return;
    }
    std::size_t replaced = 0;
    for (std::size_t position = served_index.find(upstream_url);
         position != std::string::npos;
         position = served_index.find(upstream_url, position + bundle_url.size())) {
        served_index.replace(position, upstream_url.size(), bundle_url);
        ++replaced;
    }
    expect(replaced == 4,
           "real official: every zh-Hans resource row points at the controlled source");
    server.set_body("/v1.4.2/index.json", ServeBody{served_index, {}, false});

    const std::filesystem::path index_target = fixture.root / "index.json";
    std::atomic<bool> index_progress{false};
    const DownloadResult index_result = download_release_catalog(
        "http://127.0.0.1:" + std::to_string(server.port()) + "/v1.4.2/index.json",
        index_target, DownloadCancellation{},
        [&](const DownloadProgress& progress) {
            if (progress.received_bytes > 0) {
                index_progress.store(true, std::memory_order_release);
            }
        });
    expect(index_result.error == DownloadFailure::none,
           "real official: index downloads from the controlled source: " +
               index_result.detail);
    expect(index_progress.load(std::memory_order_acquire),
           "real official: index download reports progress");
    expect(read_file_bytes(index_target) == served_index,
           "real official: the served index is stored byte for byte");

    ReleaseCatalog served_catalog;
    expect(parse_release_catalog(read_file_bytes(index_target), served_catalog) ==
               ReleaseCatalogError::none,
           "real official: the served index parses");
    const auto served_pack = find_release_pack(served_catalog, "zh-Hans");
    expect(served_pack.has_value(), "real official: served index exposes zh-Hans");
    if (!served_pack.has_value()) {
        return;
    }
    expect(served_pack->bundle.url == bundle_url,
           "real official: the served index points at the controlled source");
    expect(served_pack->bundle.sha256 == kExpectedBundleSha256,
           "real official: the served index still declares the official SHA-256");

    std::atomic<std::uintmax_t> last_bytes{0};
    const DownloadResult result = download_and_install_pack(
        *served_pack, fixture.download_path, fixture.managed, DownloadCancellation{},
        [&](const DownloadProgress& progress) {
            last_bytes.store(progress.received_bytes, std::memory_order_release);
        });
    expect(result.error == DownloadFailure::none,
           "real official: the full language bundle downloads and installs: " +
               result.detail);
    if (result.error != DownloadFailure::none) {
        return;
    }
    expect(result.bytes_received == kExpectedBundleSize,
           "real official: the streamed byte count matches the released bundle");
    expect(last_bytes.load(std::memory_order_acquire) == kExpectedBundleSize,
           "real official: progress reaches the full bundle size");
    expect(result.installed.archive_sha256 == kExpectedBundleSha256,
           "real official: the installed snapshot matches the released SHA-256");
    expect(result.installed.pack.resources.size() == 4,
           "real official: the installed snapshot carries all four resources");
    expect(result.installed.pack.subtitle_revision == "1.4.2",
           "real official: the installed snapshot matches the indexed revision");

    LanguagePackManager manager(fixture.companion, served_pack->expected_by_resource);
    expect(manager.associate_directory(result.installed.snapshot_path) ==
               ManagerError::none &&
               manager.select_pack(result.installed.snapshot_path) ==
                   ManagerError::none,
           "real official: the installed snapshot becomes selectable");
    QueryResult query;
    expect(manager.query_by_cue_id(
               "radio", "audio_1141c7000_00000000_007e6f88",
               "radio_audio_1141c7000_00000000_007e6f88_c0001", query) ==
               ManagerError::none &&
               query.ok() && !query.cue->translated_text.empty(),
           "real official: an actual cue query returns the official translation");

    const std::string bundle_after = read_file_bytes(zip_path);
    expect(bundle_after.size() == kExpectedBundleSize &&
               sha256_bytes(bundle_after) == kExpectedBundleSha256,
           "real official: the release bundle source stays read-only");
    expect(read_file_bytes(index_path).size() == kExpectedIndexSize &&
               sha256_bytes(read_file_bytes(index_path)) == kExpectedIndexSha256,
           "real official: the release index source stays read-only");
}

}  // namespace

int main() {
    test_release_catalog_matches_official_index_shape();
    test_download_install_progress_and_query();
    test_corrupt_bundle_is_rejected_without_install();
    test_version_mismatch_is_rejected_without_install();
    test_retry_after_transient_failure_keeps_previous_selection();
    test_in_flight_cancellation_stops_the_download();
    test_concurrent_requests_to_same_target_use_independent_files();
    test_real_official_v142_index_and_bundle();
    std::cout << (failures == 0 ? "PASS download_install_tests\n"
                                : "FAIL download_install_tests\n");
    return failures == 0 ? 0 : 1;
}
