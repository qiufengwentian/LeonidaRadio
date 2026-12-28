#include "runtime/language_resource_service.hpp"
#include "runtime/supported_resource_identity.hpp"
#include "leonidaradio/resources/windows_path.hpp"
#include "leonidaradio/settings/resource_service_port.hpp"
#include "leonidaradio/settings/settings.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace leonidaradio::settings;
using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::runtime::LanguageResourceService;
using leonidaradio::runtime::LanguageResourceServiceOptions;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "CHECK failed at %d: %s\n", line, expression);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

fs::path source_root() {
#ifdef LEONIDARADIO_ONBOARDING_SOURCE_DIR
    return fs::path(LEONIDARADIO_ONBOARDING_SOURCE_DIR);
#else
    return {};
#endif
}

fs::path output_root() {
#ifdef LEONIDARADIO_ONBOARDING_OUTPUT_DIR
    const char* env = std::getenv("LEONIDARADIO_ONBOARDING_OUTPUT_DIR");
    const fs::path from_env = env != nullptr && *env != '\0'
        ? fs::path(env) : fs::path();
    return from_env.empty() ? fs::path(LEONIDARADIO_ONBOARDING_OUTPUT_DIR) : from_env;
#else
    return {};
#endif
}

std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring output(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
            output.data(), size) <= 0) {
        return {};
    }
    return output;
}

void write_file(const fs::path& path, const std::string& content) {
    const fs::path extended = leonidaradio::resources::extended_path(path);
    fs::create_directories(leonidaradio::resources::extended_path(path.parent_path()));
    std::ofstream output(extended, std::ios::binary | std::ios::trunc);
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    CHECK(output.good());
}

std::string read_file(const fs::path& path) {
    std::ifstream input(leonidaradio::resources::extended_path(path),
                        std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input),
                       std::istreambuf_iterator<char>());
}

std::map<std::string, ExpectedIdentity> fixture_expected() {
    return {
        {"radio", ExpectedIdentity{"radio", "demo-audio-rev-v1"}},
        {"music", ExpectedIdentity{"music", "demo-audio-rev-v1"}},
    };
}

fs::path make_pack(
    const fs::path& directory,
    const std::string& locale,
    const std::string& subtitle_revision,
    bool include_music = true) {
    const auto extended = [](const fs::path& path) {
        return leonidaradio::resources::extended_path(path);
    };
    fs::create_directories(extended(directory));
    const fs::path fixtures = source_root() / "native" / "resources" / "tests" / "fixtures";
    fs::copy_file(
        extended(fixtures / "official_demo_native_identity.sqlite"),
        extended(directory / "radio.sqlite"),
        fs::copy_options::overwrite_existing);
    if (include_music) {
        fs::copy_file(
            extended(fixtures / "official_demo_music_identity.sqlite"),
            extended(directory / "music.sqlite"),
            fs::copy_options::overwrite_existing);
    }
    write_file(
        directory / "pack.json",
        "{\"schema_version\":1,\"locale\":\"" + locale + "\","
        "\"subtitle_revision\":\"" + subtitle_revision + "\","
        "\"updated_at\":\"2026-12-27T00:00:00Z\"}\n");
    fs::create_directories(extended(directory / "catalog"));
    fs::copy(
        extended(fixtures / "catalog" / "radio"),
        extended(directory / "catalog" / "radio"),
        fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    return directory;
}

template <typename Predicate>
bool wait_until(std::uint32_t timeout_ms, Predicate&& predicate) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        if (predicate()) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            return false;
        }
        Sleep(10);
    }
}

struct ScenarioRoot {
    fs::path root;

    explicit ScenarioRoot(const std::string& name) {
        std::error_code error;
        root = fs::weakly_canonical(output_root(), error) /
               ("onboarding-" + name + "-" + std::to_string(GetCurrentProcessId()));
        fs::remove_all(root, error);
        fs::create_directories(root, error);
        root = fs::weakly_canonical(root, error);
    }

    ~ScenarioRoot() {
        std::error_code error;
        fs::remove_all(root, error);
    }
};

LanguageResourceServiceOptions service_options(
    const fs::path& companion,
    const std::string& preferred_locale = "zh-Hans",
    const std::map<std::string, ExpectedIdentity>& expected = fixture_expected()) {
    LanguageResourceServiceOptions options;
    options.companion_directory = companion;
    options.expected_by_resource = expected;
    options.preferred_locale = preferred_locale;
    return options;
}

void test_first_start_discovers_bundled_pack() {
    ScenarioRoot scenario("first-start");
    const fs::path companion = scenario.root / "LeonidaRadio";
    const fs::path resources = companion / "resources";
    const fs::path pack = make_pack(resources / "es-419", "es-419", "1.4.2");

    LanguageResourceService service(service_options(companion, "es-419"));
    CHECK(wait_until(10000, [&]() {
        const ResourceSnapshot snapshot = service.snapshot();
        return snapshot.discovery_completed;
    }));
    const ResourceSnapshot snapshot = service.snapshot();
    const bool has_single_pack = snapshot.packs.size() == 1;
    CHECK(has_single_pack);
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    if (has_single_pack) {
        const bool selected_fixture_locale = snapshot.selected_locale.has_value() &&
                                             *snapshot.selected_locale == "es-419";
        CHECK(selected_fixture_locale);
        if (selected_fixture_locale) {
            CHECK(snapshot.packs.front().selected);
            CHECK(snapshot.packs.front().path == pack.wstring());
        }
        CHECK(snapshot.discovery_completed);
        CHECK(snapshot.discovery.stage == ResourceDiscoveryStage::completed);
        CHECK(snapshot.discovery.candidates_visited >= 1);
        CHECK(snapshot.discovery.errors_ignored == 0);

        leonidaradio::resources::QueryResult query;
        const auto error = service.query_selected_at_time(
            "radio", "fictional_demo_radio_01", 0.0, query);
        CHECK(error == leonidaradio::resources::ManagerError::none);
        if (error == leonidaradio::resources::ManagerError::none) {
            CHECK(query.ok() && query.cue.has_value() && !query.cue->cue_id.empty());
        }
    } else {
        std::wcerr << L"DIAG stage=" << static_cast<int>(snapshot.discovery.stage)
                   << L" visited=" << snapshot.discovery.candidates_visited
                   << L" links=" << snapshot.discovery.links_skipped
                   << L" errors=" << snapshot.discovery.errors_ignored
                   << L" last_error=" << snapshot.discovery.last_error
                   << L" status=" << snapshot.status_message
                   << L" companion=" << companion.wstring() << L"\n";
        std::error_code probe;
        const fs::path pack_json = pack / "pack.json";
        std::wcerr << L"PROBE resources="
                   << fs::is_directory(resources, probe)
                   << L" pack=" << fs::is_directory(pack, probe)
                   << L" pack.json=" << fs::is_regular_file(pack_json, probe)
                   << L" radio=" << fs::is_regular_file(pack / "radio.sqlite", probe)
                   << L" music=" << fs::is_regular_file(pack / "music.sqlite", probe)
                   << L" attr=" << GetFileAttributesW(pack_json.wstring().c_str())
                   << L"\n";
        for (const auto& entry : snapshot.packs) {
            std::wcerr << L"PACK locale=" << entry.locale.c_str()
                       << L" path=" << entry.path << L"\n";
        }
        for (const auto& item : fs::directory_iterator(companion, probe)) {
            std::wcerr << L"COMPANION item=" << item.path().wstring() << L"\n";
        }
    }
}

const ResourcePackSnapshot* selected_pack(const ResourceSnapshot& snapshot) {
    for (const ResourcePackSnapshot& pack : snapshot.packs) {
        if (pack.selected) {
            return &pack;
        }
    }
    return nullptr;
}

void test_external_disappearance_preserves_selection_and_fails_closed() {
    ScenarioRoot scenario("external-disappearance");
    const fs::path companion = scenario.root / "LeonidaRadio";
    const fs::path external = scenario.root / "readonly-external";
    make_pack(external, "es-419", "1.4.2");
    const std::string radio_before = read_file(external / "radio.sqlite");
    const std::string manifest_before = read_file(external / "pack.json");

    {
        LanguageResourceService seed(service_options(companion, "es-419"));
        ResourceServicePort port = seed.create_port(GetModuleHandleW(nullptr));
        CHECK(static_cast<bool>(port.submit));
        if (port.submit) {
            port.submit({ResourceRequestKind::select_directory, external.wstring(), "es-419"});
        }
        CHECK(wait_until(10000, [&]() { return port.snapshot().discovery_completed; }));
        const ResourceSnapshot seeded = port.snapshot();
        const ResourcePackSnapshot* selected = selected_pack(seeded);
        CHECK(selected != nullptr);
        if (selected != nullptr) {
            CHECK(fs::path(selected->path).lexically_normal() == external.lexically_normal());
            CHECK(selected->external_readonly);
        }
        seed.request_stop();
    }

    const fs::path bundled = companion / "resources" / "es-419";
    make_pack(bundled, "es-419", "1.4.2");
    const std::string state_before =
        read_file(companion / "language_pack_state.json");
    CHECK(!state_before.empty());
    for (int index = 0; index < 300; ++index) {
        fs::create_directories(
            companion / "resources" / ("noise-locale-" + std::to_string(index)));
    }

    {
        LanguageResourceService service(service_options(companion, "es-419"));
        // 让后台遍历耗时可观察，并在它进入 manager 操作前移走外部只读目录。
        const fs::path disappeared = scenario.root / "readonly-external-moved";
        std::error_code rename_error;
        fs::rename(external, disappeared, rename_error);
        CHECK(!rename_error);
        CHECK(wait_until(10000, [&]() { return service.snapshot().discovery_completed; }));

        const ResourceSnapshot after = service.snapshot();
        const ResourcePackSnapshot* selected = selected_pack(after);
        CHECK(selected != nullptr);
        if (selected != nullptr) {
            CHECK(fs::path(selected->path).lexically_normal() == external.lexically_normal());
            CHECK(selected->external_readonly);
        }
        CHECK(after.selected_locale.has_value() && *after.selected_locale == "es-419");
        CHECK(read_file(disappeared / "radio.sqlite") == radio_before);
        CHECK(read_file(disappeared / "pack.json") == manifest_before);
        CHECK(read_file(companion / "language_pack_state.json") == state_before);

        leonidaradio::resources::QueryResult query;
        const auto error = service.query_selected_at_time(
            "radio", "fictional_demo_radio_01", 0.0, query);
        CHECK(error != leonidaradio::resources::ManagerError::none);
        CHECK(!query.ok());
        service.request_stop();
    }

    {
        LanguageResourceService restarted(service_options(companion, "es-419"));
        CHECK(wait_until(10000, [&]() {
            return restarted.snapshot().discovery_completed;
        }));
        const ResourceSnapshot snapshot = restarted.snapshot();
        CHECK(snapshot.availability == ResourceServiceAvailability::ready);
        CHECK(selected_pack(snapshot) == nullptr);
        CHECK(read_file(companion / "language_pack_state.json") == state_before);
        leonidaradio::resources::QueryResult query;
        const auto error = restarted.query_selected_at_time(
            "radio", "fictional_demo_radio_01", 0.0, query);
        CHECK(error != leonidaradio::resources::ManagerError::none);
        CHECK(!query.ok());
        restarted.request_stop();
    }
}

void test_missing_offline_and_later_guidance() {
    ScenarioRoot scenario("missing-offline");
    const fs::path companion = scenario.root / "LeonidaRadio";
    LanguageResourceService service(service_options(companion, "en-US"));
    CHECK(wait_until(5000, [&]() {
        return service.snapshot().discovery_completed;
    }));
    const ResourceSnapshot snapshot = service.snapshot();
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    CHECK(snapshot.packs.empty());
    CHECK(snapshot.discovery.stage == ResourceDiscoveryStage::missing);
    CHECK(snapshot.discovery_completed);
    CHECK(snapshot.discovery.errors_ignored == 0);
    CHECK(snapshot.discovery.links_skipped == 0);
    CHECK(!snapshot.selected_locale.has_value());
    CHECK(snapshot.guidance.download_url.find(L"v1.4.2") != std::wstring::npos);
    CHECK(snapshot.guidance.allow_select_directory);
    CHECK(snapshot.guidance.allow_offline_import);
    CHECK(snapshot.guidance.allow_later);
    CHECK(!fs::exists(companion / "resources"));
    CHECK(!fs::exists(companion / "language_pack_state.json"));

    ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
    CHECK(static_cast<bool>(port.submit));
    if (port.submit) {
        port.submit({ResourceRequestKind::refresh, L"", ""});
        const ResourceSnapshot refreshed = port.snapshot();
        CHECK(refreshed.discovery.stage == ResourceDiscoveryStage::missing);
        CHECK(refreshed.packs.empty());
        CHECK(refreshed.task.completed_count == 1);
    }
    service.request_stop();
}

void test_stop_is_nonblocking_and_worker_joins_with_port_lifetime() {
    ScenarioRoot scenario("stop");
    const fs::path companion = scenario.root / "LeonidaRadio";
    const fs::path resources = companion / "resources";
    for (int index = 0; index < 240; ++index) {
        fs::create_directories(
            resources / ("scan-locale-" + std::to_string(index)));
    }
    const fs::path digests = resources / "languages" / "snapshots";
    for (int index = 0; index < 160; ++index) {
        std::string digest(64, 'a');
        digest[0] = static_cast<char>('0' + (index % 10));
        digest[1] = static_cast<char>('a' + (index / 10) % 6);
        fs::create_directories(digests / digest / "es-419");
    }

    auto service = std::make_unique<LanguageResourceService>(
        service_options(companion, "es-419"));
    ResourceServicePort port = service->create_port(GetModuleHandleW(nullptr));
    CHECK(port.module_pin.handle != nullptr);

    const auto stop_start = std::chrono::steady_clock::now();
    service->request_stop();
    const auto stop_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - stop_start);
    CHECK(stop_elapsed.count() < 1000);
    CHECK(service->stopped());

    const ResourceSnapshot stopped_snapshot = port.snapshot();
    CHECK(stopped_snapshot.availability == ResourceServiceAvailability::ready);
    leonidaradio::resources::QueryResult stopped_query;
    CHECK(service->query_selected_at_time(
              "radio", "fictional_demo_radio_01", 0.0, stopped_query) ==
          leonidaradio::resources::ManagerError::invalid_state);
    CHECK(!stopped_query.ok());

    const auto reject_start = std::chrono::steady_clock::now();
    port.submit({ResourceRequestKind::refresh, L"", ""});
    const auto reject_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - reject_start);
    CHECK(reject_elapsed.count() < 1000);
    CHECK(port.snapshot().task.stop_rejected_count >= 1);

    {
        ResourceServicePort copy = port;
        CHECK(copy.module_pin.handle == port.module_pin.handle);
    }
    port = ResourceServicePort{};
    CHECK(port.module_pin.handle == nullptr);

    const auto join_start = std::chrono::steady_clock::now();
    service.reset();
    const auto join_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - join_start);
    CHECK(join_elapsed.count() < 2000);
}

void test_reparse_ancestor_is_not_followed() {
    ScenarioRoot scenario("reparse-ancestor");
    const fs::path companion = scenario.root / "LeonidaRadio";
    const fs::path resources = companion / "resources";
    const fs::path outside_languages = scenario.root / "outside-languages";
    const std::string digest(64, 'a');
    const fs::path outside_pack =
        outside_languages / "snapshots" / digest / "es-419";
    make_pack(outside_pack, "es-419", "1.4.2");
    const std::string radio_before = read_file(outside_pack / "radio.sqlite");
    const std::string manifest_before = read_file(outside_pack / "pack.json");

    fs::create_directories(leonidaradio::resources::extended_path(resources));
    std::error_code link_error;
    fs::create_directory_symlink(
        leonidaradio::resources::extended_path(outside_languages),
        leonidaradio::resources::extended_path(resources / "languages"),
        link_error);
    if (link_error) {
        std::wcerr << L"SKIP reparse-ancestor: directory symlink unavailable: "
                   << link_error.message().c_str() << L"\n";
        return;
    }

    LanguageResourceService service(service_options(companion, "es-419"));
    CHECK(wait_until(5000, [&]() {
        return service.snapshot().discovery_completed;
    }));
    const ResourceSnapshot snapshot = service.snapshot();
    CHECK(snapshot.packs.empty());
    CHECK(snapshot.discovery.stage == ResourceDiscoveryStage::missing);
    CHECK(snapshot.discovery.links_skipped >= 1);
    CHECK(read_file(outside_pack / "radio.sqlite") == radio_before);
    CHECK(read_file(outside_pack / "pack.json") == manifest_before);
}

void test_extended_length_companion_path_discovers_pack() {
    ScenarioRoot scenario("extended-path");
    fs::path companion = scenario.root / L"LeonidaRadio";
    for (int index = 0; index < 6; ++index) {
        companion = companion /
                    (L"long-path-segment-" + std::to_wstring(index) + L"-" +
                     std::wstring(32, static_cast<wchar_t>(L'a' + index)));
    }
    companion = companion / L"LeonidaRadio";
    CHECK(companion.wstring().size() > 260);
    const fs::path pack = make_pack(
        companion / L"resources" / L"es-419", "es-419", "1.4.2");

    LanguageResourceService service(service_options(companion, "es-419"));
    CHECK(wait_until(5000, [&]() {
        return service.snapshot().discovery_completed;
    }));
    const ResourceSnapshot snapshot = service.snapshot();
    const bool has_pack = snapshot.packs.size() == 1;
    CHECK(has_pack);
    if (has_pack) {
        const fs::path reported =
            leonidaradio::resources::plain_path(fs::path(snapshot.packs.front().path));
        CHECK(reported.lexically_normal() == pack.lexically_normal());
        CHECK(snapshot.packs.front().selected);
    }
    CHECK(snapshot.selected_locale.has_value() &&
          *snapshot.selected_locale == "es-419");
    leonidaradio::resources::QueryResult query;
    CHECK(service.query_selected_at_time(
              "radio", "fictional_demo_radio_01", 0.0, query) ==
          leonidaradio::resources::ManagerError::none);
}

void test_automatic_discovery_does_not_override_user_selection() {
    ScenarioRoot scenario("user-selection");
    const fs::path companion = scenario.root / "LeonidaRadio";
    const fs::path bundled = companion / "resources" / "es-419";
    const fs::path external = scenario.root / "user-choice";
    make_pack(bundled, "es-419", "1.4.2");
    make_pack(external, "es-419", "1.4.2");
    for (int index = 0; index < 120; ++index) {
        fs::create_directories(
            companion / "resources" / ("scan-locale-" + std::to_string(index)));
    }

    {
        LanguageResourceService service(service_options(companion, "es-419"));
        ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
        CHECK(static_cast<bool>(port.submit));
        if (port.submit) {
            port.submit(
                {ResourceRequestKind::select_directory, external.wstring(), "es-419"});
        }
        CHECK(wait_until(10000, [&]() {
            const ResourceSnapshot snapshot = port.snapshot();
            return snapshot.discovery_completed &&
                   selected_pack(snapshot) != nullptr;
        }));
        const ResourceSnapshot snapshot = port.snapshot();
        const ResourcePackSnapshot* selected = selected_pack(snapshot);
        CHECK(selected != nullptr);
        if (selected != nullptr) {
            CHECK(fs::path(selected->path).lexically_normal() ==
                  external.lexically_normal());
        }
        CHECK(snapshot.selected_locale.has_value() &&
              *snapshot.selected_locale == "es-419");
        leonidaradio::resources::QueryResult query;
        CHECK(service.query_selected_at_time(
                  "radio", "fictional_demo_radio_01", 0.0, query) ==
              leonidaradio::resources::ManagerError::none);
        service.request_stop();
    }

    {
        LanguageResourceService restarted(service_options(companion, "es-419"));
        CHECK(wait_until(10000, [&]() {
            return restarted.snapshot().discovery_completed;
        }));
        const ResourceSnapshot snapshot = restarted.snapshot();
        const ResourcePackSnapshot* selected = selected_pack(snapshot);
        CHECK(selected != nullptr);
        if (selected != nullptr) {
            CHECK(fs::path(selected->path).lexically_normal() ==
                  external.lexically_normal());
        }
        restarted.request_stop();
    }
}

void test_parallel_submit_and_query_keep_selected_pack() {
    ScenarioRoot scenario("parallel-submit-query");
    const fs::path companion = scenario.root / "LeonidaRadio";
    const fs::path external = scenario.root / "concurrent-choice";
    make_pack(external, "es-419", "1.4.2");
    for (int index = 0; index < 240; ++index) {
        fs::create_directories(
            companion / "resources" / ("scan-locale-" + std::to_string(index)));
    }

    LanguageResourceService service(service_options(companion, "es-419"));
    ResourceServicePort port = service.create_port(GetModuleHandleW(nullptr));
    CHECK(static_cast<bool>(port.submit) && static_cast<bool>(port.snapshot));
    if (!port.submit || !port.snapshot) {
        return;
    }
    port.submit({ResourceRequestKind::select_directory, external.wstring(), "es-419"});

    std::atomic<bool> queries_stop{false};
    std::atomic<int> bad_queries{0};
    std::thread query_thread([&]() {
        while (!queries_stop.load(std::memory_order_acquire)) {
            leonidaradio::resources::QueryResult result;
            const auto error = service.query_selected_at_time(
                "radio", "fictional_demo_radio_01", 0.0, result);
            if (error == leonidaradio::resources::ManagerError::none) {
                if (!result.ok()) {
                    bad_queries.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    });
    std::thread submit_thread([&]() {
        for (int index = 0; index < 40; ++index) {
            port.submit({ResourceRequestKind::refresh, L"", ""});
        }
    });

    CHECK(wait_until(10000, [&]() {
        return port.snapshot().discovery_completed;
    }));
    submit_thread.join();
    queries_stop.store(true, std::memory_order_release);
    query_thread.join();

    const ResourceSnapshot snapshot = port.snapshot();
    const ResourcePackSnapshot* selected = selected_pack(snapshot);
    CHECK(selected != nullptr);
    if (selected != nullptr) {
        CHECK(fs::path(selected->path).lexically_normal() ==
              external.lexically_normal());
    }
    CHECK(bad_queries.load(std::memory_order_relaxed) == 0);
    leonidaradio::resources::QueryResult final_query;
    CHECK(service.query_selected_at_time(
              "radio", "fictional_demo_radio_01", 0.0, final_query) ==
          leonidaradio::resources::ManagerError::none);
    CHECK(final_query.ok());
    service.request_stop();
}

void test_total_visit_budget_limits_discovery() {
    ScenarioRoot scenario("bounded-visit");
    const fs::path companion = scenario.root / "LeonidaRadio";
    const fs::path resources = companion / "resources";
    for (int index = 0; index < 520; ++index) {
        std::string name = "entry-" + std::to_string(1000 + index) + ".tmp";
        write_file(resources / name, "");
    }
    make_pack(resources / "zzzzzz", "es-419", "1.4.2");

    LanguageResourceService service(service_options(companion, "es-419"));
    CHECK(wait_until(10000, [&]() {
        return service.snapshot().discovery_completed;
    }));
    const ResourceSnapshot snapshot = service.snapshot();
    CHECK(snapshot.packs.empty());
    CHECK(snapshot.discovery.stage == ResourceDiscoveryStage::missing);
    CHECK(snapshot.discovery.errors_ignored == 0);
    CHECK(snapshot.discovery.candidates_visited <= 256);
    service.request_stop();
}

}  // namespace

int main(int argc, char** argv) {
    const std::string scenario = argc > 1 ? argv[1] : "first-start";
    if (scenario == "first-start") {
        test_first_start_discovers_bundled_pack();
    } else if (scenario == "external-disappearance") {
        test_external_disappearance_preserves_selection_and_fails_closed();
    } else if (scenario == "missing-offline") {
        test_missing_offline_and_later_guidance();
    } else if (scenario == "stop") {
        test_stop_is_nonblocking_and_worker_joins_with_port_lifetime();
    } else if (scenario == "reparse-ancestor") {
        test_reparse_ancestor_is_not_followed();
    } else if (scenario == "extended-path") {
        test_extended_length_companion_path_discovers_pack();
    } else if (scenario == "user-selection") {
        test_automatic_discovery_does_not_override_user_selection();
    } else if (scenario == "parallel-submit-query") {
        test_parallel_submit_and_query_keep_selected_pack();
    } else if (scenario == "bounded-visit") {
        test_total_visit_budget_limits_discovery();
    } else {
        std::cerr << "unknown scenario " << scenario << '\n';
        return 2;
    }
    if (failures == 0) {
        std::cout << "PASS leonidaradio_onboarding_tests " << scenario << '\n';
        return 0;
    }
    std::cerr << "FAIL leonidaradio_onboarding_tests " << scenario << ": "
              << failures << " checks failed\n";
    return 1;
}
