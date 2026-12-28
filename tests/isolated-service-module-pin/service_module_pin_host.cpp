#include "leonidaradio/settings/resource_service_port.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <type_traits>

namespace {

using leonidaradio::settings::ResourceServiceAvailability;
using leonidaradio::settings::ResourceRequest;
using leonidaradio::settings::ResourceRequestKind;
using leonidaradio::settings::ResourceServicePort;

// 宿主只接触公开 seam：真实服务的工厂/销毁，以及公开 ResourceServicePort 类型。
using CreateServiceFn = void* (*)(const wchar_t*);
using DestroyServiceFn = void (*)(void*);
using CreatePortFn = int (*)(void*, void*);

struct FixtureApi {
    HMODULE module = nullptr;
    CreateServiceFn create_service = nullptr;
    DestroyServiceFn destroy_service = nullptr;
    CreatePortFn create_port = nullptr;
};

int failures = 0;

void stage(const char* message) {
    std::fprintf(stderr, "[service-pin] %s\n", message);
    std::fflush(stderr);
}

void expect(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

std::filesystem::path fixture_dll_path() {
    wchar_t buffer[MAX_PATH];
    const DWORD length = GetModuleFileNameW(
        nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= static_cast<DWORD>(std::size(buffer))) {
        expect(false, "host executable path resolves");
        return {};
    }
    return std::filesystem::path(buffer).parent_path() /
           L"leonidaradio_service_module_pin_fixture.dll";
}

bool prepare_scenario_directory(
    std::filesystem::path& root,
    std::filesystem::path& companion) {
    wchar_t buffer[MAX_PATH];
    const DWORD length = GetTempPathW(
        static_cast<DWORD>(std::size(buffer)), buffer);
    if (length == 0 || length >= static_cast<DWORD>(std::size(buffer))) {
        expect(false, "temporary root resolves");
        return false;
    }
    root =
        std::filesystem::path(buffer) / L"LeonidaRadioPinFixture" /
        std::to_wstring(GetCurrentProcessId());
    companion = root / L"LeonidaRadio";
    std::error_code remove_error;
    std::filesystem::remove_all(root, remove_error);
    std::error_code create_error;
    std::filesystem::create_directories(companion, create_error);
    expect(!remove_error && !create_error,
           "temporary companion directory is clean");
    return !remove_error && !create_error;
}

bool fixture_dll_loaded(const std::wstring& dll_name) {
    return GetModuleHandleW(dll_name.c_str()) != nullptr;
}

bool resolve_exports(FixtureApi& api) {
    const auto resolve = [&](const char* name) {
        return reinterpret_cast<void*>(
            GetProcAddress(api.module, name));
    };
    api.create_service =
        reinterpret_cast<CreateServiceFn>(resolve("service_module_pin_create_service"));
    api.destroy_service =
        reinterpret_cast<DestroyServiceFn>(resolve("service_module_pin_destroy_service"));
    api.create_port =
        reinterpret_cast<CreatePortFn>(resolve("service_module_pin_create_port"));
    const bool resolved = api.create_service != nullptr &&
                          api.destroy_service != nullptr &&
                          api.create_port != nullptr;
    expect(resolved, "fixture exports resolve");
    return resolved;
}

void submit_refresh(ResourceServicePort& port, const char* label) {
    ResourceRequest request{ResourceRequestKind::refresh, L"", ""};
    stage((std::string("submit -> ") + label).c_str());
    port.submit(request);
    stage((std::string("submit <- ") + label).c_str());
    const auto snapshot = port.snapshot();
    stage((std::string("snapshot <- ") + label).c_str());
    expect(snapshot.availability == ResourceServiceAvailability::ready,
           std::string(label) + ": snapshot stays ready");
    expect(snapshot.task.completed_count >= 1,
           std::string(label) + ": refresh completed");
}

void run_module_pin_lifecycle() {
    stage("resolve fixture DLL path");
    const std::filesystem::path source_dll_path = fixture_dll_path();
    if (source_dll_path.empty()) {
        return;
    }
    expect(std::filesystem::is_regular_file(source_dll_path),
           "fixture DLL exists: " + source_dll_path.string());
    if (!std::filesystem::is_regular_file(source_dll_path)) {
        return;
    }

    stage("prepare temporary scenario directory");
    std::filesystem::path scenario_root;
    std::filesystem::path companion;
    if (!prepare_scenario_directory(scenario_root, companion)) {
        return;
    }
    const std::filesystem::path dll_path =
        scenario_root / source_dll_path.filename();
    std::error_code copy_error;
    const bool copied = std::filesystem::copy_file(
        source_dll_path,
        dll_path,
        std::filesystem::copy_options::overwrite_existing,
        copy_error);
    expect(copied && !copy_error,
           "fixture DLL copy is ready: " + dll_path.string());
    if (!copied || copy_error) {
        return;
    }
    const std::wstring dll_name = dll_path.filename().wstring();

    stage("LoadLibraryW fixture DLL");
    FixtureApi api;
    api.module = LoadLibraryW(dll_path.wstring().c_str());
    expect(api.module != nullptr, "fixture DLL loads");
    if (api.module == nullptr || !resolve_exports(api)) {
        if (api.module != nullptr) {
            FreeLibrary(api.module);
        }
        return;
    }

    stage("create real LanguageResourceService inside DLL");
    void* service = api.create_service(companion.wstring().c_str());
    expect(service != nullptr,
           "real LanguageResourceService is constructed inside the DLL");
    if (service == nullptr) {
        FreeLibrary(api.module);
        return;
    }

    {
        // 端口对象本体由消费者宿主持有：构造与析构都落在 EXE 代码里，
        // 与 SettingsController/coordinator 拷贝并销毁端口的路径一致。
        stage("construct host-owned ResourceServicePort storage");
        ResourceServicePort port;
        stage("ask DLL to assemble real port into host storage");
        const int created = api.create_port(service, &port);
        expect(created == 0,
               "DLL assembles the real port into host-owned storage");
        if (created != 0) {
            api.destroy_service(service);
            FreeLibrary(api.module);
            return;
        }
        stage("port assembled; verifying public callbacks");
        expect(static_cast<bool>(port.submit),
               "real submit callback crosses the boundary");
        expect(static_cast<bool>(port.snapshot),
               "real snapshot callback crosses the boundary");
        expect(port.module_pin.handle == api.module,
               "port pin refers to the fixture DLL image");

        // 掉初始 LoadLibrary 引用，只剩端口自己持有的模块 pin。
        stage("release initial LoadLibrary reference");
        expect(FreeLibrary(api.module) != FALSE,
               "initial load reference is released");
        stage("initial FreeLibrary returned");
        expect(fixture_dll_loaded(dll_name),
               "DLL stays resident on the port pin alone");
        stage("residency check finished");
        stage("refresh on original port with only pin references");
        submit_refresh(port, "original port after initial reference release");

        {
            stage("copy host-owned port");
            ResourceServicePort copy = port;
            expect(copy.module_pin.handle == api.module,
                   "copied port keeps its own module pin");
            expect(static_cast<bool>(copy.submit) &&
                       static_cast<bool>(copy.snapshot),
                   "copied port keeps the real callbacks");
            stage("refresh on copied port");
            submit_refresh(copy, "copied port");
        }
        stage("copied port destroyed in host code");
        expect(fixture_dll_loaded(dll_name),
               "DLL stays resident after the copied port is destroyed");
        stage("refresh on original port after copy destruction");
        submit_refresh(port, "original port after copy destruction");

        // 服务对象在 DLL 内销毁；端口回调与共享状态必须继续可用。
        stage("destroy service object inside DLL");
        api.destroy_service(service);
        service = nullptr;
        stage("refresh on surviving port after service destruction");
        submit_refresh(port, "original port after service destruction");
        stage("leaving host-owned port scope");
    }
    // 宿主在上一作用域末尾销毁最后一个端口：回调先析构，最后模块 pin 释放。

    stage("final port destroyed; checking DLL unmapped");
    expect(!fixture_dll_loaded(dll_name),
           "DLL image is unmapped after the final host-owned port dies");
    std::error_code remove_error;
    const bool removed = std::filesystem::remove(dll_path, remove_error);
    expect(removed && !remove_error,
           "unloaded DLL file is deletable (no residual mapping)");
    if (removed && !remove_error) {
        std::cout << "removed unloaded fixture DLL: " << dll_path.string()
                  << '\n';
    }
    stage("lifecycle complete");
}

template <typename Port>
concept HasResourceObserverLease = requires(Port& port, std::function<void()> wake) {
    port.observe(wake);
    requires !std::is_void_v<decltype(port.observe(wake))>;
};

struct ObserverCallbackLifetime {
    std::atomic<bool>* destroyed = nullptr;

    ~ObserverCallbackLifetime() noexcept {
        if (destroyed != nullptr) {
            destroyed->store(true, std::memory_order_release);
        }
    }
};

bool wait_for_observer_wake(const std::atomic<int>& wake_count) {
    const ULONGLONG deadline = GetTickCount64() + 3000;
    while (wake_count.load(std::memory_order_acquire) == 0 &&
           GetTickCount64() < deadline) {
        Sleep(5);
    }
    return wake_count.load(std::memory_order_acquire) != 0;
}

template <typename Port>
void exercise_observer_pin_lifecycle(
    FixtureApi& api,
    void* service,
    const std::wstring& dll_name,
    std::function<void()> wake,
    const std::atomic<int>& wake_count,
    const std::atomic<bool>& callback_destroyed) {
    Port port;
    const int created = api.create_port(service, &port);
    expect(created == 0,
           "DLL assembles the real port for observer lifetime coverage");
    if (created != 0) {
        api.destroy_service(service);
        FreeLibrary(api.module);
        return;
    }

    expect(FreeLibrary(api.module) != FALSE,
           "initial load reference is released for observer lifetime coverage");
    expect(fixture_dll_loaded(dll_name),
           "port pin keeps the DLL resident before observer registration");

    if constexpr (HasResourceObserverLease<Port>) {
        using Lease = decltype(std::declval<Port&>().observe(
            std::declval<std::function<void()>>()));
        auto lease = std::make_unique<Lease>(
            port.observe(std::move(wake)));
        expect(static_cast<bool>(*lease),
               "real service returns a resource observer lease");
        expect(wait_for_observer_wake(wake_count),
               "registered observer receives the real discovery wake");

        port = {};
        const bool lease_pinned_dll = fixture_dll_loaded(dll_name);
        expect(lease_pinned_dll,
               "observer lease keeps the DLL pinned after the last port dies");
        if (!lease_pinned_dll) {
            // DLL 已经卸载时不能析构其控制块；保留泄漏以让测试安全返回确定性红。
            (void)lease.release();
            return;
        }

        Port guard;
        const int guard_created = api.create_port(service, &guard);
        expect(guard_created == 0,
               "DLL creates a guard port while the observer lease pins it");
        if (guard_created == 0) {
            *lease = {};
            expect(callback_destroyed.load(std::memory_order_acquire),
                   "releasing the observer lease destroys the callback while service lives");
            expect(fixture_dll_loaded(dll_name),
                   "guard port keeps the DLL resident after observer lease release");
            api.destroy_service(service);
            service = nullptr;
            guard = {};
        } else {
            api.destroy_service(service);
            service = nullptr;
            *lease = {};
        }
        expect(!fixture_dll_loaded(dll_name),
               "DLL unmaps only after the last port pin is released");
    } else {
        port.observe(std::move(wake));
        expect(wait_for_observer_wake(wake_count),
               "registered observer receives the real discovery wake");

        port = {};
        // 旧实现只释放 port 自己的 pin，service 仍强持有 observer 尾回调。
        // 若此处 DLL 已卸载，不能再调用 destroy_service；直接保留确定性红。
        expect(fixture_dll_loaded(dll_name),
               "observer registration remains pinned after the last port dies");
        if (fixture_dll_loaded(dll_name)) {
            api.destroy_service(service);
        }
        expect(callback_destroyed.load(std::memory_order_acquire),
               "observer callback is destroyed when its registration ends");
    }
}

void run_observer_module_pin_lifecycle() {
    stage("resolve fixture DLL path for observer lifetime coverage");
    const std::filesystem::path source_dll_path = fixture_dll_path();
    if (source_dll_path.empty()) {
        return;
    }
    expect(std::filesystem::is_regular_file(source_dll_path),
           "observer fixture DLL exists: " + source_dll_path.string());
    if (!std::filesystem::is_regular_file(source_dll_path)) {
        return;
    }

    std::filesystem::path scenario_root;
    std::filesystem::path companion;
    if (!prepare_scenario_directory(scenario_root, companion)) {
        return;
    }
    const std::filesystem::path dll_path =
        scenario_root / source_dll_path.filename();
    std::error_code copy_error;
    const bool copied = std::filesystem::copy_file(
        source_dll_path,
        dll_path,
        std::filesystem::copy_options::overwrite_existing,
        copy_error);
    expect(copied && !copy_error,
           "observer fixture DLL copy is ready: " + dll_path.string());
    if (!copied || copy_error) {
        return;
    }
    const std::wstring dll_name = dll_path.filename().wstring();

    FixtureApi api;
    api.module = LoadLibraryW(dll_path.wstring().c_str());
    expect(api.module != nullptr, "observer fixture DLL loads");
    if (api.module == nullptr || !resolve_exports(api)) {
        if (api.module != nullptr) {
            FreeLibrary(api.module);
        }
        return;
    }

    void* service = api.create_service(companion.wstring().c_str());
    expect(service != nullptr,
           "real LanguageResourceService is constructed for observer lifetime coverage");
    if (service == nullptr) {
        FreeLibrary(api.module);
        return;
    }

    std::atomic<int> wake_count{0};
    std::atomic<bool> callback_destroyed{false};
    auto lifetime = std::make_shared<ObserverCallbackLifetime>();
    lifetime->destroyed = &callback_destroyed;
    std::function<void()> wake = [lifetime, &wake_count]() noexcept {
        wake_count.fetch_add(1, std::memory_order_acq_rel);
    };
    lifetime.reset();

    exercise_observer_pin_lifecycle<ResourceServicePort>(
        api,
        service,
        dll_name,
        std::move(wake),
        wake_count,
        callback_destroyed);

    if (!fixture_dll_loaded(dll_name)) {
        std::error_code remove_error;
        const bool removed = std::filesystem::remove(dll_path, remove_error);
        expect(removed && !remove_error,
               "observer fixture DLL file is deletable after unload");
    }
    stage("observer lifetime coverage complete");
}

}  // namespace

int main() {
    run_module_pin_lifecycle();
    run_observer_module_pin_lifecycle();
    if (failures != 0) {
        std::cerr << "FAILED " << failures << " checks\n";
        return 1;
    }
    std::cout << "PASS service module pin lifecycle\n";
    return 0;
}
