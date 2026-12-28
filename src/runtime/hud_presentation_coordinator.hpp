#pragma once

#include "leonidaradio/hud/overlay.hpp"
#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/timeline/timeline_runtime.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace leonidaradio::runtime {

// 生产首选 locale：只映射到官方语言包实际使用的 locale。
// 官方目录提供 ko / ru / zh-Hans / zh-Hant，没有英文包，英文界面不产生偏好。
[[nodiscard]] std::string preferred_locale_for_ui_language(
    leonidaradio::settings::UiLanguage language) noexcept;
// 把系统 locale 名（zh-Hans-CN、zh-TW、ko-KR…）映射到官方语言包 locale；
// 映射不到时返回空字符串，由服务按稳定顺序选择。
[[nodiscard]] std::string preferred_locale_from_locale_name(
    std::wstring_view locale_name) noexcept;
// 系统用户 locale 的映射结果；取不到时返回空字符串。
[[nodiscard]] std::string preferred_locale_from_system() noexcept;

struct CoordinatorDiagnostics {
    bool running = false;
    bool stop_requested = false;
    bool exited = false;
    bool settings_active = false;
    bool resource_unavailable_reported = false;
    std::uint64_t publish_count = 0;
    std::uint64_t rejected_count = 0;
    std::uint64_t settings_applied_count = 0;
    std::uint64_t timeline_applied_count = 0;
    std::wstring font_path;
    int spacing_percent = -40;
    std::string last_error;
};

class HudPresentationCoordinator final {
public:
    using LogSink = void (*)(void* context, const char* line) noexcept;

    HudPresentationCoordinator() noexcept;
    ~HudPresentationCoordinator() noexcept;
    HudPresentationCoordinator(const HudPresentationCoordinator&) = delete;
    HudPresentationCoordinator& operator=(const HudPresentationCoordinator&) = delete;
    HudPresentationCoordinator(HudPresentationCoordinator&&) = delete;
    HudPresentationCoordinator& operator=(HudPresentationCoordinator&&) = delete;

    [[nodiscard]] bool start(
        HMODULE module,
        std::shared_ptr<hud::HudOverlay> overlay,
        LogSink log_sink = nullptr,
        void* log_context = nullptr) noexcept;
    // 生产入口：后台创建真实 LanguageResourceService 与唯一 SettingsController。
    // companion_directory 固定为 <ASI 目录>/LeonidaRadio，ExpectedIdentity 固定为
    // 官方 v1.4.2 独立 profile；不在此线程执行目录扫描或 ZIP 解压。
    [[nodiscard]] bool start_with_production_resources(
        HMODULE module,
        std::shared_ptr<hud::HudOverlay> overlay,
        LogSink log_sink = nullptr,
        void* log_context = nullptr) noexcept;

    [[nodiscard]] timeline::TimelineScenePort timeline_port() noexcept;
    // Binds a real SettingsController to this coordinator's shared HUD session.
    [[nodiscard]] settings::HudApplyPort settings_port() noexcept;
    [[nodiscard]] bool request_resource(
        const settings::ResourceRequest& request) noexcept;
    [[nodiscard]] settings::ResourceSnapshot resource_snapshot() const noexcept;
    // 只查询当前服务实例选中的同一个语言包，不重开 LanguagePackManager。
    [[nodiscard]] resources::ManagerError query_selected_at_time(
        const std::string& resource_id,
        const std::string& audio_id,
        double position_seconds,
        resources::QueryResult& result) const noexcept;
    [[nodiscard]] CoordinatorDiagnostics diagnostics() const noexcept;
    [[nodiscard]] hud::HudScene current_scene() const noexcept;

    void request_stop() noexcept;
    [[nodiscard]] bool wait_until_ready(std::uint32_t timeout_ms) noexcept;
    [[nodiscard]] bool wait_until_exited(std::uint32_t timeout_ms) noexcept;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace leonidaradio::runtime
