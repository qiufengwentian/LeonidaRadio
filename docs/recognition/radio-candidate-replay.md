# Radio candidate replay CLI

`leonidaradio_radio_candidate_replay_cli` 是一个离线诊断工具。它读取一份 AutoProbe 日志和一份本地字幕包 SQLite，对每个采样点做候选回放，把结果写到 stdout。它不写游戏、不改输入文件、不自动创建输出路径；用户通过 shell 重定向把结果保存到项目 `.tmp/`。

## 构建开关

该工具默认不构建。CMake 选项是 `LEONIDARADIO_RADIO_CANDIDATE_REPLAY_CLI`，显式开启后才会生成 `leonidaradio_radio_candidate_replay_cli` 目标：

```text
cmake -DLEONIDARADIO_RADIO_CANDIDATE_REPLAY_CLI=ON ...
```

源码里的 `LEONIDARADIO_RADIO_CANDIDATE_REPLAY_OPT_IN` 由这个 CMake 目标定义；没有该宏时 CLI 直接拒绝运行。这个工具只离线回放，不参与 `LeonidaRadio.asi`，也不复制 SQLite 查询或产品换算逻辑，全部候选计算走公开的 `replay_candidate_log`。

## 参数

```text
radio_candidate_replay_cli --log PATH --pack PATH --resource music|radio --audio-revision EXPECTED
```

- `--log`：只读 AutoProbe 日志。
- `--pack`：本地字幕包 SQLite。
- `--resource`：本次回放的资源类型，只支持 `music` 或 `radio`，每次调用只回放一个资源。
- `--audio-revision`：期望的音频包 revision，必须显式传入，工具不会默认猜值。

参数缺失、未知选项、资源名非法或 revision 为空都直接非零退出。`--help` 可用。Windows 下入口是 `wmain`，路径支持空格和 Unicode。

## 示例

已核实官方 v1.4.2 metadata（来源 `.tmp/upstream-v1.4.2-bundle-check/allowed/zh-Hans/{music,radio}.sqlite` 的 meta 表，与 `.tmp/upstream-v1.4.2-check/official-catalog/{music,radio}.resource.json` 顶层一致）。注意 `subtitle_revision=1.4.2` 不是 audio_revision，不能拿来当 `--audio-revision`。

music 回放：

```text
leonidaradio_radio_candidate_replay_cli.exe --log F:/Porject/LeonidaRadio/.tmp/implement-spec/archive/radio-auto-probe-track-time-real-20261230/LeonidaRadioAutoProbe.68f7722a3f2b.snapshot.log --pack F:/Porject/LeonidaRadio/.tmp/upstream-v1.4.2-bundle-check/allowed/zh-Hans/music.sqlite --resource music --audio-revision 9b01fa1d9e953562a1a4ae23781e4aef63c2fef4512b3164ccfd41fd130b7821 > F:/Porject/LeonidaRadio/.tmp/radio-candidate-replay-music.txt
```

radio 回放（单独调用，不与 music 混在一次回放里）：

```text
leonidaradio_radio_candidate_replay_cli.exe --log F:/Porject/LeonidaRadio/.tmp/implement-spec/archive/radio-auto-probe-track-time-real-20261230/LeonidaRadioAutoProbe.68f7722a3f2b.snapshot.log --pack F:/Porject/LeonidaRadio/.tmp/upstream-v1.4.2-bundle-check/allowed/zh-Hans/radio.sqlite --resource radio --audio-revision e7501f3622d07935732d6fb06067d975eab410ca4851ff2672329b38d91024e7 > F:/Porject/LeonidaRadio/.tmp/radio-candidate-replay-radio.txt
```

## 输出

stdout 是稳定的诊断行，每行开头固定声明 `candidate_only=yes trusted_playback_identity=no audible=unverified`。随后是 summary 行和每个样本的 `sample elapsed=... cue_id=... a=... b=... status=... power=... reason=...`。cue 缺失时 `cue_id=none` 且 `a`/`b` 写 `-`。reason 只写短标签，不输出真实歌词全文。

所有回放错误都以 `error=...` 列在 stdout，并且 CLI 非零退出；不会在报错后继续声称 `replay_ok`。

## 候选边界

回放结果只是候选对齐。`trusted_playback_identity=no` 表示工具不会宣称播放身份可信。日志里的 audio_id 只按字幕包里实际存在的裸小写 8 位 hex 查询（例如 `0xEBEF8E8E` 对应 `ebef8e8e`），不存在 `audio_ebef8e8e` 或带 revision 后缀的形式。样本不会按 station 猜 music/radio，也不会用任意 audio_id 覆盖真实 track。

历史样本观测：5 个观测 track 中 2 个精确命中 music 目录；`0xEBEF8E8E` 为器乐标注；`0x647706A7` 的采样未进入 33.89 秒首歌词。这些是回放观测，不是已验收结论。

## 问题跟踪

与回放 CLI 相关的 #6、#8、#21 保持 OPEN，等待实机回归。
