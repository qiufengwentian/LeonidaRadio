# 正式插件界面词典契约

本目录发布随插件 ZIP 附带的界面语言资源。`#50` 负责维护和打包这些可用词典；原生加载、系统语言检测、英语回退、手动选择持久化和即时切换由 `#17` 负责。发布词典不表示原生界面已经接线。

## 可用语言

| 文件 | `locale` | 界面语言 |
| --- | --- | --- |
| `zh-CN.json` | `zh-CN` | 简体中文 |
| `zh-TW.json` | `zh-TW` | 繁体中文 |
| `en.json` | `en` | 英语 |

## 资源契约

- 文件为 UTF-8 无 BOM 的 JSON，统一 LF 换行并以换行结尾，保留原字节进入归档。
- 顶层只允许 `locale` 和 `messages`。`locale` 必须等于文件名语言标签。
- `messages` 是从稳定 ASCII 键到非空本地化字符串的对象。三份词典必须有完全相同的 89 个键，不增删单个语言的独有键。
- 键用于正式插件的通用设置、外观与字体、歌词和字幕、战术板、四路名称、资源包管理、诊断及操作反馈。文案描述正式插件用途，包含 `language`、`subtitleLanguage`、`followSystem`、`simplifiedChinese`、`traditionalChinese`、`english`、`save`、`reset`、`storageError` 等语言与操作词条，不包含离线 Demo、模拟资源、模拟警情或占位内容提示。
- 词典是可扩展的发布基线。新增词条必须同时提供三种语言、保持键集一致，并更新字节摘要和用词回归。`#17` 可按本格式读取与扩展，不要求加载离线 HUD Demo。
- 本目录文件不得带 CRLF 或 BOM；检出工具如果自动转换换行，会使原字节校验失败。`tests/packaging.test.cjs` 独立核对键集、必要真实 UI 词条、禁用演示文案和三个文件的 SHA-256 原字节摘要。

## 原字节摘要

| 文件 | SHA-256 |
| --- | --- |
| `zh-CN.json` | `5dcf8a55ddebc88a0000dd713cdec741cc47c9847c02fdc6d5a3da7a5d24e9c5` |
| `zh-TW.json` | `fdde542d914f8363b1cc5d23fe77ea3ecef4fd592fd53c611c7a8755d0089006` |
| `en.json` | `f3bcd4881555bed1cf2ae03656ab692d37619b74dfed1620bf76075a410256ca` |
