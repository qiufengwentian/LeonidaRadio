#include "leonidaradio/settings/settings.hpp"

#include "leonidaradio/settings/detail/runtime_control.hpp"

#include <windows.h>

#include <atomic>
#include <concepts>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace leonidaradio::settings;

int failures = 0;

template <typename Port>
concept HasResourceObserver = requires(Port& port, std::function<void()> wake) {
    { port.observe(wake) } -> std::convertible_to<ResourceObserverLease>;
};

struct ResourceObserverLeaseLifetime {
    std::atomic<bool>* released = nullptr;

    ~ResourceObserverLeaseLifetime() noexcept {
        if (released != nullptr) {
            released->store(true, std::memory_order_release);
        }
    }
};

template <typename Port>
    requires HasResourceObserver<Port>
void install_reentrant_resource_observer(
    Port& port,
    std::function<void()>& wake_observer,
    std::atomic<bool>& lease_released) {
    port.observe = [&](std::function<void()> wake) -> ResourceObserverLease {
        wake_observer = std::move(wake);
        // observe 注册时同步回调，覆盖启动阶段的重入与代次处理。
        if (wake_observer) {
            wake_observer();
        }
        auto lifetime =
            std::make_shared<ResourceObserverLeaseLifetime>();
        lifetime->released = &lease_released;
        return ResourceObserverLease(std::move(lifetime));
    };
}

template <typename Port>
    requires(!HasResourceObserver<Port>)
void install_reentrant_resource_observer(
    Port&,
    std::function<void()>&,
    std::atomic<bool>&) {}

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

std::filesystem::path font_path() {
    return source_root() / "demos" / "hud" / "Maple.ttf";
}

std::filesystem::path test_config(const std::wstring& name) {
    const char* output = std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR");
    const std::filesystem::path root = output != nullptr
        ? std::filesystem::path(output)
        : source_root() / ".tmp" / "settings-native";
    const std::filesystem::path path = root / (name + L".json");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return path;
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

SettingsOptions base_options(const std::wstring& name) {
    SettingsOptions options;
    options.config_path = test_config(name);
    options.font_path = font_path();
    options.register_hotkey = false;
    options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    return options;
}

struct CallbackLifetime {
    std::atomic<bool>* destroyed = nullptr;

    explicit CallbackLifetime(std::atomic<bool>* flag) noexcept
        : destroyed(flag) {}
    CallbackLifetime(const CallbackLifetime&) = delete;
    CallbackLifetime& operator=(const CallbackLifetime&) = delete;

    ~CallbackLifetime() {
        if (destroyed != nullptr) {
            destroyed->store(true, std::memory_order_release);
        }
    }
};

// 系统 URL 边界只接受网页地址，避免把本地路径或脚本交给系统打开。
void test_only_web_urls_are_opened() {
    using leonidaradio::settings::detail::is_web_url;
    CHECK(is_web_url(L"https://github.com/owner/repo/releases/tag/v1.4.2"));
    CHECK(is_web_url(L"http://127.0.0.1:8080/pack.zip"));
    CHECK(!is_web_url(L"file:///C:/Windows/System32/cmd.exe"));
    CHECK(!is_web_url(L"cmd.exe /c dir"));
    CHECK(!is_web_url(L"https://"));
    CHECK(!is_web_url(L""));
    CHECK(!is_web_url(L"https://example.com/\nmalicious"));
}

// 第一个纵切：未注入资源服务时，公共端口必须在诊断与快照中诚实报告不可用。
void test_unconfigured_resource_service_reports_unavailable() {
    SettingsOptions options = base_options(L"resource-unconfigured");
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    std::fprintf(stderr, "unconfigured running\n");
    const ResourceSnapshot snapshot = controller->resource_snapshot();
    CHECK(snapshot.availability == ResourceServiceAvailability::unavailable);
    CHECK(snapshot.packs.empty());
    CHECK(!snapshot.status_message.empty());
    CHECK(!controller->diagnostics().resources.status_message.empty());
    CHECK(!controller->request_resource({ResourceRequestKind::refresh, L"", ""}));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
    std::fprintf(stderr, "unconfigured stopped\n");
}

// 注入公开请求 seam 后，资源页诊断应携带完整包字段并接受请求。
void test_injected_resource_port_reports_pack_fields() {
    SettingsOptions options = base_options(L"resource-injected");
    std::mutex service_mutex;
    std::vector<ResourceRequest> requests;
    std::atomic<DWORD> submit_thread{0};
    ResourceSnapshot published;
    published.availability = ResourceServiceAvailability::ready;
    published.selected_locale = "zh-CN";
    published.status_message = L"已选择语言包";
    published.packs.push_back({
        .locale = "zh-CN",
        .version = "1.3.0",
        .path = L"C:\\mods\\LeonidaRadio\\resources\\zh-CN",
        .size_bytes = 1048576,
        .updated_at = L"2026-12-24 10:00",
        .coverage = L"96%",
        .external_readonly = false,
        .selected = true,
    });
    options.resource_port.submit = [&](const ResourceRequest& request) {
        submit_thread.store(GetCurrentThreadId(), std::memory_order_release);
        std::lock_guard lock(service_mutex);
        requests.push_back(request);
    };
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        return published;
    };
    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    std::fprintf(stderr, "injected start=%d\n", controller != nullptr);
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.running &&
               diag.resources.availability == ResourceServiceAvailability::ready &&
               diag.resources.packs.size() == 1;
    }));
    const ResourceSnapshot snapshot = controller->resource_snapshot();
    CHECK(snapshot.packs.size() == 1);
    CHECK(snapshot.packs.front().version == "1.3.0");
    CHECK(snapshot.packs.front().size_bytes == 1048576);
    CHECK(snapshot.packs.front().coverage == L"96%");
    CHECK(snapshot.packs.front().selected);
    CHECK(controller->request_resource(
        {ResourceRequestKind::select_directory, L"C:\\custom\\packs", ""}));
    CHECK(wait_until(2500, [&]() {
        std::lock_guard lock(service_mutex);
        return requests.size() == 1;
    }));
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == 1);
        if (!requests.empty()) {
            CHECK(requests.front().kind == ResourceRequestKind::select_directory);
            CHECK(requests.front().request_path == L"C:\\custom\\packs");
        }
    }
    CHECK(submit_thread.load(std::memory_order_acquire) != GetCurrentThreadId());
    CHECK(wait_until(2500, [&]() {
        const auto diag = controller->diagnostics();
        return !diag.resources.task.running &&
               diag.resources.task.accepted_count == 1 &&
               diag.resources.task.completed_count == 1 &&
               diag.resources.task.failed_count == 0;
    }));
    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

// 后台发现只通过观察者请求唤醒；start 只读取一次初始快照，worker 不轮询。
// 回调在外部端口调用中重入也不得持控制器锁，停止后不得继续刷新或绘制。
void test_background_snapshot_refresh_without_user_request() {
    SettingsOptions options = base_options(L"resource-background-refresh");
    std::mutex service_mutex;
    ResourceSnapshot published;
    published.availability = ResourceServiceAvailability::ready;
    published.status_message = L"pending";
    published.discovery.stage = ResourceDiscoveryStage::pending;
    std::atomic<int> snapshot_calls{0};
    std::atomic<int> reentrant_wake_once{1};
    std::atomic<bool> observer_lease_released{false};
    std::function<void()> wake_observer;
    options.resource_port.submit = [](const ResourceRequest&) {};
    options.resource_port.snapshot = [&]() {
        const int call =
            snapshot_calls.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (call == 3 &&
            reentrant_wake_once.fetch_sub(
                1, std::memory_order_acq_rel) == 1) {
            // 外部端口调用期间同步重入观察者；控制器锁必须已经释放。
            if (wake_observer) {
                wake_observer();
            }
        }
        std::lock_guard lock(service_mutex);
        return published;
    };
    install_reentrant_resource_observer(
        options.resource_port,
        wake_observer,
        observer_lease_released);
    CHECK(HasResourceObserver<ResourceServicePort>);
    if constexpr (!HasResourceObserver<ResourceServicePort>) {
        return;
    } else {

        std::unique_ptr<SettingsController> controller;
        CHECK(SettingsController::start(options, controller));
        if (controller == nullptr) {
            return;
        }
        CHECK(!observer_lease_released.load(std::memory_order_acquire));
        CHECK(wait_until(2500, [&]() {
            const auto diagnostics = controller->diagnostics();
            return diagnostics.running &&
                   diagnostics.resources.discovery.stage ==
                       ResourceDiscoveryStage::pending;
        }));
        // 启动阶段仅来自 start 的一次 snapshot；同步 observe 回调不应额外取快照。
        CHECK(snapshot_calls.load(std::memory_order_acquire) == 1);

        {
            std::lock_guard lock(service_mutex);
            published.status_message = L"ready";
            published.discovery_completed = true;
            published.discovery.stage = ResourceDiscoveryStage::completed;
            published.packs.push_back({
                .locale = "es-419",
                .version = "1.4.2",
                .path = L"C:\\mods\\LeonidaRadio\\resources\\es-419",
                .selected = true,
            });
            published.selected_locale = "es-419";
        }
        wake_observer();
        CHECK(wait_until(2500, [&]() {
            const auto resources = controller->resource_snapshot();
            return resources.discovery_completed &&
                   resources.discovery.stage ==
                       ResourceDiscoveryStage::completed &&
                   resources.packs.size() == 1 &&
                   resources.selected_locale.has_value() &&
                   *resources.selected_locale == "es-419";
        }));
        CHECK(wait_until(1000, [&]() {
            return snapshot_calls.load(std::memory_order_acquire) == 2;
        }));
        Sleep(150);
        CHECK(snapshot_calls.load(std::memory_order_acquire) == 2);

        {
            std::lock_guard lock(service_mutex);
            published.packs.clear();
            published.packs.push_back({
                .locale = "",
                .path = L"C:\\mods\\LeonidaRadio\\resources\\gone",
            });
            published.selected_locale.reset();
            published.status_message = L"missing";
            published.discovery.stage = ResourceDiscoveryStage::missing;
            published.guidance.download_url =
                L"https://github.com/liusihang/GTAVI-LocalizationPlus-Translations/releases/tag/v1.4.2";
            published.guidance.allow_select_directory = true;
            published.guidance.allow_offline_import = true;
            published.guidance.allow_later = true;
        }
        wake_observer();
        CHECK(wait_until(2500, [&]() {
            const auto diagnostics = controller->diagnostics();
            return diagnostics.resources.discovery.stage ==
                       ResourceDiscoveryStage::missing &&
                   diagnostics.resources.packs.size() == 1 &&
                   !diagnostics.resources.packs.front().selected &&
                   diagnostics.resource_guidance_visible &&
                   diagnostics.resource_guidance_active;
        }));
        // 第 3 次 snapshot 内的同步重入会合法地再请求一次唤醒；这次重入必须
        // 完成且不得进入持续刷新循环。
        CHECK(wait_until(1000, [&]() {
            return snapshot_calls.load(std::memory_order_acquire) == 4;
        }));
        Sleep(150);
        CHECK(snapshot_calls.load(std::memory_order_acquire) == 4);

        controller->request_stop();
        CHECK(observer_lease_released.load(std::memory_order_acquire));
        CHECK(controller->wait_until_exited(3000));
        wake_observer();
        Sleep(80);
        CHECK(snapshot_calls.load(std::memory_order_acquire) == 4);
        wake_observer = {};
        options.resource_port = {};
        controller.reset();
    }
}

void test_duplicate_task_and_failure_preserve_previous_snapshot() {
    SettingsOptions options = base_options(L"resource-duplicate-failure");
    std::atomic<int> submit_calls{0};
    std::atomic<bool> first_entered{false};
    std::atomic<bool> release_first{false};
    std::atomic<bool> return_failure{false};
    std::atomic<bool> throw_snapshot{false};
    ResourceSnapshot published;
    published.availability = ResourceServiceAvailability::ready;
    published.selected_locale = "zh-CN";
    published.status_message = L"已选择语言包";
    published.packs.push_back({
        .locale = "zh-CN",
        .version = "1.3.0",
        .path = L"C:\\mods\\LeonidaRadio\\resources\\zh-CN",
        .size_bytes = 1048576,
        .updated_at = L"2026-12-24 10:00",
        .coverage = L"96%",
        .external_readonly = false,
        .selected = true,
    });
    options.resource_port.submit = [&](const ResourceRequest&) {
        const int call =
            submit_calls.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (call == 1) {
            first_entered.store(true, std::memory_order_release);
            while (!release_first.load(std::memory_order_acquire)) {
                Sleep(1);
            }
        }
    };
    options.resource_port.snapshot = [&]() {
        if (throw_snapshot.load(std::memory_order_acquire)) {
            throw std::runtime_error("resource snapshot failed");
        }
        if (return_failure.load(std::memory_order_acquire)) {
            ResourceSnapshot failed;
            failed.availability = ResourceServiceAvailability::failed;
            failed.status_message = L"磁盘扫描失败";
            return failed;
        }
        return published;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (controller == nullptr) {
        return;
    }
    CHECK(wait_until(2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.running &&
               diag.resources.availability == ResourceServiceAvailability::ready &&
               diag.resources.packs.size() == 1;
    }));

    CHECK(controller->request_resource(
        {ResourceRequestKind::refresh, L"", ""}));
    CHECK(wait_until(1500, [&]() {
        return first_entered.load(std::memory_order_acquire);
    }));

    bool snapshot_returned_while_callback_blocked = false;
    bool duplicate_rejected = false;
    std::atomic<bool> duplicate_finished{false};
    std::thread duplicate([&]() {
        const ResourceSnapshot observed = controller->resource_snapshot();
        snapshot_returned_while_callback_blocked = observed.packs.size() == 1;
        duplicate_rejected = !controller->request_resource(
            {ResourceRequestKind::select_pack, L"", "zh-CN"});
        duplicate_finished.store(true, std::memory_order_release);
    });
    const bool duplicate_returned = wait_until(1000, [&]() {
        return duplicate_finished.load(std::memory_order_acquire);
    });
    if (!duplicate_returned) {
        release_first.store(true, std::memory_order_release);
    }
    duplicate.join();
    CHECK(duplicate_returned);
    CHECK(snapshot_returned_while_callback_blocked);
    CHECK(duplicate_rejected);
    CHECK(controller->diagnostics().resources.task.duplicate_rejected_count == 1);

    release_first.store(true, std::memory_order_release);
    CHECK(wait_until(2500, [&]() {
        const auto task = controller->diagnostics().resources.task;
        return !task.running &&
               task.accepted_count == 1 &&
               task.completed_count == 1 &&
               task.failed_count == 0;
    }));

    return_failure.store(true, std::memory_order_release);
    CHECK(controller->request_resource(
        {ResourceRequestKind::refresh, L"", ""}));
    CHECK(wait_until(2500, [&]() {
        const auto resources = controller->diagnostics().resources;
        return !resources.task.running &&
               resources.availability == ResourceServiceAvailability::failed &&
               resources.task.accepted_count == 2 &&
               resources.task.completed_count == 2 &&
               resources.task.failed_count == 1 &&
               resources.task.duplicate_rejected_count == 1;
    }));
    {
        const ResourceSnapshot snapshot = controller->resource_snapshot();
        CHECK(snapshot.packs.size() == 1);
        CHECK(snapshot.selected_locale.has_value());
        if (snapshot.selected_locale.has_value()) {
            CHECK(*snapshot.selected_locale == "zh-CN");
        }
        CHECK(snapshot.task.last_error == L"磁盘扫描失败");
    }

    return_failure.store(false, std::memory_order_release);
    throw_snapshot.store(true, std::memory_order_release);
    CHECK(controller->request_resource(
        {ResourceRequestKind::refresh, L"", ""}));
    CHECK(wait_until(2500, [&]() {
        const auto resources = controller->diagnostics().resources;
        return !resources.task.running &&
               resources.availability == ResourceServiceAvailability::failed &&
               resources.task.accepted_count == 3 &&
               resources.task.completed_count == 3 &&
               resources.task.failed_count == 2;
    }));
    {
        const ResourceSnapshot snapshot = controller->resource_snapshot();
        CHECK(snapshot.packs.size() == 1);
        CHECK(snapshot.selected_locale.has_value());
        if (snapshot.selected_locale.has_value()) {
            CHECK(*snapshot.selected_locale == "zh-CN");
        }
        CHECK(!snapshot.task.last_error.empty());
    }

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

void test_stop_rejects_without_waiting_for_inflight_callback() {
    SettingsOptions options = base_options(L"resource-stop-nonblocking");
    std::atomic<bool> callback_destroyed{false};
    auto lifetime = std::make_shared<CallbackLifetime>(&callback_destroyed);
    std::atomic<bool> submit_entered{false};
    std::atomic<bool> release_submit{false};
    ResourceSnapshot initial;
    initial.availability = ResourceServiceAvailability::ready;
    initial.selected_locale = "zh-CN";
    initial.status_message = L"已选择语言包";
    initial.packs.push_back({
        .locale = "zh-CN",
        .version = "1.3.0",
        .path = L"C:\\mods\\LeonidaRadio\\resources\\zh-CN",
        .size_bytes = 1048576,
        .updated_at = L"2026-12-24 10:00",
        .coverage = L"96%",
        .external_readonly = false,
        .selected = true,
    });
    options.resource_port.submit =
        [lifetime, &submit_entered, &release_submit](
            const ResourceRequest&) {
            submit_entered.store(true, std::memory_order_release);
            while (!release_submit.load(std::memory_order_acquire)) {
                Sleep(1);
            }
        };
    options.resource_port.snapshot = [lifetime, initial]() {
        return initial;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (controller == nullptr) {
        return;
    }
    CHECK(wait_until(2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.running &&
               diag.resources.availability == ResourceServiceAvailability::ready &&
               diag.resources.packs.size() == 1;
    }));
    CHECK(controller->request_resource(
        {ResourceRequestKind::refresh, L"", ""}));
    CHECK(wait_until(1500, [&]() {
        return submit_entered.load(std::memory_order_acquire);
    }));

    const ULONGLONG stop_started = GetTickCount64();
    controller->request_stop();
    const ULONGLONG stop_elapsed = GetTickCount64() - stop_started;
    CHECK(stop_elapsed < 1000);
    const ULONGLONG exit_started = GetTickCount64();
    const bool ui_exited = controller->wait_until_exited(1500);
    const ULONGLONG exit_elapsed = GetTickCount64() - exit_started;
    CHECK(ui_exited);
    CHECK(exit_elapsed < 1000);
    CHECK(!controller->request_resource(
        {ResourceRequestKind::refresh, L"", ""}));
    CHECK(controller->diagnostics().resources.task.stop_rejected_count == 1);

    release_submit.store(true, std::memory_order_release);
    CHECK(wait_until(2500, [&]() {
        const auto task = controller->diagnostics().resources.task;
        return !task.running && task.completed_count == 1;
    }));
    controller.reset();
    options.resource_port = {};
    lifetime.reset();
    controller = nullptr;
    CHECK(wait_until(2500, [&]() {
        return callback_destroyed.load(std::memory_order_acquire);
    }));
    pump_messages(60);
}

void test_worker_module_pin_survives_controller_during_inflight_task() {
    wchar_t system_directory[MAX_PATH]{};
    const UINT system_length =
        GetSystemDirectoryW(system_directory, MAX_PATH);
    CHECK(system_length > 0 && system_length < MAX_PATH);
    std::filesystem::path source_dll;
    if (system_length > 0 && system_length < MAX_PATH) {
        source_dll =
            std::filesystem::path(system_directory) / L"version.dll";
    }
    const std::filesystem::path output_root =
        std::filesystem::path(
            std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR") != nullptr
                ? std::getenv("LEONIDARADIO_TEST_OUTPUT_DIR")
                : ".tmp") /
        "module-pin";
    std::error_code ignored;
    std::filesystem::create_directories(output_root, ignored);
    const std::filesystem::path pinned_dll =
        output_root /
        (L"leonidaradio-resource-pin-" +
         std::to_wstring(GetCurrentProcessId()) + L".dll");
    std::filesystem::remove(pinned_dll, ignored);
    std::filesystem::copy_file(
        source_dll,
        pinned_dll,
        std::filesystem::copy_options::overwrite_existing,
        ignored);
    CHECK(!ignored);
    HMODULE module = ignored ? nullptr : LoadLibraryW(pinned_dll.c_str());
    CHECK(module != nullptr);
    if (module == nullptr) {
        std::filesystem::remove(pinned_dll, ignored);
        return;
    }

    SettingsOptions options = base_options(L"resource-module-pin");
    std::atomic<bool> callback_destroyed{false};
    auto lifetime = std::make_shared<CallbackLifetime>(&callback_destroyed);
    std::atomic<bool> submit_entered{false};
    std::atomic<bool> release_submit{false};
    ResourceSnapshot initial;
    initial.availability = ResourceServiceAvailability::ready;
    initial.selected_locale = "zh-CN";
    initial.status_message = L"已选择语言包";
    initial.packs.push_back({
        .locale = "zh-CN",
        .version = "1.3.0",
        .path = L"C:\\mods\\LeonidaRadio\\resources\\zh-CN",
        .size_bytes = 1048576,
        .updated_at = L"2026-12-24 10:00",
        .coverage = L"96%",
        .external_readonly = false,
        .selected = true,
    });
    ResourceServicePort port;
    port.module_pin =
        leonidaradio::hud::detail::PortModulePin(module);
    port.submit = [lifetime, &submit_entered, &release_submit](
                      const ResourceRequest&) {
        submit_entered.store(true, std::memory_order_release);
        while (!release_submit.load(std::memory_order_acquire)) {
            Sleep(1);
        }
    };
    port.snapshot = [lifetime, initial]() {
        return initial;
    };
    options.resource_port = port;
    port = {};

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (controller == nullptr) {
        options.resource_port = {};
        std::filesystem::remove(pinned_dll, ignored);
        return;
    }
    CHECK(wait_until(2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.running &&
               diag.resources.availability == ResourceServiceAvailability::ready;
    }));
    CHECK(controller->request_resource(
        {ResourceRequestKind::refresh, L"", ""}));
    CHECK(wait_until(1500, [&]() {
        return submit_entered.load(std::memory_order_acquire);
    }));

    const ULONGLONG destroy_started = GetTickCount64();
    controller.reset();
    const ULONGLONG destroy_elapsed = GetTickCount64() - destroy_started;
    CHECK(destroy_elapsed < 1000);
    options.resource_port = {};
    lifetime.reset();
    CHECK(!callback_destroyed.load(std::memory_order_acquire));
    CHECK(GetModuleHandleW(pinned_dll.c_str()) != nullptr);

    release_submit.store(true, std::memory_order_release);
    CHECK(wait_until(3000, [&]() {
        return callback_destroyed.load(std::memory_order_acquire);
    }));
    CHECK(wait_until(3000, [&]() {
        return GetModuleHandleW(pinned_dll.c_str()) == nullptr;
    }));
    std::filesystem::remove(pinned_dll, ignored);
    pump_messages(60);
}

}  // namespace

// 在线下载进度必须越过被占用的 Settings worker：资源服务的 submit 立即返回，
// 之后只靠观察唤醒把中间进度刷新到控制器快照，不依赖轮询，也不依赖新请求。
void test_download_progress_refreshes_without_user_request() {
    SettingsOptions options = base_options(L"resource-download-progress");
    std::mutex service_mutex;
    ResourceSnapshot published;
    published.availability = ResourceServiceAvailability::ready;
    published.status_message = L"downloading";
    published.download.stage = ResourceDownloadStage::downloading_pack;
    published.download.running = true;
    published.download.locale = "es-419";
    published.download.received_bytes = 1024;
    published.download.expected_bytes = 4096;
    std::atomic<int> submit_calls{0};
    std::function<void()> wake_observer;
    options.resource_port.submit = [&](const ResourceRequest&) {
        submit_calls.fetch_add(1, std::memory_order_acq_rel);
    };
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        return published;
    };
    std::atomic<bool> observer_lease_released{false};
    install_reentrant_resource_observer(
        options.resource_port,
        wake_observer,
        observer_lease_released);
    CHECK(HasResourceObserver<ResourceServicePort>);
    if constexpr (!HasResourceObserver<ResourceServicePort>) {
        return;
    } else {
        std::unique_ptr<SettingsController> controller;
        CHECK(SettingsController::start(options, controller));
        if (controller == nullptr) {
            return;
        }
        CHECK(wait_until(2500, [&]() {
            return controller->diagnostics().running;
        }));

        // 用户请求进入真实在线流程：submit 立即返回，任务保持运行中。
        CHECK(controller->request_resource(
            ResourceRequest{ResourceRequestKind::download_release, L"", "es-419"}));
        CHECK(wait_until(2500, [&]() {
            return submit_calls.load(std::memory_order_acquire) == 1;
        }));
        CHECK(wait_until(2500, [&]() {
            const ResourceSnapshot resources = controller->resource_snapshot();
            return resources.download.running &&
                   resources.download.received_bytes == 1024 &&
                   resources.download.expected_bytes == 4096;
        }));

        // 没有新请求，只靠观察唤醒：中间进度必须刷新到控制器快照。
        {
            std::lock_guard lock(service_mutex);
            published.download.received_bytes = 2048;
        }
        wake_observer();
        CHECK(wait_until(2500, [&]() {
            return controller->resource_snapshot().download.received_bytes == 2048;
        }));

        // 下载结束：失败原因可见，任务收尾，既有选择不受影响。
        {
            std::lock_guard lock(service_mutex);
            published.download.running = false;
            published.download.stage = ResourceDownloadStage::failed;
            published.download.failure_reason = L"网络请求失败。";
            published.download.retry_available = true;
        }
        wake_observer();
        CHECK(wait_until(2500, [&]() {
            const ResourceSnapshot resources = controller->resource_snapshot();
            return !resources.download.running &&
                   resources.download.stage == ResourceDownloadStage::failed &&
                   !resources.download.failure_reason.empty() &&
                   !resources.task.running;
        }));

        controller->request_stop();
        CHECK(controller->wait_until_exited(3000));
        wake_observer = {};
        options.resource_port = {};
        controller.reset();
    }
}

// 在线请求被资源服务立即拒绝时不能被记成成功：服务侧受理请求时清空
// last_error，被拒时写入失败原因，但不会改 availability；设置侧必须按
// 失败原因结算，失败数增加且失败原因保持可见。
void test_online_request_rejected_by_service_is_counted_as_failure() {
    SettingsOptions options = base_options(L"resource-online-rejected");
    std::mutex service_mutex;
    std::vector<ResourceRequest> requests;
    ResourceSnapshot published;
    published.availability = ResourceServiceAvailability::ready;
    options.resource_port.submit = [&](const ResourceRequest& request) {
        std::lock_guard lock(service_mutex);
        requests.push_back(request);
        // 受理在线请求后立即拒绝：受理时清空 last_error，随后写入失败
        // 原因，但 availability 保持 ready，下载也从未真正开始。
        published.task.last_error = L"未确定首选语言，无法选择下载包。";
        published.status_message = published.task.last_error;
        published.download.stage = ResourceDownloadStage::failed;
        published.download.failure_reason = published.task.last_error;
        published.download.retry_available = true;
    };
    options.resource_port.snapshot = [&]() {
        std::lock_guard lock(service_mutex);
        return published;
    };

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(2500, [&]() { return controller->diagnostics().running; }));
    CHECK(controller->request_resource(
        {ResourceRequestKind::download_release, L"", ""}));
    CHECK(wait_until(2500, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resources.task.completed_count >= 1 &&
            !diag.resources.task.running;
    }));
    {
        const auto diag = controller->diagnostics();
        CHECK(diag.resources.task.completed_count == 1);
        // 立即拒绝不是成功：失败数必须增加。
        CHECK(diag.resources.task.failed_count == 1);
        // 失败原因必须留在任务状态里，界面才能把它显示成失败而不是成功。
        CHECK(diag.resources.task.last_error ==
              L"未确定首选语言，无法选择下载包。");
        CHECK(diag.resource_guidance_status ==
              L"未确定首选语言，无法选择下载包。");
        CHECK(diag.resource_guidance_status_error);
    }
    {
        std::lock_guard lock(service_mutex);
        CHECK(requests.size() == 1);
    }

    controller->request_stop();
    CHECK(controller->wait_until_exited(3000));
    pump_messages(60);
}

int main() {
    std::fprintf(stderr, "RUN settings-resource\n");
    std::fprintf(stderr, "STEP web-url\n");
    test_only_web_urls_are_opened();
    std::fprintf(stderr, "STEP unconfigured\n");
    test_unconfigured_resource_service_reports_unavailable();
    std::fprintf(stderr, "STEP injected\n");
    test_injected_resource_port_reports_pack_fields();
    std::fprintf(stderr, "STEP background-refresh\n");
    test_background_snapshot_refresh_without_user_request();
    std::fprintf(stderr, "STEP download-progress\n");
    test_download_progress_refreshes_without_user_request();
    std::fprintf(stderr, "STEP duplicate-failure\n");
    test_duplicate_task_and_failure_preserve_previous_snapshot();
    std::fprintf(stderr, "STEP stop-nonblocking\n");
    test_stop_rejects_without_waiting_for_inflight_callback();
    std::fprintf(stderr, "STEP module-pin\n");
    test_worker_module_pin_survives_controller_during_inflight_task();
    std::fprintf(stderr, "STEP online-rejected\n");
    test_online_request_rejected_by_service_is_counted_as_failure();
    if (failures != 0) {
        std::fprintf(stderr, "%d settings resource checks failed\n", failures);
        return 1;
    }
    std::puts("Settings resource tests passed.");
    return 0;
}
