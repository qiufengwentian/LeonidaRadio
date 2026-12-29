# #6 候选原生时钟最小 opt-in 采样

适用范围：ViceHook 官方 `v0.37.0`（发布 commit `cc6d716949e9d01c3fb5f896552adfd5a3e00d97`，目标 Xbox Series `v1.0.2.1` / PE timestamp `1794606036`）。仅固定已公开且确认签名的导出与 native；`AUDIO::GET_MUSIC_PLAYTIME`（`0x3BEBAF84185F2DC2`）为 `int GET_MUSIC_PLAYTIME()`、零实参，在脚本 fiber 内以 `nativeExists` 通过后调用。`VI_GET_RADIO_STATION_INFO` 未给出记录结构大小，`VI_ADD_*_RADIO_*_CALLBACK` 未给出回调签名，因此均不调用、不注册。`radioStationNow() -> uint32_t` 和 `gameState(uint32_t* known) -> uint32_t` 见官方 `sdk/inc/main.h` 与 `sdk/abi/exports.txt`。

独立诊断目标 `LeonidaRadioNativeSampler.asi` 默认不构建，由 `native/radio/CMakeLists.txt` 的 `LEONIDARADIO_NATIVE_SAMPLER=OFF` 隔离，绝不并入生产 `LeonidaRadio.asi`。仅有用户把该 `.asi` 放入游戏 `mods` 目录并让 ViceHook 加载时才是 opt-in；无额外 marker 或设置开关。日志写到 `.asi` 同目录 `LeonidaRadioNativeSampler.log`，路径按宽字符获取，用户目录含中文时可用。

## 人工触发与有界窗口

临时诊断快捷键避开设置窗口的 `Ctrl+Alt+0`，产品设置键保持不变。

- `Ctrl+Alt+9`：上升沿启动一次采样。加载 ASI 时写一条 `event=radio_native_sampler_ready` 就绪行，触发前不调用候选 native，也不写采样行。
- `Ctrl+Alt+8`：提前停止当前采样。
- 每次触发窗口 `duration_ms=75000`（75 秒），每 `500 ms` 一条，最多 `150` 条；最多 `max_triggers=3` 轮。每轮写一条 `event=radio_native_sampler_trigger`，结束时写一条 `event=radio_native_sampler_stop`，原因可能是 `duration_limit`、`sample_limit`、`stopped` 或 `native_missing`。

推荐分段操作，使 30 秒开台、15 秒切台、10 秒关机的窗口均落在采样窗内：

1. 启动游戏、载入存档并进入车辆，等能正常操作电台后再按键。
2. 按一次 `Ctrl+Alt+9`，立刻打开电台；保持约 30 秒。若需要提前结束本段按 `Ctrl+Alt+8`，否则等 75 秒自动结束。
3. 再按一次 `Ctrl+Alt+9`，立即切到另一电台；保持约 15 秒，可继续听到下一次换曲或关机准备。
4. 第三次按 `Ctrl+Alt+9`，立即关闭电台；保持约 10 秒后按 `Ctrl+Alt+8` 或等本段结束。三轮后不再触发新采样。

也可把三段改为各 30–75 秒，只要每次切台/关机在对应触发后执行。日志中 `station=` 每次采样重新读取 `radioStationNow()`，因此切台后的下一行即显示新哈希；`host_monotonic_ms=` 给出触发、采样和结束时间。

## 回传字段与边界

每行候选样本包含 `native_id=0x3BEBAF84185F2DC2`、`native_exists=0|1`、`get_music_playtime_raw`、`get_music_playtime_called`、`station`、`game_state`、`game_state_known`，并固定标注：

`candidate_raw_only=yes trusted_radio_position=no audio_id=unmapped recording_identity=absent audible=unverified`

该整数仅为候选时钟原值，不能标为可信 radio position，不能据此映射 `audio_id` 或渲染字幕。`native_exists=0` 时只写一行缺 native 记录并停止本轮，绝不调用 `GET_MUSIC_PLAYTIME`。本采样不采集音频、不做指纹、不读猜测 slot/offset、不操纵播放状态。0 游戏样本表示本改动尚未实机采集，需用户按上述步骤回传日志。

当前代码以固定 `v0.37.0` 头文件签名编译；实机应确认 ViceHook 为 `v0.37.0` 或兼容公开 ABI 的版本。
