# GitHub Issues

本仓库的需求、规格和任务都记录在 `qiufengwentian/LeonidaRadio` 的 GitHub Issues 中。使用 `gh` 操作。每个会话首次创建 Issue 前，运行 `gh repo view --json nameWithOwner` 核对目标。若指向其他仓库，先与用户确认，避免误发到上游仓库。

## 维护范围

总规格 Issue #1 维护 V1 范围和用户故事。子 Issue 发布前在[拆票草案](../v1-tickets.md)审阅粒度与依赖，发布后以子 Issue 的交付行为、原生阻塞关系和验收记录为准。批量核对可用 GitHub MCP，读取最新正文和讨论。

仓库用 ADR 记录选型理由，术语表定义跨模块用语，设计记录与 HUD Demo 给出交互细节和视觉基准，[交付计划](../v1-delivery.md)定义验收方法。变更时在对应位置更新内容，跨文档引用链接。`.tmp/` 中的副本仅供当次操作使用。

## 常用操作

- 发布到跟踪器时，用 `gh issue create --title "标题" --body-file <正文文件>` 创建 Issue。单行正文可用 `--body "正文"`。
- 获取任务时，用 `gh issue view <编号> --json number,title,body,labels,comments` 读取正文和讨论。
- 列出任务用 `gh issue list --state open --json number,title,body,labels,comments`，按需调整 `--state` 或添加 `--label`。
- 按技能规则用 `gh issue edit <编号> --add-label "标签"` 添加标签，用 `--remove-label` 移除。分诊角色见[分诊标签](triage-labels.md)。
- 需要说明处理结果时，先用 `gh issue comment <编号> --body "说明"` 发布评论，再用 `gh issue close <编号>` 关闭。已关闭的条目也单独发布评论。

## 父子任务与阻塞关系

优先使用 GitHub 原生关系。支持相应参数的 `gh` 可在创建时指定 `--parent <父编号>` 或 `--blocked-by <编号1>,<编号2>`，也可事后关联。

- 添加子任务用 `gh issue edit <父编号> --add-sub-issue <子编号>`。
- 标记阻塞用 `gh issue edit <被阻塞编号> --add-blocked-by <阻塞项编号>`。
- 查询未关闭的阻塞项数量用 `gh api repos/{owner}/{repo}/issues/<编号> --jq .issue_dependencies_summary.blocked_by`。所有阻塞项关闭后才解除阻塞。

旧版 CLI 可先用 `gh api repos/{owner}/{repo}/issues/<编号> --jq .id` 获取子任务或阻塞项的数字数据库 ID，再执行对应命令。

```sh
gh api --method POST repos/{owner}/{repo}/issues/<父编号>/sub_issues -F sub_issue_id=<子任务数据库ID>
gh api --method POST repos/{owner}/{repo}/issues/<被阻塞编号>/dependencies/blocked_by -F issue_id=<阻塞项数据库ID>
```

原生关系不可用时，在子任务正文顶部用 `Part of #<父编号>` 标明归属，用 `Blocked by: #<编号1>, #<编号2>` 列出阻塞项，逐一核对其状态。

## PR 分诊

**PRs as a request surface: no.**

默认关闭外部 PR 需求分诊。若日后改为 `yes`，外部 PR 沿用 Issue 的分诊角色和状态。用 `gh pr list` 筛选外部贡献者提交的 PR，分别用 `gh pr view <编号>`、`gh pr view <编号> --comments` 和 `gh pr diff <编号>` 查阅正文、评论和差异。评论、标签和关闭操作分别使用 `gh pr comment`、`gh pr edit` 和 `gh pr close`。

Issue 与 PR 共用编号。仅给出编号时，先用 `gh pr view <编号>` 判断是否为 PR，若为 Issue 则用 `gh issue view <编号>` 读取。

## Wayfinder

- 地图使用一个带 `wayfinder:map` 的 Issue，正文保留 `## Notes`、`## Decisions so far` 和 `## Fog`，分别记录笔记、已有决策和待澄清问题。
- 子任务关联到地图，按类型使用 `wayfinder:research`（调研）、`wayfinder:prototype`（原型验证）、`wayfinder:grilling`（澄清问题）或 `wayfinder:task`（实施）。原生子任务不可用时，在地图正文维护任务清单，并在子任务中标明归属。
- 按地图顺序选择第一个仍开放、无人认领且没有未关闭阻塞项的子任务。用 `gh api --paginate repos/{owner}/{repo}/issues/<地图编号>/sub_issues` 读取子任务，使用正文清单时按相同条件筛选。
- 认领时将 `gh issue edit <编号> --add-assignee @me` 作为该次认领会话的首次写入。
- 解决后先评论答复，再关闭子任务，最后在地图的 `## Decisions so far` 下补充结论摘要和子任务链接。
