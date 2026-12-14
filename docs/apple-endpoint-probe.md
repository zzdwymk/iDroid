# Apple 公共端点宿主探针

[Java 探针](../tests/android/AppleEndpointProbe.java)及[Windows 构建脚本](../scripts/build-apple-endpoint-probe.ps1)仅采集 **Android 宿主 UID 下的 DNS / HTTPS transport 证据**。它不运行 iOS 网络栈，不登录 Apple ID，不检验 App Store 会话、下载、DRM、商店 daemon 或区域可用性。即使所有请求都返回 HTTP 200，也不能宣称 iOS App Store 已修复。

## 固定范围与约束

只能对下列三个编译期固定 URL 发出 HTTPS `HEAD`，不接受 URL、账号或 header 参数：

- `https://apps.apple.com/`
- `https://itunes.apple.com/`
- `https://init.itunes.apple.com/bag.xml`

不跟随重定向，不调用 response input/error stream，不读 body，不读取账号、cookie、授权信息，也不设置 `Authorization` / `Proxy-Authorization`。新建 `app_process` VM 中的 `Authenticator`、`CookieHandler`、`ResponseCache` 默认值被设为 `null`，以阻止自动 origin/proxy authentication、cookie 和 HTTP response cache；每个连接另设 `useCaches=false`、`Cache-Control: no-store, no-cache`。这些只是本次独立 VM 的进程内设置，不修改正在运行的 app、系统网络配置、权限、代理、Private DNS 或用户数据。

DNS 使用公开 `InetAddress.getAllByName`，保留返回的全部 numeric IPv4/IPv6 地址，不做 reverse DNS。保留 Android resolver（含既有系统 DNS 缓存）和默认 proxy/TLS trust/hostname verification；不清空系统缓存、不硬编码公共 DNS、不使用 trust-all、hidden API 或 reflection。

探针自身只向 stdout 输出一行 JSON，没有文件写入代码。部署者仅需暂存自己的只读 JAR；无需 APK、Manifest、安装、重启 iDroid、UI 操作、权限变更或写入 guest Data/keybag。

## 构建（无下载、无环境策略修改）

已精确检查并使用：

```text
JDK: D:\software\Java\jdk-17.0.8
Android library: D:\study\code\iDroid\build\perf\connectivity-v071-20261214\sdk\platforms\android-36\android.jar
D8: 同 SDK 的 build-tools\36.0.0\lib\d8.jar
DEX inspection: 同 SDK 的 build-tools\36.0.0\dexdump.exe
```

编译使用 Android public SDK 作为 bootclasspath，`source=8`、`target=8`，D8 `min-api=26`。脚本直接调用既有 `java.exe` 和 D8 JAR，不设置 `JAVA_HOME` / `PATH`、不下载工具、不修改 PowerShell execution policy。产物是 **仅含 `classes.dex` 的 JAR**，无 Manifest；其余 classes、日志及 metadata 留在独立的 ignored build 目录中。ZIP 时间固定，staging 目录唯一，不删除之前的构建文件。

本机已有 `LocalMachine=RemoteSigned`，直接执行 WSL UNC 路径上的未签名 PS1 会被策略拒绝。实际成功方法是把同一脚本复制到 Windows ignored build 路径执行；没有降低或绕写 execution policy：

```powershell
$root = '\\wsl.localhost\Ubuntu-24.04\home\wymk\idroid\fix-connectivity-v071'
$out = 'D:\study\code\iDroid\build\apple-host-probe'
New-Item -ItemType Directory -Path $out -Force | Out-Null
$builder = Join-Path $out 'build-apple-endpoint-probe.ps1'
Copy-Item -LiteralPath (Join-Path $root 'scripts\build-apple-endpoint-probe.ps1') -Destination $builder
& $builder -RepositoryRoot $root -OutputDirectory (Join-Path $out 'final-uid-guard')
```

其它已允许本地脚本执行的环境可直接运行脚本，默认输出为工作树的 `build/apple-host-probe`。若组织策略要求所有脚本签名，应取得合法签名或由管理员执行正常审批流程，不能通过本脚本改策略。

## UID 与执行命令（仅供 root agent 统一操作）

入口类是 `dev.idroid.probe.AppleEndpointProbe`。**必须**传 `--expected-uid N`，并事先由部署者核实当前原 app UID；本次已知为 `10431`，重装或换用户后不能盲用旧值。预计 UID 必须至少是 Android `FIRST_APPLICATION_UID` (`10000`)；当前 UID 不匹配则返回 typed JSON、exit 3，完全不启动 DNS / HTTPS。

在部署者已把 JAR 暂存在 app 私有 `files/dev/apple-endpoint-probe.jar`、核验 hash 并设为只读（例如 owner mode `0400`）之后，命令为：

```powershell
adb -s 192.168.154.232:6666 shell "run-as dev.idroid.panel sh -c 'CLASSPATH=/data/user/0/dev.idroid.panel/files/dev/apple-endpoint-probe.jar app_process /system/bin dev.idroid.probe.AppleEndpointProbe --expected-uid 10431'"
```

实际私有目录应以部署者核实的 app data 路径为准。`run-as` 必须成功，不能失败后切成 shell/root UID 再做网络测试，也不能将不同 UID 的成功视为原 app 成功。独立 VM 的 UID 相同并不证明 SELinux context、前台生命周期、Android Application 初始化或 guest 网络行为完全等价，报告 scope 始终只是 `android_host_transport_only`。

`System.exit` 只结束本次独立 `app_process` VM，不终止活跃 iDroid app。构建 agent 没有执行任何设备命令；上面的命令只给统一设备操作的 lead 使用。

## 超时与 JSON 语义

每个端点独立执行 DNS，再独立执行 HTTPS；DNS 失败也不跳过 HTTPS。时间来自 `SystemClock.elapsedRealtime()`，以毫秒整数输出：

- DNS 外层 deadline：5000 ms。`InetAddress` 没有公开 per-call timeout；daemon worker 的取消仅 best-effort，不能宣称 native resolver 已被 interrupt。
- HTTPS connect / read timeout：各 5000 ms。
- 每个 HTTPS 外层 deadline：15000 ms，覆盖 native DNS、TLS、header I/O 等可能超出 socket timeout 的阶段。
- 三端点总等待预算约 60000 ms，加线程/VM/调度开销。期限到达冻结本次阶段结果，不采信迟到结果；最后显式退出 VM，结束可能仍停留在 native I/O 的 daemon worker。期限是结果采集上界，不保证线程即时取消，也不改系统超时。

顶层 schema 为 `dev.idroid.apple_endpoint_probe.v1`。

| 字段 | 类型 / 含义 |
| --- | --- |
| `uid`, `expectedUid` | 当前 UID integer；预计 UID integer 或 invalid arguments 时 null |
| `uidMatchesExpected` | boolean；invalid arguments 时 null |
| `scope` | 固定 `android_host_transport_only` |
| `endpoints` | 固定三端点 array；参数/UID 拒绝时 empty array |
| `elapsedMs` | 正常采集及 probe error 的总体耗时 integer |
| `allDnsAndHostResponsesObserved` | 正常采集时 boolean；仅表示三次 DNS 非空且三次收到有效 HTTP response |
| `appStoreAuthenticated`, `appStoreUsabilityVerified` | 永远 false |
| `exitCode` | integer，与进程退出状态一致；不等于 App Store 状态 |

每个 endpoint 有 `url`, `host`, `dns`, `https`：

- `dns.outcome`: `ok` / `error` / `timeout`；`addresses` 为全部 numeric address strings；`elapsedMs`, `deadlineMs` 为整数；`errorClass` 为 null 或 Java exception class，最多 160 字符，不输出 exception message、stack trace 或账户相关数据。
- `https.outcome`: `response` / `error` / `timeout`；`connectTlsMs` 与 `responseHeadersMs` 独立计时，尚未进入的阶段为 null；`elapsedMs` 为整体时间。
- `https.httpStatus`: integer 或 null；`httpResponseObserved` 为 boolean。仅接受最终 200..599 作为 HTTP response evidence，不读 body、Location、Set-Cookie 等 headers。
- `https.tls.cipherSuite`: 默认验证连接取得的 cipher string 或 null；`handshakeObserved` 为 boolean；`defaultTrustAndHostnameVerification=true`。Android public `HttpsURLConnection` 没有 TLS version accessor，故 `protocol` 明确为 null，不推测版本，也不反射隐藏接口。
- `https.failedStage`: `connect_tls` / `response_headers` / null；`errorClass`: exception class string / null。同一端点 DNS 与 HTTPS 的错误不互相覆盖。
- socket 自己的 `SocketTimeoutException` 是 `outcome=error` 并保留其 class；只有外层 deadline 的 `TimeoutException` 是 `outcome=timeout`。`SSLHandshakeException` 不能自动归结为权限问题；一般 `SocketException` 也不能在省略 message 的情况下断言就是 EACCES。

**HTTP 3xx / 4xx / 5xx（例如 302、401、403、404、405）只说明默认验证的 host HTTPS transport 收到了响应。** 不会跟随跳转、自动认证或把 HEAD 不支持当成 App Store 功能判定。`statusMeaning` 固定为 `host_transport_only_not_appstore_or_auth`。

| exit | outcome / 判定 |
| --- | --- |
| 0 | `host_transport_observed_not_appstore_success`：全部 DNS ok、全部收到 HTTP 200..599，仍不是 App Store/auth 成功 |
| 2 | `incomplete_host_transport`：至少一个 DNS 或 HTTPS 证据不足；需阅读逐端点结果 |
| 3 | `invalid_arguments_no_network` / `uid_mismatch_no_network` / `probe_error`；类加载/VM 启动错误可能只由 app_process 自身输出，不能当作有效探针 JSON |

例如无设备 host fixture 把当前 UID 设为 shell UID 2000、预计 10431 时，真实入口输出包含下面的 typed 拒绝字段（这是模拟 Android Process 的 host 单元验证，不是手机观测）：

```json
{"schema":"dev.idroid.apple_endpoint_probe.v1","scope":"android_host_transport_only","uid":2000,"expectedUid":10431,"uidMatchesExpected":false,"endpoints":[],"appStoreAuthenticated":false,"appStoreUsabilityVerified":false,"errorClass":"java.lang.SecurityException","outcome":"uid_mismatch_no_network","exitCode":3}
```

## 本次构建证据与边界

最终冻结源码的产物：

```text
JAR: D:\study\code\iDroid\build\apple-host-probe\final-uid-guard\apple-endpoint-probe.jar
JAR SHA256: 0bee22ab45389cd6377cbae69dedb47d5c4920ebd74d26ce5df7a1830a317b24
DEX SHA256: bd045ac76bccfbb8fcb59936606b6f141048989f8ac8bda859f92b2e4ce1f8ad
Java source SHA256: c8f24a35c3ea98ad2587f1eeb5c9ae496a5fe7a859b35f3ebe3f2b83690b5e9a
```

两次独立 staging 的 javac / D8 / dexdump 构建通过并给出相同 JAR / DEX hash。JAR entry listing 只有 `classes.dex`。DEX inspection 验证 `Ldev/idroid/probe/AppleEndpointProbe;`、`main([Ljava/lang/String;)V` 为 `PUBLIC STATIC`，含恰好三个固定 HTTPS URL。另有七个离线 host guard fixtures 通过：missing args、未知 URL 参数、zero UID、overflow UID、shell 作为 expected target、shell 实际 UID、不匹配 app UID；全部 typed JSON、exit 3、empty endpoints。fixtures 用本地 Android Process/SystemClock/org.json 最小替身，仅验证入口的无网络拒绝分支，不证明 Android ABI、TLS、DNS 或设备运行。

lead 在冻结源码前取得的早期 JAR（hash `44bfae2f3d2d8a8e646da61074c1a44bd2459033d3e8e1a4e4dcf9d694ade042`）保留在原输出目录，没有被覆盖。最终版唯一行为加强是拒绝 `--expected-uid` 指定 0..9999；原 UID 10431 的执行参数、JSON 和网络逻辑不变。若 lead 已执行早期 JAR，应保留对应 hash，不能把其设备结果混称最终源码产物。

本 agent 的交付是源码、可重复编译、DEX 检查和 host guard 验证，没有直接操作手机。以下实机执行由 lead 统一完成，本 agent 只读取已保存证据并更新文档；Java 源码、构建脚本及最终产物仍保持冻结。

## lead 实机验证：仅 Android 宿主 transport

lead 已冻结并校验最终 `0bee22ab45389cd6377cbae69dedb47d5c4920ebd74d26ce5df7a1830a317b24` JAR，通过 `run-as dev.idroid.panel` 在原 app UID 中启动独立 `app_process`。证据为 ignored build 中的 [原始 probe.json](../build/device-apple-host-probe/probe.json) 与 [summary.json](../build/device-apple-host-probe/summary.json)，不应把这些运行产物或手机文件提交进 Git。

已读取的原始记录：`uid=10431`、`expectedUid=10431`、`uidMatchesExpected=true`、JSON `exitCode=0`；summary 的 native returncode 也是 `0`，artifact SHA256 与最终构建一致。整体 `elapsedMs=1437`。三个 endpoint 的 DNS 均为 `ok`，HTTPS 均为 `response`，`handshakeObserved=true`、`defaultTrustAndHostnameVerification=true`，逐端点 error class 均为 null。

| 端点 | DNS 地址数 / ms | Connect+TLS ms | HEAD headers ms | HTTP | cipher suite |
| --- | --- | --- | --- | --- | --- |
| `apps.apple.com/` | 1 / 54 | 159 | 272 | 302 | `TLS_AES_256_GCM_SHA384` |
| `itunes.apple.com/` | 8 / 30 | 96 | 326 | 301 | `TLS_AES_128_GCM_SHA256` |
| `init.itunes.apple.com/bag.xml` | 5 / 33 | 96 | 371 | 200 | `TLS_AES_256_GCM_SHA384` |

lead 保存的私有暂存目录是：

```text
/data/user/0/dev.idroid.panel/files/dev/apple-host-a79a0aba39ad4b8cae5551552600daa9
```

probe policy 中 accounts/auth/cookies/redirect/body/cache/system-network-change 字段均为 false；summary 的 `changedNetworkOrAccount=false`。本次没有账号、权限、网络设置或 guest Data 修改，也没有跟随 302/301，未读取 bag.xml body。

**本次已验证的结论仅为：原 app UID 10431 的 Android 宿主能够解析这三个固定域名，并经默认 TLS 验证收到其 HTTPS HEAD 响应。** 301/302 只是 redirect response，200 也只是 HEAD response；不能据此声称 iOS App Store 首页、Apple ID 登录、认证、下载、商店 daemon 或 guest 网络已通过。原始 JSON 中 `appStoreAuthenticated=false`、`appStoreUsabilityVerified=false`，outcome 仍是 `host_transport_observed_not_appstore_success`。

lead 已向用户询问实际失败发生在首页、登录还是下载；在真实用户功能证据返回前，不猜测 App Store 故障已消失，也不把无凭据 host 测试解释为认证成功。
