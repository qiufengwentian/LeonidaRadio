用中文和我交流。

## 本地工作目录

- `.tmp/` 用于存放临时文件和中间产物。
- `.worktrees/` 用于存放 Git 工作树。
- 构建、测试输出与临时证据统一写入项目 `.tmp/`，禁止把项目产物写到 `C:` 等项目目录之外的位置。

这两个目录均由 `.gitignore` 忽略，请勿将它们强制添加到主仓库的提交中。

## 提交规范

- 标题使用 `feat: 说明`、`fix: 说明` 等形式，说明语言按内容需要选择。
- 标题与正文之间空一行，正文用编号分段说明具体变更、相关契约与已执行的验证，条目数量按实际内容确定。
- 末尾逐行写对应的 `Refs #编号`。
- 准确区分测试通过、失败、跳过、未运行、替代宿主验证与实机待测。
- 合并提交同样说明集成范围与实际验收结果。

## Agent skills

### Issue tracker

本仓库使用 GitHub Issues 跟踪需求和规格。See `docs/agents/issue-tracker.md`.

### Triage labels

使用默认的五个 triage 角色，标签名与角色名一致。See `docs/agents/triage-labels.md`.

### Domain docs

采用 multi-context 布局，根目录索引指向各子项目的术语表。See `docs/agents/domain.md`.

## 项目导航

- 确认术语和架构时，从 `GLOSSARY-MAP.md` 和 `docs/adr/` 开始。
- 核对播放识别与平台能力时，查阅 `docs/recognition/vicehook-research.md`。
- 修改 HUD 或设置时，对照 `docs/presentation/design-notes.md` 与 `demos/hud/`，运行 `npm test`。
- 修改资源管理或诊断时，查阅 `docs/maintenance-design.md`。
- 拆票、安排实机测试或发布时，查阅 `docs/v1-delivery.md`。
