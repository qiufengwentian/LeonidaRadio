#include "runtime/language_resource_service.hpp"
#include "runtime/supported_resource_identity.hpp"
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
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    CHECK(output.good());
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
    fs::create_directories(directory);
    const fs::path fixtures = source_root() / "native" / "resources" / "tests" / "fixtures";
    fs::copy_file(
        fixtures / "official_demo_native_identity.sqlite",
        directory / "radio.sqlite",
        fs::copy_options::overwrite_existing);
    if (include_music) {
        fs::copy_file(
            fixtures / "official_demo_music_identity.sqlite",
            directory / "music.sqlite",
            fs::copy_options::overwrite_existing);
    }
    write_file(
        directory / "pack.json",
        "{\"schema_version\":1,\"locale\":\"" + locale + "\","
        "\"subtitle_revision\":\"" + subtitle_revision + "\","
        "\"updated_at\":\"2026-12-27T00:00:00Z\"}\n");
    fs::create_directories(directory / "catalog");
    fs::copy(
        fixtures / "catalog" / "radio",
        directory / "catalog" / "radio",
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
    const fs::path pack = make_pack(resources / "zh-Hans", "zh-Hans", "1.4.2");

    LanguageResourceService service(service_options(companion));
    CHECK(wait_until(10000, [&]() {
        const ResourceSnapshot snapshot = service.snapshot();
        return snapshot.discovery_completed;
    }));
    const ResourceSnapshot snapshot = service.snapshot();
    const bool has_single_pack = snapshot.packs.size() == 1;
    CHECK(has_single_pack);
    CHECK(snapshot.availability == ResourceServiceAvailability::ready);
    if (has_single_pack) {
        const bool selected_zh_hans = snapshot.selected_locale.has_value() &&
                                      *snapshot.selected_locale == "zh-Hans";
        CHECK(selected_zh_hans);
        if (selected_zh_hans) {
            CHECK(snapshot.packs.front().selected);
            CHECK(snapshot.packs.front().path == pack.wstring());
        }
        CHECK(snapshot.discovery_completed);
        CHECK(snapshot.discovery.stage == ResourceDiscoveryStage::completed);
        CHECK(snapshot.discovery.candidates_visited >= 1);
        CHECK(snapshot.discovery.errors_ignored == 0);

        leonidaradio::resources::QueryResult query;
        const auto error = service.query_selected_at_time("radio", "demo", 0.0, query);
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

}  // namespace

int main(int argc, char** argv) {
    const std::string scenario = argc > 1 ? argv[1] : "first-start";
    if (scenario == "first-start") {
        test_first_start_discovers_bundled_pack();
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
