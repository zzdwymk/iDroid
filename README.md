<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# iDroid 云端分支维护

查看源码请打开 **[官方镜像 main](https://github.com/zzdwymk/iDroid/tree/main)** 或 **[个人功能 custom](https://github.com/zzdwymk/iDroid/tree/custom)**。

| 分支 | 用途 |
| --- | --- |
| [`main`](https://github.com/zzdwymk/iDroid/tree/main) | 官方 `tiann/iDroid:main` 的纯镜像，使用同一提交 SHA。 |
| [`custom`](https://github.com/zzdwymk/iDroid/tree/custom) | 保留个人改动；Rebase 有冲突或历史 merge 需要审阅时停止并告警。 |
| `automation`（当前默认分支） | 保存维护工作流、脚本和说明，让 GitHub 从默认分支调度任务。 |

**[核对 main 与官方 main 的差距](https://github.com/zzdwymk/iDroid/compare/tiann:main...main)**。`automation` 使用独立历史；判断源码是否落后应比较 `main`，而不是当前默认分支。

维护结果见 [Actions](https://github.com/zzdwymk/iDroid/actions/workflows/maintain-branches.yml)。任务支持定时、配置 push 和手动触发；手动或 push 成功不能证明定时器已派发。请在运行记录中核对事件是否为 `schedule`。发生冲突时查看 [维护告警](https://github.com/zzdwymk/iDroid/issues/2)。

权限、恢复标签和冲突处理详见 [自动化说明](docs/automation.md)。
