# ViceHook 与字幕同步调研

2026-12-25，按官方发布、固定标签下的公开 SDK 和文档静态核对。实机加载、识别率、同步误差和帧耗时待测。

## 本地基线

- LarpCity v1.4-amd-rc.3 的 game-dir.txt 指向 E:\GTA6-Build\GTA6-Xbox。游戏清单版本 1.0.2.1 与 ViceHook 标注的版本一致。
- .tmp/vicehook/bin/ViceHook.dll 的 SHA-256 为 `81faa8379dff5af0fbd7de00aa120a9d9850e8a6c6912f29d3ba2862ac433adc`，与 [0.31.0 发布页](https://github.com/0x000NULL/vicehook/releases/tag/v0.31.0) 一致。ViceMenu.asi 为可选菜单。
- 0.31.0 保留为初始支持基线，SDK 缓存为 `.tmp/vicehook/SDK`。此前核对的 Test/Larp/mods/ViceHook.dll 哈希也与 0.31.0 一致，现存日志首行记录的是 0.25.0，实测时需要核对当次启动记录。
- 官方最新正式版已为 `v0.32.0`，`published_at` 为 `2026-12-24T18:23:28Z`，即北京时间 2026-12-25 02:23:28。发布页标明适用 Xbox Series 构建 `v1.0.2.1`、PE timestamp `1794606036`。本地独立缓存为 `.tmp/vicehook-v0.32.0`，SDK 位于其 `SDK/` 目录。[0.32.0 发布页](https://github.com/0x000NULL/vicehook/releases/tag/v0.32.0)
- 已下载并校验官方 `ViceHook-0.32.0-windows-x64.zip`，SHA-256 为 `49547065a747fb35c4c8dbe725c6ce5f843843f7f1e7806f62508e9c99a64a4a`。解压后 `bin/ViceHook.dll` 的 SHA-256 为 `c2bd4413f96243a32a7fdda116161ba47634e6c64f2e7fb02129cb95c71c1623`，与发布资产摘要及文件清单一致。原 0.31.0 缓存继续保留。[官方资产与文件校验信息](https://github.com/0x000NULL/vicehook/releases/tag/v0.32.0)
- STABILITY.md 面向 1.x 承诺接口稳定，并说明 1.0 前的发行也已遵循导出、结构、常量及 native 名称的前四项约束。具体游戏构建、NativeDB 名称及某项功能在目标构建上是否可用仍需分别核对；`getHookFeature` 返回 0 时对应能力不可用。[v0.32.0 稳定性约定](https://github.com/0x000NULL/vicehook/blob/v0.32.0/STABILITY.md) · [能力查询声明](https://github.com/0x000NULL/vicehook/blob/v0.32.0/sdk/inc/main.h)

## 0.32.0 生命周期契约

本次通过 GitHub MCP 读取 `v0.31.0`、`v0.32.0` 的公开 `sdk/inc/main.h`，并核对缓存头文件与标签 blob 一致。比较声明得到 29 个新增导出声明，既有声明保持一致。`scriptRegister` 和 `scriptUnregister` 仍可从任意线程及 DllMain 调用，注销结束该模块所有脚本。脚本以 fiber 在游戏脚本线程运行，循环每轮调用 `scriptWait`，等待仅适用于脚本 fiber。[v0.31.0 头文件](https://github.com/0x000NULL/vicehook/blob/v0.31.0/sdk/inc/main.h) · [v0.32.0 头文件](https://github.com/0x000NULL/vicehook/blob/v0.32.0/sdk/inc/main.h)

`unloadHandlerRegister` 的声明和约束保持一致。回调在脚本线程上执行，于 reload 时先于脚本 fiber 删除和 DLL detach，可调用 natives，须在几毫秒内返回并避免等待锁或线程。回调内 `scriptWait` 立即返回，会等待的导出（如 `spawnVehicle`、`giveWeapon`）被拒绝。游戏正常退出以及由其他加载器加载的模块均不会触发该回调。普通 reload 仍按回调、结束脚本、宿主清理、DLL detach、重新加载的顺序执行，脚本在最后一次 `scriptWait` 处结束，栈上局部对象析构函数不会运行，需要自行处理其资源。[v0.32.0 头文件](https://github.com/0x000NULL/vicehook/blob/v0.32.0/sdk/inc/main.h) · [公开热重载文档](https://github.com/0x000NULL/vicehook/blob/v0.32.0/docs/wiki/hot-reload.md)

0.32.0 新增了游戏线程仍在插件 hook 内时的保留情形。宿主可让旧 DLL 保留到游戏退出，同时加载新副本，旧副本不会收到 `DLL_PROCESS_DETACH`，`ViceHook.log` 记录保留原因。插件若自行创建工作线程，需要在 unload handler 发出停止信号并安排清理，同时遵守回调的等待约束。自定义 hook、VISE 席位及无法从临时副本重载的插件仍有文档列出的独立限制。[公开热重载文档](https://github.com/0x000NULL/vicehook/blob/v0.32.0/docs/wiki/hot-reload.md) · [0.32.0 变更日志](https://github.com/0x000NULL/vicehook/blob/v0.32.0/CHANGELOG.md)

发行说明还记录 VISE 或 ScriptHook VI 插件初始化失败后的清理、启动期 reload 延后到加载结束、VISE shutdown 不重复执行等修复，这批条目标注为尚未实机检查。`vise_plugin_shutdown`、`shvi_plugin_unload` 在 reload 时可调用 natives，原 ViceHook unload handler 已支持这一能力。这些兼容入口不等同于原生 ASI 的完整退出去留证明，项目的 #2 仍需通过自身自动回归及 M1 两轮实机日志验收。[0.32.0 变更日志](https://github.com/0x000NULL/vicehook/blob/v0.32.0/CHANGELOG.md) · [0.32.0 发布说明](https://github.com/0x000NULL/vicehook/releases/tag/v0.32.0)

## 0.32.0 新能力与四路播放信息

| 公开能力 | SDK 提供的信息与约束 | 本项目可用范围 |
| --- | --- | --- |
| `gameState(&known)` | 返回 loading、faded out、fading、map、pause menu、paused、switching、cutscene、dead、shop menu、phone、menu 及 not ready 等状态位。`known` 标明当前可判断位，未置位的含义是未知。暂停菜单期间自建线程只能得到 `PAUSED`、`NOT_READY` 等有限状态。可从任意线程调用，首次调用开始逐帧读取 | 可作为暂停和呈现的候选门控。`MAP`、`PAUSE_MENU`、`PAUSED`、`SWITCHING`、`CUTSCENE`、`SHOP_MENU` 来自上游读码而尚未在测试运行中观察到开启，上游也说明无法判断任务已接管控制的情况 |
| `worldToScreen`、`raycast` | 二者限脚本线程。`worldToScreen` 返回屏幕左上起 0 至 1 的坐标，点位于屏幕外或相机后时返回 FALSE。`raycast` 返回 1 命中、0 无遮挡、-1 无法执行，可给出命中点、法线及实体；仅世界碰撞已加载处有效，独立射线位尚待实机验证 | 可用于字幕定位与遮挡判断。说话人、当前对白及播放位置仍需独立证据 |
| `worldGetNear` | 限脚本线程，在三维半径内由近到远返回到 ped、vehicle 或 object，返回总数可超过容量。只列出已取得脚本句柄的实体，ped 列表包含玩家，部分交通车辆不在列表中 | 可缩小候选实体范围，当前发声实例及对白关联仍需独立确认 |
| `phoneCall` | 限脚本线程，针对构建 1.0.2.1。返回 1 表示通话中，0 表示无通话，-1 表示无法读取且不改动输出。提供状态、方向、结束方式、contact、set、conversation、handle、phase、flags 及保留字段 | 为电话通话提供公开身份线索，contact 等身份线索不等同于车载电台、歌曲、行人或警频的通用录音标识 |

以上字段及其适用范围来自固定标签下的公开头文件和 wiki。[SDK main.h](https://github.com/0x000NULL/vicehook/blob/v0.32.0/sdk/inc/main.h) · [世界与实体 API](https://github.com/0x000NULL/vicehook/blob/v0.32.0/docs/wiki/cpp-world.md) · [电话 API](https://github.com/0x000NULL/vicehook/blob/v0.32.0/docs/wiki/cpp-phone-and-hud.md)

能力探测和调用时机影响这些 API 的可用性。文档说明 `raycast`、`worldGetNear` 等在目标构建缺少必要 native 时可通过 `getHookFeature` 报告不可用。`gameState` 的 `phone` 位需要先调用 `phoneScreenOpen` 才开始识别。`phoneCall` 首次调用启动逐帧观察，排队中的电话在接通前读作无通话，拨号尚未产生通话数据时 `handle`、`set`、`conversation` 为 0 且 `phase` 为 -1。结束的通话保留到下一次通话开始，通话数据搬移可能错过结束状态，替换通话时旧通话会结束一帧。重定位数据时一次读取可耗时约 0.1 秒，稳定后通常每分钟至多一次。已实机观察到拨号、交谈及听到结束，响铃、来电和其余结束方式尚未实机观察。[SDK main.h](https://github.com/0x000NULL/vicehook/blob/v0.32.0/sdk/inc/main.h) · [0.32.0 变更日志](https://github.com/0x000NULL/vicehook/blob/v0.32.0/CHANGELOG.md)

本次 SDK 差异核对中，`natives.h`、`types.h`、`nativecaller.h` 在规范化换行后与 0.31.0 相同。新增的 29 个导出声明中未发现直接给出汽车电台节目、歌曲、行人对白、警频四路当前录音标识及同步播放位置的通用接口。已有 `GET_MUSIC_PLAYTIME`、`GET_CURRENT_SCRIPTED_CONVERSATION_LINE`、`_GET_LAST_PLAYED_SPEECH_FOR_PED` 仍需针对通道验证语义、录音映射及更新时机。[v0.31.0 natives.h](https://github.com/0x000NULL/vicehook/blob/v0.31.0/sdk/inc/natives.h) · [v0.32.0 natives.h](https://github.com/0x000NULL/vicehook/blob/v0.32.0/sdk/inc/natives.h) · [新增导出所在头文件](https://github.com/0x000NULL/vicehook/blob/v0.32.0/sdk/inc/main.h)

## 如何判断字幕能否同步

0.31.0 与 0.32.0 的公开 SDK 均注明 `radioStationNow` 在收音机关机时也能返回选台。`audioState` 读取的是 `audioPlay`、`audioPlayAt` 播放句柄的样本计数与音量，声音由 Windows XAudio2 播放，不经过游戏混音器，适用于插件自己的音频文件。natives.h 中的 GET_MUSIC_PLAYTIME 和行人语音哈希需分别验证适用范围和更新时机。[0.32.0 公开头文件](https://github.com/0x000NULL/vicehook/blob/v0.32.0/sdk/inc/main.h) · [声音 API](https://github.com/0x000NULL/vicehook/blob/v0.32.0/docs/wiki/cpp-events-and-storage.md)

从车载电台中途切入时，选台状态只告诉我们频道。要显示正确的一行，还需要知道当前可听的录音版本和播放位置。0.32.0 的 `radioStationAdd` 仍播放插件提供的音频文件，`radioStationTune(0)` 新增了仅撤销调用者自身选台的所有权约束，其他插件接管后不会撤销其选台，调用仍返回 TRUE，失败的选台也不会清掉其他插件的选择。四路播放适配仍按各路真实标识和时序验证，信息不足的片段按既定 ADR 跳过。[0.32.0 公开头文件](https://github.com/0x000NULL/vicehook/blob/v0.32.0/sdk/inc/main.h) · [0.32.0 变更日志](https://github.com/0x000NULL/vicehook/blob/v0.32.0/CHANGELOG.md)

| 场景 | 实机验证要回答的问题 |
| --- | --- |
| 车载节目 | 同时长的两条新闻能否区分？关闭收音机后能否及时清掉旧句？ |
| 歌曲 | 中途切台能否直接显示当前行？同曲不同剪辑能否选对时间轴？ |
| 警用电台 | 能否区分排队中的通报与已经出声的通报？ |
| 行人对白 | 两人交谈时能否把每句关联到正确的人？镜头移开后如何显示？ |

## 参考项目与数据

- [LeonidaSub 的播放匹配说明](https://github.com/Rakanrkk/LeonidaSub/blob/main/docs/m0-analysis.md) 描述了如何结合播放实例、编号和时钟选取字幕。其游戏版本相关的判断需要独立验证。
- [GameSub Overlay 自测](https://github.com/jimokulou2-ops/gamesub-overlay#performance-and-testing) 在 9700X 上四库持续搜索约占 2.6 至 2.8 个逻辑核、3.1 GB 内存。评估时应分别测量识别和绘制开销。
- [翻译项目](https://github.com/liusihang/GTAVI-LocalizationPlus-Translations) 独立发布字幕包，共用声纹库由 Veyra-LocalizationPlus 提供。[v1.3.0](https://github.com/liusihang/GTAVI-LocalizationPlus-Translations/releases/tag/v1.3.0) 的简繁中文均覆盖四类资源。
- 按[数据契约](https://github.com/liusihang/GTAVI-LocalizationPlus-Translations/blob/HEAD/SPEC.md)，先核对 resource_id 和 audio_revision，再按 audio_id 选轨、cue_id 关联译文。源时间以毫秒计，运行库的 a、b 以秒计。游戏内录音标识与 audio_id 的映射仍待验证。

## 2026-12-27 最新核对（v0.35.0）

本节是 2026-12-27 对官方最新发布的静态核对。上方 0.32.0 段落与 0.31.0 记录保留为 2026-12-25 的历史快照；本节更新的是公开版本与命名线索，不推翻此前实机边界。官方最新发布为 `v0.35.0`，`published_at` 为 `2026-12-26T18:21:40Z`，即北京时间 2026-12-27 02:21:40，对应 commit `875d5718aafa2d4f8e121aac78c51dc12f002965`。本轮仅查官方发布页、固定 commit 的 SDK 头文件与 `natives.html` 缓存，未下载发行 zip，未修改 SDK 依赖或游戏目录，也未重做全部 Native 覆盖率统计。[v0.35.0 发布页](https://github.com/0x000NULL/vicehook/releases/tag/v0.35.0) · [固定 commit main.h](https://github.com/0x000NULL/vicehook/blob/875d5718aafa2d4f8e121aac78c51dc12f002965/sdk/inc/main.h) · [固定 commit natives.h](https://github.com/0x000NULL/vicehook/blob/875d5718aafa2d4f8e121aac78c51dc12f002965/sdk/inc/natives.h) · [natives.html](https://github.com/0x000NULL/vicehook/blob/875d5718aafa2d4f8e121aac78c51dc12f002965/docs/wiki/natives.html)

将本地 0.33 的 `main.h` 与固定 0.35 的 `main.h` 去注释、归一化后比较，双方均为 351 条 `VH_API` 声明且集合相同，因此 0.35 在本项目已核对范围内没有新增导出。0.34 与 0.35 的变化集中在 `natives.h` 与 `natives.html` 的大量 Native 命名和类型修正，以及每次 Native 内存检查开销的降低；降低开销一项标注为上游仅在游戏外测，本项目尚未实测帧耗时。这属于公开静态核对结论，不代替目标游戏构建上的运行验证。

`natives.html` 与固定 SDK 的关键候选如下，均为 `inferred-descriptive, not checked in game`。旧 `_0x` 同 hash 条目在本地 0.33 `natives.h` 中已存在，新增命名只改善可读性与线索，不代表新增游戏能力，也不证明这些 hash 在目标构建可用。

| 候选命名 | hash | 缓存页面给出的线索 |
| --- | --- | --- |
| `VI_GET_PED_CURRENT_SPEECH_HASH` | `0x56C92433B5671DD7` | 从 ped 语音数据读取当前对白名称 hash，无语音时为 0；脚本常与 `IS_ANY_SPEECH_PLAYING` 并用并比对固定 hash |
| `VI_GET_CONVERSATION_LINE_TIME_LEFT` | `0x2B5C25E06CA24269` | 按 conversation 与行号给出该行剩余毫秒数，与 `VI_GET_SCRIPTED_CONVERSATION_TIME_LEFT` 同一实现、行数替换为指定行 |
| `VI_GET_SCRIPTED_CONVERSATION_TIME_LEFT` | `0xE70B727DD6A7A614` | 给出脚本化会话剩余毫秒数，未播放时为 0，按最后一行结束时间减已播放时间 |
| `VI_IS_POLICE_REPORT_PLAYING` | `0x3228AB1245B77A2D` | 警频通报正在播放或排队等待时为 true，判定依据是通报系统空闲标记关闭 |
| `VI_GET_RADIO_STATION_INFO` | `0x677FF584DDFB6EF5` | 按电台名称 hash 填充记录，含名称 hash、第二 hash、文本标签与数值 |

实体电台开关与切台回调同样为 `inferred-descriptive, not checked in game`：`VI_ADD_ENTITY_RADIO_ON_OFF_CALLBACK`（`0x162F83ECA6218A46`，`entity, any`，返回回调 id，收到开关布尔值）、`VI_ADD_ENTITY_RADIO_STATION_CALLBACK`（`0x0EBE4BD680AD8903`，`entity, any`，收到新台名称 hash 或 `"off"` hash）、`VI_ADD_PLAYER_RADIO_STATION_CALLBACK`（`0x091882DE52B6EA54`，`any`）以及 `VI_REMOVE_RADIO_CALLBACK`（`0xFDCAF8B7B65A82CA`，`int`）。页面说明 `any` 参数是脚本函数，回调列表由电台管理器维护。

这些命名线索仍不构成四路完整录音到 `audio_id`/clip 位置的实测证明；`radioStationNow` 在关机时保留选台、`audioState` 仅统计插件自己经 `audioPlay`/`audioPlayAt` 播放的音频这两项边界维持不变。需在人工辅助实机测试中确认四项：语音 hash 到字幕条目及变体的映射、剩余时间在暂停与打断语境中的单位与语义、`VI_IS_POLICE_REPORT_PLAYING` 是否只在警频实际已播出时为真、电台开关与切台回调的参数及所有权契约。本节仅覆盖公开静态核对；上述四项与识别率、同步误差及帧耗时均属实机边界。

## 2026-12-30 实机与下一步（v0.37.0）

2026-12-30 实机采样 314 条样本，3 轮 147/97/70 条；ViceHook `0.37.0` release `cc6d7169`、游戏 Xbox Series `1.0.2.1`、本轮 opt-in 采样器 ASI SHA-256 `FC1172ECD0D8F143B15987561A00BB5EF26F26A615D81437F9520AFA66A1AB5F`。日志 SHA-256 `0C2767A90B3C6BCCE64F99AE658640EFDBA62A929255502CDF62D8F1EEEC7310`，归档位于主根 `.tmp/implement-spec/real-samples/20261230/`。用户记录电台持续可听，第三轮执行关闭，而 `GET_MUSIC_PLAYTIME()` 314 次均返回 `-1`。`radioStationNow()` 候选哈希在 seq 248→249 由 `2301169230` 变为 `3175016863`，邻接 `host_monotonic_ms` 相差 515 ms；变化发生在第三轮，精确关台时刻未记录，尚无法核对两者时序，不能作为人工切台成功证据，也不推断站名或哈希含义。详见 [原生时钟采样说明](./radio-native-sampling.md)的 2026-12-30 实机采样结果节。

NativeDB 当前把 `GET_MUSIC_PLAYTIME` 记为无参 `int`、`not checked in game`，`VI_GET_RADIO_STATION_INFO` 是 station list row 且无记录大小，均不能作为 clip 身份或播放时间来源。Context7 旧片段关于“无 station 注册”的说法与固定 SDK 反证冲突，不作依据。

下一人工步骤由玩家在已运行的游戏内使用已装 ViceHook `v0.37.0` 内置 call tracer，不装新 ASI。按控制台打开键（1 左侧键）打开控制台，输入字面命令 `trace count 10`，关闭控制台后第一轮保持静止且电台可听约 10 秒，等待自动结束；第二轮输入同样命令并关闭控制台后，在第 3 至第 5 秒执行一次手动关台，记录动作秒数及是否静音，等待自动结束；提前取消使用 `untrace`。保存既有日志后回传完整 `ViceTrace.log`、`ViceConsole.log` 与动作和可听说明。先比较两轮实际游戏脚本调用列表，有稳定差异才由开发者选择定向 trace 名称，不猜未知 ABI 或 struct。官方 tracer 只见游戏脚本调用，忽略 ViceHook 与插件调用，看不到引擎内部，0 调用同样有记录价值，不保证得到 clip 或播放时间。详细步骤见主根 `.tmp/implement-spec/reports/radio-native-call-tracer-next.md`。官方出处 [v0.37.0 call tracer 文档](https://github.com/0x000NULL/vicehook/blob/v0.37.0/docs/wiki/call-tracer.md)。

以上实测不关闭 #6、#8，M2、M6、M8 不因 314 条样本通过；M2 快照与边界见 [M2 样本测试包说明](./m2-sample-package.md)的 2026-12-30 实机结果节。
