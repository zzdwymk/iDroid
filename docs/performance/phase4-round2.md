<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Phase 4 round 2：独立 ABBA 重复与系统状态分离

## 本轮实际完成的内容

2026-12-13，在 OnePlus 13 / PJZ110、Android 17 上保留原 APK、固件、Data、
Phase 1 原始 JSON、Phase 2 与 Phase 4 round 1 记录。开始时设备在 Android 桌面，
iDroid 没有运行；只用 `am start` 启动已安装 APK，没有重装或清数据。
重新部署已有的 6144-byte 只读 CLOCK_MONOTONIC 探针至此前不存在的设备开发路径。

通过原生 Android screenshot 确认 iOS Settings 主列表后，使用现有 panel touch 路径，
执行 **4 个新的 OFF/ON/ON/OFF 区块（16 trials）**。每 trial 是 8 对 0.4s 往返滑动，
trial 间 15s cooldown；每次相同向下预热、无导航 tap。原数据不覆盖，新产物：
`build/perf/phase4-round2-abba-20261213/`。

这四个区块是时间顺序分离的重复单元，不把同一个 trial 的数百帧当成独立样本。
区块仍在同一设备/boot 中，不能据此宣称跨设备、跨日期独立或统计显著。

采集器本轮增加 `--blocks`、protocol/installed-APK identity 记录、非空且完整的
app/GPU/relay 进程 guard。GPU rate 汇总按**每 client**丢弃首尾窗口，避免对交织
日志只丢全局首尾。SF 所有 >=100ms 间隔保留；API reported period 不是物理 Hz。

## 四个新区块的结果

| 区块 | Saver − normal：present-span rate (/s) | Saver − normal：per-trial p95 (ms) |
| --- | ---: | ---: |
| 1：01–04 | -9.41 | +24.91 |
| 2：05–08 | +5.72 | -33.20 |
| 3：09–12 | -15.33 | +99.62 |
| 4：13–16 | +11.24 | -33.21 |

| 8 个 trial 的中位数 | Normal | Battery saver |
| --- | ---: | ---: |
| Present-span rate (/s) | 49.76 | 41.83 |
| Per-trial p95 interval (ms) | 33.21 | 74.72 |
| Per-trial maximum interval (ms) | 348.68 | 199.26 |

所有 16 trials 完成，SF overlapping-sample ring-risk 检查为 0，app/GPU/relay PID 集合
在每个 trial 前后不变。ring-risk=0 不证明 SF 提供每一帧，PID 不变也不是完整 guest
稳定性证明。截图保留了 before/after；协调者抽查首 trial 前与末 trial 后均是同一
Settings 主列表，**未把仅文件存在当成全部 32 张图片的独立人工验证**。

**仍不能将 battery saver 采用为性能优化。** 四个区块效应反复变号，与 round 1 的
两个区块相同地提示时间/缓存/系统后台变化；总体 median 也不能替代区块因果证据。
未做能耗测量。saver 是合并策略：panel 60Hz 限制、Android policy 与 guest boot-time
refresh 的不匹配不能被归为纯 CPU 因子。

`restored.json` 验证原始 `low_power=0`。没有修改 thermal protection、governor、
affinity、VM/drop_caches、freezer 或其他应用，没有删除 firmware/Data/缓存。

## GPU 与 IPC 同窗口复核

同一批 GPU log slices 由 Phase 2 离线解析器生成
`build/perf/phase2-round2-abba.json`；保留原始行、行号与 SHA256。
backboardd GPU work median 3.1–5.4ms、p95 7.3–9.8ms、maximum 13.0–22.3ms。
这些 slice 的首尾 GPU/call windows 可能跨 setup/idle，不能全部精确归为 motion。
旧格式没有新 `perf-life`/`perf-cb` 事件，所以 Lifecycle 分段/host CB latency **仍未测**。
GPU work 尾部超 8.33ms 说明部分 buffer 超预算，不证明每 pass、shader、IPC 或 CPU encode
已经被定位为主因。参见 `phase2-round2.md`。

在 ABBA 之后单独运行 Android-native IPC/同步探针，不与滑动采集并发。正式原生产物：
`build/perf/phase3-native-round2b-20261213/`。独立 app-owned 新目录、二进制 hash 核验，
所有试次具备 end marker、无命令失败，6×1000 samples 与 4 个 1000-sample socket payload
试次保留。

| 原生控制（all-64 trial） | wall p95 (µs) | caller-thread CPU p95 (µs) |
| --- | ---: | ---: |
| Empty clock bracket | 0.886 | 0.469 |
| Uncontended mutex | 0.886 | 0.469 |
| Condition-variable roundtrip | 89.532 | 48.021 |
| Anonymous socketpair roundtrip, 64 bytes | 70.468 | 26.302 |
| Private futex roundtrip | 143.542 | 72.448 |
| Deliberate 1ms sleep | 1262.032 | 29.636 |

另开的 socket 0/64/256/4096-byte trials wall p95 分别为 29.062/24.792/29.531/41.511µs。
它们不是同一个 trial 的 payload-controlled ABBA，也未验证与 app 工作线程相同的调度
上下文，不应从这些数值推导线性 payload 成本或 guest Mach 成本。

**这些是 Android-native 控制，不是 Mach IPC、ikernel CPU 或 Android runqueue delay。**
wall 与 caller CPU 的差包含 sleep/peer/lock/可能抢占；不能把这个差全部归为 Android
调度。独立报告保留每 sample 的 paired residual，不用两个 percentile 相减。
首个 exec-in 部署试次虽返回 0 但没有目标文件，实际执行失败；其目录
`build/perf/phase3-native-round2-20261213/` 保留为失败证据，不混入正式测量。
随后采用常规 adb push + app-owned copy 并核对 SHA，新的 b 试次才成功。

## CPU hint/priority、缓存、恢复必须各自隔离

详见 `android-state-protocol.md`：

- **Hint**：已有 `--no-frame-hint` 只影响 FrameHint；A/B 必须保持 priority/placement
  相同，双方同样创建新 host、预热并核验 accepted session。
- **Priority**：现有 boost 同时设置 nice 与 affinity，不能联合开关后称单因子。
  不 shell renice 活跃线程，因为非特权恢复可能 EPERM；需未来创建时单独 opt-in policy。
- **Cache**：只考虑可证明可重建的 size cache、单独的 negative pipeline cache 等；
  不清 shared arenas/in-flight resources/firmware。必须记录 miss、恢复延迟和正确性，
  RSS 下降不是性能收益。本轮没有执行这些缓存回收干预。
- **Lifecycle**：独立工具区分 Settings 覆盖 full-background 与 HOME 实际 PiP 状态，
  finally 返回 iDroid，重新获取 SF layer、设备-clock fresh present、PID/starttime。
  首次现实只读 preflight 检出了厂商 dumpsys 的同 ID summary 与 detailed Record，以及
  window windows 缺 focus；因此动作前拒绝，并保留失败目录，不能叫恢复通过。
  现实 dump 回放修正已通过：同 ID summary 与 detail 归并，新增 window displays
  的真实 focus 字段，保持未知/冲突拒绝。b 目录重跑的 Settings 启动返回 success，
  但 settle 后 iDroid 仍为 foreground，故 first trial 被拒绝，不能算 full-background。
  finally 恢复核验成功：foreground、fresh SF、相同 PID/starttime，观测 request→首个
  fresh present 为 291.66ms；由于没有建立 away state，这不是成功背景恢复的耗时。
  产物 `build/perf/android-state-cover-round2b-20261213/` 保留原始失败与恢复证据。
  另开的 HOME trial 实际进入 **full-background**（没有被假定为 PiP），dwell 与恢复
  成功，critical PID/starttime 相同，设备-clock request→首个 fresh SF present 为
  **2518.26ms**。仅 1 个 trial，不是稳定的恢复分布/优化比较；fresh SF 不等于所有 links
  恢复。原始 away/restored 图片与 JSON 在
  `build/perf/android-state-home-round2b-20261213/`。不存在的 link 埋点不能由 fresh SF 冒充。

## 复现与下一步

在拥有授权 adb server 与 localhost panel forward 的 host 上：

```sh
python tests/perf/system_phase4.py --serial "$ANDROID_SERIAL" --run --scene current \
  --blocks 4 --rounds 8 --cooldown 15 --clock-device-path /data/local/tmp/idroid-phase4-clock \
  --out build/perf/NEW-independent-abba
python tests/perf/system_phase4_summary.py build/perf/NEW-independent-abba
python3 -B -m unittest discover -s tests/perf -p 'test_*.py'
```

WSL 负责编译与离线测试，Windows Python/adb 负责本轮手机操作。所有新输出路径必须
此前不存在。后续重点不是继续无界堆帧，而是完成新仪器实际同场景测量、真实 Mach
SDK 构建/隔离 guest 测试、三种系统因子的单独受控实验，再以不同、核验的构建做 Phase 5。
