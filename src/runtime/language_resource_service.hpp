#pragma once

#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/settings/resource_service_port.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>

namespace leonidaradio::runtime {

// 发行源配置：生产使用官方仓库的发行索引，受控测试源注入同样的来源身份。
// 四个字段必须成套描述同一个来源，缺省时逐项回落到官方仓库值；官方默认
// 源不固定发行标签，索引自身声明的标签与完整包地址仍须经身份校验。
struct ReleaseSourceOptions {
    // 发行索引地址；为空时使用官方仓库最新发行索引。
    std::string index_url;
    // 允许的仓库标识；为空时使用官方仓库。
    std::string repository;
    // 允许的发行标签；为空时接受官方仓库的有效发行标签。
    std::string release_tag;
    // 允许的完整包地址前缀；为空时使用官方发行路径前缀。
    std::string bundle_url_prefix;
};

struct LanguageResourceServiceOptions {
    // 伴随目录（如 mods/LeonidaRadio）的绝对路径，直接用于 language_pack_state.json
    // 与 resources/，不依赖 CWD，也不做 parent_path() 推导。
    std::filesystem::path companion_directory;
    // 独立的资源身份期望；为空时服务只报告诊断，绝不从待验证数据库自填。
    std::map<std::string, resources::ExpectedIdentity> expected_by_resource;
    // 首选 locale 只来自系统用户 locale 的映射。为空或没有精确匹配的可用
    // 语言包时不自动猜测；已有有效手动选择不会因该偏好变化而替换。
    std::string preferred_locale;
    // 在线发行源；为空时逐项使用官方仓库的发行索引。
    ReleaseSourceOptions release_source;
    // 由设置持久状态注入的启动检查开关；默认关闭，仅提示可更新项，
    // 不在启动时后台下载语言包。
    bool startup_update_check = false;
    // 持久切换前的可选边界回调；默认无操作。资源服务在整包校验通过并装入
    // 受管快照之后、关联与选择持久化之前调用它，用来把提交停在这个边界
    // 上验证中断语义；回调返回后照旧走既有 CAS 语义，胜出即完成提交。
    std::function<void()> before_release_commit;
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

    // 与 SettingsController::resource_worker 的执行语义配套：离线请求由 submit
    // 在 settings worker 线程里同步执行完；在线请求只在 submit 里同步接纳，
    // 随后由服务自己的后台线程异步完成。
    // 完成情况看 snapshot 的 download 阶段与 task 计数；阶段与结果变化时服务会
    // 唤醒已注册的 observer，设置侧据此刷新。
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

    [[nodiscard]] resources::ManagerError query_at_time_by_locale(
        const std::string& locale,
        const std::string& resource_id,
        const std::string& audio_id,
        double seconds,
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
        double seconds,
        resources::QueryResult& result) const noexcept;
    [[nodiscard]] resources::ManagerError query_by_cue_id_by_path(
        const std::filesystem::path& path,
        const std::string& resource_id,
        const std::string& audio_id,
        const std::string& cue_id,
        resources::QueryResult& result) const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace leonidaradio::runtime

