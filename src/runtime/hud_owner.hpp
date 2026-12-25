#pragma once

#include "leonidaradio/hud/overlay.hpp"

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>

namespace leonidaradio::runtime {

enum class HudOwnerState {
    stopped,
    starting,
    running,
    failed,
};

struct HudOwnerDiagnostics {
    HudOwnerState state = HudOwnerState::stopped;
    bool start_requested = false;
    bool overlay_started = false;
    bool stop_requested = false;
    bool owner_exited = false;
    hud::OverlayError start_error = hud::OverlayError::none;
    std::string error_detail;
    std::string font_path;
    hud::HudOverlayDiagnostics overlay;
};

// 每个已加载 ASI 只有一个生产 HUD 会话，由本对象通过 shared_ptr 共享。
//
// - start(module, log_sink, log_context) 在脚本首轮让出后调用；只启动 owner
//   线程。线程按 <module_dir>/LeonidaRadio/fonts/Maple.ttf 构造首屏并调用真实
//   HudOverlay::start。日志回调接收一条 event=hud 记录，成功或失败只记录一次。
// - overlay() 返回唯一 HudOverlay 的 shared_ptr，供 #7 TimelineRuntime::start
//   和 #10 HudApplyPort 复用；不得再独立创建 HUD。first_screen 的中英文诊断
//   样例保留到生产时间轴接管，之后由时间轴在无可靠数据时清屏并记录其自身原因。
// - set_scene() 只把场景交给该 overlay；请求停止后返回 false。
// - request_stop() 只发布停止信号，不等待。可在卸载回调中调用。
// - wait_until_exited() 仅用于后台/清理线程等待 owner 退出，不可在卸载回调、
//   DllMain 或 loader lock 中调用。owner 线程负责等待 overlay worker 退出后再
//   释放自身模块引用，因此卸载回调绝不会等 HUD 线程或持有最终引用。
class HudOwner final {
public:
    using LogSink = void (*)(void* context, const char* line) noexcept;

    HudOwner() noexcept;
    ~HudOwner() noexcept;
    HudOwner(const HudOwner&) = delete;
    HudOwner& operator=(const HudOwner&) = delete;
    HudOwner(HudOwner&&) = delete;
    HudOwner& operator=(HudOwner&&) = delete;

    [[nodiscard]] bool start(
        HMODULE module,
        LogSink log_sink = nullptr,
        void* log_context = nullptr) noexcept;

    [[nodiscard]] bool wait_until_ready(std::uint32_t timeout_ms) noexcept;
    [[nodiscard]] std::shared_ptr<hud::HudOverlay> overlay() const noexcept;
    [[nodiscard]] bool set_scene(const hud::HudScene& scene) noexcept;
    void request_stop() noexcept;
    [[nodiscard]] bool wait_until_exited(std::uint32_t timeout_ms) noexcept;
    [[nodiscard]] HudOwnerDiagnostics diagnostics() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace leonidaradio::runtime
