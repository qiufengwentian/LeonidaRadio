# M2 最小样本测试包说明（#6 / #8）

本包复用当前主根 67a848f 同源的已验证生产 ASI 与阶段性人工测试 ZIP，未改动生产 ASI，未安装到 `E:\GTA6-Build\Test\Larp`。

## 包与来源

- ZIP：`LeonidaRadio-0.1.0-windows-x64-test.zip`，SHA-256 `bb50481d18f95e55320246a786789bf0cbaa7c9e8921b0f2d4aafe6ade3872cf`。
- 包内 `LeonidaRadio.asi`：594,944 字节，SHA-256 `37326766b756ccf735738e494b15bdefbe82e0ba366159ff440268cd67ade55b`。
- 同源构建证据：合并根 `4a29620`（见 `.tmp/implement-spec/reports/port-copy-final-integration.md`），Release 全量构建与 93 项 CTest 对应上述 ASI；打包证据见 `.tmp/implement-spec/reports/current-human-test-package.md`。当前主根 `67a848f` 相对 `4a29620` 未改 ASI 源码输入。
- 本机只读核验：`E:\GTA6-Build\Test\Larp\mods\ViceHook.dll` 为 SHA-256 `81faa8379dff5af0fbd7de00aa120a9d9850e8a6c6912f29d3ba2862ac433adc`（0.31.0），其 `ViceHook.log` 首行仍记录 `0.25.0 (release 935843f)`；`game-dir.txt` 指向 `E:\GTA6-Build\GTA6-Xbox`，LarpCity `v1.4-amd-rc.3`。

## 此包能验证的有限问题

1. 生产 ASI 在当前 Larp / ViceHook 组合中能否加载与正常退出，并写入 `LeonidaRadio/logs/leonidaradio.log`。
2. 日志中 `event=capability` 的 `radioStationNow` 是否可用，以及 `event=radio` 诊断是否只给出选台 hash 与 `invalid_state` / `not_audible` 等拒绝原因。
3. 关闭收音机后日志是否仍保留旧 `station_hash`，且没有上报 `playing`、录音身份 `audio_id`、剪辑版本或片内进度。

## 此包不能验证的问题

一次上车操作不能凭空取得录音标识、剪辑版本、片内时钟或字幕命中。现有 `src/runtime/plugin_runtime.cpp` 的 `refresh_radio_on_tick` 只调用 `radioStationNow()`，`RawPlaybackObservation` 的 `audible`、`recording`、`position` 均为空，未安装已验证映射；因此本包的 M2 只能验证“选台可见、播放身份与位置缺失且安全跳过”，不能作为 #6 或 #8 的实机通过证据。

## 安装与撤回

1. 退出游戏。备份 `E:\GTA6-Build\Test\Larp\mods` 中任何同名 `LeonidaRadio.asi` 与 `LeonidaRadio\`。
2. 将本 ZIP 直接解压到 `E:\GTA6-Build\Test\Larp\mods`，保持 `LeonidaRadio.asi` 与 `LeonidaRadio/` 并列，不覆盖 `ViceHook.dll`。
3. 撤回时只删除 `LeonidaRadio.asi` 与 `LeonidaRadio/`，恢复备份；保留 ViceHook 与 Larp 原有文件。

## 操作与回传

1. 记录实际游戏版本、Larp 版本、ViceHook 版本（`ViceHook.log` 首行与 DLL SHA-256）、ZIP 与 ASI SHA-256。
2. 上车开台，从节目中途连续观察约 30 秒并记下操作时间点；切到另一台再观察约 15 秒；关闭收音机再观察约 10 秒；正常退出游戏。
3. 回传完整 `LeonidaRadio/logs/leonidaradio.log`、`ViceHook.log`、操作时间戳与画面；如出现字幕，附对应截图。

## 判定口径

- 日志仅见 `station_hash` 与 `invalid_state` / `not_audible`、无 `playing` 行：证实当前生产路径缺少真实播放身份和位置，M2 仍为受阻。
- 若出现带 `playing` 的行，必须同时核对实听内容、录音/剪辑身份、片内位置与字幕行；仅有选台或截图不能判 #6/#8 通过。