# 字幕资源模块

`native/resources` 提供离线语言包读取的 C++20 公开入口
`leonidaradio::resources::SubtitlePack`，只读打开 SQLite 语言包并核对
`meta.resource_id`、`meta.audio_revision` 与 `meta.schema_version = 1`。

## 语言包目录清单

`leonidaradio::resources::list_language_pack_directory` 把一个语言目录按
locale 聚合为语言包条目：读取 `pack.json` 的 `locale`、`subtitle_revision`
与可选 `updated_at`，枚举 `*.sqlite`，并用调用方提供的独立
`ExpectedIdentity` 逐个核对 `meta.resource_id` 与 `meta.audio_revision`。
数据库 `meta.language`、`meta.subtitle_revision` 必须与 `pack.json` 一致。
展示字段包括版本、路径、SQLite 总大小、更新时间和逐资源的实际覆盖计数；
外部目录只读。资源数量不要求覆盖 `expected_by_resource` 全部身份，
有效部分资源包（例如 `ko` 缺 `music`）可用于实际含有的资源。
缺少 `pack.json` 的旧外部目录可只读复用，其 `locale` 与
`subtitle_revision` 由各库 `meta` 汇总，实际缺失的展示字段保持未知；
现存但损坏的 `pack.json`、资源元数据互相矛盾或资源损坏仍整包拒绝，
不按缺文件处理。损坏、身份不一致或 locale/修订不匹配的资源进入
`rejected_resources` 并使整包 `rejected`；无资源空目录拒绝且不产生
可激活条目；同一目录在同一个 catalog 中重复出现会被拒绝。

## 支持的身份来源

- 包内原生身份：官方发行包在 `subtitle_cue` 包含 `cue_id` 和 `source_rev`
  时，按 `audio_id` 与 `cue_id` 精确读取同轨原译文。
- 官方 catalog 联查：严格六列基础契约包（`audio_id, a, b, src, zh, speaker`）
  保留 `audio_id` 与半开区间 `[a, b)` 的时间查询。通过
  `attach_catalog("catalog/<resource_id>")` 校验官方 `resource.json` 与
  `cues.jsonl` 后，可启用 `catalog_joined` 身份查询；缺失 catalog、版本不匹配、
  身份冲突或身份不一致时明确返回错误，不伪造 `cue_id`。
- 没有身份列的包仍可读取时间轴与文本，`query_by_cue_id` 返回
  `ResourceError::identity_unavailable`，`identity_source()` 为
  `IdentitySource::unavailable`。

时间边界为 `[a, b)`：查询值等于 `a` 时命中，等于 `b` 时跳过。原始 SQLite
中的 `a`、`b` 保持秒单位；catalog 中的 `start_ms`/`end_ms` 转换为秒后验证。
引用的 SQLite 文本均通过预编译语句参数绑定或表名白名单访问。

## 玩家本地覆盖译文

`attach_local_overrides(overrides_file, language)` 加载独立于正式语言包保存的
UTF-8 JSON 本地覆盖译文。文件随后只读使用，不会因加载、官方包更新或失败而
被改写。格式如下：

```json
{
  "schema_version": 1,
  "resource_id": "radio",
  "overrides": [
    {
      "language": "zh-Hans",
      "audio_id": "audio_1141c7000_00000000_007e6f88",
      "cue_id": "radio_audio_1141c7000_00000000_007e6f88_c0001",
      "source_rev": 1,
      "translated_text": "玩家保存的译文"
    }
  ]
}
```

- 文件只绑定 `resource_id`，不绑定 `audio_revision` 或正式语言包版本，因此同一
  份文件可跨官方包更新与回滚继续使用。调用参数 `language` 为空，或与所附官方
  包元数据 `meta.language` 不一致时返回 `ResourceError::language_mismatch`
  （包未声明语言时以调用参数为准）。
- 条目按 `language`、`audio_id`、`cue_id` 与 `source_rev` 精确匹配。官方的
  `cue_id` 与 `source_rev` 来自包内原生列，或六列包的官方 catalog 联查；身份
  不可用、不匹配或修订不适用时保留该条目并回退正式译文，不按时间或文本猜测。
- 查询 `query_by_cue_id` 与 `query_at_time` 在得到官方 cue 后使用当前语言的
  有效个人译文替换 `translated_text`，原文、说话人、时间与身份保持官方值。
  正式缺译时，有效的个人译文可直接补全译文。
- 同一 `language`、`audio_id`、`cue_id`、`source_rev` 只允许一条个人译文。
  未知扩展字段会被忽略；非法 JSON、缺失必填字段、空译文、空白条目标识、
  非正整数修订、非法 `cue_id` 或重复条目会使整次加载返回
  `ResourceError::invalid_schema`。任何失败都保留此前已激活的覆盖译文与官方
  查询能力。

## 测试与真实包验收

默认 CTest 不需要网络，使用官方虚构示例文本与符合真实 schema 的小型 SQLite
夹具。完整上游发行包不提交到仓库，可放在被忽略的 `.tmp/` 目录中通过环境变量
执行只读验收：

- `LEONIDARADIO_REAL_SQLITE`：官方 `v1.3.0` radio 简体中文包路径。
- `LEONIDARADIO_REAL_PARTIAL_SQLITE`：官方 `v1.3.0` radio 俄语社区包路径，
  用于验证真实缺译保留原文。
- `LEONIDARADIO_REAL_CATALOG`：固定 commit `0919b8a` 的官方
  `catalog/radio` 目录路径，用于核对真实包与 catalog 身份一致性。

真实 `v1.3.0` 发布的 radio SQLite 为包含 `cue_id` 与 `source_rev` 的八列
原生身份格式；严格六列是 SPEC 基础契约，仍需官方 catalog 才能参与身份匹配。
`LEONIDARADIO_REAL_SQLITE` 同时验证真实包的本地覆盖优先级、语言拒绝与玩家
文件字节不变。

## 依赖与许可

Windows 上直接使用系统自带的 `winsqlite3`（SQLite 3.53.x，Windows SDK
`winsqlite3.h` 与 `winsqlite3.lib`），SQLite 为公有领域软件，详见
https://www.sqlite.org/copyright.html 。非 Windows 构建通过 CMake
`find_package(SQLite3 REQUIRED)` 使用系统 SQLite3。

官方语言包 ZIP 解压另使用固定 vendored 静态依赖 miniz 3.1.2（commit
`77d0dce8627735138c51770d1799a1ef48f2117d`），MIT 许可，源码与许可见
`native/resources/third_party/miniz/`，构建目标为 `miniz`，不下载依赖。
