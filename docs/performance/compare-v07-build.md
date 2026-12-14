# 当前冻结修改 / 官方 v0.7 独立 Android 构建

日期：2026-12-13。shared task-9。**构建完成，未安装，未执行任何 adb/手机操作。**

## 结论与边界

- A 是当前冻结的 v0.6 后源码修改：Java/resources、ikernel、gpu-host 从冻结源码构建；其它组件逐字节复用已备份的手机 APK。
- B 是官方 v0.7 commit 的 Java/resources、ikernel、gpu-host 源码构建；其它组件逐字节复用官方 v0.7 APK。它不是官方原 APK，也不是全部从源码构建。
- 两包保留各自匹配的 GPU runtime、shader compile helper、Turnip/hooks、iOS/watchOS/macOS Metal bundle、fwprep 和 guest assets。没有省略 GPU 而打成 CPU-only 包。实际设备是否启用 GPU仍需 root 验证。
- 两包的 display JNI/relay **最终复用各自 donor**。JNI 源码虽编译成功，但没有纳入交付包；当前源码尚未证明包含手机已有的所有 display-link 修复，不能作此声称。
- 不修改产品策略；A 的 trap/GPU 计时仍默认关闭：没有添加 --perf-traps 或 --phase2-timing。
- 签名相同只证明 Android 包更新签名条件，不证明数据迁移/回滚安全。v0.7 首次启动可能修改 guestfiles/jobs/cache/locale；必须等 root 的完整 files/shared_prefs 隔离与恢复方案以及实机结论。

## 交付 APK

| 变体 | 独立输出 | SHA-256 | 字节数 | versionName | versionCode |
|---|---|---|---:|---|---:|
| A / 当前修改 | [idroid.apk](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/current-apk-verified/idroid.apk>) | `63b11b7fd8f66c556b7b6a8ee5024531b395cc42bdf22d60b52a80e9ba7c74ea` | 23924988 | `0.6-6-g417542e-perf-frozen` | 426 |
| B / v0.7 重建 | [idroid.apk](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/v07-apk-verified/idroid.apk>) | `a96463489f78349fd13bd3ed7cdbe6de5c44c654d883d16d04115ce7c17270e9` | 24269455 | `0.7-bench-source-591e8c9` | 426 |

两个交付包的 package 均为 `dev.idroid.panel`。426 是显式、相同的 **bench** code，高于已备份包的 310 和官方 v0.7 的 425；不得冒称官方 versionCode。两包交替更新不需要版本号降级条件，但仍需核验安装策略及数据迁移。

完整报告：[delivery.json](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/delivery.json>)、[build-validation.json](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/build-validation.json>)。每个包的 [A apk-build.json](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/current-apk-verified/apk-build.json>) / [B apk-build.json](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/v07-apk-verified/apk-build.json>) 记录 Java 输入、class count、组件 SHA、donor 和签名。报告内 `apk` 记录最初 Windows 构建位置，交付位置以 delivery 为准，复制后 SHA 已核验。

## 签名及原件保护

| 对象 | 公共证书 SHA-256 | 版本 | 可否直接覆盖已安装包 |
|---|---|---|---|
| 现存 debug keystore / installed-before / 两交付包 | `e54c1869ab959b82acdb6ed76bc34beac980b9adc38d6d78379a51ff6ba4158f` | 原件 0.6 / 310；交付 bench 426 | 签名条件满足；数据安全另行审核 |
| 官方 v0.7 原 APK | `dbd0325a75485abfb049b96ae0d2526fc65a968a73f1deec6d1bc7631d055a79` | 0.7 / 425 | **不能**保留数据直接覆盖本机签名 |

- 仅执行 keytool 的 public certificate listing，不导出私钥、不生成 key、不修改 key。签名前后 keystore SHA-256 均为 `b60cfd36a982803500c9536df8d87f25e9cb6036557e5cc87002bf1c6b8b7d23`。
- 两交付 APK 均通过 apksigner 验证：v2=true、v3=true，certificate 与 installed-before 一致；zipalign 校验成功。
- 原 APK、source archive、tracked patch、debug keystore、原工作树和 repo/work/src 未被覆盖、删除或 reset。
- 如必须测官方原 APK，只能由 root 在独立设备/隔离安装环境、完整备份和迁移批准后测试，不能因为它也写 CN=iDroid debug 就当成同一证书。

## 匹配 donor APK 的精确身份

| 变体 | donor | versionName / versionCode | APK SHA-256 |
|---|---|---|---|
| A | [installed-before.apk](</home/wymk/idroid/repo/build/perf/compare-v07-current-snapshot-20261213/installed-before.apk>) | 0.6 / 310 | `15657e160647fefedf8f8e6262df298b99b5b478a1fd4b685f0f33e86fbeecb8` |
| B | [official-v0.7.apk](</home/wymk/idroid/repo/build/perf/compare-v07-current-snapshot-20261213/official-v0.7.apk>) | 0.7 / 425 | `100c5b106f71d7c639e3990936486906027d3692b9f35cfd40ad8769b68520b8` |

这些 donor 的源码来源不由二进制 SHA 自动证明。A donor 的额外 display 修复是否已入冻结源码仍未核实，正是保留 donor JNI 的原因。

## 冻结源码及 upstream headers

- A HEAD：`417542e40749e2d561b61b0969ef8e2d4b7f1b4f`，describe `v0.6-6-g417542e-dirty`。
- A 冻结 archive SHA-256：`333041a716c61fc3ae4219178d4c1ad1b2447d81805e8d1eba7234ab62bc541f`；manifest SHA-256：`87bf93276ef820317c4ef2cb7b71d0a9db333809f82e817e6c21d95e2eaf0588`。解包后、构建后均核验 **509/509** 原文件 SHA。
- B HEAD：`591e8c96e6943b48b01ecc1bf902623a213bb512`，tag `v0.7`；git archive SHA-256 `cd640cd9331e4384134b32dd491b5ca4dc8bd54c0498a5baec2c50329802e4b7`，核验 **524/524** 原文件。
- 两源码归档均在 build/perf 新目录构建，未直接从会变动的原 repo 编译。
- GPU-host 的 reims headers 不是借用 v0.6 working copy：分别在新目录 clone 本地已有公共 upstream objects，checkout sources.lock pin，再用各自归档的 gpu-sources.sh 应用各自 prepare+patch series。该脚本的 apply/save round-trip 检查通过。未修改原 repo/work/src。
- 两版本 reims upstream pin 均为 `abc5591f05303feed659d4236edfdef15c03aec7`；runtime pin 为 `ea3ae5c095719234b213ec521b67e16b5dffc6d5`。这仅描述源码锁文件，**不把 donor 二进制反推为已验证源码构建**。
- A patched reims headers HEAD：`50fc9ccdf5eca8f975d1c5b8299c9f2122c910a0`；B：`e20aa0e3ad6321f7c177ccd60ca3a302a0299c81`。所有使用目录中的 header 文件 SHA 在 native-build 报告中。

证据：[source-provenance.json](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/source-provenance.json>)、[windows-staging-validation.json](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/windows-staging-validation.json>)、[A native-build.json](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/current-native-matched/native-build.json>)、[B native-build.json](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/v07-native-matched/native-build.json>)。

## 工具与源码构建清单

| 部件 | A | B | 工具/参数 |
|---|---|---|---|
| Android Java/resources | 49 Java（含生成 R）；106 class | 58 Java（含生成 R）；121 class | Windows JDK 17.0.8；javac --release 8 -encoding UTF-8；SDK36 aapt2/D8；min API26 |
| ikernel | 当前冻结完整 kernel + assembly | v0.7 完整 kernel + assembly | Linux NDK r29；CMake Unix Makefiles；Release；arm64-v8a/API33；static |
| gpu-host | 当前冻结源（含 opt-in timing） | v0.7 源 | 同版本 patched reims headers + matching donor runtime；clang++ API33，C++17 -O2，static-libstdc++；strip |
| JNI panel / relay | 源码编译验证成功但不纳入包 | 源码编译验证成功但不纳入包 | NDK API29；最终复用各自 donor |
| GPU runtime / compile helper / driver | installed-before donor | official-v0.7 donor | 未在此轮从 Rust/Mesa 源构建；记录并验证精确字节 |
| fwprep | installed-before donor | official-v0.7 donor | 本轮未源构建 |
| guest / Metal assets | installed-before donor | official-v0.7 donor | 没有 Apple SDK；不冒称源构建 |

### 所有打包 native libraries

下面是 APK 内 `lib/arm64-v8a` 的 **13/13** 文件。A donor 为手机备份包；B donor 为官方 v0.7，绝不跨版本复用。相同 SHA 代表组件本身相同，不代表 donor 版本被混用。

| ZIP entry basename | 策略 | A SHA-256 | B SHA-256 |
|---|---|---|---|
| `libfile_redirect_hook.so` | 各自 donor 逐字节复用 | `53b2014bede9f49701bdc3d2cc986a4af45132b4870db6dfa96721203b42b091` | `53b2014bede9f49701bdc3d2cc986a4af45132b4870db6dfa96721203b42b091` |
| `libfwprep.so` | 各自 donor 逐字节复用 | `09807b56c6408555cb30a59cc5ddaf1cfa60cec1761caa77a4cacde7f73283e5` | `a3e22f331b27962cccdbbf9f51fca1af6b37574aabb442e1eb590d1c1a888baf` |
| `libgpuhost.so` | 源码构建 | `8a9ee3b57dcb7433400ed6d43349142429d25066b85828bec5aaaa9ffccd9559` | `968016a3b9c4561265be944fae8276b28f280f008e26486507ac0001c1ae67d9` |
| `libgsl_alloc_hook.so` | 各自 donor 逐字节复用 | `ee646ba4eff05f963a3659fdc0ecc370f415445c82b9fad2d8bb3ce0120fd0f0` | `ee646ba4eff05f963a3659fdc0ecc370f415445c82b9fad2d8bb3ce0120fd0f0` |
| `libhook_impl.so` | 各自 donor 逐字节复用 | `aeff6279242cfc74315558335996e165c0329304a7bd24f8a2ddd6195b3fb5fa` | `aeff6279242cfc74315558335996e165c0329304a7bd24f8a2ddd6195b3fb5fa` |
| `libidroid_vulkan.so` | 各自 donor 逐字节复用 | `45289af2a6b8787c807ccfc28f92e35c77adc77b97618dfffc42e9923faa6ee4` | `45289af2a6b8787c807ccfc28f92e35c77adc77b97618dfffc42e9923faa6ee4` |
| `libidroidpanel.so` | 各自 donor 逐字节复用 | `1b35336908d8058592aeb87dc02f8c69f4a141602fad4dda9e943115b7fbfb38` | `68a45c06b549fd2a9b893150e66d5b3d0eb235f80b2ba699eeeabd409b4b88e2` |
| `libidroidrelay.so` | 各自 donor 逐字节复用 | `daa4aacc9bcad3f2da2775dd13af5889758c130f50d19ac7ff5b93e009cc1944` | `daa4aacc9bcad3f2da2775dd13af5889758c130f50d19ac7ff5b93e009cc1944` |
| `libikernel.so` | 源码构建 | `49e67188bef4beff1f75e7aac198cc31517c676570b9fbb075b2c72db2724e58` | `bf09ec63ce93234c72f7f49795f09543add85e387e6e1b2a3aeafe486e55254b` |
| `libmain_hook.so` | 各自 donor 逐字节复用 | `507b1141fccf590a1800dd4d42eabc6e04a688c09682ff38d132f9231cbcef39` | `507b1141fccf590a1800dd4d42eabc6e04a688c09682ff38d132f9231cbcef39` |
| `libreims_vgpu.so` | 各自 donor 逐字节复用 | `7368405f134d68020b425773bfe066f6a1f6e0305955914d5d60c9fe65cc8232` | `113d96486bc51be00d22717313623febf9ff002ff3d878aef0159afe0465e273` |
| `libreims_vgpu_compile.so` | 各自 donor 逐字节复用 | `c22131218b7741cbc48602dbc981c8407289cf7d3776408df68c14a002442bcc` | `814355c6f8bccb75a5afc5d518dea589cabe94b1b1876c4ca92f1578760e6b55` |
| `libvulkan_freedreno.so` | 各自 donor 逐字节复用 | `8d72fa3f5872358d0253e4c7a2a9735c0da799ed1681a5f94e7581739ed0b5a8` | `8d72fa3f5872358d0253e4c7a2a9735c0da799ed1681a5f94e7581739ed0b5a8` |

### 所有 assets 复用组

除 source LICENSE 外，所有 assets 均逐字节来自各自 donor。下表的 SHA 是该组按 entry path 排序后，对 `[{path,sha256,bytes}, ...]` 使用 JSON sort_keys/compact UTF-8 编码的 SHA-256；不是某一个 Mach-O 的 SHA。所有单文件 SHA 在 build-validation/native-build 中，避免用目录名掩盖版本混用。

| 组 | A 文件数 / manifest SHA-256 | B 文件数 / manifest SHA-256 |
|---|---|---|
| `assets/LICENSE` | 1 / `27a73f248963dba2030f5a7db5d116aeb283b0c9f1220286c82f2241dbf835a9` | 1 / `27a73f248963dba2030f5a7db5d116aeb283b0c9f1220286c82f2241dbf835a9` |
| `assets/NOTICES.txt` | 1 / `225e34ec8c97f9f9fc08ec39b0789cc1043d34b585422c7c3a64bc3e86470568` | 1 / `225e34ec8c97f9f9fc08ec39b0789cc1043d34b585422c7c3a64bc3e86470568` |
| `assets/audio` | 2 / `5d9a843c2ca8021d0ed6ae87bffb96931241fbc9e59d1ae243a62fa925025040` | 2 / `2e3d87513fa5eb159b60c531cbc7ef102afa03bfe6f0b45e890a41f4692bac0d` |
| `assets/audio-mac` | donor 不含此组 | 3 / `caf15d7914c9ec181ec60c39c9380bbecb8e03ab499772ace040bcd0230e8841` |
| `assets/camera` | 1 / `1c71e099529e5e24676bc129a65034c955601ca4fba08810b81bb16e84a376da` | 1 / `b01f548ae3758f712e93609964965e48adbb245a0f4689f783fbd0128209a856` |
| `assets/clip` | 3 / `e7ee40219c3273baafc084c8a40fe251c50c8be2498c2be0f13ed2b04f0fc405` | 3 / `e7ee40219c3273baafc084c8a40fe251c50c8be2498c2be0f13ed2b04f0fc405` |
| `assets/daemons` | 2 / `2054d96b49859ae957481387bb3f1018c6da408ce6351b8667bc1cc6b9dd0d3b` | 2 / `c4bacacabdb6af0daa73de83932f195a5e1503fc41bbd35ce00fcbe59089e0ff` |
| `assets/daemons-mac` | donor 不含此组 | 1 / `49b406f3312cafe2e9b855d9ff9e012545199f6c5ece6f4bd80366629344b31c` |
| `assets/gpu` | 4 / `fec5fa5b08416485c5f9da3fdafba7023e58735c21af12c12133458b5311ca48` | 4 / `d1617dc9d2ad43de03c5ad3e01783d1f432b3dfa8b957ba72bc5434356eaac5d` |
| `assets/gpu-mac` | 4 / `d5020c7d3776b315cdb241bcff3cc0b4713a8d49ca06ddf987793630c99b338e` | 4 / `a173fc593208734778e02545e7d7a18cc628398c3377df13190042d0689625e1` |
| `assets/gpu-watch` | 4 / `6dadcdf6c569716622ef0c9964f59fb6f735e5117f523184d842fe0f4e81aac1` | 4 / `67d364a13078f1c6c02d229a1b099013dcbe01807a0adff5314932dfde213489` |

## 构建方法与安全 helper

- [build-perf-native.sh](</home/wymk/idroid/repo/scripts/build-perf-native.sh>)：仅在新的 build/perf 输出目录生成 kernel、gpu-host、JNI 源构建验证、matching donor payload 与组件报告；默认 `PERF_DISPLAY_MODE=donor`，只有审查后可显式 source。没有 adb 或 key 操作。
- [build-perf-apk.ps1](</home/wymk/idroid/repo/scripts/build-perf-apk.ps1>)：显式 Source/NativeOutput/Output/version/SDK/JDK/KeyStore；拒绝既存输出，拒绝缺少 kernel/GPU/runtime/guest Metal，核验声明组件 SHA、已有 public certificate 后编译、对齐、签名、验证，并核验 keystore 字节未变。不会生成 key、rm build/apk 或覆盖原 APK。
- Windows aapt2 在这台机器以 WSL UNC source/platform jar/output 执行 link 时持续 CPU spin，首次两输出已取消并保留为未完成证据。helper 因此拒绝 Source/SDK/Output 的 UNC path；需要新 Windows 原生路径 staging，再 SHA 验证复制回真实 repo。
- Windows staging 下 A 的 app 78 文件、B 的 app 89 文件 SHA 全部与隔离源码相同；SDK aapt2/zipalign/D8/apksigner/platform jar SHA 与原工具链相同。
- 仅在单次 pwsh 进程用 ExecutionPolicy Bypass 运行自己创建的 helper；没有修改系统执行策略。Java argfiles 由 Java launcher 展开；不要把带引号路径交给 D8 自己的 @file parser。

实际构建目录（命令参数位置；不是另一个产品 repo）：

```text
WSL source/native/final:
/home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/
Windows local stage:
D:\study\code\iDroid\build\perf\compare-v07-dual-build-20261213-2153/
Windows JDK:
D:\software\Java\jdk-17.0.8/
Linux NDK:
/home/wymk/.cache/idroid-offline-toolchains/android-ndk-r29/
```

### 安全 helper 用法

下列变量必须指向已核验的独立源码、matching donor、按同版本 patches 准备的 headers，以及**尚不存在**的输出目录。不会执行安装。

```bash
bash /home/wymk/idroid/repo/scripts/build-perf-native.sh \
  "$SOURCE" "$NEW_NATIVE_OUT" "$MATCHING_DONOR_APK" "$PATCHED_REIMS_TREE"
```

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File $Helper -Source $NativeWindowsSource -NativeOutput $NativeOutput -Output $NewNativeWindowsBuildPerfOutput -VersionName $ExplicitBenchName -VersionCode 426 -Sdk $NativeWindowsSdk -Jdk 'D:\software\Java\jdk-17.0.8' -KeyStore $ExistingKeystore
```

完成后复制到 repo 新 build/perf 目录并验证 SHA；不要复用上文已有交付目录。

### 完全源构建缺项（不隐瞒、不擅自降级 CPU）

- 此主机没有 xcrun / Apple iOS、watchOS、macOS SDK，因此本轮未构建 guest daemons/audio/camera/clip 或 Metal bundle；保留各自 donor 的已编译 assets。
- 已核验 Rust nightly-2026-11-03 及其 aarch64-linux-android target **实际存在**；不能错误声称 Rust/Android target 缺失。本轮为了尽早给出精确匹配双包，没有重编 Rust runtime/compile helper 和 Mesa/Turnip，也未声称其完整 crates/dependency 链已经核验。
- 被检查的 WSL PATH 没有 Go；fwprep 采用各自 donor，未下载整个 Go/SDK/Rust 工具链。进一步全源工作应另立输出，不能把旧 v0.6 runtime 塞给 v0.7。

## 验证结果与尚未完成项

- 当前冻结离线 Python performance regression：**175 tests PASS**，包括 trap mock-clock C++ integration；没有真实设备操作。[offline-tests.log](</home/wymk/idroid/repo/build/perf/compare-v07-dual-build-20261213-2145/offline-tests.log>)。
- 双版本 CMake kernel、JNI source check、gpu-host 编译成功；gpu-host -Werror，native ELF 已检查。kernel 的既有 getrandom unused-result warning 已保留在日志，不是编译失败。
- 两个 patched headers 系列通过原脚本 apply/round-trip 检查。A GPU-host 8 个、B 7 个 `rvg_*` imported APIs 全被其 **对应打包 runtime** 导出；这只是静态 ABI 检查，不替代设备 GPU smoke。
- 所有声明组件的最终 APK SHA 匹配、所有 reused 组件与对应 donor byte-equal、ZIP CRC/unique entries/class dex/13 libs 全通过。
- apksigner v2/v3、zipalign、package/version badging 均通过；复制回 repo 后 APK SHA 相同。
- 更新后的 hardened helper 另在新 Windows 输出完整 smoke 构建成功（相同组件/version/cert，ZIP 时间戳使 APK SHA 不必相同）；交付仍以上面的两个明确 SHA 为准。
- **尚未完成**：安装、v0.7 迁移/回滚安全性、真实 GPU 启动、系统稳定性、帧率/后台/PiP/功耗的双版本实机结论。均由 root 统一执行和判定，不能把构建验证当成性能 PASS。
