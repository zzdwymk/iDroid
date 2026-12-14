# 官方 v0.7 与当前修改版：源码差异、Data 安全和实机比较协议

审查日期：2026-12-13。仅静态审查；没有设备/ADB操作，没有修改产品源码或固件。

## 1. 身份与结论边界

- 当前树 A：`/home/wymk/idroid/repo`，HEAD `417542e40749e2d561b61b0969ef8e2d4b7f1b4f`；另有未提交 GPU Lifecycle/command-buffer 与 ikernel trap 可选计时，默认关闭。冻结 source archive/hash 清单由 root 保存在 `build/perf/compare-v07-current-snapshot-20261213`；本审查没有重新生成或覆盖它。
- 官方树 B：`/home/wymk/idroid/compare-v07`，v0.7/HEAD `591e8c96e6943b48b01ecc1bf902623a213bb512`。已读两个树根 AGENTS；本报告唯一写入范围为本文件。
- [官方 release](https://github.com/tiann/iDroid/releases/tag/v0.7) 只是版本来源，不把发布宣传或历史异机测量当成本机性能证据。本审查没有使用 release 描述证明速度。
- 两树 [A GPU sources.lock](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/repo/gpu/sources.lock#L5-L8>) / [B GPU sources.lock](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/sources.lock#L5-L8>) 的四个 upstream pins 一致；差异在 iDroid 的 host、kernel、Android 代码和 patch series，不是简单“升级了全部 GPU upstream”。
- **现在不能说哪个更好。** B 有真实的锁域、clock、frame pacing、兼容性和后台存活改动；A 另有 B 没有的两个 blur compute 禁用项和 20s pipeline-cache 写回。必须本机 matched configuration 测量，并报告画面/输入/稳定性，不能只比 GPU command-buffer 计数。
- **不推荐在唯一原 Data 上原位 ABBA 反复启动。** 安装 APK 本身与首次运行是两回事：首次运行会改 app-owned root、Data preferences、job cache、guest binaries、GPU driver/cache/logs。root 拟采用完整原始备份、A/B 独立整个 files + shared_prefs 副本、激活到同一固定路径的方法，方向正确；仍需满足第 4–6 节条件。

证据标签：下文“代码”是已读实现或 git diff；“推测”是机制可能影响；“未测”代表本审查没有设备验证。代码注释中的历史数字不是本次测试。

## 2. 安装/首次 boot 的写入：先备份再运行

| 路径/操作 | 代码证据 | 安全影响 |
| --- | --- | --- |
| APK 后第一次真正新 boot | [B Kernel:50–77](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Kernel.java#L50-L77>)：先 kill leftovers，再 GuestFiles.install；[Kernel:103–142](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Kernel.java#L103-L142>)：Gpu.start、Locales.apply、启动 ikernel | 非只读。若已有 panelAnswers 则复用旧 boot；APK 替换成功不证明真正运行 B native components。 |
| guest driver/daemons | [B GuestFiles:32–55](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/GuestFiles.java#L32-L55>)、[copy:216–237](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/GuestFiles.java#L216-L237>) | 每 boot 以 APK assets 替换不同文件，包含 root/Library/Audio/Plug-Ins/HAL/iDroidAudio.driver 和 root/usr/libexec。rename 避免覆盖活跃映射，不表示完整 root 可在线复制。 |
| job cache + Data disabled overrides | [B GuestFiles:190–204](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/GuestFiles.java#L190-L204>) 调 fwprep job；[launchd:16–18](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/launchd.go#L16-L18>) 版本从 A 的 `p1-2-v11` 到 B 的 `p1-2-v16`；[job:682–695](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/launchd.go#L682-L695>) | 自动更新 private/var/db/com.apple.xpc.launchd/{disabled.plist,disabled.migrated} 与 System/Library/xpc/{launchd.plist,.launchd.pruned}，从 launchd.plist.orig 重新剪枝；旧版再 boot 会再剪为旧版本，不能把迁移后 A 当冻结 A。 |
| launchd 的可恢复源 | [B pruneLaunchdCache:414–473](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/launchd.go#L414-L473>) | `.orig` 不存在时从现有 cache 生成；已有 `.orig` 则读它。保留 `.orig`、stamp 和整目录，不靠删 stamp 恢复全部状态。B 检查现有 binary plist 有效性；原子文件写入还增加 Sync（见 [registry:872–916](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/registry.go#L872-L916>)）。 |
| shallow framebuffer managed pref | [B GuestFiles:156–179](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/GuestFiles.java#L156-L179>) | private/var/Managed Preferences/mobile/.GlobalPreferences.plist 若不含 CAEnableDeepFramebuffer，会写只含此 key 的新 plist。A/B 这一行为相同，但仍需保留整个原文件和不存在状态，不能假设“保留其他 keys”。 |
| timezone/registry/camera | [B GuestFiles:99–148](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/GuestFiles.java#L99-L148>)、[camera:58–83](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/GuestFiles.java#L58-L83>) | phone 时区 link 每 boot 跟随 Android（两树 phone 逻辑一致）；registry 版本/内容可能被重建，B 还修复缺失/坏 registry（[registry:799–824](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/registry.go#L799-L824>)）。camera-provider、capabilities、ISP 配置也在 app-owned files/root 下变化。 |
| Metal bundle + GPU 目录 | [B Gpu:100–156](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Gpu.java#L100-L156>)、[installBundle:480–502](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Gpu.java#L480-L502>) | 替换 root/System/Library/Extensions/reims-graphics.bundle；GPU HOME/TMPDIR 是整个 files/gpu（[Gpu:294–303](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Gpu.java#L294-L303>)）。保存整个目录而不是猜某个 cache 文件名。 |
| 日志/markers | [B Kernel:135–142](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Kernel.java#L135-L142>)、[Gpu:117](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Gpu.java#L117>) | ikernel.log 启动时截断，gpu-host.log 在 start 删除；ikernel.reboot 消费/删除。每组下一 boot 前先归档日志。 |
| FirmwareInstall 成功 | [B FirmwareInstall:111–162](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/FirmwareInstall.java#L111-L162>) | **删除旧 root 整棵（含 Data），再 rename root.new。不是无损固件更新！** 两树已有这个风险。别点 reinstall/import/start install，不用 fwprep install 准备唯一原 root。 |
| 安装失败/下载清理 | [B FirmwareInstall:173–201](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/FirmwareInstall.java#L173-L201>)、[fwprep install:306–317](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/install.go#L306-L317>) | B 失败会删除 staging；检测 downloaded member integrity error 可删除 member；成功 install 默认可移除大 firmware images。备份下载/本地 IPSW provenance，不能把这些操作混入 benchmark。 |

### phone dyld cache 的关键澄清

B [cache:68–108](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/cache.go#L68-L108>) 新增 PencilKit nil Metal、CA software push_surface、Neutrino software renderer、CoreImage CPU fallback 等 code patches。**它们不会在现有 phone root 的普通 boot 自动追加**：[refreshWatchCachePatches:862–887](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/cache.go#L862-L887>) 在 `!isWatch` 时直接返回；phone `fwprep job` 调这个函数而非 `patchCache`。因此“0.7运行过”不等于所有新固件补丁生效。

`fwprep cache -patch-only` 和 install 会原位修改 prepared cache（[patchCache:838–859](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/cache.go#L838-L859>)、[cache CLI:959–972](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/cache.go#L959-L972>)）；旧列表不主动 undo 新补丁。若要测试完整新 preparation，另开 B-full-prep 副本，不能把 B 补丁共享到 A；主比较建议先两版从相同 prepared phone firmware/data 起点运行，明确标“existing-root upgrade”，再单独研究新 prep。GPU loader 按其 restore metadata 恢复 window-server 的指定 patches，不是通用降级 unpatch。

## 3. Android 设置同步：默认、精确控制与保存恢复

### 代码证据

B [Kernel:132](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Kernel.java#L132>) 在 phone/pad 新 boot 无条件调用 Locales.apply；没有发现 app-owned disable-sync preference、marker、exported Intent 或 ikernel.args 控制能阻止这个 Java 前置步骤。A 没有 Locales。

[B Locales:30–74](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Locales.java#L30-L74>) 传真实 Android 首选 LocaleList 的 language/script/region、全部语言、简单语言 keyboards、24h、uiMode dark；[accessibility:93–119](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Locales.java#L93-L119>) 传 fontScale→TextSize、ANIMATOR_DURATION_SCALE==0→ReduceMotion、API31+ fontWeightAdjustment→BoldText。这里只**读** Android global/system 设置，写的是 guest app-owned Data；本协议禁止改变 Android global settings。

[B locale:23–36](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/locale.go#L23-L36>) stamp 是 root/private/var/idroid/locale.json，keys：`locale,languages,hour24,dark,textsize,reducemotion,boldtext,keyboards`。缺失/坏 stamp 在 [applyLocale:80–109](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/locale.go#L80-L109>) 被视为空：首次写 Android 这些值。后续只有与 stamp 不同的字段才写；不是每次比较 guest 实际 preference，所以 iOS 内自行更改可以保留到 Android 对应设置变化。

| app-owned guest 文件 | B 写入 keys/行为 |
| --- | --- |
| root/private/var/mobile/Library/Preferences/.GlobalPreferences.plist | AppleLocale、AppleLanguages、AppleICUForce24HourTime/AppleICUForce12HourTime；AppleKeyboards 追加，不清已有 keyboards；无 keyboards 时 seed en_US + emoji（[locale:110–148](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/locale.go#L110-L148>)）。 |
| 同目录 com.apple.uikitservices.userInterfaceStyleMode.plist | UserInterfaceStyleMode=1/light 或 2/dark（[locale:150–159](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/locale.go#L150-L159>)）。 |
| 同目录 com.apple.UIKit.plist | UIPreferredContentSizeCategoryName（[locale:161–166](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/locale.go#L161-L166>)）。 |
| 同目录 com.apple.Accessibility.plist | ReduceMotionEnabled、EnhancedTextLegibilityEnabled（[locale:168–177](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/locale.go#L168-L177>)）。 |

Locale CLI 的 omitted flags 是 empty→leave，**但 app 并不 omit 大部分 flags**（[locale:216–238](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/locale.go#L216-L238>)）。TextSize 区间 `<0.9 S, <1.07 L, <1.22 XL, <1.4 XXL, <1.65 XXXL, <1.9 AccessibilityM, else AccessibilityL`，正常 1.0→L；night undefined 才 omit dark；animations 默认1→ReduceMotion=false；字体 weight undefined 才 omit bold。不能说 v0.7 的 dark 永远默认 false，也不能把 device configuration 未读时猜为1.0/en_US。

mergePlist 保留其他 dictionary keys，拒绝坏 plist，写 `.tmp` 再 rename（[locale:187–214](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/locale.go#L187-L214>)）。**多文件更新没有共同事务**，15s timeout 只 destroy，不提供已写文件回滚（[Locales:75–86](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Locales.java#L75-L86>)）；失败/中断要检查所有 plists/stamp，不能把部分更新作为有效样本。

### 推荐 matched 方案（只给 root/操作者；本审查未执行）

1. 完整原始 files/shared_prefs 只保存不启动。记录 Android language list/region、24h、uiMode、fontScale、animation scale、fontWeightAdjustment 的**实际**值；整个实验不改这些 framework settings。
2. A/B 从共同冻结 files/root + shared_prefs 生成独立 pristine 副本，先保存上述四个 guest plists 的 bytes/metadata/存在性和时区 symlink。别让 B 代码补丁进入 A 副本。
3. 在 B 的 disposable 副本做一次不计分 preflight boot，允许 Locales 按 app 实际配置生成 stamp。停止所有 writers，保存得到的 locale.json 与 log；这是最可靠的 stamp 来源，避免猜 JSON。
4. B 独立目录内保留这个真实 Android stamp；在 guest 完全停止时，将四个 plists 恢复为共同冻结的期望状态（原来不存在就保持不存在）。A 也保持同一组 guest preferences。后续 B 因 Android 值与 stamp 相同，不再覆盖这些 keys；A 忽略 stamp。若需要第一轮就完全 pristine，可将从 disposable B 得到的 stamp 放入另一个 pristine B 副本后再开始 boot。
5. **不能只恢复 plist 却删 stamp**，否则下一次 B 又全量同步；也不能只恢复 stamp 却保留 B 首次同步后的 guest prefs。每次核对 preferences 和 Android configuration fingerprint，不以视觉上看似同 dark 为唯一证据。
6. `.GlobalPreferences` 的 keyboard append 也要回滚，避免扩大 guest 配置。GuestFiles 的时区同步没有 stamp，Android zone 必须固定；两版 phone 同行为，保持共同预期 link。
7. 如果 Android configuration 中途变化，当前分组作废并重建 B stamp/重新对齐；不为通过测试去修改 global settings。上述是 app-owned 实验准备，非产品新增开关，也非声称静态审查已验证成功。

## 4. files 全目录 clone 能隔离什么、不能隔离什么

**代码**：phone home 是 Context.getFilesDir（[B Device:125–130](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Device.java#L125-L130>)）；watch/pad/mac 是其子目录。Kernel 使用 home/root、home 下 logs/args/run/markers；GPU HOME/TMPDIR 是 home/gpu；battery socket 是 home/battery.sock（[BatteryLink:42–43](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/BatteryLink.java#L42-L43>)）。已检索 app Java/JNI、kernel cpp 与 gpu-host 默认路径，未见产品硬编码另一套 `/data/...`、`/sdcard`、`/storage` 固件目录。默认 guest Data、cache、stamps、driver controls 随整个 files 被隔离。

但不能因此说 `cp -a` 自动证明完整隔离：

- 克隆必须在 package/guest/GPU/fwprep/download/installer 全部停止后；在线 `cp -a` 不提供数据库/映射文件的一致快照。应用 JNI/guest helper 可持有旧目录 FD；先验证 UID PID/starttime 全部消失，再 rename 活动目录。
- 激活到**同一个真实 files 路径**，不只把 `--root` 指到另一个路径。Java、socket、HOME 仍按 getFilesDir，单独改 root 不隔离 Data 外控制。rename 完成前不要启动 app。
- 不要用 `cp -al`/hardlink farm。普通 `cp -a` 可保留副本内部 hardlinks/symlinks/mode，不等于不同副本共享可写 inode；须比对原始与 A/B 的 dev+inode，确保未跨副本硬链接。reflink 仅在有可靠 COW 支持时可用，不能猜 Android 文件系统支持。
- root 内有 firmware 的**guest absolute symlinks**，不能用 follow-symlink 的复制/哈希破坏它们。另一方面，自定义 host symlink 若指向原始备份或 app 外目录，`cp -a` 会原样保留、继续越界；需记录全部 link targets，区分 guest 命名空间和 host 真正访问。
- 真实 ikernel.args/gpu-host.args（及 ikernel.run）可能带绝对 `--root/--scratch/--driver`、`--env HOME/TMPDIR/XDG_*` 等，能破坏隔离；本审查没有手机上这些文件。先保存 bytes/hash，白名单审查所有 overrides，不直接复用旧 debugging args。
- cp 工具是否保留 xattrs/SELinux labels、sparse extents、mtime、owner、hardlinks，需由实际 Android toybox/filesystem验证；`cp -a` 不是 blanket guarantee。以同UID复制和同父目录rename避免跨context；核对 SELinux label，而不是无权限时强行chown/chcon。稀疏 APFS disk image可能因复制膨胀，空间用 allocated blocks+du 同时评估，保留大安全余量。
- shared_prefs 在 files 外，必须独立副本，package停止后换。不要让旧 app进程内缓存偏好写回新目录。保存全部 shared_prefs（含 `.bak`），不是只 panel.xml；phone-display/setup/update/brightness/PiP 等各有状态。
- 保存/库存 app CE父目录其他现有目录：cache、code_cache、no_backup、databases、app_*。代码明确 [LogProvider:24–25](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/LogProvider.java#L24-L25>) 的 logs 在 getCacheDir；它不是性能cache，但需避免日志来源串组。**推测/未测**：Android driver/ART/JNI可能用 code_cache/其他厂商cache；整个父目录库存比仅files靠谱，不能凭未找到Java调用就认定这些目录无关。
- 不复制或替换安装级 `lib` 路径、framework-owned ART/OAT/package数据库。安装会改变nativeLibraryDir，B代码从ApplicationInfo取得新路径；已保存原APK要验证signature/version/native hashes，不能从源码HEAD猜已安装身份。
- framework外部状态不随 files clone：permissions/appops、notification channels、battery optimization policy、usage/scheduler/LMK、thermal、SurfaceFlinger、page cache、ART安装编译。记录固定而不修改；禁止 uninstall/pm clear/清Data/全局drop_caches/renice/改变其他app。必要时保存 app DE目录库存（代码无明确 device-protected storage调用，不代表framework没状态）。
- Manifest [allowBackup=false](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/AndroidManifest.xml#L22-L27>)：不要假设 adb backup 可代替同UID完整备份。

## 5. 停止路径：没有 exported shutdown Intent

- **代码**：B [Manifest:29–70](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/AndroidManifest.xml#L29-L70>) 没有 shutdown receiver；MainActivity exported，但 [onNewIntent:135–146](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/MainActivity.java#L135-L146>) 仅处理 IPA/quickactions，不处理 stop extra。BackgroundService不exported，stop它只移除保活而非guest shutdown。不能发一个猜造广播并称优雅停止。
- GuestQuickActions 的 restartPhone（[B:177–181](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/GuestQuickActions.java#L177-L181>)）会立即boot，不适合目录切换。Settings设备switch可触发killAll，但也选择/重启另一设备，不能作为无副作用stop。
- B 的 iOS UI Power Off 可让 launchd 调 reboot(RB_HALT)：[bsd_misc:279–308](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/bsd_misc.cpp#L279-L308>) 限 guest pid1，写 home/ikernel.reboot、以'H'退出；[Kernel:305–341](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Kernel.java#L305-L341>) watcher调用shutdown。A没有这条B新实现，不能假设普通guest standalone reboot或host ADB命令能够同样完成。
- 两版共同 GPU graceful机制：[B gpu-host:3339–3362](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L3339-L3362>) SIGTERM专用thread执行 rvg_quiesce_for_exit(2500)，打印 `quiesced (clean/not clean)`，然后_exit。同UID可对**经exe/UID/PID+starttime验证**的本app GPUhost发SIGTERM；是否实机run-as可执行/SELinux允许由root测试，禁止模糊pkill或碰其他UID。清洁cache完成需日志与进程消失双证据。
- [B Kernel.killAll:464–528](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Kernel.java#L464-L528>) 是 guest ikernel SIGKILL + GPU SIGTERM，host总等待3s后SIGKILL；[A killAll:388–452](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/repo/app/src/dev/idroid/panel/Kernel.java#L388-L452>) 相同。这是“GPU尝试graceful”，不是“所有guest Data优雅flush”。Data一致性仍靠停止后共同snapshot/独立baseline，不能把guest SIGKILL改名为graceful。
- 为保留warm pipeline cache，不要先force-stop/SIGKILL APK再声称cache写回。若不能从app执行全系统停止：先排除任何新boot线程/foregroundservice重启，按root授权用精确同UID目标停止guest，然后给GPUhost SIGTERM并等clean和消失，再force-stop package固定stopped状态/确认所有writers已死，保存对应clone。动作可能扰动shutdown-time，必须两版相同且不计入warm frame样本。出现timeout/not clean记录失败，不伪造回滚完成。

## 6. GPU、IPC、clock、lifecycle 的关键差异与可能效果

| 主题 | B代码变化（相对A） | 解释/未测边界 |
| --- | --- | --- |
| GPU page reclamation锁域 | [gpu-host:1301–1340](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L1301-L1340>) 脱离client blocks，slot/chunks先归还，再独立blocks_lock回收；[锁声明:3253–3260](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L3253-L3260>) 将free_从lock_移走 | **推测**：MADV_REMOVE/zeroing不再堵全client completions，可能降低transition尾延迟；allocator/surface锁交互需stress/correctness，不能静态证明本机改善。 |
| surface allocation/release锁次序 | [gpu-host:2664–2685](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L2664-L2685>)、[2810–2826](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L2810-L2826>) | blocks_lock与surface_lock用try/std::lock重获且重查，避免等回收时挡present；这是结构优化，不是完全无锁。 |
| verbose census | [gpu-host:2273–2330](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L2273-L2330>) 正常-v用scan_posted<false>仅读headers，trace才copy payload | 可能降低-v开销；因此A/B相同-v也不是完全相同诊断成本。主成绩用最低共同日志级别，辅助-v另组。 |
| size cache | [gpu-host:823–863](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L823-L863>) std::hash<string_view>全binary descriptor、node extract/insert、swap清代保留buckets | 仍两代每代8192，不是新增无限cache；减少hash/alloc与rotation损失的推测，需miss/CPU验证。 |
| completion测量 | [gpu-host:2519–2594](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L2519-L2594>) 新delivery histogram、host CLOCK_MONOTONIC窗口 | 代码明确是**upper bound**，split encoder后续parts也算进去；每completion读clock，非精确GPU完成→IPC延迟。不能与A旧GPU时间窗口直接混池。 |
| present refusal | [gpu-host:3102–3119](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L3102-L3119>)、[3180–3189](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L3180-L3189>) CopyState Pending/Drawn/Refused | 明确拒绝可早返回unsupported而不是只等50ms；不代表正常路径每frame减50ms。 |
| priority/placement | [gpu-host:363–416](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L363-L416>) boost返回成功与否，500ms节流scan，缓存TID+comm，加入gpu-service/display-link | 意图仍nice -8/Pcore affinity；实机被Android cpuset拒绝需实测，不能由函数调用推成功。没有独立priority-off开关。 |
| host frame hint | [frame_hint:25–45](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/frame_hint.hpp#L25-L45>)、[121–126](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/frame_hint.hpp#L121-L126>)、[211–300](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/frame_hint.hpp#L211-L300>) 优先window/frame线程、硬cap32 | 避免某vendor powerhal超32线程风险，fallback覆盖关键pipeline；非一概更快，记录ADPF实际接受/拒绝。已有--no-frame-hint只关host session，不关JNI ADPF/nice/affinity。 |
| glass pacing | [B DisplayLink:92–102](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/DisplayLink.java#L92-L102>)、[display.c:325–380](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/jni/display.c#L325-L380>) flick后最多半物理refresh等待commit，1.25s区间可discard superseded frame | API31+可用commit回调才启；改变glass节奏/丢弃，GPU swaps不能等于present数。代码无app-owneddisable-fling开关；可区分finger-down连续drag和post-lift fling场景，不通过禁globalanimations规避。 |
| JNI surface parent/Android11 | [display.c:681–797](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/jni/display.c#L681-L797>) layer reparent保活buffer；[display_out:71–99](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/display_out.hpp#L71-L99>)、[135–180](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/display_out.hpp#L135-L180>) fallback buffer IDs | external/foldable显示/旧Android兼容性变化，当前phone单显示也需确认glasslayer/fence正确；不从兼容patch宣称当前设备FPS必升。 |
| IPC/shared allocator | [shm:35–45](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/shm.cpp#L35-L45>)、[179–277](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/shm.cpp#L179-L277>) 每size-class cacheline锁、小块批4分配 | 降低arena全局锁压力的机制；IPC主g->lock仍存在，不可说已经把Mach IPC全局锁消除。 |
| IPC handle释放/readiness | [ipc:229–269](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/ipc.cpp#L229-L269>) GoneHandles将fileport/IOSurface释放放到IPC解锁后；[ipc:1587–1600](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/ipc.cpp#L1587-L1600>) batch ready hook；[kevent:1009–1054](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/kevent.cpp#L1009-L1054>) receive返回member/more并保护activation | 减阻塞/重复peek、修race/语义；A已把IOSurface release放到IPC锁外，B不是从零实现该优化。必须复杂portset/fileport死亡/kill回归。 |
| Mach timer | [ipc:1461–1538](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/ipc.cpp#L1461-L1538>) ticks→ns用128位，scan后重算left；[arm:2790–2810](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/ipc.cpp#L2790-L2810>) 只更早/过期deadline kick | 可能少futex wake并避免overflow/scan拖延；需要timer correctness/latency而不只CPU下降。 |
| clock fast path | [commpage:83–100](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/commpage.cpp#L83-L100>) 19.2MHz→24MHz elapsed+elapsed>>2；[entry.S:83–135](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/entry.S#L83-L135>) -3/-4零context-save fast path，pending signals/suspend/autoreap回slow | 特定host frequency命中。trap/enter/caller log或probe配置会关闭fast time（[commpage:148–149](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/kernel/commpage.cpp#L148-L149>)），主速度组不能开这些日志再说测到clock收益；signal/suspend/continuous-time回归仍需。 |
| Android background | [MainActivity:568–571](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/MainActivity.java#L568-L571>) boot后启动 [BackgroundService:29–62](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/BackgroundService.java#L29-L62>) foregroundservice | 新quiet notification/START_NOT_STICKY保活，不是guestCPU暂停。服务启动可被framework拒绝。背景/恢复测量独立，不与持续foreground帧成绩混合。 |
| Android screen/input | [PanelView:930–957](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/PanelView.java#L930-L957>) guest panel-off清KEEP_SCREEN_ON；[MainActivity:294–321](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/MainActivity.java#L294-L321>) 可选navigationbar；更多pointer/volume/ringer | 新默认nav bar false，但开启会改变可用矩形/触摸坐标。input native-vs-panel-link路径要分组；不能用直接panel触摸成功替代Androidtouch恢复成功。 |

B还有 GPU patch correctness/coverage：narrow unsigned→float转signed（[0038:62–75](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/patches/metal2vulkan/0038-An-unsigned-integer-narrower-than-its-container-conv.patch#L62-L75>)）、直接dispatch不观察threadgroup时放宽device limit（[0039:43–58](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/patches/metal2vulkan/0039-A-threadgroup-past-the-device-s-limit-runs-where-its.patch#L43-L58>)）、copied-buffer按sync chunks归并范围（[reims0021:49–77](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/patches/reims-vgpu/0021-Track-copied-buffer-uses-in-runs-of-sync-chunks.patch#L49-L77>)）、IOSurface shared-event listener兼容（[reims0022:45–72](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/patches/reims-vgpu/0022-bundle-Deliver-shared-event-notifications-on-IOSurfa.patch#L45-L72>)）、8bit-storage feature floor与two-plane YCbCr等。以上均代码/兼容改变，不是本次速度结论。shader semantics version从2433到2434再2435（[0038:49–54](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/patches/metal2vulkan/0038-An-unsigned-integer-narrower-than-its-container-conv.patch#L49-L54>)、[0042:35–41](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/patches/metal2vulkan/0042-YCbCr-integer-conversion-subtracts-positive-green-we.patch#L35-L41>)），更说明不能共享同一warm GPU diskcache并把第一轮cold纳入平均。

B fwprep v16还重新启用 siriactionsd/linkd/intelligentroutingd/generativeexperiencesd、store服务、duetexpertd/mobileassetd（[launchd:315–327](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/tools/fwprep/launchd.go#L315-L327>)），消除缺服务重连/崩溃的意图可改变Settings/Control Center等场景CPU和daemon集合。不要为“matching”把B新增daemon强行删掉；这是版本行为，需归档process inventory并等迁移/启动安静。

## 7. 当前 local fixes 是否被覆盖

| 当前fix | B覆盖/冲突结论 | 比较控制 |
| --- | --- | --- |
| display-active / nativehook历史修复 | [迁移说明:10–11](<D:/study/code/iDroid/PROJECT-MOVED.md#L10-L11>) 指向 [archive0003:32–46](<D:/study/code/perf-fixes/0003-docs-the-OnePlus-13-display-link-regression-its-fix-.patch#L32-L46>)：历史混编gpu_warm调用idroid_display_gpu_active缺定义，dlopen失败退30fpsbitmap。archive是documentation patch；当前A/B app源码均检索不到gpu_warm或idroid_display_gpu_active。**不能宣称B“覆盖该补丁”或A源码等于installed修复JNI。** | root拟A保留installed-before APK JNI/nativehook、B用官方JNI，必须hash/native symbol/dlopen/实际glasslayer核验；明确A是source+preservednative的混合provenance，不能做单项因果归因。B自身不含该hook，不需要该symbol，但实际打包成功仍未测。 |
| 额外blurcompute禁用 | [A Gpu:370–387](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/repo/app/src/dev/idroid/panel/Gpu.java#L370-L387>) 额外 CA_DISABLE_COMPUTE_COPY_BASE_MIP / CA_DISABLE_COMPUTE_DOWNSAMPLE_BLUR=1；B [Gpu:382–388](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Gpu.java#L382-L388>) 只有precompiled/compressed/RB/compute blur/backdrop通用禁用 | B未覆盖两个开关，不假定新shaderpatch已经让它们无用。主product-default组保留差异；另开matched-render组用两版共同支持的ikernel.args后置--guest-env给B两个=1（并记录最终env），不用改源码。 |
| precompiled pipelines | A有本机测量注释，B删除注释但仍=1 | 两版仍关闭；不能从注释删除说B启用了预编译或解决该崩溃。 |
| cache write max delay | [A patch0042:52–59](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/repo/gpu/patches/metal2vulkan/0042-The-pipeline-cache-writes-past-its-delay-too.patch#L52-L59>)、[93–165](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/repo/gpu/patches/metal2vulkan/0042-The-pipeline-cache-writes-past-its-delay-too.patch#L93-L165>) 新dirty/20s写；B删除该patch，仍[0011:25–48](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/patches/metal2vulkan/0011-The-pipeline-cache-is-written-where-it-grew-by-a-qua.patch#L25-L48>) quarter-growth/quiesce | 未覆盖。强制杀host可能B反复丢小批compile；warm比较用真实独立cache热身/clean quiesce，另开abrupt-stop持久性实验，不混入稳态帧样本。当前A0042与B0042编号相同但主题不同，不按编号搬补丁。 |
| InputTrace | [A InputTrace:18–34](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/repo/app/src/dev/idroid/panel/InputTrace.java#L18-L34>) 每DOWN/focus/resume/pause log，B移除文件及调用 | 不是产品输入修复；B可观测性减少、A多log开销。实际input correctness两版独立验证。 |
| slow/diag CLI | A有--slow/--slow-call/--diag-every/rvg_write_counts；B [CLI:3408–3455](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/gpu/host/gpu-host.cpp#L3408-L3455>) 不接受 | **直接复用A gpu-host.args会失败并可能fallback CPU**；严格共同CLI白名单，日志确认GPUhost和driver。B新delivery并非A慢帧trace等价。 |
| 未提交 instruments | [A phase2_timing:7–25](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/repo/gpu/host/phase2_timing.hpp#L7-L25>) wall/threadCPU分解；[perf_trap:4–20](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/repo/kernel/perf_trap.hpp#L4-L20>) opt-in默认count0；B无--phase2-timing/--perf-traps | 主benchmark全部关闭，别把A instrumentation-on与B-off混比。新B clockfastpath还可能绕开handler-local trap计时，不能直接移植后称统计语义相同。 |

## 8. Matched test configuration 的具体共同控制

- Render quality **B默认仍3×，不是Auto**：[Kernel:82–88](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Kernel.java#L82-L88>) 默认points390/scale3；[PhoneDisplay:6–25](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/PhoneDisplay.java#L6-L25>) AUTO=-1时boot按PowerSave选择2/3。A把-1当3，直接共享Auto偏好会失配。主比较两版shared_prefs选显式3（或相同2）/points390，不选Auto；ikernel.args显式 `--phone-display` 应同时让Gpu以同尺寸启动（两版effective处理此flag），需读最终kernelargs/Gpu--mode核对。
- Refresh B [Gpu:413–442](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Gpu.java#L413-L442>) 默认AUTO；refresh_mode缺失时读legacy cap-60hz，true→HZ60。B新60/30设置影响guest --refresh（CPUfallback也会传），A不识别新refresh_mode。建议两版app-owned ikernel.args固定同一支持的 `--refresh`（一参数一行），从实际screenallowed选择60或120；B preferences设AUTO而不靠新key使A匹配。30Hz另组不要混；实际SF refresh仍可能与request不同。
- [B allowedRate:461–475](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/Gpu.java#L461-L475>) 读取peak_refresh_rate但不写；[PanelView:968–1019](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/compare-v07/app/src/dev/idroid/panel/PanelView.java#L968-L1019>) Saver动态cap窗口/图层到60，不动态改变guest heartbeat。固定AndroidSaver并核对真实物理模式，不改变global peak/min刷新设置。
- GPUdriver用两版已有TurnipMode明确SYSTEM或TURNIP（若两包都携带），不只沿用gpu-driver历史stamp。APK/system变化会影响stamp/auto重试顺序。主组必须相同vendor/device/driver、GPUon；fallback CPU属于失败/独立组。
- gpu-host.args共同支持最小项；主成绩不带trace/trace-draws/slow/diag/phase2/perf-traps，也不带trap/enter/caller/probe。-v辅助组可记录calls/commandbuffers/host frames，不把B新delivery当exact latency。hint选择两版相同；--no-frame-hint仅控制host的那一路，不等于全部Androidhint关闭。
- keep navigation-bar/QuickButton等B新overlay默认false，PiP旧偏好相同；窗口大小/Insets/朝向/屏幕亮度和Androidtouch来源相同。A preservedJNI可能有额外warm/hint行为必须注明，不能静态删除它后还叫installedbaseline。
- 两版guest dark/language/textsize/ReduceMotion/BoldText/keyboard相同，用第3节stamp方法。不要因dark不同导致wallpaper/blur或Settings行高不同后拿同坐标swipe比较。

## 9. 推荐实机 protocol 与 remaining risks

1. **Preflight与救援**：原APK/native hashes/source snapshot/原app-owned目录完整保存；检查disk allocated capacity、symlink/inode/SELinux、可恢复性。原始备份不启动，目录activation目标绝对路径逐次核对，严禁删唯一备份。签名/downgrade能力由root验证；失败不uninstall或清Data解决。
2. **两套prepared baselines**：共同pristine起点→独立A/B files+shared_prefs（加库存的app-owned cache dirs），不共享可写inode。B非计分locale stamp准备，恢复共同guestprefs；每版自身job/guestbundle准备留在自己的clone。主组existing-root upgrade不额外patchphonecache；B-full-prep另组。
3. **先分别功能回归**：确认正确APK/native进程、GPUdriver、displayrelay成功、glass fresh present与真实触摸，guest HomeReady、Settings/Control Center/AssistiveTouch/app开闭、无backboardd/daemon crashloop、必要音频与后台恢复。B新daemon集合先稳定，不把首次SystemAppMigrator或warmcompile归为steadyjank。
4. **Warm分开**：各版至少同样次数完整场景预演和同样settle；独立保存其warm caches。必要clean GPU quiesce→重新boot验证第二轮仍warm；不能仅wait20s就认B所有compile已写（B仅quarter-growth）。记录cold-first-use与warm-steady两套结果，禁止混池。
5. **主帧组**：固定相同renderresolution/guestrefresh/physicalrefresh/brightness/power/Androidconfiguration、matchedscene；至少两次balanced ABBA/BAAB，每slot切换到对应停止状态clone并验证PID+starttime+nativehash；热状态不匹配、GPUfallback、freshlayer不成立、场景漂移的slot保留原始失败而不补一个好样本覆盖。持续fingerdown drag、postlift fling、appopen/close分别统计。
6. **Metrics**：以fresh SurfaceFlinger实际present/device CLOCK_MONOTONIC窗口为glass主证据；帧间隔p50/p95/p99/max、超过1/2/3预算比例、stall count、input丢失/错误画面、crashloop和CPU/RSS/thermal。GPUhostswaps/commandbuffers只辅助，不能等同glassFPS；Bfling会skip supersededframe，receivedframes计数与实际appliedpresent也不等价。
7. **第二因子组**：产品default A/B结果与matched-blur A/B结果分别报告。Hint on/off、cold cache、新firmwareprep、abruptstop持久性、visible-not-foreground/PiP/fullbackground/恢复独立protocol，不交叉进入主warm统计。Bforegroundservice是版本行为不通过随意stopservice掩盖。
8. **停止与恢复**：两版按第5节相同精确停止→归档log与对应clone→package完全stopped→activation。最终恢复原APK+完整原目录，验证hash/metadata/启动与输入；不能只报install成功。原始Data始终不清理。

剩余风险（未测）：A安装版JNI/nativehook不能由当前源码重现，故不是纯source因果A/B；Androidframework/driver/ARTcache不完全由files隔离；copy的sparse/xattr/SELinux支持、同UID停止能力/权限、新foregroundservice厂商策略、clockfastpath频率与signals回归、复杂GPU锁域/portsetfileport correctness、locale多文件部分更新、B新daemon和网络后台活动、warmcache跨semantics版本无可比性。若任一无法验证，降低结论为“该配置下的observational comparison/暂无法判定”，不能release faster宣传填补证据。

## 10. 审查完成状态

完成两树AGENTS、source/gitdiff/局部历史与本地display归档只读审查。无设备操作、无产品修改、无性能实测；仅产出本报告。Root需review本文与最终buildprovenance并执行授权的实机protocol；本文件不宣称clone/停止/恢复或性能结果已验证。
