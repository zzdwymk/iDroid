<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# 无线实机验证：软件 SEP、基带和 KeyStore 接口

> **历史记录（v0.7.1）：** 以下实机结果、设备端点和本机证据路径来自此前 v0.7.1 修复阶段，不是当前 v0.8 整合分支的实机验证。旧工作树/构建产物链接仅用于定位本地历史档案，不随源码上传，也不能在 GitHub 打开。v0.8 的验证范围与限制见 [整合状态](INTEGRATED-V08.md)。

目标设备为已授权的 PJZ110，ADB `192.168.154.232:6666`，iDroid UID 10431。
本批使用原安装/原固件 root，在**各自独占的新 scratch** 内运行自有测试。
没有安装 APK、重启/停止原 iOS、prepare-data、改写现有 keybag 或网络/账号设置。
只在私有开发目录和独占的 usr/local/bin 名字中放入了项目测试工具。

## 真正执行的 guest 测试

| 测试 | 实际结果 | 证据 |
| --- | --- | --- |
| libc / CF / XPC / dispatch 基础 smoke | 11 项 PASS，native exit 0 | [原始日志](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-connected-dns-smoke/smoke.log>)、[正确评估](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-connected-dns-smoke/assessment.json>) |
| 核心模式默认关闭 | 11 checks，服务不存在，native exit 0 | [default](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-core-default/summary.json>) |
| 明确启用软件 SEP / 基带 | 160 checks，native exit 0 | [software](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-core-software/summary.json>) |
| 显式测试解锁 + P256 + owner fork | 266 checks，native exit 0 | [strong](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-core-strong/summary.json>)、[日志](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-core-strong/smoke.log>) |
| 原有 AppleKeyStore 软件兼容调用 | 66 checks，native exit 0 | [AKS software](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-aks-software/summary.json>)、[日志](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-aks-software/smoke.log>) |
| 原有默认 IDKW 路径回归 | 24 checks，native exit 0；仅 legacy plaintext compatibility | [AKS legacy](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-aks-legacy/summary.json>) |

这里的 core/AKS **不是 host facade**：真正的 arm64e iOS guest 调用了原固件
IOKit/Mach 公开接口，由新 ikernel 处理并连接独立 Android Go worker。
Strong 模式使用实际 iOS Security.framework 公共 API，独立验证软件 SEP
生成的 P256 公钥/签名，修改消息拒绝；另有实际 guest fork 的 owner/控制拒绝。

已验证的是所用 IOKit/CF/XPC/dispatch/密码接口与模拟数据行为，不是全部 Darwin ABI、
Apple SEP 固件、硬件隔离、真实 Apple UID/attestation/DRM 或运营商认证。
默认 IDKW 仍是原明文封套，回归通过不意味着它变安全了。

### 两处兼容问题与一次报告器修正

- 显式 --software-sep-test 现在 bootstrap 一次软件模型并检查 powered/locked；
  不自动 TestUnlock。普通 core 模式仍 OFF。
- 原有 IOConnectCallMethod 接受输出容量 128/scalar容量4，实际返回40/1；
  unwrap容量64返回32/0。小容量、错误class/domain、tamper和畸形请求实机拒绝。
  实验软件 profile 的 async 明确 Unsupported，不退回明文 wrap。
- 基础 smoke 第一次 native exit 为0、11项实际都PASS；但报告器正则漏掉了
  `cf-string-utf8` 中的数字。保留原 summary，按原日志生成独立正确评估；
  没有重跑来掩盖失败。新报告器还验证最终模式旗标和 native 状态。

## 实际使用的自有程序

| 程序 | SHA-256 |
| --- | --- |
| kernel（NDK29/Android29，兼容修复完成） | `c3cb763421ac43b0f8c26d1997aad2b262ca4eb33d60faf09a2f3a2368e54cc4` |
| DNS interface smoke | `99de9b975cb6419e0d7e6fba8b2d060d5f492c7f29446e3e6cd09f299a030c37` |
| core guest | `5dc7ca06f0036963171f310c0b65b01515ba65a4e123cb8ff580c0dad165f28b` |
| software AKS guest | `c8d4f0ec210917260525b64301bf18cdbd4beee79658d62703fb9e85556d0bd1` |
| Android private worker | `be5839045eadcec48a5793352a2d0ba5aefcf624b879950065dc3e69dde68ff0` |

这些是项目自有程序及正常 ad-hoc guest 签名，不是 Apple 生产签名或固件信任证明。
代码页/arm64e/auth-stub/chained-fixup 的静态验证与上述 runtime 是不同证据。

## 最终构建与日常 DNS 更新

最终 source 构建的 Android33 kernel SHA256
`e2aabc172dde34f840790ee19039c87b6201a832e0186263cf54d51520988352`
也已再次无线执行强测266和AKS软件66，native exits0：
[最终strong](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-final-core-strong/summary.json>)、
[最终AKS](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-final-aks-software/summary.json>)。
这避免将默认Android33构建误称为先前Android29的字节相同产物。

自有artifact共用strict validator后来进一步强化：exactARM64E/PAC00、必有iOS命令/authstubs/chainedfixups、
正常flags2、有效SHA256及全部codepage/special-slot hash；24unit+1000malformed/truncation负例通过。
原四份实机guest的SHA未改，新build在独立目录，runner在任何ADB/staging前验证ELF AArch64与guest签名。

随后只对日常系统的项目自有DNS桥做了可回退更新：原文件56640bytes的SHA
`76175b9541fa5ffc5704635b63e4772a33a3f0e205db7d60fce66def5754897b`已host/remote备份，
新文件SHA `82790d43f3e2cb0044c5514802e3469a31d4e2519468b8b0101af7a8a1570259`原子替换、mode755。
仅TERM已验证旧DNS28372，既有KeepAlive启动新DNS3944；主iOS28275保持。
[完整操作和备份位置](appstore-live-diagnostics.md)；没有更改Data/keybag/账号/launchd policy或重启iOS。

**这次DNS更新的post-update三层网络/AppStore重试尚未验证**：无线ADB再次离线。
原`summary.restartVerified=false`保留历史，另外记录后来实际新PID/image及主PID存活；不覆盖旧记录。
原AppStore四个daemon都已观察为进程候选，稳定页面仍曾显示Today“无法连接”，不能归咎于旧prune单一原因。

无线host调查显示默认路径选Meta/TUN198.18.0.1，TCP建立不能证明到手机；WLAN192.168.154.77/index15
的旧目标邻居Incomplete/MAC0，单socket绑定超时，无AUTH/CNXN/STLS。未改全局网络或keys。
需要确认手机当前实际无线调试IP/连接端口，再复测，不盲目重复旧端点或报告成功。

## 同 UID 的 Apple 公共网络验证

在原 iDroid UID 10431 运行独立 app_process probe，固定 HTTPS HEAD：

- apps.apple.com：DNS 正常、默认 TLS/hostname 校验成功、HTTP 302。
- itunes.apple.com：DNS 正常、默认 TLS 成功、HTTP 301。
- init.itunes.apple.com/bag.xml：DNS 正常、默认 TLS 成功、HTTP 200。

[Host 网络证据](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-apple-host-probe/summary.json>)：
native exit0，artifact `0bee22ab45389cd6377cbae69dedb47d5c4920ebd74d26ce5df7a1830a317b24`。
没有读取响应body、cookie、账号或认证，没有跟随redirect或改系统网络。
这证明 **Android host transport**，不是 App Store 首页/登录/下载或 iOS Apple-domain TLS 通过。

## 仍未完成

- 当前日常 iOS 仍运行原 libikernel；新 core 验证在独立测试 namespace，不能混称日常系统已接入。
- 模拟器仍为 ephemeral/test-only；core profile 禁止 initial launchd，暂无安全持久化/真实 keybag 迁移。
- 完整 securityd/AppleSEPManager/CommCenter 私有行为未实现，不能只依据字符串猜接口。
- App Store 的实际失败阶段仍需错误页/请求证据。Host 端正常不意味着账号/设备认证正常。
- 手机序列号未改写；当前原 iOS 在运行，保留无活跃 writer 才窄更新的安全条件。
- 未卸载、清数据或用不同签名强行更新现有 App；原性能树保留。

本批实现和实机接口测试成立，**不是完整 SEP/基带芯片或全部用户功能已经修复**。
