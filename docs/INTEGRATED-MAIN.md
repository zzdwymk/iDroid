<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# 当前 main：官方优先的 v0.6 / v0.8 增量整合

## 基线与合并方式

官方基线为 `tiann/iDroid` 的 `main`：`812261673dc2dc152d379941f415a745eff9101b`。以它为主线，依次正常合并两条历史分支，不用旧文件整份覆盖新官方实现：

1. `perf-v06-history` / `b6b7197`：相对 v0.6 的 7 个提交、64 文件增量；性能去重合并提交为 `1037958`。详见 [性能合并记录](performance/README.md)。
2. `trial-v08-connectivity` / `9a9de06`：相对 v0.8 的 121 文件整合增量。官方 v0.8 之后修改了 98 个路径，其中 10 个与整合增量重叠；重叠路径不等于全部行都重复，逐项保留官方行为后移植独有部分。

两条历史分支保留，旧修改和旧缓存补丁仍能从 Git 历史查阅。未新建工作树，也未操作手机。

另保留了整合期间远端 main 新增的 `d7d1c9a` / `c63f77a` CI 提交，未覆盖它们。既有同步 workflow 只更新 `upstream/main` 镜像分支，不把个人 main 作为同步目标；本次没有创建或更改该同步规则、部署密钥或环境 secret。其嵌入 Bash 语法已检查，合入 CI 后所有已测试应用源码字节保持不变。

## 重复内容与独有内容

| 范围 | 以官方为主保留 | 合入的独有内容 |
| --- | --- | --- |
| GPU / v0.6 | 当前默认参数、driver/device/refresh 选择、Windows 编译器支持、builder/adapter/shim、常规统计、scan_posted 非 trace 零 payload 复制、blocks/cache/ordering | default-off phase2 wall/thread-CPU 细分诊断；LF 名称只作为官方脚本的兼容入口；修正后的独有 cache deadline 补丁 0049 |
| Kernel / v0.6 | dispatch/call 前后 ending guards、quiescent tick、assembly fast time 和所有原生产路径 | default-off `--perf-traps` TLS 有界诊断；不为采样禁用官方 -3/-4 fast time |
| 输入 | 官方 PanelView、keyboard/PiP/lifecycle 和当前输入路由 | app-home `input-trace` marker 显式启用的轻量日志，正常 touch 不格式化、不读取文件、不打印 |
| 定位 / v0.8 | 官方 [LocationLink](../app/src/dev/idroid/panel/LocationLink.java) 的 48-byte production bridge、权限和 guest location daemon；官方电池/传感器/键盘/显示源保持主线字节 | 旧 80-byte 私有快照 collector 独立为 [VirtualLocationLink](../app/src/dev/idroid/panel/VirtualLocationLink.java)，前台、显式 opt-in，Settings/EN-ZH-JA 文本只控制实验快照，不控制官方桥 |
| 网络 / v0.8 | 官方 DNS、Private DNS、Wi-Fi、VPN/default-route 和 datagram 语义 | 自有 exact native endpoint / SCM guard、独立 DNS guest/helper/tests；不让旧 resolver 接管生产 DNS |
| IOKit / VM / v0.8 | 官方 node publication、稳定 ObjectList、counter/sensors、VM/MapsSnap 和现有服务生命周期 | default-off owned software/virtual services；在初始化阶段追加独有节点，不退回旧 vector connection 索引；独立 maps-prefix skip 保留完整 callback 语义 |
| 软件模型 / 工具 | 官方已有生产服务与 registry/firmware preparation 逻辑 | 软件 SEP、虚拟基带/蓝牙/GPS、自有 worker 与 test wire、local-test serial 工具、限定的 host/guest smoke 和离线测试 |

新增模拟/owned 接口不是硬件安全芯片、真实 SIM/运营商或 Apple 身份/attestation。普通 core/legacy 模式的默认行为保留；实验解锁必须单独显式启用。不会迁移或替换真实 keybag。

## 本次验证

- 完整 Android ARM64 / API33 `ikernel` 配置、编译、链接通过；C11 GPS 与 C++20 代码分开编译，保留官方 counter/sensors 依赖。
- 完整 ARM64 host-test builder 编译 **26 个可执行文件**通过；只运行 `build` 路径，没有推送或运行手机程序。
- 最终 Android 资源 compile/link、**78 个 Java inputs、171 个 classes、1 个 DEX**通过；没有签名或安装 APK。
- sepemu Go tests/vet、fwprep 在 pinned APFS reader 临时副本中的 tests/vet 通过，无下载或共享 module cache 修改。
- 实际 host worker + production core dispatcher 的四个 profile：112 / 115 / 123 / 126 checks；transport/default 31 checks 通过。兼容 decoder 的 final 10,976 checks、首次标准 wrap、不重放失败 bootstrap 通过。
- Virtual Bluetooth：295,084 checks；virtual baseband：352,516 checks；均是自有模拟模型与离线 fuzz，不是真实蓝牙/蜂窝链。
- 实验定位 Java：43 + 35 断言；合并契约 6 tests；官方 LocationLink 和 12 个受保护 Android 源文件字节保持检查通过。
- 最终 DNS：183 + 76 checks；C location snapshot：107 assertions；virtual GPS：9,375 assertions；maps full-callback differential：65,316 comparisons，全通过。
- Mach-O validator：24 tests，22 执行通过、2 因相关工具不可用而跳过。性能 unittest：212 tests，211 在 WSL 执行、1 个 JDK 用例在 Windows 实际补跑通过；另 6 个 Mach tests 和 GPU 24 类 mock 场景通过。纯 Java BluetoothSnapshot 的 132 checks 通过。
- v0.6 缓存补丁：33 个 cache tests（含 7 个新生产-helper回归）通过，2 个既有子进程辅助用例按原配置忽略；runtime offline all-features check 通过。官方 1..48 + 新 0049 完整应用校验通过，修改文件与已测试外部源码逐字节一致。

缓存补丁修复了 dirty-only deadline 不再唤醒、写盘期间新 creation 的 dirty 被清掉、失败被当成成功，以及失败在 20 秒之前/相同 size 的重试。持续创建、不满足 quiet、驱动/磁盘失败或调度延迟可推迟写盘；20 秒不是硬 crash-loss 上界。

Clippy 被未修改 translator 的既有 indexing_slicing lint 阻断；不声称全工作区 lint、完整 Vulkan/runtime 或 ARM64 实机测试通过。

## 使用与界限

- 生产构建仍使用官方 `scripts/build.sh`、`build-gpu.sh`、`build-apk.sh`。旧 mixed-source donor packager 默认拒绝，必须显式 opt-in，不能当作当前完整源码 APK 构建。
- 软件/virtual core flags、实验 GPS 快照和性能记录器默认关闭。官方 production location bridge 不受实验 GPS 开关控制。
- `--phase2-timing` 为 GPU host 参数；`--perf-traps` 为 ikernel 参数。输出会扰动时序；缺样本是未知，不能把 wall−thread CPU 直接当成 Android runqueue 延迟。
- [定位实验](location-bridge.md)、[定位协议](location-protocol.md)、[v0.8 快照](INTEGRATED-V08.md) 与早期修复/实机文档已标明历史范围。旧 binary hash、私网端点、绝对工作树/构建路径不是本次实机结果，也不随源码上传。
- 未安装、重启或停止 iOS，未改 Data/keybag/账号/手机序列号、未复制 Apple firmware 或密钥。没有证明 App Store 首页/登录/下载、日常 securityd/CommCenter 或全部真实硬件行为已经修复，也不声称性能更快。

本地验证日志在 `build/v08-main-merge-check` 与各 owner 的独占检查目录。Git 中只提交源码、测试、patch 和文档，不提交构建产物、固件或真实凭据。
