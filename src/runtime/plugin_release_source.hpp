#pragma once

#include "leonidaradio/settings/settings.hpp"

#include <atomic>
#include <functional>
#include <string>

namespace leonidaradio::runtime {

constexpr char kPluginReleaseApiUrl[] =
    "https://api.github.com/repos/qiufengwentian/LeonidaRadio/releases/latest";
constexpr char kPluginReleasesPageUrl[] =
    "https://github.com/qiufengwentian/LeonidaRadio/releases/latest";

struct PluginReleaseHttpResult {
    bool transport_ok = false;
    int status_code = 0;
    std::string body;
};

using PluginReleaseHttpFetch =
    std::function<PluginReleaseHttpResult(
        const std::string& url,
        const std::atomic<bool>& stop_requested)>;

struct GitHubLatestRelease {
    std::string tag_name;
    std::string html_url;
    std::string zip_download_url;
};

[[nodiscard]] bool parse_github_latest_release(
    const std::string& body,
    GitHubLatestRelease& out);

[[nodiscard]] settings::SettingsOptions::PluginUpdateResponse
fetch_github_latest_release(
    const std::atomic<bool>& stop_requested,
    PluginReleaseHttpFetch http_fetch = nullptr);

}  // namespace leonidaradio::runtime
