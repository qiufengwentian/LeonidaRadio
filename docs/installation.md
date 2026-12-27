# LeonidaRadio 安装说明

LeonidaRadio 是面向 Larp 的本地字幕测试插件。玩家需预先安装 ViceHook。此测试 ZIP 由真实 Release 构建和现有 Maple 字体生成。归档根只有 `LeonidaRadio.asi` 与同名 `LeonidaRadio/`。

## 安装与更新

1. 退出游戏，核对模组目录已有自己的 ViceHook 安装；本包不提供、不覆盖或自动更新 `ViceHook.dll`。
2. 将 ZIP 解压到 Larp 模组目录，不要额外套一层文件夹。保持 `LeonidaRadio.asi` 与 `LeonidaRadio/` 并列。不要单独把 ASI 搬到其他目录。
3. 启动游戏。插件在 `LeonidaRadio/logs/leonidaradio.log` 记录生命周期事件，在 `LeonidaRadio/` 下保存自己的状态。
4. 更新时先退出游戏，再覆盖解压 ZIP；请先备份重要文件。卸载时移除 `LeonidaRadio.asi` 与整个 `LeonidaRadio/`，不要移除 ViceHook。

## 随包附带

- `locales/zh-CN.json`、`locales/zh-TW.json`、`locales/en.json`：正式插件设置界面的简体中文、繁体中文和英语词典，覆盖通用设置、字幕与四路名称、资源包校验、诊断和保存反馈。三份资源各有 89 个相同的稳定键，全部为非空的正式产品文案，不含离线演示或模拟状态提示。每份文件顶层只有 `locale` 与 `messages` 两个字段，`locale` 为 `zh-CN`、`zh-TW` 或 `en`，`messages` 将稳定键映射到本地化文本。文件统一为 UTF-8 无 BOM、LF 换行并带末尾换行，包内按原字节复制。
- 语言资源契约以随包文件为准。原生运行时如何选择系统语言、回退英语、即时切换和保存玩家选择由 #17 实现；本包发布可供该运行时读取的正式词典，不表示当前 ASI 已完成原生界面接线。
- `fonts/Maple.ttf`：原样随包附带 Maple Mono CN Regular。`fonts/LICENSE.txt` 为其 SIL OFL 1.1 许可全文与版权声明。
- `licenses/LeonidaRadio-GPL-3.0.txt`：LeonidaRadio 自身 GPL 3.0 许可全文。
- `licenses/miniz-MIT.txt`：随包静态链接的 miniz 3.1.2 MIT 许可全文与版权声明。

## 依赖与可选内容

- 目标是 Windows x64 与 Larp，构建使用 MSVC C++20 和 Windows SDK WinSQLite。随包不分发 `ViceHook.dll`、任何模拟宿主或第三方运行库安装包。
- 玩家可另行准备兼容字幕包。本测试 ZIP 不内置字幕内容包或上游目录；字幕资源及其覆盖范围需按对应版本单独核对。

## 支持范围与已知限制

本票生成可重复测试包与安装内容。四路识别、原生 HUD、原生设置界面和实机资源切换尚未取得全量验证结论，不把当前自动检查当作实机通过。原生国际化运行时由 #17 负责加载和切换上述词典，本包已提供语言资源与契约，不表示原生界面已经接线。请在只预装 ViceHook 的 Larp 环境按总规格 P9 / M8 验收，并记录 ZIP 哈希、包版本、游戏与 ViceHook 版本、启动退出日志、资源发现情况与画面。**需人工辅助测试 · M8 · 待实测**，实测前保持待实测。
