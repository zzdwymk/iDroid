<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Phase 5：综合回归的证据门禁（尚未完成优化前后验证）

## 当前状态

本轮建立 `tests/perf/regression_phase5.py` 与离线单测，不把阶段工具或同构建重复
伪称为完整优化回归。**当前实际报告为 `INCOMPLETE`**：
`build/perf/phase5-round2-evidence.json`。

该报告只对照保留的 Phase4 final-abba 与新增 round2-abba 的 normal trials。
没有安装优化版，没有新增生产优化；原记录缺本轮 protocol/installed-APK hash，
试次数也不同，且新 GPU 分段与真正 guest Mach/sync 指标缺失。
因此下面数值是**探索性跨时间重复**，不是优化收益/退化的因果结论：

| 跨 trial median | 旧 corrected ABBA normal | 新 round2 normal | 含义 |
| --- | ---: | ---: | --- |
| Per-trial sliding p95 (ms) | 41.507 | 33.211 | 所有 SF 间隔，含 stalls；不是通过的优化收益 |
| Per-trial traced GPU-span p95 (ms) | 7.95 | 8.25 | GPU work span，不是 CPU encode/host buffer latency |
| Interior GPU-host dispatch wall/call (ms) | 0.02455 | 0.03478 | 粗粒度窗口平均；非 CPU utilization/guest IPC roundtrip |
| Observed CB posted→complete latency | 未测 | 未测 | 旧 log 无 perf-cb correlated events |
| Lifecycle heap-query posted wall p95 | 未测 | 未测 | 旧 log 无 perf-life stages |
| Guest Mach IPC / key sync wall p95 | 未测 | 未测 | Android-native control 不满足 Mach 证据 |

GPU-host wall/call 的探索性变化约 +41.65%，报告仍保留 `regressed` 提示，
但总体 `INCOMPLETE`；不能因滑动 p95 下降就判 PASS，也不能将这个窗口差
当成已证实的优化回归。完整原始报告保留所有不足和数值。

## 门禁与口径

新工具完全离线，不调用 adb，不安装/恢复 APK，不发输入，不改 baseline 或旧报告。
输出使用 exclusive create，已有结果不能静默覆盖；损坏/缺失 artifacts 返回结构化
unverified/incomplete，而不是用零或成功样本插补。

- 检查 collector clean completion、restored policy、trial 文件/summary 名称和顺序、
  protocol 模式序列、前后选定 policy/trial 数量、设备 serial/model/Android 和 APK hashes。
  **同 installed build 只能测 repeatability，不算优化前后 PASS**。
- 验证每个 trial 非空且完整的 app/GPU/relay 清单、可读状态、PID+/proc/stat starttime；
  对齐设备 monotonic start/end 与原始 SF timestamps，并重算 frames，不只相信预计算 p95。
- 校验 current HAL 温度/各 sensor status、thermal global status、ring-overrun 风险，
  before/after screenshot 与独立 scene-review 记录。仅存在 PNG 不等于场景验证。
- GPU 分段使用 Phase2 parser 的 wire type/route，**不是 selector/type 混淆**。
  当前概要的 Lifecycle comparison 固定为 posted **wire type 536**（heap texture size/align
  query），外层 Lifecycle Submit selector 是 `0x105`。其他 wire types 仍由 Phase2
  独立分组报告，不拿不同 query/pipeline workload 混池当同一 latency。
- CB 用 client/context/queue/seq 关联，posted→complete 是 host service ring-observation
  latency，不是 Vulkan encode/driver queue latency；GPU timer span 单列。缺事件、乱序、
 失败 completion 与失败 Lifecycle dispatch 不能被成功样本的 median 掩盖。
- Host calls 的 `4/0x107` completion sleep 不算 active dispatch；窗口每 client 去首尾，
  selectors 计数不一致拒绝。wall/call 与 GPU span/frame 是不同指标，不能相减当传输时间。
- 每 trial 的必需指标都应有值；少数完整 trial 不能掩盖另一 trial 的 missing metric。
  Guest IPC 只接受完整 `ikernel-guest` probe trial。按 **case + payload** 单独门禁，
  queued-send/receive、thread roundtrip、Mach semaphore、pthread/不同 payload 不互相抵消。
  全局概要可展示，但不能替代分项回归。

默认 relative budget 5% 是可配置的工程非退化门限，不是统计显著性阈值。
每个概要是 per-trial summary 的 median，不把每帧当独立样本。
`PASS` = 必需证据齐全、匹配、无超预算回归；`FAIL` = 完整证据中发现超预算；
`INCOMPLETE` = 任何必需证据缺失/不匹配，即使可测子项改善也不通过。
CLI exit code 分别为 0/1/2。

## 复现

准备两个不同、可核验且同一 instrumentation/protocol 的正式构建；两边分别执行
相同 Settings workload 与独立 guest IPC/sync probes，保留原始数据，不清 Data。
`scene-review.json` 应记录真实核查过的所有 selected trials，例如：

```json
{"verified": true, "trials": ["01-normal-current", "04-normal-current"],
 "method": "Explicitly reviewed every selected trial's native before/after images"}
```

示例只表达 schema；不能复制 verified=true 去冒充未做的核查。必须覆盖实际全部
selected trials，与 collector summary 名称一致；实际正式 trial 数不能被示例缩短。

```sh
python3 tests/perf/regression_phase5.py BEFORE_DIR AFTER_DIR \
  --mode normal --before-ipc BEFORE_GUEST_IPC.json --after-ipc AFTER_GUEST_IPC.json \
  --tolerance 0.05 --output NEW-regression-report.json
python3 -B -m unittest discover -s tests/perf -p test_regression_phase5.py
python3 -B -m unittest discover -s tests/perf -p 'test_*.py'
```

Phase3 parser 生成 `probe_trials`/complete markers；Android-native socket/futex 文件
可以作为附录控制，**不能替代** guest Mach 报告。CPU 内核归因或 runnable-to-running
延迟需要另一个可信 instrumentation/trace；本工具不制造该证据。

## 尚需补齐的工程验证

1. **实际新仪器设备验证**：候选 gpu-host 已 NDK 编译和离线测试，但尚未在完整同场景
   GPU 链采 `perf-life`/`perf-cb`。先 isolated smoke 验证 ABI/输出和错误路径，再与
   matched uninstrumented control 量化观测开销。不能将 smoke 的简单工作负载当滑动瓶颈。
2. **Mach SDK/guest 实测**：现有 WSL Android NDK 不提供 Mach APIs；已查的 Xcode SDK/
   xcrun/codesign 不可用。需合法 iOS SDK 构建签名与独立 ikernel scratch 运行；不要用
   native socket 向用户声称重测了 Mach。guest CPU 当前保持 unknown。
3. **Runtime provenance**：APK SHA 不足以证明运行中的 ikernel/GPU/driver 与源码一致。
   正式版本需补录当前进程可执行映像、GPU runtime/driver、guest firmware/patch 身份和
   instrumented args，核验新启动的 generation；不得 source HEAD 冒充已安装二进制。
4. **语义错误**：`perf-life status=0` 表示 host dispatch/transport success，不保证 pipeline
   reflection/device success。需把 pipeline refusal、GPU semantic errors 与图像正确性单列；
   限流日志中没出现错误不是“绝无错误”。当前门禁不声称完整语义覆盖。
5. **系统单因子与长期稳定性**：CPU hint、priority、cache 分别受控，确认有效回滚与
   正确性之后再比性能；前后台/PiP 恢复另测。短 trial 的 PID/starttime 不变，不等于
   guest 全部服务、音频、相机、内存增长、长期运行或 suspend/resume 已通过。

所以本轮完成的是**可执行的回归框架与证据审计**，不是 Phase 2–5 全部研究完成。
