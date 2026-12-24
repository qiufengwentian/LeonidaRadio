# 字幕资源模块

`native/resources` 提供离线语言包读取的 C++20 公开入口
`leonidaradio::resources::SubtitlePack`，只读打开 SQLite 语言包并核对
`meta.resource_id`、`meta.audio_revision` 与 `meta.schema_version = 1`。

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

## 测试与真实包验收

默认 CTest 不需要网络，使用官方虚构示例文本与符合真实 schema 的小型 SQLite
夹具。完整上游发行包不提交到仓库，可放在被忽略的 `.tmp/` 目录中通过环境变量
执行只读验收：

- `LEONIDARADIO_REAL_SQLITE`：官方 `v1.3.0` radio 简体中文包路径。
- `LEONIDARADIO_REAL_PARTIAL_SQLITE`：官方 `v1.3.0` radio 俄语社区包路径，
  用于验证真实缺译保留原文。
- `LEONIDARADIO_REAL_CATALOG`：固定 commit `0919b8a` 的官方
  `catalog/radio` 目录路径，用于核对真实包与 catalog 身份一致性。

## 依赖与许可

Windows 上直接使用系统自带的 `winsqlite3`（SQLite 3.53.x，Windows SDK
`winsqlite3.h` 与 `winsqlite3.lib`），没有引入额外第三方库或下载依赖。SQLite
为公有领域软件，详见 https://www.sqlite.org/copyright.html 。非 Windows
构建通过 CMake `find_package(SQLite3 REQUIRED)` 使用系统 SQLite3。
