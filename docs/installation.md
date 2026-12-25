# LeonidaRadio 安装说明

LeonidaRadio 是面向 Larp 的本地字幕测试插件。玩家需预先安装 ViceHook。此测试 ZIP 由真实 Release 构建和现有 Maple 字体生成。归档根只有 `LeonidaRadio.asi` 与同名 `LeonidaRadio/`。

## 安装与更新

1. 退出游戏，核对模组目录已有自己的 ViceHook 安装；本包不提供、不覆盖或自动更新 `ViceHook.dll`。
2. 将 ZIP 解压到 Larp 模组目录，不要额外套一层文件夹。保持 `LeonidaRadio.asi` 与 `LeonidaRadio/` 并列。不要单独把 ASI 搬到其他目录。
3. 启动游戏。插件在 `LeonidaRadio/logs/leonidaradio.log` 记录生命周期事件，在 `LeonidaRadio/` 下保存自己的状态。
4. 更新时先退出游戏，再覆盖解压 ZIP；请先备份重要文件。卸载时移除 `LeonidaRadio.asi` 与整个 `LeonidaRadio/`，不要移除 ViceHook。

## 随包附带

- `locales/zh-CN.json`、`locales/zh-TW.json`、`locales/en.json`：现有设置界面的三套真实界面词条，完整键集一致。资源以 UTF-8 JSON 保存，字段 `locale` 表示语言，`messages` 以稳定词条键映射到界面文本。
- `fonts/Maple.ttf`：原样随包附带 Maple Mono CN Regular。`fonts/LICENSE.txt` 为其 SIL OFL 1.1 许可全文与版权声明。
- `licenses/LeonidaRadio-GPL-3.0.txt`：LeonidaRadio 自身 GPL 3.0 许可全文。

## 依赖与可选内容

- 目标是 Windows x64 与 Larp，构建使用 MSVC C++20 和 Windows SDK WinSQLite。随包不分发 `ViceHook.dll`、任何模拟宿主或第三方运行库安装包。
- 玩家可另行准备兼容字幕包。本测试 ZIP 不内置字幕内容包或上游目录；字幕资源及其覆盖范围需按对应版本单独核对。

## 支持范围与已知限制

本票生成可重复测试包与安装内容。四路识别、原生 HUD、原生设置界面和实机资源切换尚未取得全量验证结论，不把当前自动检查当作实机通过。测试包也不能保证每个原生界面已接线。请在只预装 ViceHook 的 Larp 环境按总规格 P9 / M8 验收，并记录 ZIP 哈希、包版本、游戏与 ViceHook 版本、启动退出日志、资源发现情况与画面。**需人工辅助测试 · M8 · 待实测**，实测前保持待实测。
