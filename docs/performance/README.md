<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# v0.6 性能改动与当前 main：官方优先的去重合并

> 本页记录第一笔 v0.6 性能去重合并（`1037958`）的范围和验证，保留当时的官方基线。后续 v0.8 独有增量的当前主线整合见 [INTEGRATED-MAIN](../INTEGRATED-MAIN.md)；不要把此处单阶段字节相等检查或旧实机结果扩展为最终全部功能验证。

## 范围与基线

- 官方基线：`tiann/iDroid` 的 `main`，`812261673dc2dc152d379941f415a745eff9101b`，2026-12-15 获取；当时用户 fork 的 `main` 与它一致。
- 合入来源：`perf-v06-history`，`b6b7197265bc1fd6cab6bbe095023e3f1366068d`。相对 `v0.6` 共 7 个提交、64 个文件、9,320 行新增 / 26 行删除；不只是最后一个提交的 51 个文件。
- 仅合入这条性能历史；`trial-v08-connectivity` 的软件 SEP、虚拟基带、GPS/蓝牙等整合内容不在本次范围。
- 使用正常 Git merge 保留原历史，不用旧文件整份覆盖新官方实现，不强制推送，不删除其他分支，也没有新建工作树。

## 重复项与处理

| 项目 | 与当前官方的关系 | 本次处理 |
| --- | --- | --- |
| Windows NDK `.cmd` 编译器选择、GPU 环境 | 官方 `gpu/env.sh` 已具有相同选择和环境逻辑 | `env-lf.sh` 只保留兼容入口，直接使用官方环境，不保留另一份实现 |
| LF 版 GPU 构建 / mechanical preparation | 官方 builder/prepare 已覆盖主要工作，且 builder 还包含新 adapter/shim 输入 | 两个 `*-lf.sh` 改为调用官方入口，避免旧复制版遗漏新功能；保留 `.gitattributes` 的 LF 规则 |
| GPU 启动与 blur 配置 | 官方已有默认 workaround，并改用 `--system-env`、维护新的 device/driver/refresh 逻辑 | `Gpu.java` 和 `boot-gpu.sh` 与官方逐字节一致；不恢复两条旧设备特定的默认 copy/downsample blur 开关 |
| 常规 GPU 统计与旧阈值日志 | 官方已有 calls 分组、completion sleep 单列、GPU longest、CB trace、delivery 分位数和 frame hint；不是所有旧阈值开关的同名替代 | 保留官方统计；不加回 `--slow`、`--slow-call`、`--diag-every` 或 weak counter 接口 |
| GPU Lifecycle / CB 细分计时 | 官方没有同等 wall/thread CPU 阶段记录 | 移植 default-off `--phase2-timing`；保留官方 `scan_posted`、非 trace 零 payload 复制、blocks/cache/ordering 和 surface read-view 路径 |
| Mach handler 细分计时 | 官方没有这套可选、TLS 有界记录器 | 移植 default-off `--perf-traps`；保留官方 `call/dispatch`、前后 ending guards、quiescent tick 和 assembly fast-time |
| Android 输入/焦点诊断 | 原分支独有，原来常开日志不适合默认生产路径 | 保留为 `input-trace` marker 显式启用；只在 resume 读取 marker，普通 touch 不格式化或输出日志 |
| Pipeline cache 写盘 | 官方 `0011` 是 quarter-growth；旧补丁额外的 20 秒 dirty deadline 并未被官方覆盖 | 保留官方增长策略，修正独有 deadline/dirty/失败处理，按当前 series 导出 `0049`，不占用官方已有的 `0042` 编号 |
| 历史 benchmark、parser、native probes 与测试 | 大部分独有，但结果来自旧版本 | 保留源码和历史文档，不重新标成当前 main 的实机性能结果 |

旧实验所用的 display/JNI 修复并不在这条分支相对 v0.6 的 64 文件增量中；本次不从 APK donor 或手机复制它们覆盖官方 JNI。

## 独有缓存补丁为何不能直接照搬

旧 `0042-The-pipeline-cache-writes-past-its-delay-too.patch` 有三处问题：

1. `dirty=true`、`grown=false` 且未到期时，`look_in()` 返回 `None`，没有可靠安排 deadline 唤醒。
2. snapshot 的 creation exclusive lock 释放后、写盘完成再清 dirty，会抹掉写盘期间新 creation 的 dirty 标记。
3. 原 `write()` 返回 `()`；失败或超 bound 被当成成功，更新时间并清 dirty。

修正要求：dirty-only 也安排剩余 deadline，尊重 creating/quiet，失败不能 busy-spin；在持 exclusive lock、确定 snapshot 时清 dirty，写失败恢复 dirty，仅成功写入更新时间。**20 秒是满足 quiet 且可成功写入时的策略，不是持续创建、I/O 失败或进程被杀情况下的硬 crash-loss 上界。**

原补丁仍可在 `perf-v06-history` 和合并提交的历史中查看。默认官方 GPU 配置不改变；这里不声称完整 Vulkan/实机验证或性能一定提高。

## 本轮实际验证

- Android ARM64 / API33 完整 `ikernel` 配置、编译、链接通过。
- Android 资源 compile/link、74 个 Java inputs / 158 个 classes、D8 的 1 个 DEX 通过；没有签名或安装 APK。
- `tests/perf` 的 212 个 unittest：211 执行通过，1 个 JDK 用例在 WSL 跳过；该输入诊断用例随后在 Windows JDK17 实际执行通过。
- `phase3_mach` 的 6 个离线 unittest 通过。
- GPU 实际方法抽取 mock 的 24 类检查通过：8 posted 组合、10 skipped/truncated ring 情况、2 completion 模式、4 lifecycle 模式；默认新增时钟读取为零，非 trace 不复制 payload。
- GPU helper 与 mock 的 ASan/UBSan 通过；全 host 的 NDK ARM64 syntax check 和 object 编译通过，不等于完整 runtime/Vulkan 链接和运行。
- trap 生产代码 mock、默认关闭与返回/errno/guards/tick 路由检查通过；helper ASan/UBSan 通过。去掉诊断增量后，main/trap/header 与官方逐字节一致；entry/commpage/signals 保持官方字节。
- Shell、历史 PowerShell packager 语法和兼容入口校验通过。
- 缓存补丁：33 个 cache 测试通过（含 7 个新增生产 helper 回归），2 个既有子进程辅助用例按原配置忽略；offline runtime all-features check 通过。修正后的 0049 在官方全部 1..48 补丁之后应用校验通过，所有修改文件与已测试外部源码逐字节一致。Clippy 被未修改的 translator 既有 indexing_slicing lint 阻断，不声称全工作区 lint 或完整 Vulkan/设备验证通过。

日志在本地 `build/perf-main-merge-check`、`build/perf-gpu-merge-check`、`build/perf-kernel-merge-check` 和缓存专用目录；它们不是待上传的源码。

## 使用与限制

```sh
# 无设备的 parser/native mock 回归
python3 -B -m unittest discover -s tests/perf -p 'test_*.py'
python3 -B -m unittest discover -s tests/perf/phase3_mach -p 'test_*.py'
python3 -B gpu/host/test_phase2_merge.py
```

- `--phase2-timing` 是 GPU host 参数；`--perf-traps -31,-33,-38,-3:128` 是 ikernel 参数。两者默认关闭，记录会扰动时序。
- `-3/-4` 可走官方 assembly fast-time 路径，绕过 C++ 计时；缺样本不是零成本。wall − thread CPU 也不能直接解释为 Android runqueue 延迟。
- 输入诊断只在 app home 的 `input-trace` 文件存在时启用；移除后下一次 resume 停止日志。本次没有在手机创建它。
- 旧 blur 额外开关若要做受控、匹配版本的实验，可通过官方参数配置显式指定 `--system-env CA_DISABLE_COMPUTE_COPY_BASE_MIP=1` / `CA_DISABLE_COMPUTE_DOWNSAMPLE_BLUR=1`；不是本次默认策略或已验证的新性能修复。
- 当前 main 的生产构建使用官方 `build.sh`、`build-gpu.sh`、`build-apk.sh`。旧 mixed-source donor 构建不是当前完整源码 APK 构建，默认拒绝执行；仅审查了匹配版本后可显式设置 `PERF_ALLOW_LEGACY_DONOR_BUILD=1` 或 `-AllowLegacyDonorBuild`。
- 下列 phase 文档均为历史 v0.6/v0.7.1 记录，其绝对路径、旧二进制 hash、已移除日志开关不能直接当成当前 main 的运行配方。本次没有跑手机、重启 iOS、改变 Data/keybag、签名或刷机，不能声称更快或全部实机行为已验证。
