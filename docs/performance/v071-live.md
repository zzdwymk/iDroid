<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# 官方 iDroid 0.7.1：当前运行系统的实机验证

## 结论

在本机 PJZ110 / OnePlus 13、Android 17 上，官方 **0.7.1 的 GPU 显示链路已接通**。
有效的 Android 原生触摸采样中，主屏动态呈现约 104–105/s，Settings 约 110/s；
约 55 秒连续滚动约 107/s。多数已采帧间隔约 8.30ms，p95 约 16.60ms，仍有少量长间隔。

这与用户“比上一版流畅很多”的主观反馈相容，但本轮已按用户要求停止旧版对照，
**没有旧版同条件测试，不能给提升百分比、持续120fps或全面回归通过的结论**。
建议先保持当前 0.7.1；不回到已撤回的 0.7，也不急于叠加未验证的优化。

## 版本、环境与操作边界

- 官方发布：[v0.7.1](https://github.com/tiann/iDroid/releases/tag/v0.7.1)。
- 发布源码：`685e40306781170c75f1e2fef44cac36e6cfe705`，独立 WSL 工作目录
  `/home/wymk/idroid/try-v071`。原修改树及旧包记录未覆盖。
- 官方 APK SHA-256：`3efc60c073416c7b2c94468dd976b61822ce7494e96ad98542eaa8526798588c`，
  23,471,695 bytes；签名验证通过，手机安装文件最后再次核对为同一 SHA。
- 用户完成本地 IPSW 导入并告知 iOS 已运行后，本段测试**没有安装、重启、清数据，
  没有改变 Android 电源模式、频率、affinity、VM或其他应用的播放控制**。
- 当前 kernel 启动参数请求 `--refresh 120`。设置值/请求不是持续物理120Hz证明。
- GPU启动日志有 `the display: the app shows it`、wire 3、1024MiB region、GPU host listening；
  实际安装的 Metal bundle 目录/可执行文件为0755、Info.plist为0644。
- 短测中 app/GPU host/relay/main kernel 的 PID/starttime 检查未发现改变。
  main kernel 始终为 host PID19805、starttime81287208；不能据此覆盖所有guest daemon。
- 本次独立ADB服务5038解决共享5037的旧握手offline，不修改代理、路由或ADB密钥。

## 有效成绩：Android原生触摸 + 改进采样

每次短试验8对、每方向0.4s滑动；连续试验64对。
主屏为横向翻页，Settings为已核查的主列表上下滚动。
原生Android触摸经过App实际输入路径，不打开额外Panel帧连接；不是手指端到端延迟测试。

| 有效场景 | 捕获帧数 | 设备窗口秒数 | 整个窗口 count/s | 首末帧 span/s | p50 / p95 ms | 最大同snapshot间隔 ms |
| --- | ---: | ---: | ---: | ---: | --- | ---: |
| 主屏1 | 794 | 7.570 | 104.89 | 104.86 | 8.30 / 16.60 | 99.63 |
| 主屏2 | 756 | 7.245 | 104.35 | 104.29 | 8.30 / 16.60 | 116.24 |
| Settings1 | 763 | 7.384 | 103.34 | 109.67 | 8.30 / 16.60 | 41.51 |
| Settings2 | 793 | 7.573 | 104.71 | 109.78 | 8.30 / 16.60 | 33.21 |
| Settings连续滚动 | 5787 | 54.782 | 105.64 | 106.65 | 8.30 / 16.60 | 49.82 |

这些有效复核样本的disjoint snapshot pairs及unwitnessed merged intervals均为0；
没有检测到滚动历史覆盖风险，但仍不能证明SF接口暴露每个物理帧。
连续滚动5786个已采间隔中，62个>25ms、0个>=100ms；短测不等于零卡顿或长期稳定。

`count/s`包括设备采样窗口首尾空白及脚本启动/结束开销；`span/s`只用首末已采帧之间
的跨度，二者不能混称。主屏第二轮仍有一个约116ms、同snapshot可见的长间隔。
不删除长间隔后报告“修正FPS”。

## GPU 与 IPC

按每个client自己的窗口排除首尾，不把GPU command buffers当glass frames。
主成绩没有开启每CB trace，因此**没有完整CB p95或host encode/driver queue latency**。

- Settings短试验中 backboardd 的interior GPU rates约121.26/123.88 command buffers/s，
  相应窗口报告的longest GPU buffer为14.8/18.3ms。
- 连续滚动52个interior窗口约116.76 buffers/s、longest16.2ms。
- 同段backboardd active host calls31737、dispatch wall sum560.7ms，平均约17.67µs/call。
  这是host dispatch的wall，不是CPU利用率、Mach/guest往返或Android runqueue delay。
- `4/0x107` completion sleep单列，不作active load或stall。
- continuous sample的current HAL thermal status均0；battery28.3–28.8°C，skin30.686–35.29°C。
  不作功耗/能耗结论。

## 前后台与交互恢复

一次Android HOME实验实际进入full-background，5s dwell后返回前台：

1. 静态验证12s内未见action-new SF present，严格“foreground+fresh SF+same critical
   process”标准未通过；此结果保留，不偷换成完整恢复成功。
2. main kernel PID/starttime前后相同，没有主动重启。
3. 随后根据原生截图执行已观察到的Ethernet返回按钮，1.81s设备窗口内捕获56个fresh
   presents，首个约380.54ms；截图返回Settings主列表，证明主动交互/渲染可用。
4. 此后通过App支持的guest Consumer Home键返回主屏，原生截图确认后才做最终主屏复测。

没有音频、相机、所有IPC links或长时间后台测试，不能升级为这些功能全部通过。

## 为什么早期数字不能替代最终成绩

- 第一轮采样时另一个Android应用在前台，iDroid layer absent；该次无有效成绩。
- Panel路径两轮约52/33 captured presents/span，与原生Android输入的路径/轨迹/观测开销不同，
  作为诊断保留，不代表日常手指成绩，不与Android样本合并。未证明差异仅由readback造成。
- 原生Android早期串行SF/thermal采样时，约5s处有0.7–0.8s查询间隙，SF实际常见61–63个
  unique timestamps，最大249/183ms跨snapshot间隔没有共同snapshot证据；存在漏采风险。
  不直接叫真实GPU stall，也不删除它们美化结果。
- 改进采样用0.02s sleep及独立只读thermal worker，原始窗口、全部timestamps、最大同snapshot
  间隔和覆盖风险都保存。默认旧采集器行为不变。
- 一次Panel导航没有建立Home，后续错误标home的横向试验截图实际为Settings，**整组排除**。
  标记保存在该目录scene-review.json；正确Home键返回并截图核查后的新组才有效。

## 原始证据与复现

全部在忽略的`build/perf/`，未覆盖既有baseline：

- `v071-home-fast-verified-20261214/`：最终主屏两轮、原始SF/GPU/commands/native screenshots。
- `v071-settings-fast-20261214/`：最终Settings两轮。
- `v071-soak-fast-20261214/`：最终54.782s连续滚动。
- `v071-recovery-20261214/`：静态失败、主动恢复验证与kernel generation。
- `v071-final-20261214/`：最终已安装SHA、bundle权限、focus、当前process/thermal。
- `v071-live-overview.json`：衍生汇总，原始数据未改；包含排除项。

在同一个已授权ADB服务、操作者先核查scene后：

```sh
python tests/perf/live_v071.py --serial "$ANDROID_SERIAL" --adb-port 5038 \
  --run --injector android --fast-sf --scene home --trials 2 --rounds 8 --out NEW_HOME_DIR
python tests/perf/live_v071.py --serial "$ANDROID_SERIAL" --adb-port 5038 \
  --run --injector android --fast-sf --scene current --trials 2 --rounds 8 --out NEW_SETTINGS_DIR
python3 -B -m unittest discover -s tests/perf -p 'test_*.py'
```

本轮208项离线测试通过，旧Phase4 49项仍通过，`git diff --check`通过。
已安装0.7.1产品代码未修改；只改主机测试工具/默认兼容的注入factory和文档。
