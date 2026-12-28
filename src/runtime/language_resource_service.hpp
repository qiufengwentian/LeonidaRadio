#pragma once

#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/settings/resource_service_port.hpp"

#include <filesystem>
#include <map>
#include <memory>
#include <string>

namespace leonidaradio::runtime {

struct LanguageResourceServiceOptions {
    // 伴随目录（如 mods/LeonidaRadio）的绝对路径，直接用于 language_pack_state.json
    // 与 resources/，不依赖 CWD，也不做 parent_path() 推导。
    std::filesystem::path companion_directory;
    // 独立的资源身份期望；为空时服务只报告诊断，绝不从待验证数据库自填。
    std::map<std::string, resources::ExpectedIdentity> expected_by_resource;
    // 首选 locale 只来自系统用户 locale 的映射。为空或没有精确匹配的可用
    // 语言包时不自动猜测；已有有效手动选择不会因该偏好变化而替换。
    std::string preferred_locale;
};

class LanguageResourceService final {
public:
    explicit LanguageResourceService(LanguageResourceServiceOptions options);
    ~LanguageResourceService() noexcept;
    // 已发出的 ResourceServicePort 回调与 *this 共享状态，服务对象先销毁仍安全。
    // request_stop() 只置停，不等待在途任务；完全清理由端口/回调析构自然完成。
    void request_stop() noexcept;
    [[nodiscard]] bool stopped() const noexcept;

    LanguageResourceService(const LanguageResourceService&) = delete;
    LanguageResourceService& operator=(const LanguageResourceService&) = delete;
    LanguageResourceService(LanguageResourceService&&) = delete;
    LanguageResourceService& operator=(LanguageResourceService&&) = delete;

    // 与 SettingsController::resource_worker 的执行语义配套：submit 同步执行当前
    // 请求，长期 IO 与解压不会在 UI 线程执行；Settings 已有单层串行队列。
    [[nodiscard]] settings::ResourceServicePort create_port(HMODULE module);
    [[nodiscard]] settings::ResourceSnapshot snapshot() const;

    // 查询始终使用本服务实例内部同一个 LanguagePackManager 的当前选中包。
    // 不额外创建管理器，不读取待验证数据库来推断独立 ExpectedIdentity。
    [[nodiscard]] resources::ManagerError query_selected_at_time(
        const std::string& resource_id,
        const std::string& audio_id,
        double seconds,
        resources::QueryResult& result) const noexcept;
    [[nodiscard]] resources::ManagerError query_selected_by_cue_id(
        const std::string& resource_id,
        const std::string& audio_id,
        const std::string& cue_id,
        resources::QueryResult& result) const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace leonidaradio::runtime

