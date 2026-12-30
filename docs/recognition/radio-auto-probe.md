# 自动电台诊断 ASI（被动 watch 与主动查询候选，独立 opt-in）

本目录是独立诊断产物 `LeonidaRadioAutoProbe.asi` 的规格与交付说明。默认 OFF，只在显式打开 `LEONIDARADIO_RADIO_AUTO_PROBE` 时构建独立 ASI。核心单元测试只链接 `radio_auto_probe.cpp`，不加载 ASI；本产物不参与生产 `LeonidaRadio.asi`。固定基线为 ViceHook `v0.37.0` 官方 SDK（Xbox Series `1.0.2.1`）。

## 用户操作

1. 先正常退出游戏。保留现有 `LeonidaRadioNativeSampler.log`、旧 `.asi` 和可能已有的 `LeonidaRadioAutoProbe.log` / `LeonidaRadioAutoProbe.old.log`；本包不覆盖这些旧文件。
2. 把 `LeonidaRadioAutoProbe.asi` 放入 `E:/GTA6-Build/Test/Larp/mods`，可与生产 `LeonidaRadio.asi` 共存，不需要移除生产 ASI。为减少旧按键采样器噪声，可在游戏退出时临时把旧的 `LeonidaRadioNativeSampler.asi` 移出 `mods`。ViceHook 运行时会从临时副本加载 ASI，请只在退出游戏后增删文件；回退时退出游戏并把 `LeonidaRadioAutoProbe.asi` 移出 `mods`。
3. 启动游戏、读档、进车，能正常操作电台后按 **电台开/关** 2–3 轮（每轮间隔约 10–20 秒，可顺带切台一次）。无需热键、无需控制台命令。
4. 做完 2–3 轮即可正常退出游戏，不需要等满自动窗口。ViceHook 的公开 `modLog` 会按原始 ASI 归属，把结果写到原 `mods` 目录的 `LeonidaRadioAutoProbe.log`（不是临时加载副本目录），并自动加日期时间前缀。优先只回传这份当前日志。若本次运行前未清走旧日志且累计文件超过 1 MB，ViceHook 会把旧内容轮转为 `LeonidaRadioAutoProbe.old.log` 并继续写当前日志；若确认发生轮转，请同时回传当前日志和 `.old.log`，并以当前日志中的本轮时间段为准。
5. 自动路径先观察 `gameState` 的已知位与状态位。未知状态、加载、淡入淡出等已知阻塞位不会判为就绪，也不会据此立即启动。**30 秒 ready timeout 是显式降级例外**：到期仍未满足就绪判据时会写 `degraded=ready_timeout`，随后仍启动有界诊断观察，以便加载较慢时仍能回传日志。正常就绪路径会注册原有 12 个被动 watcher 与 1 个 Entity 车辆候选 watcher，并启动每秒一次的有界主动查询候选，默认活动上限为 **10 分钟**；配置中的总上限为 30 分钟，但在默认配置下 10 分钟活动上限会先触发。达到活动上限会写 `reason=active_time_limit`。游戏退出或 reload 不保证写出 `reason=stopped` 终止行，因此判断一次测试是否完整应以本轮已出现 ready/watch/degraded 和可选 summary 为准，不能假定退出时必有 summary。

## 被动观察范围

下表 12 个被动候选全部来自 `v0.37.0` 固定 `sdk/inc/natives.h` 的精确 hash 与签名，仅通过 `nativeWatch` 观察游戏脚本自己的调用。另有 `PLAYER_PED_ID` 与 Entity 关联诊断见下一节；它们不依赖下表 watcher 命中。插件不直接猜读内存、不改游戏状态、不采集音频或指纹，也不做标签查询。

| 名称 | ID | 已知返回格 |
| --- | --- | --- |
| `VI_TURN_OFF_PLAYER_RADIO` | `0xCCF4C8D984F88D22` | 0（`void`） |
| `VI_TURN_ON_PLAYER_RADIO` | `0x5F757FE3CEA9DC72` | 1 |
| `VI_TURN_OFF_ENTITY_RADIO` | `0xE762788D92177600` | 1 |
| `VI_TURN_ON_ENTITY_RADIO` | `0x31B01D2DA84EFE7B` | 1 |
| `VI_CHANGE_ENTITY_RADIO_STATION` | `0xBB4785FF35F169D8` | 1 |
| `VI_GET_RADIO_STATION_CURRENT_TRACK` | `0x82C12348BE8EF532` | 1 |
| `VI_GET_ENTITY_RADIO_STATION` | `0x383462BD52AD0E50` | 1 |
| `IS_RADIO_RETUNING` | `0xB5DEB19A5EAE58C6` | 1 |
| `VI_GET_ENTITY_RADIO_TRACK_ARTIST` | `0x4561E0BA4D1CE9CA` | 1 |
| `VI_GET_ENTITY_RADIO_TRACK_TITLE` | `0x2698153DBC2B0B9A` | 1 |
| `AUDIO_IS_MUSIC_PLAYING` | `0xB01105C17BA003C5` | 1 |
| `VI_IS_ENTITY_RADIO_ON` | `0x2D6C7D8A73506B74` | 1 |

Entity 关联诊断另外注册一个被动 watcher `GET_VEHICLE_PED_IS_USING`（`0xE5D157829F6B52FE`）。固定签名是 `Entity(Entity, BOOL) -> Entity`，展开为 3 个参数格（Entity 两格加 BOOL 一格）和 2 个返回格。它只观察游戏自己的调用，本 ASI 不主动调用该未验证 getter，也不增加 setter、切换、tune 或游戏状态修改。该 watcher 与原 12 个候选共用同一个四参桥接、固定 128 条队列、单 tick 32 条消费上限和有界去重缓存，不建立第二套 host、队列或去重协议。

固定 SDK 的精确 ABI 是 `BOOL nativeWatch(uint64_t id, void (*watcher)(uint64_t id, const uint64_t* args, int argc, const uint64_t* ret))`：注册导出返回 32 位 `BOOL` 并接收两参，注册的 watcher 是四参 `void` 回调，没有 context 参数。实现与构建期静态断言同时核对 `BOOL`、`NativeWatcher` 和 `decltype(&nativeWatch)`。watcher 在并发调用线程只做原子计数和固定队列的短 `atomic_flag` try-lock 标量复制，不调用 native、不等待、不做 IO；消费者先复制并释放队列，再格式化并调用脚本线程上的 `modLog`。队列容量为 128 条，单 tick 至多消费 32 条，队列溢出或争用计入 `dropped`。

## 主动查询候选

脚本 fiber 的活动态 `tick()` 每个 `status_interval_ms` 调度时，先执行三项原有主动查询并写 `event=radio_auto_probe_active_query`，同一节拍调用一次 `PLAYER_PED_ID`，随后仍写原周期 summary，并写一条 `event=radio_auto_probe_entity_compare`。默认间隔 1 秒。主动调用者是本 ASI 的脚本 fiber，`source=active_fiber_query` 与被动 watch 的 `seq/name/native_id/argN/ret` 行明确区分；被动 watcher 回调永不调用 native，也不更新这些候选字段。实现通过公开 `nativeInit(uint64_t)`、`nativePush64(uint64_t)`、`nativeCall() -> uint64_t*`、`nativeExists(uint64_t)` 调用，三项均按固定 SDK 签名核对。若 `nativeInit/nativePush64/nativeCall` 导出缺失，周期 active query 由 core 通过共享预算账本记 `query_status=native_api_missing`，不另写前置 degraded 行，既有被动观察与周期 summary 保持。

| 主动候选 | ID | 固定 ABI | 官方元数据语义与置信度 |
| --- | --- | --- | --- |
| `VI_GET_RADIO_STATION_CURRENT_TRACK` | `0x82C12348BE8EF532` | `int(int)` | 按 station name hash 取当前歌曲 hash；`inferred-descriptive`，未实机 checked |
| `GET_CURRENT_TRACK_PLAY_TIME` | `0xC5B48E0FBDE625BF` | `float(int)` | 按 station name hash 取当前歌曲小数播放位置；`inferred-medium`，未实机 checked，官网正文未确认单位为秒 |
| `VI_GET_CURRENT_TRACK_DURATION` | `0xBD161DCEA2827A85` | `float(int)` | 按 station name hash 取当前歌曲时长；`inferred-descriptive`，未实机 checked，官网描述为秒 |
| `PLAYER_PED_ID` | `0x6471F11FF69D8A77` | `Entity()` | `verified-medium`，无参只读 Entity 候选，不能用 watcher 订阅 |

每个状态周期到期的查询只读取一次公开 `radioStationNow()`，取得非零 `uint32_t` station hash 后把同一原始 32 位值零扩展成一格 `nativePush64` 参数，依次处理三个精确 ID。`nativeExists` 仅证明 ID 存在于运行中的游戏，不证明语义；每个存在的 ID 先经 `nativeExists` 确认才 `nativeInit`、推入同一 station hash 并 `nativeCall`。结果按初始化 ID 归属，`current_track` 取低 32 位为 song hash 候选，两个时间 native 保留 32 位原始位模式并转为 IEEE float 候选。不把 song hash 回填为另外两项的参数，不把 label 当 `audio_id`，也不调用 `textLabelGet`。

同一状态周期在三个 station-hash 查询后处理 `PLAYER_PED_ID`。它仍受 `nativeInit/nativePush64/nativeCall`、`nativeExists` 与 `(state & known & kAutoProbeKnownBlocking) != 0` 门控，不压入参数，`nativeCall()` 返回非空时立即复制完整两个 64 位 cell，不等待下一次 native 调用。门控与结果分别写为 `ped_status=native_api_missing`、`native_exists_missing`、`state_blocked`、`native_missing`、`native_call_null`、`zero_entity` 或 `ok`。失败、缺失和全零都不写成有效 ped，也不相互冒充。

查询门槛与结果分类如下：

- `native_api_missing`：`nativeInit/nativePush64/nativeCall` 任一无公开导出，不发查询。核心 host seam 未提供 `native_exists` 回调时记 `native_exists_missing` 且不发查询；打包 ASI 始终提供 adapter，若其公开 `nativeExists` 导出缺失，adapter 对每个 ID 返回 false，因此不发起 `nativeCall`，三项均无返回格并最终记 `native_results_unavailable`。
- `station_missing`：`radioStationNow()` 为 0，不发查询。它是公开选台状态，关机时也可保留非零选台，因此非零不证明电台已开机、正在播放或可听。
- `state_blocked`：仅当最新 `gameState` 的 `(state & known & kAutoProbeKnownBlocking) != 0` 时跳过主动查询。未知位或未列入阻塞集合的状态位不据此推断停止播放。
- `query_status=native_missing`：部分 ID 的 `nativeExists` 为假，跳过该 ID 而其余仍查询；三个 `nativeCall()` 都未给出结果格时为 `native_results_unavailable`。`avail=a,b,c` 只表示对应结果格是否取得，不表示值可用于播放、身份或字幕。
- 正常返回原始值的状态为 `ok`。行内记录 `station`、`game_state/game_state_known`、`track_hash`（十六进制或 `unavailable`）、`play_time_bits/duration_bits` 原始位、`play_time/duration` 格式化候选及固定声明 `candidate_only=yes trusted_playback_identity=no`。非有限 float 保留原始 bits，文本值写 `invalid`，不能静默变为 0。原始零、负值、非有限或互相矛盾的候选也不被宣称为可信身份、时钟或验收结果。每行正文仍不超过 512 字节。

song hash 不是已确认的 `audio_id`、录音、clip 或当前人声/广告 ID。`CURRENT_TRACK h=0` 仍只表示被动 watcher 未命中，不否定主动候选存在。主动查询返回值只用于日志，不反馈到电台控制、生产播放状态机或字幕输出。

重复值压缩只在消费者串行路径执行。原有只读 getter 候选 `5..11` 继续使用 `candidate + 实际复制的 args/argc` 固定有界键并只缓存 `retc=1` 的 `ret[0]`。`GET_VEHICLE_PED_IS_USING` 复用同一有界缓存，键仍为候选与实际参数，比较同时包含全部返回 cell 与 `retc`。无有效返回格时原样记录详情且不更新缓存。主机采样时间不混入键；相同键与相同全部返回值不再形成详情行，但沿用既有 `dropped` 计数，不新增 summary 字段；任一返回 cell 变化或 `A → B → A` 变化都会记录。消费者在去重判断前先刷新最新 Entity 样本，因此稳定重复 watcher 即使日志被压缩也会刷新 recency，不完整、全零或 monotonic 非法的观察会清掉旧样本，不会被去重跳过清状态。写操作候选 `0..4` 即使参数与返回值相同也不压缩。有界缓存满时宁可多记，任何未命中或淘汰只可能导致重复详情，不会吞掉真实变化。回调线程不读写该缓存。

原 12 个回调条目仍最多复制 4 个原始参数格和非 `void` 候选 1 个原始返回格。`GET_VEHICLE_PED_IS_USING` 在同一条目结构中复制最多 3 个参数格与 2 个返回格，完整保留 ped 两格、BOOL 格和返回车辆两格，不做指针解引用。每个 ID 的注册成功/失败和累计命中数均落日志，包括 0 命中。脚本 fiber 通过公开 `nativeExists` 确认存在后逐个注册 `nativeWatch`，缺少 `nativeWatch` 时写明确降级日志并终止为 `reason=native_watch_missing`；缺少 `radioStationNow` 或 `gameState` 时写对应 `degraded` 日志并保留有界的降级轮询。缺少公开 `modLog` 时不会注册任何 watcher，也不会产生游戏内日志。

## Entity 关联候选诊断

每秒 `event=radio_auto_probe_entity_compare` 最多一条且正文不超过 512 字节。它记录 `ms`（宿主 monotonic 毫秒）、`stale_ms=5000`、当前 ped 状态、最新 `GET_VEHICLE_PED_IS_USING` watch 的 ped 两格、原始 BOOL 格与返回车辆两格、最新既有 radio watch 对象两格，以及 `vped_eq_ped`、`vret_eq_radio`。仅当数值处于有效新鲜状态时输出对应十六进制完整 64 位格。字段始终带 `candidate_only=yes trusted_entity_binding=no audibility=unverified`。

最新车辆 watch 必须同时满足 `argc=3`、`retc=2`、ped 两格非全零、返回车辆两格非全零、时间戳不早于本次活动 session 且不晚于当前宿主时间。radio 对象取既有 `VI_GET_ENTITY_RADIO_STATION` 或 `VI_IS_ENTITY_RADIO_ON` 观察的 `arg0/arg1` 两格，要求非全零。比较只做两格成对精确相等：ped 与当前 `PLAYER_PED_ID` 比较，车辆 `ret0/ret1` 与 radio 对象两格比较。不同值输出 `no`，缺少任一有效前提或观察过期输出 `unknown`，从不默认绑定。

新鲜阈值固定为宿主 monotonic 5000 ms，不使用游戏时钟。样本年龄等于 5000 ms 仍为新鲜，大于 5000 ms 标记 `stale` 并清空比较，不再输出旧值。稳定重复 watch 会在去重前刷新样本时间。车辆或 radio 观察分别可输出 `vehicle_status` 或 `radio_status`：`unknown`（尚无观察）、`ok`、`stale`、`incomplete`（字段不足）、`zero_entity`（全零）或 `invalid_monotonic`（跨 session 或时间倒退）。`GET_VEHICLE_PED_IS_USING` 的第二参数始终作为原始格记录，不推断其语义。该诊断不接 production Provider、Timeline 或离线 replay。

`modLog` 只在脚本线程调用。调用结束后立即更新原子接受/拒绝计数并返回实际 `BOOL` 结果，该可观察操作避免编译器尾跳隐藏调用归属。周期与终止 summary 输出 `logok=<接受数> logref=<拒绝数>` 快照；快照在尝试写入当前 summary 行之前读取，因此**不包含当前 summary 自身**。若当前 summary 被接受，其计数只在后续 summary 可见；若被拒绝，该行不会出现在日志中。摘要格式化只读取已有计数，不会调用 `modLog`，不存在递归写入。摘要格式不变，`obs` 与 `h` 仍只统计原 12 个被动候选，`rec` 与 `d` 是共享被动详情账本并包含 Entity watch 的记录和去重丢弃，`b` 为全部实际尝试写入的保守字节数。主动查询、周期 summary、Entity 注册行与每秒 Entity 诊断行不并入 `obs/rec/d/h`，但每次实际尝试写入都计入预算字节 `b`、行额度及 `logok/logref`。

单会话正文（含换行，不含 ViceHook 追加的时间戳）上限仍为 **700 KiB** 和 **3500 行**，并为最终 summary 预留 513 字节及 1 行；单行正文不超过 512 字节，最坏合法 summary 也严格不超过 512 字节。700 KiB/3500 行按**尝试写入**保守计费：即使宿主 `modLog` 拒绝某一行，该行仍消耗尝试行数/字节预算，从而保证正文上界不依赖宿主接收结果。默认正常稳定流中每 1 秒写一次主动查询、原周期 summary 与 Entity 诊断，活动运行至默认 10 分钟上限；周期 summary、主动查询、Entity 注册/诊断与 watch 详情共用详情额度。详情额度耗尽时仍按原行为写 `reason=file_limit` 终止本次会话，不承诺耗尽后继续产生周期状态。该预算是单次加载会话的预算，跨多次启动时 ViceHook 会继续向同一日志追加，并由宿主在文件超过 1 MB 时轮转为 `.old.log`。

所有共享状态为静态生命周期。卸载 handler 只置原子停止位并立即返回，不等待也不做大 IO；依据官方 reload 顺序（unload handlers → fiber 结束、其栈不运行析构 → 宿主收回 native watchers → `DllMain` detach），无需也不存在 `nativeUnwatch`。探针 destructor 仅在仍有借用中的 watcher 时等待，借用在进入四参桥接时增加并在返回前减少。核心 `finish()`（活动时限、总时限、预算耗尽或显式 `stop()`）会先关闭 `active_`、再排空至多 4 个 batch（覆盖队列容量 128），其余计入 `dropped` 后写一次保留预算的 summary；ASI 的 `stop()` 只在脚本 fiber 能继续执行到循环退出时可达，reload 会直接结束 fiber、进程退出也不保证调用它。因此周期 summary 与核心上限收尾是可用证据，退出/reload 的终止 summary 仍是尽力而为，不能承诺必写。

## 判读边界

- 被动 watch 观察的是游戏脚本调用，不含引擎内部与插件调用；某 ID 0 命中**不能**推断电台关闭、没有播放或主动候选不存在。主动查询是本 ASI 在脚本 fiber 的调用，不算被动命中。
- `radioStationNow()` 是选台状态，关机时也可能保留；轨道 artist/title 等 getter 的返回值只是原始线索格，仍需后续独立匹配，不能直接当作录音标识或可信播放位置。
- 原三项主动候选的官方元数据均为 inferred、未实机 checked。song hash 不是已确认 `audio_id`，播放位置单位及零点未实机确认，时长的秒数仍待实机校准。当前自动诊断不等同于已取得可信身份或同步时钟，不构成真实字幕验收，10 分钟仅为有界单元仿真而非实机通过。
- `PLAYER_PED_ID` 虽为 `verified-medium`，`GET_VEHICLE_PED_IS_USING` 仅为 corroborated 且未实机 checked，第二参数语义未验证。即使两格精确相等，`vped_eq_ped=yes` 与 `vret_eq_radio=yes` 也只表示候选关联，`trusted_entity_binding=no` 且 `audibility=unverified` 始终保留，不能据此宣称实际可听或关闭 `#21`。
- 单会话保持 700 KiB/3500 行正文预算，只为最终 summary 预留 513 字节及 1 行。正常稳定流可在默认 10 分钟活动窗口内每 1 秒输出主动查询、周期 summary 与 Entity 诊断；详情额度耗尽时写 `reason=file_limit` 并结束本次会话，不承诺此后仍有心跳。ViceHook 继续控制跨启动追加及 1 MB 轮转，ASI 不会自行删除、覆盖或另建日志文件。
