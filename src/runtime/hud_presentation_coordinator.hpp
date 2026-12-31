#pragma once

#include "runtime/language_resource_service.hpp"
#include "leonidaradio/hud/overlay.hpp"
#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/settings/settings.hpp"
#include "leonidaradio/timeline/timeline_runtime.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace leonidaradio::runtime {

// 把系统 locale 名规范化到语言包 locale：中文保留 script/地区规则，
// 其他语言保留脚本或三位数字地区（例如 ja-JP -> ja、es-419 -> es-419），
// 非法输入返回空字符串。这里不维护语言白名单。
[[nodiscard]] std::string preferred_locale_from_locale_name(
    std::wstring_view locale_name) noexcept;
// 取当前系统 locale 并按上述规则规范化；取不到时返回空字符串。
[[nodiscard]] std::string preferred_locale_from_system() noexcept;
// 当前快照中已安装且可供服务只读查询的语言包 locale 集合。
// ResourceSnapshot::preferred_locale 是服务观察到的规范化系统偏好元数据；
// selected_locale 是资源中心当前选中的包，不是自动字幕语言覆盖。自动字幕
// 策略只读取显式传入的 system_preferred，并与当前可选已装 locale 匹配。
[[nodiscard]] std::vector<std::string> installed_caption_locales(
    const settings::ResourceSnapshot& resources);
// 自动全局字幕语言的已安装解析：先以同一规范化规则命中已装可选的系统
// 首选，未命中时仅在已装 en/en-* 包存在时回退英语；否则返回空串供调用方
// fail-closed。不可用资源不会参与选择。
[[nodiscard]] std::string auto_global_caption_locale(
    const settings::ResourceSnapshot& resources,
    const std::string& system_preferred);
// 四路有效语言：单路覆盖优先，其次手动全局，最后自动全局已安装解析。
// 返回空串表示没有已安装的可用语言，调用方必须保持 fail-closed。
[[nodiscard]] std::string effective_caption_locale(
    const settings::SettingsState& state,
    timeline::TimelineCaptionChannel channel,
    const settings::ResourceSnapshot& resources,
    const std::string& system_preferred) noexcept;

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

struct QueryDiagnostics {
    std::uint64_t query_count = 0;
    std::uint64_t hit_count = 0;
    double last_latency_ms = 0.0;
    double average_latency_ms = 0.0;
    double max_latency_ms = 0.0;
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
    // release_source 为空时逐项使用官方仓库发行索引；受控测试源注入同样的
    // 来源身份（索引地址、仓库、发行标签与完整包地址前缀），生产默认值不变。
    [[nodiscard]] bool start_with_production_resources(
        HMODULE module,
        std::shared_ptr<hud::HudOverlay> overlay,
        LogSink log_sink = nullptr,
        void* log_context = nullptr,
        const ReleaseSourceOptions& release_source = {}) noexcept;

    [[nodiscard]] timeline::TimelineScenePort timeline_port() noexcept;
    // Supplies the TimelineRuntime's localized query port using the same
    // LanguageResourceService/manager instance. Query callbacks resolve the
    // effective locale for the policy channel and query read-only by locale;
    // they never change the resource-center selection.
    [[nodiscard]] timeline::TimelineQueryPort timeline_query_port() noexcept;
    // Current effective locale for one timeline channel under the coordinator's
    // accepted settings and resource snapshot. Used by the settings-to-runtime
    // adapter to build the next TimelineDisplayPolicy.
    [[nodiscard]] std::string active_caption_locale(
        timeline::TimelineCaptionChannel channel) const noexcept;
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
    // #19 资源叶子交付后接线：按显式 locale 只读查询同一服务当前已验证语言包，
    // 不改动选中包状态，也不新建 LanguagePackManager。
    [[nodiscard]] resources::ManagerError query_at_time_by_locale(
        const std::string& locale,
        const std::string& resource_id,
        const std::string& audio_id,
        double position_seconds,
        resources::QueryResult& result) const noexcept;
    [[nodiscard]] resources::ManagerError query_by_cue_id_by_locale(
        const std::string& locale,
        const std::string& resource_id,
        const std::string& audio_id,
        const std::string& cue_id,
        resources::QueryResult& result) const noexcept;
    [[nodiscard]] resources::ManagerError query_at_time_by_path(
        const std::filesystem::path& path,
        const std::string& resource_id,
        const std::string& audio_id,
        double position_seconds,
        resources::QueryResult& result) const noexcept;
    [[nodiscard]] resources::ManagerError query_by_cue_id_by_path(
        const std::filesystem::path& path,
        const std::string& resource_id,
        const std::string& audio_id,
        const std::string& cue_id,
        resources::QueryResult& result) const noexcept;
    [[nodiscard]] CoordinatorDiagnostics diagnostics() const noexcept;
    [[nodiscard]] QueryDiagnostics query_diagnostics() const noexcept;
    [[nodiscard]] hud::HudScene current_scene() const noexcept;
    // 返回内部唯一控制器的弱引用，不延长其生命周期。
    [[nodiscard]] std::weak_ptr<settings::SettingsController>
    settings_controller() const noexcept;

    void request_stop() noexcept;
    [[nodiscard]] bool wait_until_ready(std::uint32_t timeout_ms) noexcept;
    [[nodiscard]] bool wait_until_exited(std::uint32_t timeout_ms) noexcept;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace leonidaradio::runtime
