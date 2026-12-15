<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# 官方基线与个人差异维护

- `main`：纯 `tiann/iDroid/main` 镜像，不加入任何个人提交。
- `custom`：默认分支，个人代码、Agent 规范与维护/CI 配置。
- `archive/main-before-official-20261215`：迁移前个人 main 的完整恢复备份。
- `upstream/main`：旧架构的历史兼容分支，不再作为新维护基准。

## 自动流程

维护工作流每五分钟尝试触发，并支持手动触发。它先将 `main` 精确对齐官方，然后在独立工作区执行 `git rebase --rebase-merges --empty=drop`。成功时以明确的旧 SHA lease 更新 `custom`，其推送触发 Custom CI。

冲突时停止、不推送 `custom`，保留原提交和报告，创建/更新通知 `@zzdwymk` 的 Issue。相同 `custom` 提交在未解决的冲突 Issue 存续期间暂停 Rebase，但 `main` 仍持续同步。用户更新 `custom` 后自动重试；也可手动勾选 `retry_custom` 明确重试。暂停不重复通知。发生 lease/运行错误时也停止，不强行覆盖并发修改。

只自动去除 Git 可证明等价的 patch-id 或变为空的提交。不以“功能相似”自动删除代码。更高级的语义识别属于后续升级，必须有差分和回归证据。

## CI 与安全边界

Custom CI 对精确事件 SHA 构建和测试；首先确认它包含 `origin/main`，否则在 ARM/Mac/APK 构建前停止。冲突尚未解决时不能声称最终 CI 通过。

维护 SSH 私钥保存在只允许 `custom` 的 `custom-maintenance` 环境；源码 CI 无该环境、无写权限、无同步私钥。不发布 release、不提交固件、不操作用户手机。

部署密钥仅限制到本仓库，并非只允许某一个分支；脚本固定 main/custom refspec 和 lease 防误写。撤销创建密钥的 GitHub CLI OAuth 授权可能同时删除关联部署密钥。

## GitHub 调度与本机兜底

GitHub 的 schedule 不提供五分钟 SLA，本仓库此前完全没有定时派发。因此 Windows 任务 `iDroid-Maintain-Main-Custom` 每五分钟调用现有 gh 登录触发维护工作流，不复制个人令牌。任务运行记录只证明触发已提交；维护结果必须看真实 GitHub 运行/Issue。

本机兜底需要开机、未休眠、Windows 用户已登录和网络可用。电脑关机、休眠、注销、gh 登出或权限撤销时不能保持更新。全天候运行需迁移触发器到常开服务器/可信云定时源。

所有 Agent 先读仓库 `AGENTS.md`；源码只在 `custom` 或其任务分支修改。原主 Git 存储及历史试验树不得删除。
