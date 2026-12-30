#pragma once

#include "leonidaradio/hud/port_module_pin.hpp"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace leonidaradio::settings {

enum class ResourceServiceAvailability : std::uint8_t {
    unavailable = 0,
    failed = 1,
    ready = 2,
};

struct ResourcePackSnapshot {
    std::string locale;
    std::string version;
    std::wstring path;
    std::uint64_t size_bytes = 0;
    std::wstring updated_at;
    std::wstring coverage;
    bool external_readonly = false;
    bool selected = false;
    // 当前可作为字幕语言选项的已安装语言包；失联占位为 false。
    // 缺省 true 兼容未设置该标志的人工构造快照。
    bool selectable = true;
};

enum class ResourceDiscoveryStage : std::uint8_t {
    pending = 0,
    scanning = 1,
    completed = 2,
    missing = 3,
    failed = 4,
};

struct ResourceDiscoverySnapshot {
    ResourceDiscoveryStage stage = ResourceDiscoveryStage::pending;
    std::uint64_t candidates_visited = 0;
    std::uint64_t links_skipped = 0;
    std::uint64_t errors_ignored = 0;
    std::wstring last_error;
};

struct ResourceGuidanceSnapshot {
    std::wstring download_url;
    bool allow_select_directory = false;
    bool allow_offline_import = false;
    bool allow_later = false;
};

// 在线语言包下载阶段。下载在资源服务自己的后台线程执行，设置侧只观察
// 阶段与字节数，不参与传输。
enum class ResourceDownloadStage : std::uint8_t {
    idle = 0,
    fetching_index = 1,
    downloading_pack = 2,
    installing = 3,
    succeeded = 4,
    failed = 5,
};

struct ResourceDownloadSnapshot {
    ResourceDownloadStage stage = ResourceDownloadStage::idle;
    bool running = false;
    std::string locale;
    std::uint64_t received_bytes = 0;
    std::uint64_t expected_bytes = 0;
    // 失败原因使用固定文案，便于按界面语言翻译；技术细节另存，不参与翻译。
    std::wstring failure_reason;
    std::wstring failure_detail;
    bool retry_available = false;
};

// 在线发行索引里可下载的完整语言包。同一 locale 只有一项。
struct ResourceReleasePackSnapshot {
    std::string locale;
    std::string subtitle_revision;
    std::uint64_t bundle_bytes = 0;
};

struct ResourceTaskSnapshot {
    bool running = false;
    std::uint64_t accepted_count = 0;
    std::uint64_t completed_count = 0;
    std::uint64_t failed_count = 0;
    std::uint64_t duplicate_rejected_count = 0;
    std::uint64_t stop_rejected_count = 0;
    std::wstring last_action;
    std::wstring last_error;
};

struct ResourceSnapshot {
    ResourceServiceAvailability availability = ResourceServiceAvailability::unavailable;
    std::vector<ResourcePackSnapshot> packs;
    std::optional<std::string> selected_locale;
    std::wstring status_message;
    ResourceTaskSnapshot task;
    bool discovery_completed = false;
    ResourceDiscoverySnapshot discovery;
    ResourceGuidanceSnapshot guidance;
    ResourceDownloadSnapshot download;
    std::vector<ResourceReleasePackSnapshot> release_packs;
    // 资源服务当前的首选语言；为空表示系统语言没有对应发行语言包。
    std::string preferred_locale;
    // 资源服务是否提供在线发行源。为真时资源页可以获取发行索引并
    // 下载完整包；为假时资源页只保留已安装包与离线入口。
    bool online_release_available = false;
};

enum class ResourceRequestKind : std::uint8_t {
    refresh = 0,
    select_directory = 1,
    import_archive = 2,
    select_pack = 3,
    unlink_external = 4,
    fetch_release_catalog = 5,
    download_release = 6,
    check_updates = 7,
    update_pack = 8,
    reinstall_pack = 9,
    remove_pack = 10,
};

struct ResourceRequest {
    ResourceRequestKind kind = ResourceRequestKind::refresh;
    // 生产 UI 先用 Windows 标准对话框选择并填入路径；直接调用 controller 时须为非空路径。
    std::wstring request_path;
    std::string locale;
};

// 一块已注册观察者的生命周期令牌。state 在 service 内仅被弱持有；
// module_pin 必须比 state 晚销毁，确保 host 释放最后一块令牌时先销毁回调和
// 跨模块控制块，再由 host 代码释放最后一个 loader 引用。
struct ResourceObserverLease {
    hud::detail::PortModulePin module_pin;
    std::shared_ptr<void> state;

    ResourceObserverLease() = default;
    explicit ResourceObserverLease(std::shared_ptr<void> owned_state) noexcept
        : state(std::move(owned_state)) {}
    ResourceObserverLease(
        hud::detail::PortModulePin retained_pin,
        std::shared_ptr<void> owned_state) noexcept
        : module_pin(std::move(retained_pin)),
          state(std::move(owned_state)) {}
    ResourceObserverLease(const ResourceObserverLease& other) {
        if (!module_pin.retain_from(other.module_pin)) {
            throw std::runtime_error("resource observer module pin retain failed");
        }
        state = other.state;
    }
    ResourceObserverLease(ResourceObserverLease&& other) noexcept
        : module_pin(std::move(other.module_pin)),
          state(std::move(other.state)) {}
    ResourceObserverLease& operator=(const ResourceObserverLease& other) {
        if (this != &other) {
            ResourceObserverLease temp(other);
            swap(temp);
        }
        return *this;
    }
    ResourceObserverLease& operator=(ResourceObserverLease&& other) noexcept {
        if (this != &other) {
            state.reset();
            module_pin.release_handle();
            module_pin = std::move(other.module_pin);
            state = std::move(other.state);
        }
        return *this;
    }
    void swap(ResourceObserverLease& other) noexcept {
        std::swap(module_pin.handle, other.module_pin.handle);
        state.swap(other.state);
    }
    ~ResourceObserverLease() = default;

    [[nodiscard]] explicit operator bool() const noexcept {
        return state != nullptr;
    }
};

using ResourceObserverRegistration = std::function<
    ResourceObserverLease(std::function<void()>)>;

struct ResourceServicePort {
    hud::detail::PortModulePin module_pin;
    std::function<void(const ResourceRequest&)> submit;
    std::function<ResourceSnapshot()> snapshot;
    ResourceObserverRegistration observe;

    ResourceServicePort() = default;
    ResourceServicePort(const ResourceServicePort& other) {
        if (!module_pin.retain_from(other.module_pin)) {
            throw std::runtime_error("resource service module pin retain failed");
        }
        submit = other.submit;
        snapshot = other.snapshot;
        observe = other.observe;
    }
    ResourceServicePort(ResourceServicePort&& other) noexcept
        : module_pin(std::move(other.module_pin)),
          submit(std::move(other.submit)),
          snapshot(std::move(other.snapshot)),
          observe(std::move(other.observe)) {}
    ResourceServicePort& operator=(const ResourceServicePort& other) {
        if (this != &other) {
            ResourceServicePort temp(other);
            swap(temp);
        }
        return *this;
    }
    ResourceServicePort& operator=(ResourceServicePort&& other) noexcept {
        if (this != &other) {
            submit = {};
            snapshot = {};
            observe = {};
            module_pin.release_handle();
            module_pin = std::move(other.module_pin);
            submit = std::move(other.submit);
            snapshot = std::move(other.snapshot);
            observe = std::move(other.observe);
        }
        return *this;
    }
    void swap(ResourceServicePort& other) noexcept {
        std::swap(module_pin.handle, other.module_pin.handle);
        submit.swap(other.submit);
        snapshot.swap(other.snapshot);
        observe.swap(other.observe);
    }
    ~ResourceServicePort() {
        observe = {};
        submit = {};
        snapshot = {};
        module_pin.release_handle();
    }
};

}  // namespace leonidaradio::settings
