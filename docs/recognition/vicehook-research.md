# ViceHook 与字幕同步调研

2026-12-24，静态核对。实机识别率、同步误差和帧耗时待测。

## 本地基线

- LarpCity v1.4-amd-rc.3 的 game-dir.txt 指向 E:\GTA6-Build\GTA6-Xbox。游戏清单版本 1.0.2.1 与 ViceHook 标注的版本一致。
- .tmp/vicehook/bin/ViceHook.dll 的 SHA-256 为 `81faa8379dff5af0fbd7de00aa120a9d9850e8a6c6912f29d3ba2862ac433adc`，与 [0.31.0 发布页](https://github.com/0x000NULL/vicehook/releases/tag/v0.31.0) 一致。ViceMenu.asi 为可选菜单。
- 随包 STABILITY.md 将接口稳定承诺限定于 1.x。评估新版需分别核对加载器接口、游戏构建和各路数据能否使用。
- Test/Larp/mods/ViceHook.dll 的哈希也与 0.31.0 一致。现存日志首行记录的是 0.25.0，实测时需要核对当次启动记录。[上游变更日志](https://github.com/0x000NULL/vicehook/blob/main/CHANGELOG.md) 已列出 0.32.0，本次查询的最新发布和标签均为 0.31.0。

## 如何判断字幕能否同步

随包 SDK/inc/main.h 第 735–748 行注明 radioStationNow 在关机时也能返回选台。第 1328–1349 行的 audioState 只报告插件播放句柄的样本计数与音量。natives.h 中的 GET_MUSIC_PLAYTIME 和行人语音哈希需分别验证适用范围和更新时机。

从车载电台中途切入时，选台状态只告诉我们频道。要显示正确的一行，还需要知道当前可听的录音版本和播放位置。0.31.0 的 vh.radio 面向模组自带的音乐。公开 SDK 中未找到能直接交付游戏混音样本、音频指纹或全部四路录音及进度的通用接口。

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
