<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# SEP、安全芯片与基带模拟：当前实现和验证状态

> **历史记录（v0.7.1）：** 本文保留此前修复阶段的实现与验证进展，文中的“最新/当前”、设备结果和旧工作树绝对链接均指该历史阶段，不代表 v0.8 的当前实机状态。v0.8 的验证范围与限制见 [整合状态](INTEGRATED-V08.md)；本地证据链接不随源码上传。

> 最新无线实机结果：基础guest11、core默认11、software160、strong266、原有AKS软件66、旧默认24全部native exit0。详见[实机证据](device-runtime-results.md)。下面早期“offline/尚未执行/修正进行中”描述为此前阶段；所列原有AKS两BUG已完成修复与实机验证。日常iOS/CommCenter接入、持久化、AppStore实际故障和安全序列号写入仍未完成。

用户已明确优先模拟 **SEP／安全芯片／基带**，不是 GPS 或蓝牙外设。
此前完成的 GPS/蓝牙模型保留作独立测试资产，不作为这些核心芯片已模拟的证据。
**目标仍未完成；下面区分已实现、已执行与未验证。**

## 原有实现的真实边界

- [AppleKeyStore 兼容处理](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/iokit.cpp>) 原先以 `IDKW + class + 明文 key` 包裹/还原密钥；锁状态为无密码/已解锁常量，设备状态为密码关闭。这不是 SEP 加密或硬件隔离。
- 同一实现中的 `AppleSEPManager` 是被接受的兼容服务，没有完整 SEP 命令/生命周期后端；空成功不能解释成真实安全操作成功。
- [固件注册表](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tools/fwprep/registry.go>) 移除了 baseband，原服务策略禁用 CommCenter。互联网仍可经 Android socket/en0；基带存在与通用 IP 联网是不同层。
- 已知 [persona 内存测试](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tests/guest/persona.c#L81-L105>) 可验证 wrap/unwrap、错误 class 拒绝和锁状态；它不验证 Apple 身份、FairPlay、运营商或硬件保密性。

## 已实现的软件 SEP 模型

[sepemu](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tools/sepemu/model.go>) 是独立 Go 模块：默认 OFF、显式启动/复位/关机/锁定；只有创建时显式允许才有测试解锁。

- opaque handles、owner/class 绑定、容量和生命周期检查；不导出或打印模型私钥。
- 标准 AES-256-GCM 数据加解密和密钥包裹/还原；P256 公钥、本地 SHA256/RFC6979 签名和验证。
- [RFC3394 路径](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tools/sepemu/kw.go>) 使用标准 AES/HKDF，caller 数据 32→40 bytes；owner/access class/opaque domain/generation/epoch 分离。domain 7/6 的分离不代表猜测 Apple 锁策略。
- 篡改、错误 owner/class/AAD/domain、过期 handle/blob、锁定、关闭和容量错误都有拒绝路径。
- Info 一直标记 `SOFTWARE_SIMULATED`，hardwareProtected/AppleUIDKey/AppleAttestation 均为 false。
- **默认全部是内存状态，不持久化、不迁移现有 keybag/IDKW；不能用于真实用户密钥的无备份替换。**

root 已重新运行：模型与 CLI race 测试通过，host CLI **33/33 selftest** 通过，最后 OFF/generation 2/keyCount 0。
模型作者另执行了三个 15 秒 fuzz、NIST/RFC3394 vectors、Android arm64 PIE 编译，均通过；Android CLI 尚未在手机执行。

## 已实现的虚拟基带模型

[virtual_baseband.hpp](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/virtual_baseband.hpp>) 是固定容量、无 OS/堆分配/真实无线电调用的后端：

- 默认 disabled、SIM absent；显式模拟测试 SIM/电源/注册，不自动声称成功连接运营商。
- AT/CFUN/CPIN/CSQ/注册查询与 URC、测试运营商、attach/PDP/context/状态变化。
- RFC5737 保留地址上的本地 IPv4/ICMP echo-request→reply，真实检查长度、checksum、session 和队列。
- 关机、掉线、换 SIM、reset 清理上下文与队列；满队列不部分消费输入。
- 输出始终标记 `SIMULATED`，没有真实 IMEI/IMSI/card key、电话、短信、紧急呼叫或运营商认证。

root 重新运行优化测试 **352,516 checks** 通过；作者的 ASan/UBSan 和 Android arm64 编译也通过。
**尚未接入 CommCenter、iOS cellular UI 或实际运营商，不是公网基带栈。**

## 已实现的核心内核通道（实机仍待验证）

- [SEP private worker](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tools/sepemu/rpc.go>) 已冻结：ISSP v1、48-byte LE header、frame≤1024、全部13个操作；5项control仅creator。匿名socketpair/stdin/stdout，不开放网络/命名服务，不信任guest自报owner。
- [核心 IOKit 接口](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/virtual_core_devices.hpp>) 和 [生产 dispatcher](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/virtual_core_devices.cpp>) 已连接真实Go worker与基带模型。C wire严格版本/大小/保留字段，owner由native context派生；source始终软件/模拟。
- --virtual-core-devices 默认关闭；--allow-test-unlock 独立显式，默认false。每个core profile拒initial launchd及正常guest-root解析别名，不能把ephemeralkeys用于真实系统keybag。此guard不声称抵御恶意wrapper。
- private fd精确注册、fork/exec保留；普通BSD/dup/FD alias/SCM_RIGHTS不能直接使用，不拒绝整个高fd范围。SIGPIPE、超时、错帧和owner中途死亡使channel永久失败，无不确定操作重放。它不是硬件安全边界。
- 默认旧AppleKeyStore与IDKW保持；--software-sep-test只有已知32→40/40→32的AKS10/11内存用例，domain绑定且旧完整IDKW继续旧reader，不是安全迁移或完整AppleSEP固件。
- [guest smoke](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tests/guest/virtual_core_devices.c>) 已构建为真arm64e/PAC00、auth stubs/GOT/chainedfixups、正常adhocflags2并验证全部codepagehash。它有真实iOSSecurity公钥验签代码，但尚未在iOS执行。

### Root重新执行的本地验证

- 完整NDK29/Android33静态内核重建成功；最终SHA256 1349d66b2ae022e53994e008a9e0b74e1f5252bd9cccab9af1a69ddc901ca070。
- 生产dispatcher+真实Go socketpairworker+hostarena：allow0=113、allow1=116、transport/default27checks通过；计数有继承前置检查，不能简单求和。
- 同一guest C经hostIOKit facade→生产dispatcher→真实worker/model：标准160、显式testunlock164checks通过；不是iOS/Mach ABI。构建脚本19项签名/路径/默认negative也再次通过。
- 最终worker/model的race测试、go vet通过，默认33selftest与模型352516基带checks此前也由root重跑。
- [独立OpenSSL验证](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/root-sep-openssl-verification/summary.json>) 使用真实worker产生P256公钥/DER签名，OpenSSL独立Verified OK、修改消息拒绝；不是只相信worker VerifyOwned，也不是Apple身份认证。
- 当前guest二进制SHA256 5dc7ca06f0036963171f310c0b65b01515ba65a4e123cb8ff580c0dad165f28b；Androidworker SHA256 be5839045eadcec48a5793352a2d0ba5aefcf624b879950065dc3e69dde68ff0。

## 工具链与设备验证

- Linux 构建已经取得真正 arm64e/PAC00 的 [DNS daemon 与 stateless smoke](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/docs/dns-linux-build.md>)，正常 ad-hoc 签名及代码页 hash 校验通过。
- NDK LLD21 虽接受 arm64e 却输出 ARM64_ALL，不可用；使用隔离的 LLD24，而不是手改 header。没有接受 Apple SDK 合同、复制 Apple 实现或改变手机签名政策。
- 完整内核检查点已成功构建；这不是 guest ABI 或系统服务接入成功。
- 设备的 TCP ADB 此后离线。stateless guest smoke 的首次尝试 **止于 get-state**，尚未推送或运行程序；只重置了单一已授权连接，没有重装/停止 iOS。
- Windows 5037 也显示该端点 offline，5038 没有在线设备。当前无法做手机验证，仍继续本地集成。
- 之前实机原系统对 example.com 的 IPv4/DNS/HTTPS `+++` 仅证明那次目标通路，不能证明 App Store 或新模拟芯片工作。

## 原有 AKS 调用的兼容性复核（修正进行中）

Root审实际生产代码发现两处测试profile问题，不能由已通过的owned-service tests替代：

1. --software-sep-test只handshake Info、模型仍OFF；标准AppleKeyStore client首个wrap不会调用iDroid自有Boot。只有这个显式stateless兼容flag需要受控bootstrap，普通core模式仍默认OFF，不能隐式测试解锁。
2. 旧IOConnectCallMethod输出参数是容量而非固定wire长度；原persona以128-byte容量请求实际40-byte包裹。兼容parser此前要求capacity==40/32和scalarcap==1/0，会拒绝合法大容量。修正需返回实际长度/count，小容量明确拒绝，同时保持输入长度、class guard、旧IDKWreader和default。

两个专门任务正在修改生产portable decoder/真实worker first-call测试，并构建不经过自有Boot的原有AppleKeyStore stateless guest smoke。它们尚未完成，当前不得宣称原有AKS接口或真实iOS已修好。手机仍离线，未对Data或keybag执行操作。

## 明确保留的边界

软件模拟能提供本地密钥、密码运算、状态机和数据流，不能凭空获得真实 Apple UID key、厂商签名、Apple attestation、FairPlay 或运营商凭据。
模拟器始终明确标记软件/测试来源；不伪造 biometric 验证、真实 SIM/注册或 App Store 认证成功。
现有手机 Data、keybag、原性能树和旧签名安装保留；尚未完成安全更新或全部用户功能修复。
