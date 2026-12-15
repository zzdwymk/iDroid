<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# 云端分支自动维护

仓库使用三个长期分支，各自用途不同：

- `main`：与 `tiann/iDroid:main` 完全一致的官方基线，提交 SHA 和文件树都按上游更新。
- `custom`：个人功能分支。自动化将其定期 rebase 到最新官方 `main`，保留个人提交和提交顺序。
- `automation`：仓库默认分支，保存维护流程、custom CI 的可复用实现、脚本和说明。GitHub 只从默认分支调度 `schedule`，因此不要将默认分支改回 `main` 或 `custom`。

## 定期维护

GitHub Actions 每五分钟尝试运行维护任务，也可从 **Actions → Maintain official main and custom → Run workflow** 手动运行。定时事件只在 `automation` 默认分支执行。改动维护工作流、custom CI 入口/实现、脚本或本说明时，`automation` 上经过路径过滤的 push 事件也会立即运行维护；同树 heartbeat 不改这些路径，不会形成循环。

维护脚本在独立临时仓库里获取官方 `main` 以及 fork 的 `main`、`custom`，并从 `refs/tags/automation/custom-base` 读取 `custom` 上次 rebase 所基于的官方提交。先用明确 SHA lease 将 fork `main` 更新为精确的官方提交；再将 `custom` rebase 到该基线，以 lease 检查避免覆盖并发修改。成功时，脚本用一次 `git push --atomic` 同时更新 `custom` 和 `automation/custom-base` 标签：要么两个 ref 一起更新，要么都不更新。`custom` 中的个人提交、包括空提交和 cherry-pick 提交，都应保留；自动化不凭功能相似性跳过或删除提交。基线只记录在 Git 标签中，不需要额外的 `.github/state` 文件。

如果 custom rebase 发生冲突或发现历史 merge commit，`main` 仍可正常前进，`custom` 则保持原 SHA，绝不推送半成品。历史 merge commit 可能包含人工解决结果，当前自动化会先停止并告警，不会擅自重建其拓扑。维护流程为冲突建立或更新一个 Issue，并记录阻塞的 custom SHA。相同 SHA 在 Issue 未解决时暂停重复 rebase 和通知；提交新的 custom SHA 后自动重试，也可以手动勾选 `retry_custom` 重试同一个 SHA。确认冲突已人工处理并恢复成功后，维护 Issue 自动关闭。

GitHub 的 schedule 是尽力调度，可能延迟或漏投递；五分钟 cron 不构成五分钟 SLA。一个从未被 GitHub 派发的任务无法通过自身创建失败告警。默认分支在连续 45 天无活动时，独立 keepalive job 会提交一条指向同一文件树的空提交，只更新 `automation`，避免 GitHub 因仓库长期无活动而停用 schedule。该 job 使用仅授予 `contents: write` 的工作流令牌，并通过非强制更新拒绝并发覆盖。`main` 和 `custom` 不受心跳影响。

## 权限与隔离

维护工作流只在 `zzdwymk/iDroid` 的 `automation` 分支运行，并从该精确事件 SHA 检出自动化文件，不检出或执行 `main`、`custom` 的脚本。GitHub 需要事件分支上存在触发文件，因此 `automation` 和 `custom` 都保留同一个轻量 `.github/workflows/custom-ci.yml` 入口；完整 CI 定义仅在 `automation` 的 `custom-ci-reusable.yml`，入口通过 `workflow_call` 调用它。`custom` 上该入口只按 `push`、目标为 custom 的 PR 和手动 dispatch 触发。仓库级 SSH deploy key 位于仅允许 `automation` 部署的 `upstream-sync` Environment；它只对本 fork 有写权限，并用于更新 `main` 和 `custom`。维护任务的 `GITHUB_TOKEN` 只有 `contents: read` 与查询阻塞 Issue 所需的 `issues: read`。

独立 `notify` job 没有 deploy key，令牌仅有 `contents: read` 和 `issues: write`；即使维护任务超时，它仍可以根据 artifact 或 job 输出更新告警 Issue。独立 keepalive job 不读取或使用 SSH key，只能用工作流令牌更新经过仓库名、默认分支和 ref 三重限定的 `automation` ref。

Agent 和人工源码修改放在 `custom` 或从它派生的任务分支中进行。不要在 `main` 上累加个人提交，也不要删除维护工作流或把 `automation` 强制重置到上游；否则默认分支上的定时器可能随配置一起消失。
