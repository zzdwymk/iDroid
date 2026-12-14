<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# App Store 首页：实机诊断与可回退 DNS 更新

**尚未确认首页恢复，不把硬件模拟或宿主 HTTPS 成功当成 App Store 已修复。**

## 已复现的故障

用户确认是首页“无法连接”，不是登录或下载失败。将现有 iDroid task 调回前台后，
只打开 App Store，未登录、购买、下载或接受新条款。稳定画面显示 Today、底部标签，
正文为“无法连接／无法加载页面。请重试”。

[错误画面](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-appstore-home-stable.png>)
在独占 build 目录，不属于 source patch。后续用户已切到 iOS 设置，未按旧坐标重试。

## 分层证据

- 同 iDroid UID10431 的 Android host：三个 Apple 公共端点 DNS/default TLS 成功，
  HEAD 返回 apps302、itunes301、init bag200；无认证/cookie/body/redirect。
  [host 结果](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-apple-host-probe/summary.json>)
  不证明 iOS Apple-domain TLS、私有 catalog 请求或 App Store 可用性。
- 原 iOS 先前 example.com 的 IPv4/DNS/HTTPS 真实检查为 `+++`，并非所有域名都已验证。
- [只读 image-fd 诊断](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tests/host/guest_process_inventory.cpp>)
  不读取 descriptor 内容、内存、keys、stack，也不 ptrace/修改/信号操作。
  初次漏掉 Android 的 canonical `/data/data` alias，零候选不能解释为服务不存在。
- [纠正后的结果](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/appstore-process-diag-v2/device.json>)
  发现 AppStore25150、jetpackassetd25204、appstored30892、amsaccountsd31207、
  itunesstored31210，以及 configd/securityd/原 DNS；UID相同，permissionDenied0。
  image-fd 是活着的进程候选/缓存镜像证据，不保证服务请求 readiness。
- 四个商店 daemon 并非仅被剪掉。上游 [#1192](https://github.com/tiann/iDroid/pull/1192)
  本身也注明恢复四服务后 Today 内容还有不同的网络栈阻塞；不能盲目再启用所有 Apple 服务。
- 原 iOS 主 kernel28275 在上述诊断和所有独占测试后仍保持；旧安装/性能参数未替换。

## 已执行的可回退变更

只替换项目自有 `/usr/libexec/idroid-dns`，没有更改 keybag/Data 内容、账号、
launchd policy、网络权限/配置或 Android 身份。未重启整个 iOS。

1. [更新脚本](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/scripts/update-dns-bridge-device.py>)
   在 ADB 操作前用统一 strict validator 验证 arm64e、正常 ad-hoc、全部 codepage
   及原项目 SystemConfiguration entitlement；固定 target/UID、regular file、mode和SHA均确认。
2. 原文件56640 bytes、SHA `76175b9541fa5ffc5704635b63e4772a33a3f0e205db7d60fce66def5754897b`
   保留在 [host backup](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-dns-bridge-update/original-idroid-dns.bin>)，
   以及手机独占 `files/dev/dns-bridge-update-7a649897cb674921b005bf0f1e677821/original`。
3. 新58288-byte自有 daemon SHA `82790d43f3e2cb0044c5514802e3469a31d4e2519468b8b0101af7a8a1570259`，
   same-dir原子 rename，原 mode755；新文件 hash 已读回验证。
4. 在新鲜 image-fd 确认后只发送一次 TERM 给原 DNS hostPID28372，既有 KeepAlive
   实际启动新 DNS hostPID3944。原 iOS kernel28275仍在。
   [操作记录](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-dns-bridge-update/summary.json>)
   保留当时 restartVerified=false，不覆写原记录；随后 inventory 和
   [原 kernel 日志](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-dns-bridge-update/ikernel-after.log>)
   记录旧DNS signal15和新 image 路径。没有 ABI/startup 错误写入该日志。

这是错误分类/UDP启动恢复的代码更新，不是已证明 App Store 根因。
原正在运行的 kernel DNS parser 尚未替换；旧 App 的以后 guest-assets 更新也可能重新复制供体。

## 当前验证限制与下一步

新 DNS 进程已经重启，但原 iOS 三层网络的 post-update 检查尚未执行：无线 ADB 再次离线，
调用止于 app-UID检查，尚未推送工具或触发 guest check。
[networkdiag 的 --guest-only](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tests/host/networkdiag.cpp>)
只调用既有 installd 的 D 检查；不会重试之前 errno13 拒绝的私有 UDP endpoint。

连接恢复后先确认新 DNS image/旧主 kernel，再执行 guest-only `+++` 和从新鲜 App Store
画面触发重试。出现 regression 时，只在新 target SHA仍匹配本次变更时从 exact backup
原子恢复该 DNS 文件，确认 PID/image 后只重启该 daemon；不盲目覆盖其它 writer 的变化。

进一步根因仍需要 iOS 内具体 catalog/DNS/TLS/网络策略/服务返回错误；不会因为主页失败
就伪造 Apple UID、attestation、FairPlay、账号认证或运营商状态。
