#include "leonidaradio/settings/resource_service_port.hpp"
#include "runtime/language_resource_service.hpp"

#include <windows.h>

#include <filesystem>
#include <memory>
#include <utility>

namespace {

using leonidaradio::runtime::LanguageResourceService;
using leonidaradio::runtime::LanguageResourceServiceOptions;
using leonidaradio::settings::ResourceServicePort;

struct ServiceHolder {
    std::unique_ptr<LanguageResourceService> service;
};

LanguageResourceServiceOptions options_for(const wchar_t* companion_path) {
    LanguageResourceServiceOptions options;
    options.companion_directory =
        std::filesystem::path(companion_path == nullptr ? L"" : companion_path);
    // 与仓库隔离夹具相同的纯临时小 ASCII 资源身份，只验证 manager 可用。
    options.expected_by_resource = {
        {"radio", {"radio", "demo-audio-rev-v1"}},
        {"music", {"music", "demo-audio-rev-v1"}},
    };
    return options;
}

HMODULE module_containing_this_code() {
    HMODULE module = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&module_containing_this_code),
            &module) == FALSE ||
        module == nullptr) {
        return nullptr;
    }
    return module;
}

}  // namespace

extern "C" __declspec(dllexport) void* service_module_pin_create_service(
    const wchar_t* companion_path) {
    try {
        auto holder = std::make_unique<ServiceHolder>();
        holder->service =
            std::make_unique<LanguageResourceService>(options_for(companion_path));
        return holder.release();
    } catch (...) {
        return nullptr;
    }
}

extern "C" __declspec(dllexport) void service_module_pin_destroy_service(
    void* raw) {
    auto* holder = static_cast<ServiceHolder*>(raw);
    delete holder;
}

// 把真实服务对象产出的端口装配到调用方（消费者宿主）提供的 ResourceServicePort
// 存储中。端口对象本体的构造与析构都留在宿主，最后一个回调的销毁与最后一个
// 模块 pin 的释放由宿主代码执行，与生产 SettingsController/coordinator 的消费
// 方式一致；DLL 内不删除自己最后 pin 所保护的对象，避免夹具自造自卸载 AV。
extern "C" __declspec(dllexport) int service_module_pin_create_port(
    void* raw,
    void* port_storage) {
    auto* holder = static_cast<ServiceHolder*>(raw);
    auto* out = static_cast<ResourceServicePort*>(port_storage);
    if (holder == nullptr || holder->service == nullptr || out == nullptr) {
        return 1;
    }
    try {
        HMODULE module = module_containing_this_code();
        if (module == nullptr) {
            return 2;
        }
        *out = holder->service->create_port(module);
        return 0;
    } catch (...) {
        return 3;
    }
}
