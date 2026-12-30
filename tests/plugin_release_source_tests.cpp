#include "runtime/plugin_release_source.hpp"

#include <atomic>
#include <cstdio>
#include <string>

using namespace leonidaradio::runtime;
using leonidaradio::settings::SettingsDiagnostics;

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at line %d: %s\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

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
    const auto classify = [&]() {
        const auto response = fetch_github_latest_release(stop, controlled);
        if (!response.transport_ok) {
            return SettingsDiagnostics::PluginUpdateState::offline;
        }
        if (!response.latest_tag.empty() && response.latest_tag.size() <= 64 &&
            response.latest_tag != "v0.1.0") {
            return SettingsDiagnostics::PluginUpdateState::update_available;
        }
        if (response.latest_tag == "v0.1.0") {
            return SettingsDiagnostics::PluginUpdateState::up_to_date;
        }
        return SettingsDiagnostics::PluginUpdateState::invalid_response;
    };
    CHECK(classify() ==
          SettingsDiagnostics::PluginUpdateState::update_available);
    body = kSameReleaseJson;
    CHECK(classify() == SettingsDiagnostics::PluginUpdateState::up_to_date);
    body = "not json";
    CHECK(classify() ==
          SettingsDiagnostics::PluginUpdateState::invalid_response);
    body = R"({"tag_name":"v0.2.0","html_url":"ftp://example.invalid/release","assets":[]})";
    CHECK(classify() ==
          SettingsDiagnostics::PluginUpdateState::invalid_response);
    status = 404;
    body = R"({"message":"Not Found"})";
    CHECK(classify() == SettingsDiagnostics::PluginUpdateState::offline);
    status = 200;
    transport_ok = false;
    CHECK(classify() == SettingsDiagnostics::PluginUpdateState::offline);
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
