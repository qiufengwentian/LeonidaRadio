# 问题跟踪 · GitHub Issues

本仓库的问题和规格记录在 [LeonidaRadio 的 GitHub Issues](https://github.com/qiufengwentian/LeonidaRadio/issues)。使用 `gh` 操作。技能要求发布时创建 Issue，要求获取工单时读取对应 Issue 及评论。

每次会话首次创建 Issue 前，运行 `gh repo view --json nameWithOwner`，核对目标为 `qiufengwentian/LeonidaRadio`。若指向其他仓库，先向用户确认，避免误发到上游或技能仓库。

## 常用操作

- 创建用 `gh issue create --title "标题" --body "正文"`。多行正文可用 PowerShell here-string 配合 `--body-file -` 从标准输入传入。
- 读取用 `gh issue view <n> --json number,title,body,labels,comments`。
- 列表用 `gh issue list --state open --json number,title,body,labels,comments`，按需调整 `--state` 和 `--label`。
- 评论用 `gh issue comment <n> --body "说明"`。关闭前先单独发表评论，再执行 `gh issue close <n>`，避免已关闭的 Issue 遗漏说明。
- 标签用 `gh issue edit <n> --add-label "标签"` 或 `--remove-label "标签"`，按技能规则操作。分诊状态见 [分诊标签](triage-labels.md)。

## 子任务和阻塞关系

- 创建子任务时加 `--parent <父编号>`，已有工单用 `gh issue edit <父编号> --add-sub-issue <子编号>`。无法使用子任务时，在子任务正文顶部写 `Part of #<父编号>`。
- 优先使用 GitHub 原生依赖。创建时加 `--blocked-by <编号>,<编号>`，已有工单用 `gh issue edit <子编号> --add-blocked-by <阻塞项编号>`。无法使用依赖时，在正文顶部写 `Blocked by: #<编号>, #<编号>`。
- 用 `gh api repos/{owner}/{repo}/issues/<n> --jq .issue_dependencies_summary.blocked_by` 查询尚未关闭的阻塞项数量。全部关闭后才解除阻塞。使用正文记录时逐项核对状态。

## PR 分诊

**PRs as a request surface: no.**

默认不把外部 PR 作为需求纳入分诊。Issue 和 PR 共用编号，遇到不明编号时先用 `gh pr view <n>`，确认是 Issue 后用 `gh issue view <n>`。

若日后改为 `yes`，外部 PR 沿用分诊标签和状态。用 `gh api --paginate 'repos/{owner}/{repo}/pulls?state=open'` 排除作者身份为 OWNER、MEMBER 或 COLLABORATOR 的 PR。分别用 `gh pr view <n>`、`gh pr view <n> --comments` 和 `gh pr diff <n>` 阅读正文、评论及差异，用 `gh pr comment`、`gh pr edit`、`gh pr close` 处理。

## Wayfinding operations

1. 用 `gh issue create --label wayfinder:map` 创建地图，按 `/wayfinder` 模板记录目标、备注、已有决策、待明确事项和范围外事项。
2. 将工单关联为地图的子任务，按类型选择 `wayfinder:research`（调研）、`wayfinder:prototype`（原型）、`wayfinder:grilling`（追问澄清）或 `wayfinder:task`（执行）。不支持子任务时，在地图正文维护任务列表，并在子任务正文顶部写 `Part of #<地图编号>`。
3. 按地图顺序选择首个未关闭、无人认领且没有未关闭阻塞项的工单。可用下方命令查询。使用任务列表或正文依赖时，按同一条件逐项检查。
4. 认领是执行工单会话的首次写操作。用 `gh issue edit <n> --add-assignee @me` 将工单分配给负责的开发者。
5. 先评论结论，再关闭工单，最后在地图的 `## Decisions so far` 下添加一行结论摘要和工单链接。

```powershell
$map = Read-Host '地图 Issue 编号'
gh api --paginate "repos/{owner}/{repo}/issues/$map/sub_issues" --jq '.[] | select(.state == "open" and (.assignees | length) == 0 and .issue_dependencies_summary.blocked_by == 0) | "#\(.number) \(.title)"'
```
