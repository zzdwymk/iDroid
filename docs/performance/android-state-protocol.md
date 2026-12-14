# Phase 4 后续：独立 Android 状态、CPU hint/priority、缓存实验协议

## 实现边界与当前证据

本协议与电源策略 ABBA 分开，**先完成 ABBA，再另开目录、另跑状态组**。不将不同
状态/不同冷缓存的结果混入 normal/powersave 的帧间隔统计，也不改变 ABBA 当前场景。

- 已实现：[android_state_phase4.py](../../tests/perf/android_state_phase4.py) 的只读清单、
  opt-in Settings 覆盖/HOME、实际生命周期分类、异常 finally 恢复、thermal 与关键进程
  guard、设备 CLOCK_MONOTONIC 窗口内的 fresh SurfaceFlinger present 验证。
- 复用：[system_phase4.py](../../tests/perf/system_phase4.py) 的 `Experiment.command`、
  `snapshot`、`thermal`、原生 Android `screencap` 与 `device_clock`，以及 `guard_processes`。
  新工具不调用电源策略 trial/set_mode，不建立或更改 ADB forwards，不发 guest 触摸。
- 已验证：WSL 离线单测 **29 tests passed**，所有 subprocess 默认被 mock 禁止；
  测试涉及 PiP 与 STOPPED 分类、超时/异常/KeyboardInterrupt 的恢复、陈旧 SF 时间戳、
  PID/starttime 改变、CLI bounds、默认只读。**未在手机执行本工具，未声称恢复性能已测。**
- CPU hint/priority 与缓存回收在本任务中只有下面的具体研究/隔离/回滚方案；
  **没有新增产品开关、没有实施这些干预、没有测到它们的改善。**

不清数据、不重装、不 force-stop、不 kill，不修改全局 CPU governor/频率/affinity、
VM/drop_caches/freezer/其他应用；不使用 shell `renice` 已有 app 线程。
Settings 只作为可见覆盖者启动，既不改变 Settings 配置，也不结束其他进程。

## 为什么 HOME 不等于 fully background

[MainActivity](../../app/src/dev/idroid/panel/MainActivity.java) 有三条不同路径：

1. `onStop`（约 569–582 行）关闭 camera/haptics/volume/audio/panel/homeReady，
   新建 `PanelLink`；这是 Android 活动停止，**不是主动关闭 guest/GPU 进程**。
2. `onStart`（435–474 行）重新检查 `Kernel.boot`，连接 panel/audio，并重启 links；
   `onResume` 再处理相机、亮度、沉浸与 PiP。没有 link 内部事件埋点时，不能从
   “am start 返回了”推断所有 links 已重连。
3. `wantsPip` 取本 app 已有偏好，只适用于 PHONE；API 31+ `setAutoEnterEnabled`，
   老 API 由 `onUserLeaveHint` 进入 PiP。`onPictureInPictureModeChanged` 明确保持
   panel/audio 到 `onStop`，仅释放相机并移除 KEEP_SCREEN_ON。
   [Manifest](../../app/AndroidManifest.xml) 声明 `supportsPictureInPicture=true`。

因此本工具不修改 PiP 偏好：

| 分类 | 必须观察到的证据 | 不能替代的证据 |
| --- | --- | --- |
| foreground | 本 MainActivity 的详细 ActivityRecord 为 RESUMED、可见，currentFocus 属于本 app，非 pinned | 单独启动成功或已有截图 |
| pip | **本 app 的祖先 task/root-task** 为 pinned（含数字 mode=2），并实际可见 | 其他应用的 pinned task；HOME 命令 |
| full-background | 本 MainActivity STOPPED、可见标志为 false、非 pinned，currentFocus 已知且非本 app | PAUSED、失焦、图层消失、HOME 命令 |
| visible-not-foreground / unknown | 证据不足、重复实例、未知厂商 dump 格式 | 不猜测成 fully background |

`--transition cover` 使用 `am start -W --user current -a android.settings.SETTINGS
--activity-no-user-action`，希望避开 user-leave 自动 PiP，但**仍以真实 STOPPED 分类为准**；
若进入 PiP/停在 PAUSED/格式不支持，组失败且 finally 返回 iDroid，不强行关 PiP。
`--transition home` 使用 `input keyevent KEYCODE_HOME`，记录实际 pip 或 full-background，
两者不能合并成一个背景样本。离开后采集截图、thermal、Activity/Window dumps，
dwell 内若分类变了就中止；系统 LMK/厂商后台限制导致的进程退出也保留为失败，不能叫成功回收。

## 恢复与有效性

每个 armed `--run` 组的 finally 只执行本 app 的：

```sh
am start -W --user current -n dev.idroid.panel/.MainActivity --activity-reorder-to-front --activity-single-top
```

不使用 `-S`/clear-task/clear-top/force-stop。每组恢复都重新枚举 SF layer，不能继续用
离开前的 layer ID；时间窗下界是恢复请求前的**设备 CLOCK_MONOTONIC**，上界是采样时
同一时钟，只接受 `start < actualPresentTimestamp <= end`。不清 SF latency ring；旧缓存不算 fresh。

恢复成功需同时满足 foreground、至少一个 fresh SF present、thermal guard、与初始清单
相同的 app/GPU/relay **PID + /proc/stat starttime**。一个 fresh present 只证明 compositor
出现新内容，不证明动画吞吐、音频、相机、所有 IPC links 已正常。产品级 link 恢复验证
仍需未来在上述生命周期/各 link start/stop 处加只读事件计数与时间戳，保持不同 boot generation
分离；本工具没有实现这一埋点。静止场景可能没有 fresh present，因此工具保守地报 unverified，
不能为了过验证自动拖动 guest 改变场景。

每个 ADB 命令默认 8s（允许 1–15s）；每组 active phase 默认 120s（30–180s），
finally 恢复单独 45s（10–60s），restore 验证目标窗口 12s（2–20s），
dwell 5s（1–30s），settle 2s（0–5s），repeats 1（1–8）。deadline 使后续命令缩短
剩余 timeout，首个失败停止后续 repeats。恢复仍有独立预算，即 active 超时也会尝试返回。
ADB 掉线或恢复失败无法由非特权工具保证前台，`restore_error` 与原始 `error` 分开记录。
不能在工具执行期间用另一个 agent 或手动操作手机；SIGKILL/断电/host 强制退出不能触发 finally。

原始 commands（含 timeout/returncode）、inventory、lifecycle、每组 JSON、每组 before/away/
restored PNG 与 summary 均保留；全局 restored.json 是最后一次恢复详情，每组 JSON 也内嵌
完整恢复详情。`first_fresh_present_after_resume_request_ms` 是请求前设备时钟到第一个观测到的
fresh present，包含启动与采样误差，**不是 links 重连时延，也不是 FPS**。

## 精确执行命令（只给操作者；本任务没有运行）

在**拥有已授权 ADB server 的原 host** 中执行；先选定真实 `ANDROID_SERIAL`，不让工具
隐式选择设备、不另启 ADB server。工作目录是 `/home/wymk/idroid/repo`。先将 iDroid 的
现有 boot 保持前台，记录实际 installed build 身份、电源/刷新/亮度/场景，等温度恢复到
与前一组可比。下面 `$ANDROID_SERIAL` 必须已经由操作者设置，不是示例设备。

```sh
cd /home/wymk/idroid/repo
test -n "$ANDROID_SERIAL" || { echo 'Set ANDROID_SERIAL to the authorized device'; exit 1; }

# 只读；不需要 clock probe，不进行任何前后台动作。
python3 -B tests/perf/android_state_phase4.py --adb "${ADB:-adb}" --serial "$ANDROID_SERIAL" \
  --out "build/perf/android-state-inventory-$(date +%Y%m%d-%H%M%S)"

# ABBA 完成后；使用 ABBA 已部署的 NDK CLOCK_MONOTONIC probe，不能用 date 或 /proc/uptime。
python3 -B tests/perf/android_state_phase4.py --adb "${ADB:-adb}" --serial "$ANDROID_SERIAL" \
  --run --transition cover --repeats 1 --dwell 5 --settle 2 --verify-seconds 12 \
  --command-timeout 8 --group-timeout 120 --restore-timeout 45 \
  --clock-device-path /data/local/tmp/idroid-phase4-clock \
  --out "build/perf/android-state-cover-$(date +%Y%m%d-%H%M%S)"

# 再次确认同一前台 boot、相同温度/场景后单独运行 HOME；实际 state 决定分组。
python3 -B tests/perf/android_state_phase4.py --adb "${ADB:-adb}" --serial "$ANDROID_SERIAL" \
  --run --transition home --repeats 1 --dwell 5 --settle 2 --verify-seconds 12 \
  --command-timeout 8 --group-timeout 120 --restore-timeout 45 \
  --clock-device-path /data/local/tmp/idroid-phase4-clock \
  --out "build/perf/android-state-home-$(date +%Y%m%d-%H%M%S)"

# 完全离线；不得以手机执行代替这些测试。
python3 -B -m unittest discover -s tests/perf -p test_android_state_phase4.py -v
```

如果 clock 缺失、初始 critical_processes 或 foreground 不可验证，工具在第一组动作前拒绝；
只读库存本身不会为通过验证而启动/重启 app。已有 probe 的构建来源是
[system_phase4_clock.c](../../tests/perf/system_phase4_clock.c)，由 root/操作者另行管理，
本工具不部署二进制。输出目录必须不存在。需要时用 `--build-id` 填入外部核实的已安装身份，
不能用 source HEAD 冒充手机 APK。

## 研究一：CPU hint 与 priority 必须隔离，不能 shell renice

实际路径：[gpu-host](../../gpu/host/gpu-host.cpp) 的 `Host::present` 在 window draw 成功后，
将 swap→picture CLOCK_MONOTONIC 时长交给 [FrameHint](../../gpu/host/frame_hint.hpp)。
`FrameHint::report` 的 target 为 refresh 的 3/4，idle gap >250ms 后报告额外 headroom；
按本进程线程集创建/更新 session，API 缺失/拒绝要从日志判定。`--no-frame-hint` 是**已有**
启动选项，只控制 hint，不代表调度优先级或 affinity 已关闭。

另一路 `GpuPerf::boost_tid` 同时调用 `setpriority(...,-8)` 和（有 P-core mask 时）
`sched_setaffinity`；`apply_placement` 只选 window/submit/complete 线程，service_loop
也调用 boost；构造与 lifecycle Submit 路径会再调用 placement。当前代码没有独立
priority-off/placement-off 开关，且成功状态不能只从调用意图推断。

后续单因子计划（**本任务均未实施/未测**）：

1. Hint A/B：同一 installed build、场景、warm cache、refresh、thermal，保持 priority 与
   placement 不变，只通过受控的本 app GPU-host 重新创建路径切换已有 `--no-frame-hint`。
   动作前记录原 args/hash、运行身份与 hint 接受的线程数；A/B 均做同样重启/预热，否则
   restart 与 cache coldness 就是混杂。此工具不编辑 args，也不触发 boot/host restart。
2. Priority A/B：未来增加仅在**新 host/线程创建前**确定的 opt-in priority policy 开关，
   记录 setpriority 返回值/errno 与线程实际 nice；保持 hint、affinity 不变，覆盖所有
   `boost_tid`/重复 placement 调用。非特权进程提高 nice 后降低回去可能 EPERM，因此
   **不得**对现有 app 线程 shell renice 再宣称可以恢复；每个模式都用新建 host/线程
   取得相同基线，验证线程 starttime，组后回到原 policy 创建新 host。若不能证明
   baseline 创建/恢复有效，则只记录 not-applicable，不进行该组。
3. Affinity 是第三因子，不与 priority 一起开关；本协议不设置它。若以后单独研究，
   需记录原允许 CPU mask、cpuset/cgroup 与实际新线程 mask，并与 priority/hint 固定。
4. 回滚：关闭未来开关、还原精确原 args/策略，通过受控 app 内创建流程恢复并检查
   实际 hint/nice/mask；不靠提高已有线程优先级、不重装清数据、不改全局 CPU。

不要直接把跨设备的历史 FrameHint 注释结果搬成当前手机改善；本工具的后台组也不证明
priority 或 ADPF 因果关系。

## 研究二：只回收能证明可重建的 app-owned cache

具体候选路径（**未增加 trim API、未执行回收、未测**）：

| 候选 | 已有边界/持有者 | 未来隔离实验与回滚 |
| --- | --- | --- |
| `Host::size_cache_cur_/prev_` | `lookup_size_cache`/`store_size_cache` 在 `size_cache_lock_` 下；每代最多 8192，缓存成功的 size/align 结果，失效可重新请求 | 首选只清这两张 map 的 app-owned 控制接口；锁内交换空 map，锁外释放；先记录条目/估算 bytes，固定 hint/priority/场景，不删 GPU object。回滚关闭 trim 并用相同 workload 重建，比较 miss/host wall/RSS/PSS 与首次恢复 p95 |
| `refused_pipelines_` | `lock_` 下、最多 512、TTL 30s；负结果缓存避免每秒重复 pipeline translation | 不与 size cache 同组清；清负缓存可能增加翻译负载、发热与 jank，先等 TTL 做只读观察，再设计单独 opt-in trim。回滚关闭 trim、同样预热；不能把 RSS 下降当性能收益 |
| `PanelView.frame` | `onFrame` 持 `lock` 更新 bitmap，onDraw 也访问；软件显示的最后一帧，而硬件 GPU 的图像不通过它 | 不直接 recycle 活跃 bitmap。未来仅在真正 STOPPED 且读写访问已排空时释放可重建 frame，保持尺寸/状态并在新 frame 到达后恢复；需证明最后画面/恢复不黑屏。硬件路径若没有 bitmap，报告无该因子 |
| GPU 编译 pipeline 磁盘 cache | `Gpu.launch` 设置 HOME；host SIGTERM → `rvg_quiesce_for_exit(2500)` 写缓存，`Kernel.killAll` 是 boot shutdown 路径 | 本工具不调用 killAll/SIGTERM，不猜磁盘 cache 路径，不删 HOME/firmware/Data。先追踪上游真实 cache 名称、版本和句柄生命周期；只有后续有权限、明确 app-owned 单文件、无活跃 writer、备份/原子回滚且 A/B 同样 cold/warm 条件时才考虑 |

不能 trim surfaces/IOSurface 共享 arena、in-flight GPU resources、IPC queues、firmware/dyld
shared cache、Data volume；它们不等于普通可丢弃应用缓存。`malloc_trim`/RSS 即时下降也
不保证物理回收或 UI 改善。未来缓存 A/B 要同时记录 reclaimed bytes、memory pressure、
恢复首帧、miss/translation 数量、p95/max/stalls 和 thermal；不同缓存分别控制，先保证
正确性，再讨论收益。当前仅有 snapshot 的 meminfo/vmstat/进程 status 基线，不据此宣称
已完成应用缓存回收实验。
