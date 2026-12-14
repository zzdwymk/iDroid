<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# 0.8 合并评估与隔离试合并

> **历史 v0.8 评估：** 下文保留此前基于 tag v0.8 的试合并、旧路径和验证记录，不是最新 main 的部署或实机结论。当前官方优先、包含性能诊断的新主线整合见 [主线整合说明](INTEGRATED-MAIN.md)。

## 结论

**可以有条件合并。** 以官方 v0.8 为基底，移植原修复中的独有网络错误处理、
软件 SEP／虚拟基带测试接口、serial 和明确 opt-in 的 host 功能；所有重叠实现采用官方。
按用户最新策略，已撤下覆盖 production kernel DNS 的旧解析改动；独有 guest DNS/helper/tests 仍保留。
本次隔离试合并的五个文本冲突已全部解决，内核、Go 和 Android UI 构建/测试通过。
这不是可直接安装的正式更新，也不是新的实机验证或完整日常 SEP／CommCenter 接入。

官方发布：[iDroid 0.8](https://github.com/tiann/iDroid/releases/tag/v0.8)，
tag **v0.8**，commit `5513f0fb126205b2e983ee9810548dd8be78907d`。
原 repair 基底为 v0.7.1 `685e40306781170c75f1e2fef44cac36e6cfe705`。

## 工作树与数据保护

- [清洁 0.8 对照树](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/assess-v08-connectivity/AGENTS.md>) 保持清洁。
- 试合并只发生在 [trial-v08-connectivity](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/trial-v08-connectivity/AGENTS.md>)。
- 原性能 checkout 和原 repair checkout 均未覆盖；未 commit、重启/安装设备或改手机数据。
- 试合并补丁只是在 v0.8 上的增量，不应再应用到已有试验树，也不应用旧 v0.7.1 patch 覆盖 0.8。

## 已解决的冲突

首次对 v0.8 执行三方应用，109文件快照仅五个文件发生文本冲突：

| 文件 | 解决策略 |
| --- | --- |
| [MainActivity](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/trial-v08-connectivity/app/src/dev/idroid/panel/MainActivity.java>) | 历史快照保留 GuestShare、WiFi、mac desktop、导航与新生命周期，再追加默认关闭的自有 LocationLink；当前 main 中该实验 collector 已独立命名为 VirtualLocationLink，官方生产桥另见 [主线说明](INTEGRATED-MAIN.md)。 |
| [SettingsActivity](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/trial-v08-connectivity/app/src/dev/idroid/panel/SettingsActivity.java>) | 保留所有新设置页，合并重复 onResume，追加 host-only 硬件页和无活跃 writer 才执行的窄 serial 操作；补日语43keys。 |
| [bsd_net](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/trial-v08-connectivity/kernel/bsd_net.cpp>) | 保留上游 Private DNS／空策略文件及 ENOENT-only 系统 DNS fallback、NECP source-change、datagram语义；生产 DNS 使用官方实现，仅追加独有 native-endpoint/SCM guard；DNS helper 仅保留为独立测试资产。 |
| [iokit](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/trial-v08-connectivity/kernel/iokit.cpp>) | 保留原子 load 发布、稳定 ObjectList、cached io_object_port；自有服务使用 conn 指针，不恢复旧 vector size/index。 |
| [main](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/trial-v08-connectivity/kernel/main.cpp>) | 同时保留 wifi-socket、gpu-only、system-env 和自有模拟 flags；native worker 在线程/fork前建立，ephemeral profile 仍拒 launchd。 |

## 必须保留上游的新能力

0.8 的 Wi-Fi/en0 mirror、SystemConfiguration service、Private DNS policy、默认路径源地址刷新，
与此前 App Store 首页错误相关，值得实机复测，但尚未证明其已修复首页。
Wi-Fi 不能依赖 optionalLocation 权限；SSID受限时上游仍提供明确 synthetic identity。
保留 v0.8 的 VM/path/cache、single registry port、IOKit线程安全和新GPU优化。

serial 仍是独有本地测试标识功能。保留 v0.8 registry **7/3.2/mac-4/2** 及 framebuffer
迁移，不回退旧版本。序列号配置在 current-stamp、重新生成、writeRegistryAndStamp 路径应用；
v6→v7 正常迁移会修改其它注册表元数据，不能把旧“仅改serial”的断言套在版本迁移上。

## 实际本地验证

- 完整 NDK29/Android29 静态 ARM64 kernel 构建成功：
  SHA256 `13bbe3ff8afc05120ab9d5b26f9a6fc105bbb2c251086a6037e27650cd3f05ad`。
- [上游 with-apfs](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/trial-v08-connectivity/tools/fwprep/with-apfs.sh>)：
  `test ./...` 与 `vet ./...` 均通过，未改共享模块 cache。
- DNS parser183、guest reply76检查通过；虚拟基带352516检查通过。
- sepemu 两个Go packages测试通过；生产LE decoder10914、兼容/default/bootstrap10976通过，
  真worker首次wrap无需自有Boot，8种失败worker不重放。
- JDK17/SDK36：aapt2资源compile/link、75 Java inputs、163 classes、D8均通过。
  默认translation检查及7tests、Location43+35、Bluetooth132通过。
- 严格JA完整性仍缺上游原有 nav_back/nav_switcher：clean432/434，trial475/477，非新增硬件遗漏。
- 无 unresolved conflict，cached/working diff whitespace check通过。

本次**没有运行手机**。此前v0.7.1核心强测266/AKS66的实机记录是旧版本证据，不能改称v0.8结果。

## 原性能修改：保留但不要机械合入

原 checkout tracked差异仅五文件、+133/-6，主要是默认关闭的可选计时，不是生产优化。
`perf_trap.hpp`／`phase2_timing.hpp`／parsers／历史实验仍独有，原树保留未改。

- trap 入口已变为 dispatch→stay_if_ending→call；只向 call 的 mach/-3/-4 小范围移计时，
  保留退出 guard 和 quiescent tick。assembly fast-time -3/-4 可绕过 C++计时，缺样本不能算零耗时。
- GPU note_posted 已变 scan_posted，非trace不再拷贝完整 record；计时使用上游 length，
  inline seq要有界读取，不能恢复旧copy路径或丢 blocks_lock/cache/order/host-clock histogram。
- 旧 slow/slow-call/diag-every 已删除，旧 args 和混合 donor build scripts 需审查，不能称0.8全源码构建。

因此本试合并不声称已融合这些可选性能诊断，也不声称性能更快；建议第二个独立移植和benchmark步骤。

## 部署前仍需核验

- v0.8新增AIO分派不经过旧中央private-fd guard；socket读写现返回ESPIPE，未发现stream泄漏，
  但 aio_cancel 等精确endpoint返回值和 listio 需补回归，不能宣称全部fd API隔离。
- 保留 app-container fork/posix_spawn EPERM；owner-fork测试在非容器自有测试目录，不绕过sandbox。
- ephemeral SEP 不迁移真实 keybag/IDKW，未知Apple selector/QMI不假成功，日常系统接入仍未完成。
- 官方发布说明称0.8可覆盖旧官方版本保留固件；本修改包没有官方私有签名，
  不采用卸载/清数据解决签名不匹配。正式部署需备份、签名/升级策略与实机回归。

**推荐：先整合 v0.8 + 本次独有修复，再移植可选性能诊断，最后做保留Data的实机升级验证。**
