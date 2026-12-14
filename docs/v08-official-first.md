<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# 0.8 官方优先：最终合并规则

用户明确：**有重叠的改动以 0.8 官方为主。** 本版本落实此规则，替代此前的普通试合并快照。

## 官方实现保留

- 生产 networking/DNS 使用官方 v0.8 实现；不再用旧修复的完整 DNS parser/error-return
  替换官方 `resolve4` / `resolve4_linux_dns`。`kernel/bsd_net.cpp` 对官方的全部差异
  仅为 `fileport.h` include 和自有 worker endpoint 的 SCM_RIGHTS 拒绝检查，共两行。
- 保留全部官方 Private DNS、VPN/default-route source refresh、Wi-Fi/en0、socket/datagram 逻辑。
- 保留官方 IOKit 原子 registry 发布、稳定 ObjectList、cached ports 和 Wi-Fi refusal。
- 保留官方 VM/path/cache、app-container fork/posix_spawn限制、system-env、GPU优化。
- 保留官方所有新 UI、GuestShare、Wi-Fi生命周期、mac desktop及导航。
- 保留官方 registry7/watch3.2/mac4/pad2及 framebuffer迁移，不回退旧版本。

## 独有增量保留

- 明确软件来源的 SEP／虚拟基带模型、自有 IOKit、private worker 与严格接口测试。
- opt-in/stateless的AKS10/11 test bridge，默认原IDKW保持；不迁移用户密钥，不用于初始launchd。
- 独立默认关闭的 host location/Bluetooth观察和窄 serial配置，不替代官方Wi-Fi实现。
- 官方没有修改的 guest DNS 错误分类和监听重试增量。
- DNS parser header和单元测试作为独立测试/诊断资产，**不再是0.8生产kernel DNS代码**。
- 原性能诊断源码仍在原树保留，但未直接覆盖官方新trap/GPU路径；单独适配后再评估。

## 验证

官方优先版本完整 NDK29 ARM64 kernel重建通过，SHA256
`4543e604d47bceef40ed791ff7608fdb021406cb68bcfd8deb9ed56bfc533647`。

再次通过：DNS helper183+guest reply76、生产SEP decoder/default/bootstrap10976、
fwprep with-apfs全量test和vet。UI源码没有变化，上一轮SDK36资源/Java/DEX编译结果继续适用。
无冲突标记，diff whitespace检查通过。

这是源码/本地测试结果，未安装到手机、未修改原性能树/修复树或手机数据。
旧版266/66实机结果不能改名为0.8验证；AppStore、日常完整SEP/CommCenter和升级数据安全
仍需要单独实机核验。新的官方优先补丁不是可直接安装的正式APK。
