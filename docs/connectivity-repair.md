<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# 联网、商店、定位、蓝牙与序列号：第一批修复实现

> **历史 v0.7.1 首批记录：** 下文日期、实机/构建结果和旧工作树链接只描述该历史阶段，不能作为当前 main 的验证。当前官方优先整合见 [INTEGRATED-MAIN](INTEGRATED-MAIN.md)；官方生产定位桥与本实验的 80-byte 私有快照彼此独立。

日期：2026-12-14。**已落实代码并完成下列构建/离线测试；已在现有 iOS 旁运行一次网络诊断，但未安装修复 APK、未替换运行系统，未完成全部用户功能。**

## 基线与数据保护

- 修复工作树：`/home/wymk/idroid/fix-connectivity-v071`，分支 `fix-connectivity-v071`。
- 基线：`v0.7.1` / `685e40306781170c75f1e2fef44cac36e6cfe705`。
- 原工作树 `/home/wymk/idroid/repo` 的性能改动保持原样，没有 checkout/reset/覆盖。
- 开始时 ADB 离线，后已重连此前授权的 PJZ110。仅在独占的新 app 私有开发目录放入一个原生诊断工具；本批没有安装 APK、卸载、清数据、force-stop、重启或更改手机网络。
- 已保存的实机配置显示四个商店服务保留；不把旧工作树的剪裁策略重新应用到手机。

## 实现与实际状态

| 项目 | 已落实内容 | 尚未完成 |
| --- | --- | --- |
| DNS 内核 | [bsd_net.cpp](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/bsd_net.cpp>) 与 [dns_resolver.hpp](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/dns_resolver.hpp>) 区分 Android NO_DATA/NONAME/临时错误，验证完整响应终结标记，传播短帧/EOF/超时；不绕过 Android Private DNS | 手机真实域名与 App Store 请求验证 |
| DNS guest | [idroid-dns.c](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/guest/dns/idroid-dns.c>) 区分 NOERROR/NXDOMAIN/SERVFAIL，UDP 初始化失败串行重试，成功后才发布 configd | 缺 Apple SDK，完整 guest daemon 未构建；开发 APK 中这项仍是未修改的供体二进制 |
| App Store | 使用包含商店四服务按需恢复修复的 0.7.1 基线，保留现有 [NetworkCheck](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/app/src/dev/idroid/panel/NetworkCheck.java>) 真实 guest 网络检查 | 未证实本机 App Store 故障原因；未恢复全部账号服务、未验证登录/下载、不绕过 Apple 鉴权或 DRM |
| 虚拟序列号 | [serial.go](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tools/fwprep/serial.go>) 提供现有 root 窄更新与持久化，同步 DeviceTree/平台 serial，保留 UUID/MLB/身份/属性/stamp；默认 `IDROID000001`，有失败回滚和幂等测试 | 尚未写入真实手机；运行中 guest 缓存的可见值不能即时承诺 |
| 定位（历史实验快照） | 原自有 LocationLink 在当前 main 独立命名为 [VirtualLocationLink](../app/src/dev/idroid/panel/VirtualLocationLink.java)：显式 opt-in、获准、前台非 PiP 时采集宿主数据，私有 80-byte/15 秒快照，拒绝 mock/过期，暂停/撤销/关闭后清理 | 这里仅指实验快照没有 guest consumer；不代表官方生产 LocationLink/location daemon 缺失。官方桥另见 [主线说明](INTEGRATED-MAIN.md)，未做 Maps 实机端到端验证 |
| 蓝牙 | [BluetoothLink](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/app/src/dev/idroid/panel/BluetoothLink.java>) 前台读取真实宿主状态，显式 CONNECT 授权和 Android 请求启用流程；不自动开启、扫描、配对 | 无 guest Bluetooth 消费链；宿主 ON 不是 iOS 蓝牙 ON |
| 界面 | [SettingsActivity](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/app/src/dev/idroid/panel/SettingsActivity.java>) 新增双语硬件页与序列号窄操作，明确未接通状态；[MainActivity](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/app/src/dev/idroid/panel/MainActivity.java>) 前台/PiP/偏好撤销生命周期整合 | Android 真实权限、生命周期、硬件行为未在设备验证 |

## 已执行的验证（不是端到端测试）

- DNS portable 测试：183 + 76 项 checks 通过；子 agent 的 ASan/UBSan 同样通过，lead 重新运行普通测试通过。
- 定位 C reader：107 项 assertions 通过。
- 定位 Java：快照 43、collector API doubles 35 项 assertions 通过；doubles 不证明 Android 系统时序。
- 蓝牙 Java：132 项 checks 通过；宿主状态/过期/权限判定，不证明 iOS Bluetooth。
- fwprep 全部 host 包回归通过；11 个顶层 serial fixture 通过。
- fwprep 在隔离副本中应用原有 pinned APFS patch，host 回归、host 与 Android/arm64 构建通过；共享 module cache 未修改。
- 完整 Android/arm64 ikernel Release 构建通过；有一条既有 loader getrandom 未使用结果警告，不是新增 DNS 警告。
- 完整 app 资源 compile/link、62 个 Java source 与 D8 构建通过。
- 开发 APK v2/v3 签名及 zipalign 校验通过；这不代表可直接更新现有安装。
- 使用已保存的真实设备注册表副本运行新 host fwprep：两处变为 `IDROID000001`，第二次 `changed=false`、hash 不变，配置 `0600`。**这只是 host 副本，不是手机写入。**
- 原性能树状态复核未变；集成树 `git diff --check` 通过。

测试入口：[test-connectivity-host.sh](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/scripts/test-connectivity-host.sh>)。无 Linux JDK 的本次机器显式使用 `--skip-java` 跑原生/Go子集，再在 Windows JDK17 下独立执行上述 Java 测试，没有把跳过当通过。

```sh
# Linux，具备 Go/JDK/C/C++ 环境时；不会操作设备
GO_BIN=/path/to/go sh scripts/test-connectivity-host.sh
```

工具链 Go 1.26.12 下载按 [Go 官方发布元数据](https://go.dev/dl/?mode=json) SHA-256 校验。NDK r29 与 Android36 SDK 为已有本地工具。曾遇 APFS module 副本根目录只读导致 patch 失败，保留失败目录后修正新副本根权限，在新 v2 构建目录完成，没有修改共享 cache。

## 本次低扰动实机网络验证

运行新 [networkdiag](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tests/host/networkdiag.cpp>) 的 parser，在原来的、未修改的运行系统旁检查：

- Android dnsproxyd：`errno=0`、2 条 IPv4 记录。
- 现有 idroid-installd 的真实 guest IPv4/DNS/HTTPS 检查：`errno=0`、`stages=+++`，目标为 example.com。它证明此时这条链可用，不证明 App Store、所有域名或新增内核已验证。
- 直接私有 UDP 端点检查：`errno=13`，访问被拒绝，未验证；没有继续尝试替代路径或提权。
- 原始工具最初按 adb exec-out 的 0 返回码错误标记整项 passed。该传输不能证明原生退出码；保留原始记录，并发布 [更正评估](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-network-20261214-first/assessment.json>)：`guestNetworkPassed=true`、`privateEndpointVerified=false`、整体 `passed=false`。
- [设备诊断脚本](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/scripts/test-connectivity-device.py>) 已改用 shell 状态并严格解析独立字段；新增 9 项离线负例/格式测试通过。没有为了验证这个修正再次运行被拒绝的端点检查。
- 未安装修复 APK、停止/重启 iOS、改网络或写序列号到手机。诊断临时结果只在确认仍是自己创建的绝对路径/inode后清理，保留了 app 私有开发二进制供审阅。

## 开发构建产物与部署限制

- 本地 [构建记录](<D:/study/code/iDroid/build/perf/connectivity-v071-20261214/apk/apk-build.json>)。
- 开发 APK SHA-256：`147ba1ac5de921e6494400ab3bf99415e507052c345e8d01c45a89bb91fe09ed`，23,556,751 bytes。
- 新内核和 fwprep 已替换；GPU/display 与 guest assets 保留版本匹配的 0.7.1 供体。**不是全源码构建；guest DNS binary 尚未包含新的重试/RCODE 改动。**
- 供体签名 `dbd0325a75485abfb049b96ae0d2526fc65a968a73f1deec6d1bc7631d055a79`；本地已有开发 key 签名 `e54c1869ab959b82acdb6ed76bc34beac980b9adc38d6d78379a51ff6ba4158f`。
- 签名不同，**不能直接覆盖现有 App，不以卸载/清数据强行更新**。开发 APK 未安装，不作为可直接安装的完整修复包交付。
- 若手机恢复已授权 ADB，可先用 `run-as`/独立 scratch 对新内核做窄测试；不能让第二个默认 ikernel 清理当前共享目录。完整 App 的部署需要保留数据的有效更新/测试路径，不能猜测签名一致。

## 下一阶段必须完成的验证

1. 在已授权设备继续定位 App Store 的具体失败阶段；新内核/修复 guest 的验证需先取得安全的测试与更新路径，不停止或覆盖其他正在运行的开发任务。现有 guest 对 example.com 的 IPv4/DNS/HTTPS 已成功，不能继续笼统称全局断网。
2. 用合法 SDK 构建并 ad hoc 签名新 DNS daemon，验证 entitlement/configd 发布与失败重试。公开 [Theos SDK 目录](https://api.github.com/repos/theos/sdks/contents/) 当前最高列出 iPhoneOS16.5；它不能直接当作 iOS27 ABI/运行验证，尚未使用。
3. 定位需要真实 locationd provider 或受限、获准的 guest consumer，以及独立 BOOTTIME/BOOT_COUNT/session 入口；[定位协议调查](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/docs/location-protocol.md>) 已区分客户端 API 与 provider。
4. 蓝牙可研究高层前台 BLE central 代理，不必绝对依赖 raw HCI；但还需真实 CoreBluetooth/XPC 请求/事件 schema、peer 身份及授权验证，不能编造 poweredOn：[蓝牙协议调查](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/docs/bluetooth-protocol.md>)。
5. 手机逐项验证、拒绝/撤销/暂停/切网/失败恢复与启动/性能回归前，不将上述状态改成“全部修复”。
