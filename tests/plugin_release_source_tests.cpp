#include "runtime/plugin_release_source.hpp"

#include <atomic>
#include <cstdio>
#include <string>

using namespace leonidaradio::runtime;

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
    CHECK(!response.transport_ok);
    CHECK(response.latest_tag.empty());

    status = 404;
    body = R"({"message":"Not Found"})";
    response = fetch_github_latest_release(stop, controlled);
    CHECK(!response.transport_ok);

    status = 200;
    transport_ok = false;
    response = fetch_github_latest_release(stop, controlled);
    CHECK(!response.transport_ok);
}

}  // namespace

int main() {
    test_parser_new_release_zip();
    test_parser_rejects_invalid_and_source_archive();
    test_fetch_scenarios();
    if (failures != 0) {
        std::fprintf(stderr, "%d plugin release source checks failed\n", failures);
        return 1;
    }
    return 0;
}
