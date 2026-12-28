#pragma once

#include "leonidaradio/resources/language_pack_catalog.hpp"
#include "leonidaradio/resources/release_catalog.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace leonidaradio::resources {

enum class DownloadFailure {
    none,
    invalid_input,
    network_failed,
    http_status,
    write_failed,
    hash_mismatch,
    size_mismatch,
    version_mismatch,
    install_failed,
    cancelled,
};

struct DownloadProgress {
    std::uintmax_t received_bytes = 0;
    std::uintmax_t expected_bytes = 0;
};

struct DownloadCancellation {
    const std::atomic<bool>* cancelled = nullptr;

    [[nodiscard]] bool is_cancelled() const noexcept {
        return cancelled != nullptr && cancelled->load(std::memory_order_acquire);
    }
};

struct InstalledPack {
    std::string archive_sha256;
    std::filesystem::path snapshot_path;
    LanguagePackEntry pack;
    bool already_installed = false;
};

struct DownloadResult {
    DownloadFailure error = DownloadFailure::none;
    std::string detail;
    int status_code = 0;
    std::uintmax_t bytes_received = 0;
    std::uintmax_t expected_bytes = 0;
    InstalledPack installed;
};

// 下载发行 index 到本地文件。on_progress 报告已收字节与内容长度，
// 使玩家在传输过程中即可观察进度。
[[nodiscard]] DownloadResult download_release_catalog(
    const std::string& url,
    const std::filesystem::path& target_path,
    const DownloadCancellation& cancellation = {},
    const std::function<void(const DownloadProgress&)>& on_progress = {});

// 下载完整语言包 ZIP，先用发行 index 的字节数与 SHA-256 独立校验，
// 再复用 import_offline_pack 原子安装为 managed_resources_root 下的不可变快照。
// 校验或安装失败时保留既有快照、既有已选包与下载目标文件不变。
[[nodiscard]] DownloadResult download_and_install_pack(
    const ReleasePack& pack,
    const std::filesystem::path& download_path,
    const std::filesystem::path& managed_resources_root,
    const DownloadCancellation& cancellation = {},
    const std::function<void(const DownloadProgress&)>& on_progress = {});

}  // namespace leonidaradio::resources
