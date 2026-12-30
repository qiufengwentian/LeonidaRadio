# #6 候选原生时钟最小 opt-in 采样

适用范围：ViceHook 官方 `v0.37.0`（发布 commit `cc6d716949e9d01c3fb5f896552adfd5a3e00d97`，目标 Xbox Series `v1.0.2.1` / PE timestamp `1794606036`）。仅固定已公开且确认签名的导出与 native；`AUDIO::GET_MUSIC_PLAYTIME`（`0x3BEBAF84185F2DC2`）为 `int GET_MUSIC_PLAYTIME()`、零实参，在脚本 fiber 内以 `nativeExists` 通过后调用。`VI_GET_RADIO_STATION_INFO` 未给出记录结构大小，`VI_ADD_*_RADIO_*_CALLBACK` 未给出回调签名，因此均不调用、不注册。`radioStationNow() -> uint32_t` 和 `gameState(uint32_t* known) -> uint32_t` 见官方 `sdk/inc/main.h` 与 `sdk/abi/exports.txt`。

独立诊断目标 `LeonidaRadioNativeSampler.asi` 默认不构建，由 `native/radio/CMakeLists.txt` 的 `LEONIDARADIO_NATIVE_SAMPLER=OFF` 隔离，绝不并入生产 `LeonidaRadio.asi`。仅有用户把该 `.asi` 放入游戏 `mods` 目录并让 ViceHook 加载时才是 opt-in；无额外 marker 或设置开关。日志写到 `.asi` 同目录 `LeonidaRadioNativeSampler.log`，路径按宽字符获取，用户目录含中文时可用。

## 人工触发与有界窗口

临时诊断快捷键避开设置窗口的 `Ctrl+Alt+0`，产品设置键保持不变。

- `Ctrl+Alt+9`：按回调的按下边沿（`!isUpNow && !wasDownBefore`）启动一次采样。ViceHook `v0.37.0` 的键盘回调实际始终传 `repeats=1`，因此不能用 `repeats==0` 判别；按住产生的重复回调不会再次触发。加载 ASI 时写一条 `event=radio_native_sampler_ready` 就绪行，触发前不调用候选 native，也不写采样行。
- `Ctrl+Alt+8`：按回调的按下边沿提前停止当前采样；按住产生的重复回调不会重复停止。
- 每次触发窗口 `duration_ms=75000`（75 秒），每 `500 ms` 一条，每轮最多 `150` 条；最多 `max_triggers=3` 轮。每轮开始都重新检查 `nativeExists` 并重置该轮样本预算，`sample_sequence` 则跨轮累计。每轮写一条 `event=radio_native_sampler_trigger`。

结束记录按原因区分：

- 提前按 `Ctrl+Alt+8` 写 `event=radio_native_sampler_stop reason=stopped`。
- 达到 75 秒写 `event=radio_native_sampler_stop reason=duration_limit`。
- 达到该轮 150 条时，末条样本行追加 `reason=sample_limit`，不另写独立 stop 行。
- `nativeExists` 为假时，只写一条含 `native_exists=0 reason=native_missing` 的缺 native 记录并结束本轮，不调用 `GET_MUSIC_PLAYTIME`，不另写独立 stop 行；下一轮触发会重新检查，绝不复用缺失结果绕过检查。
- ViceHook 的卸载 handler 返回后会立即终止脚本 fiber，因此插件重载（reload）、手动卸载或正常进程退出时不保证写出 stop 行；游戏正常退出也不调用该卸载 handler。诊断以 `ready`、`trigger`、样本行及既有宿主记录为准，不要求把 stop 行作为完整性判据。

推荐分段操作，使 30 秒开台、15 秒切台、10 秒关机的窗口均落在采样窗内：

1. 启动游戏、载入存档并进入车辆，等能正常操作电台后再按键。
2. 按一次 `Ctrl+Alt+9`，立刻打开电台；保持约 30 秒。若需要提前结束本段按 `Ctrl+Alt+8`，否则等 75 秒自动结束。
3. 再按一次 `Ctrl+Alt+9`，立即切到另一电台；保持约 15 秒，可继续听到下一次换曲或关机准备。
4. 第三次按 `Ctrl+Alt+9`，立即关闭电台；保持约 10 秒后按 `Ctrl+Alt+8` 或等本段结束。三轮后不再触发新采样。

也可把三段改为各 30–75 秒，只要每次切台/关机在对应触发后执行。日志中 `station=` 每次采样重新读取 `radioStationNow()`，因此切台后的下一行即显示新哈希；`host_monotonic_ms=` 给出触发、采样和结束时间。

## 回传字段与边界

每行候选样本包含 `native_id=0x3BEBAF84185F2DC2`、`native_exists=0|1`、`get_music_playtime_raw`、`get_music_playtime_called`、`station`、`game_state`、`game_state_known`，并固定标注：

`candidate_raw_only=yes trusted_radio_position=no audio_id=unmapped recording_identity=absent audible=unverified`

日志单行上限为 `512` 字节，完整容纳最大合法字段及 `reason=sample_limit`（例如序号 `150`、`host_monotonic_ms=1234567890`、`station=4294967295`、`game_state=0xFFFFFFFF`、`game_state_known=0xFFFFFFFF`、`get_music_playtime_raw=2147483647` 时为 385 字节），不做截断或吞行。超过上限的异常行不会写入。

日志以原始字节二进制追加写入，每行以单个 LF 结束，不写 BOM，不做 UTF-16 转码或 CRLF 转换。

该整数仅为候选时钟原值，不能标为可信 radio position，不能据此映射 `audio_id` 或渲染字幕。`native_exists=0` 时只写一行缺 native 记录并停止本轮，绝不调用 `GET_MUSIC_PLAYTIME`。本采样不采集音频、不做指纹、不读猜测 slot/offset、不操纵播放状态。0 游戏样本表示本改动尚未实机采集，需用户按上述步骤回传日志。

当前代码以固定 `v0.37.0` 头文件签名编译；实机应确认 ViceHook 为 `v0.37.0` 或兼容公开 ABI 的版本。

## 2026-12-30 实机采样结果

主根独立核验的归档日志 SHA-256 为 `0C2767A90B3C6BCCE64F99AE658640EFDBA62A929255502CDF62D8F1EEEC7310`。本次日志位于主根 `.tmp/implement-spec/real-samples/20261230/LeonidaRadioNativeSampler.log`，同目录附 `source-integrity.json` 与 `parsed-stats.json`，分析报告见 `.tmp/implement-spec/reports/radio-native-sample-20261230.md`。主会话另核对 `ViceHook.log` 记录 ViceHook `0.37.0` release `cc6d7169`、游戏 Xbox Series `1.0.2.1`，采样器 ASI SHA-256 为 `FC1172ECD0D8F143B15987561A00BB5EF26F26A615D81437F9520AFA66A1AB5F`。

日志共 314 条样本，3 轮分别 147、97、70 条。每轮先 `nativeExists` 检查且 `native_exists=1`、`get_music_playtime_called=yes`，314 次 `AUDIO::GET_MUSIC_PLAYTIME()` 均返回 `-1`。用户记录当时能一直听到电台，第三轮执行了关闭操作，因此可听场景的该接口没有产出可用时钟。`candidate_raw_only=yes`、`trusted_radio_position=no`、`audio_id=unmapped`、`recording_identity=absent`、`audible=unverified` 是采样行固定格式声明，未知录音标识、播放位置与逐秒可听状态仍需跟踪。

`radioStationNow()` 候选站哈希 `2301169230` 出现 248 条，`3175016863` 出现 66 条，唯一变化在 seq 248→249，邻接 `host_monotonic_ms` 相差 515 ms；变化发生在第三轮，精确关台时刻未记录，尚无法核对两者时序。该变化不能当作人工切台成功证据，也不据此推断站名或哈希含义。314 个 `-1` 阻止把原始时钟直接接入生产，#6 与 #8 保持开放，M2、M6、M8 不因本轮样本通过。

下一人工步骤见 [M2 样本测试包说明](./m2-sample-package.md)的 2026-12-30 实机结果节和 [ViceHook 调研](./vicehook-research.md)的 2026-12-30 实机与下一步节。
