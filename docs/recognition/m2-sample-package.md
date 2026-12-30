# M2 最小样本测试包说明（#6 / #8，当前 67a848f 同源）

本包由主根 `67a848f` 同源 Release 生产输入打包，未改业务代码与既有工程/SDK，未安装或启动游戏，游戏目录只读。原始 `4a29620` 旧包（`37326766…`，ZIP `bb50481d…`）只保留单独历史身份，不能再作为当前输入。

## 当前包与来源

- ZIP：`LeonidaRadio-0.1.0-windows-x64-test.zip`，9,052,417 字节，SHA-256 `f709e7e3ff7b8d8ac3957e8d80130559224dba6d8b9d6458341bf0f917c59ee5`。
- 包内 `LeonidaRadio.asi`：1,223,168 字节，SHA-256 `2fd638b3c877db3df6fff5b260ab9d684d1bbb683bf018848266e7320a2a63ce`；同目录单独 `LeonidaRadio.asi`、9 项 `SHA256SUMS.txt`、打包/重链日志、Ninja 依赖与 `capability-radio-sample.log` 供核验。
- 构建来源：C 证据根 `i15final-root-r`，`CMakeCache.txt` 的 `CMAKE_HOME_DIRECTORY=F:/Porject/LeonidaRadio`、`CMAKE_BUILD_TYPE=Release`、`CMAKE_GENERATOR=Ninja`、`LEONIDARADIO_VICEHOOK_SDK=F:/Porject/LeonidaRadio/.tmp/vicehook-v0.33.0/SDK`、MSVC `14.52.37025`（`/Z7 /O2 /Ob2 /DNDEBUG`）。
- 提交等价性：`git diff --numstat c110669..67a848f` 仅 `tests/online_selection_wiring_tests.cpp`（43+/6-），不含 `src`、`native`、`CMakeLists.txt` 的生产输入；`4a29620..67a848f` 则有 56 文件 24,226 行新增、540 行删除，含 `service/settings` 等生产输入，故 `4a29620` 不可等价当前主根。
- 本轮在独占 `i15final-root-r` 上按既有入口增量重链，Ninja `-t deps` 10 个 ASI 对象全为 VALID，24 项依赖头文件与 `ViceHook.lib` 哈希记录于 `production-build-input-hashes.txt`；同树重复链接的 PE 哈希会变化（`37DFE7FC…`、`90A0BED7…`、`45C1AFD8…`、`2978FE59…`、`2FD638B3…`），交付以本次打包实际入包字节 `2FD638B3…` 为准，不凭文件名或 mtime 判定同源。
- 打包入口：`cmake -S packaging -B <build> -DLEONIDARADIO_PRODUCTION_ASI=<本次 Release ASI>` 后 `cmake --build <build> --target package`；Python 3.14.6 / zlib 1.3.2，9 文件 10 目录，解压后 ZIP 内 ASI、字体、许可证、三份词典、README 与当前 `packaging/manifest.json` 逐项 SHA-256 一致（`manifest-hash-verify.txt`）。
- 动态宿主对应样例：`leonidaradio_capability_tests.exe radio-provider-selection-and-switch <本次 Release ASI>` 退出码 0，`capability-radio-sample.log` 显示 `feature=radioStationNow status=available reason=available scope=station_selection_only`，并在两次选台 `4660`、`22136` 后给出 `state=invalid_state ... reasons=not_audible,invalid_position,invalid_recording`，无 `playing`、录音身份或片内进度。该样例是受控宿主回归，不是实机采样。

## 可行性简表与 0 样本边界

| 目的 | 最小真实样本 | 通过判据 | 当前状态 |
| --- | ---: | --- | --- |
| 选台可见与关机保留选台 | 1 次开台 + 1 次切台 + 1 次关机 | 同一 `station_hash` 跨关机保留，且 `playing` 不残留 | 生产可调用导出 `radioStationNow()` 已确认，实机待测 |
| 第一份可核对车载电台播放样本（#6） | 1 个节目中途连续 3 个时间点 + 1 次切台 + 1 次关机 | 同一可区分录音/剪辑身份、单调递增片内位置，切台/关机及时失效 | 受阻，实机待测 |
| 排除同长不同录音歧义 | 2 条同时长不同录音各 1 组 | 录音身份可区分，位置与实听一致 | 实机待测 |
| 第一条真实字幕（#8） | 1 条实听对白 + 日志样本 + 同刻画面 | 唯一映射 `audio_id`/`audio_revision` 并命中 `cue_id`，实听与显示一致 | 实机待测 |
| 未命中清屏 | 1 个无映射/版本不符片段 | 不显示字幕并记录跳过原因 | 实机待测 |

当前真实游戏采样数：**0**。生产 `src/runtime/plugin_runtime.cpp:95` 只解析 `radioStationNow`，`:189` 填入 `raw.selection.station_hash`；`audible`、`recording`、`position` 均为空，未安装游戏录音到 `audio_id` 的映射。本包只能验证加载/退出、选台可见与缺失来源时安全跳过，明确不能提供录音/时钟，也不能作为 #6/#8 实机通过证据。

## 固定上游来源与分类

- 上游公开 SDK：ViceHook `v0.37.0` Latest，publishedAt `2026-12-28T18:28:28Z`，固定 commit `cc6d716949e9d01c3fb5f896552adfd5a3e00d97`：https://github.com/0x000NULL/vicehook/releases/tag/v0.37.0 与 https://github.com/0x000NULL/vicehook/tree/cc6d716949e9d01c3fb5f896552adfd5a3e00d97
- 证据分类（首次定义）：`P` 通过，为本轮包结构、manifest 哈希、同源生产输入、受控宿主样例；`F` 失败，无；`S` 跳过，无；`NR` 未运行，为真实游戏加载/选台、30 秒连续观察、切台、关机、实听与字幕一致性。替代宿主为上述 `radio-provider-selection-and-switch` 受控现代宿主，不能替代实机。历史全量 CTest 红与前台跳过仍归父规格，详见 `.tmp/implement-spec/reports/issue-15-final-integration.md` 与 `.tmp/implement-spec/reports/radio-m2-provenance-fix.md`。
- 本机只读基线（先前记录，实测须重新核对）：`E:\GTA6-Build\Test\Larp\mods\ViceHook.dll` SHA-256 `81faa8379dff5af0fbd7de00aa120a9d9850e8a6c6912f29d3ba2862ac433adc`（0.31.0），`ViceHook.log` 首行仍记 `0.25.0 (release 935843f)`；`game-dir.txt` 指向 `E:\GTA6-Build\GTA6-Xbox`，LarpCity `v1.4-amd-rc.3`。静态 `leonidaradio_radio_probe.exe` 对 `game_scarlett_master.exe` 为 `signature_mismatch`。

## 安装与撤回

1. 退出游戏。备份 `E:\GTA6-Build\Test\Larp\mods` 中任何同名 `LeonidaRadio.asi` 与 `LeonidaRadio\`。
2. 将本 ZIP 直接解压到 `E:\GTA6-Build\Test\Larp\mods`，保持 `LeonidaRadio.asi` 与 `LeonidaRadio/` 并列，不覆盖 `ViceHook.dll`。
3. 撤回时只删除 `LeonidaRadio.asi` 与 `LeonidaRadio/`，恢复备份；保留 ViceHook 与 Larp 原有文件。

## 操作与回传

1. 记录实际游戏版本、Larp 版本、ViceHook 版本（`ViceHook.log` 首行与 DLL SHA-256）、ZIP 与 ASI SHA-256。
2. 上车开台，从节目中途连续观察约 30 秒并记下操作时间点；切到另一台再观察约 15 秒；关闭收音机再观察约 10 秒；正常退出游戏。
3. 回传完整 `LeonidaRadio/logs/leonidaradio.log`、`ViceHook.log`、操作时间戳与画面，并记录各时间点实际听到的电台内容；如出现字幕，附对应截图，可补同刻带声音的短录屏（无需上传完整歌曲）；不得伪造录音或字幕映射。

## 判定口径

- 日志仅见 `station_hash` 与 `invalid_state` / `not_audible`、无 `playing` 行：证实当前生产路径缺少真实播放身份和位置，M2 仍为受阻。
- 若出现带 `playing` 的行，必须同时核对实听内容、录音/剪辑身份、片内位置与字幕行；仅有选台或截图不能判 #6/#8 通过。

## 2026-12-30 实机结果

上方“当前真实游戏采样数：**0**”和可行性简表状态保留为本包的历史验收快照，对应本包打包时点。此后 opt-in 诊断采样器已在实机采集 314 条样本，详见 [原生时钟采样说明](./radio-native-sampling.md)的 2026-12-30 实机采样结果节。

按用户记录，采样时电台持续可听，第三轮执行关闭。3 轮 147、97、70 条样本中，`nativeExists` 每轮先检查，`GET_MUSIC_PLAYTIME()` 314 次均为 `-1`，未得到可用播放位置、录音标识或 `audio_id`。因此 M2 仍受阻，#6 与 #8 保持开放，M2、M6、M8 不因 314 条样本通过。完整归档与分析位于主根 `.tmp/implement-spec/`，不作为本包交付内容。

下一人工对照由玩家在已运行的游戏内使用已装 ViceHook `v0.37.0` 内置 call tracer，不装新 ASI，步骤见 [ViceHook 调研](./vicehook-research.md)的 2026-12-30 实机与下一步节及主根 `.tmp/implement-spec/reports/radio-native-call-tracer-next.md`。
