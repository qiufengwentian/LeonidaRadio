#include "runtime/plugin_release_source.hpp"

#include "leonidaradio/settings/settings.hpp"

#include <Windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

using namespace leonidaradio::runtime;
using leonidaradio::settings::SettingsDiagnostics;
using leonidaradio::settings::SettingsController;
using leonidaradio::settings::SettingsOptions;

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

std::filesystem::path source_root() {
    const char* root = std::getenv("LEONIDARADIO_SOURCE_DIR");
    return std::filesystem::path(root != nullptr ? root : ".");
}

std::filesystem::path test_config(const std::wstring& name) {
    const char* output = std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR");
    const std::filesystem::path root =
        output != nullptr ? std::filesystem::path(output)
                          : source_root() / ".tmp" / "settings-native";
    const std::filesystem::path path = root / (name + L".json");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return path;
}

void pump_messages() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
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

constexpr char kNewReleaseJson[] =
    R"({"tag_name":"v0.2.0","html_url":"https://github.com/qiufengwentian/LeonidaRadio/releases/tag/v0.2.0","assets":[{"name":"LeonidaRadio-0.2.0-windows-x64.zip","browser_download_url":"https://github.com/qiufengwentian/LeonidaRadio/releases/download/v0.2.0/LeonidaRadio-0.2.0-windows-x64.zip"}]})";

constexpr char kSameReleaseJson[] =
    R"({"tag_name":"v0.1.0","html_url":"https://github.com/qiufengwentian/LeonidaRadio/releases/tag/v0.1.0","assets":[{"name":"LeonidaRadio-0.1.0-windows-x64.zip","browser_download_url":"https://github.com/qiufengwentian/LeonidaRadio/releases/download/v0.1.0/LeonidaRadio-0.1.0-windows-x64.zip"}]})";

void test_parser_new_release_zip() {
    GitHubLatestRelease release;
    CHECK(parse_github_latest_release(kNewReleaseJson, release));
    CHECK(release.tag_name == "v0.2.0");
    CHECK(release.zip_download_url.find("LeonidaRadio-0.2.0-windows-x64.zip") !=
          std::string::npos);
}

void test_parser_rejects_invalid_and_source_archive() {
    GitHubLatestRelease release;
    CHECK(!parse_github_latest_release("not json", release));
    CHECK(!parse_github_latest_release("{}", release));
    const std::string kOnlySourceArchive =
        "{\"tag_name\":\"v0.2.0\","
        "\"html_url\":\"https://github.com/qiufengwentian/LeonidaRadio/releases/tag/v0.2.0\","
        "\"assets\":[{\"name\":\"Source code (zip)\","
        "\"browser_download_url\":\"https://api.github.com/repos/qiufengwentian/LeonidaRadio/zipball/v0.2.0\"}]}";
    CHECK(parse_github_latest_release(kOnlySourceArchive, release));
    CHECK(release.zip_download_url.empty());
}

void test_fetch_scenarios() {
    std::atomic<bool> stop{false};
    int status = 200;
    std::string body = kNewReleaseJson;
    bool transport_ok = true;
    const auto controlled = [&](const std::string& url,
                                const std::atomic<bool>&) {
        CHECK(url == kPluginReleaseApiUrl);
        PluginReleaseHttpResult result;
        result.transport_ok = transport_ok;
        result.status_code = status;
        result.body = body;
        return result;
    };
    auto response = fetch_github_latest_release(stop, controlled);
    CHECK(response.transport_ok);
    CHECK(response.latest_tag == "v0.2.0");
    CHECK(response.releases_url.find(L"LeonidaRadio-0.2.0-windows-x64.zip") !=
          std::wstring::npos);

    body = kSameReleaseJson;
    response = fetch_github_latest_release(stop, controlled);
    CHECK(response.transport_ok);
    CHECK(response.latest_tag == "v0.1.0");

    body = "not json";
    response = fetch_github_latest_release(stop, controlled);
    CHECK(response.transport_ok);
    CHECK(response.latest_tag.empty());

    body = R"({"tag_name":"v0.2.0","html_url":"ftp://example.invalid/release","assets":[]})";
    response = fetch_github_latest_release(stop, controlled);
    CHECK(response.transport_ok);
    CHECK(response.latest_tag.empty());
    CHECK(response.releases_url.empty());

    status = 404;
    body = R"({"message":"Not Found"})";
    response = fetch_github_latest_release(stop, controlled);
    CHECK(!response.transport_ok);

    status = 200;
    transport_ok = false;
    response = fetch_github_latest_release(stop, controlled);
    CHECK(!response.transport_ok);
}

void test_consumer_classifies_fetch_responses() {
    std::atomic<bool> stop{false};
    int status = 200;
    std::string body = kNewReleaseJson;
    bool transport_ok = true;
    const auto controlled = [&](const std::string&,
                                const std::atomic<bool>&) {
        PluginReleaseHttpResult result;
        result.transport_ok = transport_ok;
        result.status_code = status;
        result.body = body;
        return result;
    };
    SettingsOptions options;
    options.config_path = test_config(L"plugin-release-source-consumer");
    options.font_path = source_root() / "demos" / "hud" / "Maple.ttf";
    options.register_hotkey = false;
    options.hold_module_reference = false;
    options.plugin_version = "0.1.0";
    options.fetch_plugin_release = [&](const std::atomic<bool>& requested_stop) {
        return fetch_github_latest_release(requested_stop, controlled);
    };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    const auto expect_state = [&](std::uint64_t request_count,
                                  SettingsDiagnostics::PluginUpdateState expected) {
        return wait_until(2000, [&]() {
            const auto snapshot = controller->diagnostics().plugin_update;
            return snapshot.request_count == request_count &&
                   snapshot.state == expected;
        });
    };

    CHECK(controller->check_plugin_update());
    CHECK(expect_state(
        1, SettingsDiagnostics::PluginUpdateState::update_available));
    CHECK(controller->diagnostics().plugin_update.latest_tag == "v0.2.0");

    body = kSameReleaseJson;
    CHECK(controller->check_plugin_update());
    CHECK(expect_state(2, SettingsDiagnostics::PluginUpdateState::up_to_date));

    body = "not json";
    CHECK(controller->check_plugin_update());
    CHECK(expect_state(
        3, SettingsDiagnostics::PluginUpdateState::invalid_response));

    body = R"({"tag_name":"v0.2.0","html_url":"ftp://example.invalid/release","assets":[]})";
    CHECK(controller->check_plugin_update());
    CHECK(expect_state(
        4, SettingsDiagnostics::PluginUpdateState::invalid_response));

    status = 404;
    body = R"({"message":"Not Found"})";
    CHECK(controller->check_plugin_update());
    CHECK(expect_state(5, SettingsDiagnostics::PluginUpdateState::offline));

    status = 200;
    transport_ok = false;
    CHECK(controller->check_plugin_update());
    CHECK(expect_state(6, SettingsDiagnostics::PluginUpdateState::offline));

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages();
}

}  // namespace

int main() {
    test_parser_new_release_zip();
    test_parser_rejects_invalid_and_source_archive();
    test_fetch_scenarios();
    test_consumer_classifies_fetch_responses();
    if (failures != 0) {
        std::fprintf(stderr, "%d plugin release source checks failed\n", failures);
        return 1;
    }
    return 0;
}
