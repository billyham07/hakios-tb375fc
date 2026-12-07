# 当前状态
更新：2026-12-07（Asia/Taipei）。规则见 `AGENTS.md` / `PROJECT-RULES.md`；每轮记录在远端 `work/logs/devloop.tsv`。压缩前全文：[archive/2026-11-21-status-full.md](archive/2026-11-21-status-full.md)（更早：[11-14](archive/2026-11-14-status-full.md)、[11-09](archive/2026-11-09-status-full.md)）。

## 路线
- 主线 **iPadOS 16.5 / HakiOS（M4）**；iPadOS 27 / UniXNU（M5）2026-11-10 封存（[roadmap](roadmap.md)）。

## 设备
- TB375FC `HA25JSNJ`，接在 wo4，A 槽 LOS + root；专用开发机，常设授权（[experiment-policy](experiment-policy.md)）。
- 原 `boot_a` SHA256 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`；完整 misc `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`。
- super 尾部：16.5 系统卷 `04826922…`（`581090` 块，含 `/jb`、Metal 链接、J207 调音、`LocalStorageFileProvider`/`DocumentManager` 5 插件与 `VectorKit`/`CoreImage`/`SceneKit`/`SpriteKit` 24 个 `.metallib`）；回退卷 `b0f9641c…`、`fe0ee51c…`，用 `--super` 写回。
- `tb_ipados`（sdc83，64 GiB）：MiB 0–14905 为 27 封存；**16.5 Data = MiB 16384–57343，40 GiB HFSX**（`tbdata=2`，重建见 `work/evidence/datavol-20261116/`）；旧 4 GiB 卷在 MiB 57344–61439（`tbdata=1`）。

## 16.5 已在实机跑通
- **启动/内存**：stage0 + UFS、8 核 AMP、看门狗、UFS HS-G4 只读根；`bin/devloop.py` 一键上板约 70 s，意外重启回 LOS；默认 7.40 GiB（`tbextramem=0` 回 4 GiB，[hardware](hardware.md)）。
- **系统/输入**：真实 launchd/backboardd/SpringBoard，iPad7,3 16:10；**16+ 原生应用 + Split View 分屏 + `pasted` 剪贴板**（**`AppStore` 全四页签与详情页、`Podcasts` 实时目录、`Weather` 实时预报/动画天空/交互降水雷达图、`Maps` 3D 含天气角标、`Sileo` 2.5.1、`Files` `"On My iPad"` 读写/无 `⏏`、`Notes`、`Photos` 含 Edit、`Safari`/`Calendar`/`Clock`/`Reminders`/`Contacts`/`Books`/`Shortcuts`/`Music`/`Stocks`**）；**`UIKeyboard` 全宽对称适配**（`1366→1472 pt`）；NT36532 10 指（中位 **13.82 ms**）、按键、SCP 三传感器 HID（[touch](touch.md)、[daily-use](daily-use.md)）。
- **存储/时钟**：`/private/var` 持久 HFSX（卸载 `error=0`）；MT6685 RTC 校时与 **NTP 写回**（`kern.tbrtc_sync`，0 s 误差）。
- **电源/显示**：电池/充电、双背光、真息屏/唤醒、**LOS 对齐调频调度**（CPU `2200/3000/3100 MHz`、`10 ms` 窗口、触控 `DOWN/MOVE/UP` 全 3 簇 + GPU `1400 MHz` 升频 `1200 ms`；开机锁 DRAM `8528 Mbps`、锁屏停流降 `3094 Mbps`、亮屏免深睡/锁屏 `tbidle=255`；主屏 `84.9→119.6–124.5 fps`、`<8 ms` `55%→85–88%`、Settings 竖滑 `118.7 fps`）；锁屏 Wi-Fi 开 **0.84 W**/关 **0.52–0.56 W**（0 下溢）；**真 XNU 深睡（`syssleep=1`）+ USB 远程唤醒/返回**（[performance](performance.md)）。
- **联网/蓝牙/调试**：Wi-Fi/Safari/NTP（`tbwifi_at=15`）；开机自启 **`sapd-ios`**（`127.0.0.1:8099`）+ `libhakios.mescal.dylib` 提供 FairPlay SAP 签名（`Weather`/`Maps` 天气角标）；**BT 5.4**（`"iPad"`、0.28 ms HID、Wi-Fi 共存与锁屏保持，[bluetooth](bluetooth.md)）；`bin/tb375fc-ssh`；USB 实时日志（[wifi](wifi.md)、[debug-channels](debug-channels.md)）。
- **GPU/显示**：MaliMetal → PanVK → Mali-G615（`needKva=false` + **`CS_TILER_OOM` 动态堆扩展 + Mesa `141f953`/`c1584b1` FBD 保护** + **`m4-drm-mmap-refcount.patch`** + **`dracen-malimetal` `IOSurfaceLock` 防护 / `AdrenoMetal` PR #78 `parentRelative*`** + **`backboardd` `native-metal-encode` 优先级 54**），双 OVL 零拷贝、DSI 中断单节拍、**`SwapWait` + `fb_inuse=1` + 3 缓冲 + `ca_vbl=1 tbvsync_us=1000`**（0 覆写、`p50=6.95 ms`、`<8 ms 85–88%`），**Metal 3.0、ANGLE GLES 3.0、WebGL 1/2（`60.0 fps`）、`CoreImage`/`SceneKit`/`SpriteKit`/`RenderBox`、`Maps` 3D、`Notes` PencilKit、`Photos` 含 Edit、`Freeform`/`Weather`** 均走 Mali-G615 Metal（含 Data `metallibs/` 回落）；4K 稳态 8×`64800 KiB` 帧池，`WebKit2GPUProcessForDOMRendering=False` 锐利字形且 RSS `-67%`（[gpu](gpu.md)）。
- **音频**：**四喇叭立体声全通 + 冷播放无爆音**（AFE DL0→ETDM OUT4→4×AW88394，默认 `-18 dB` `tbamp_atten=144`，双阈值环+64 帧淡出+6 dB/1 ms 音量淡入消除冷启 16 ms 零断层爆音，`0x34/0x35` 左、`0x36/0x37` 右分轨精确）+ **麦克风全通**（MT6368 AIN0→VUL0，80 ms HPF 去直流，`AudioQueueNewInput` 97,280 帧 0 short reads，环回 1 kHz 提升 **11.3×**，[audio](audio.md)）。
- **相机**：**双摄 + 后置 VCM 对焦 + EEPROM/CCM/LSC（修复 `camera-wide.isp`/`camera-front.isp` 真实加载）+ 13/8 MP + NEON 高速 ISP**（OV13B10+GT9772B、SC820CS → CAMSV1 → `mdp_iommu`），实时预览/热切/AF/HEIC/HEVC 录像入库 `Photos`；NEON ISP 降 CPU `591%→93%`（[camera](camera.md)）。
- **视频硬编解码**：**VCP + VDEC + 双核 VENC + 系统级 `VideoToolbox`/Safari/`Photos`/`Weather` + 全双工转码**；硬解 **1080p H.264 `198.8` / HEVC `122.6` / 4K HEVC `110.3 fps`**，硬编 **1080p `139.0` / 4K HEVC `60–63 fps`**，4K HEVC 375 帧 0 掉帧（[video](video.md)）。

## 当前目标
1. **已完成并升级默认候选 `tb375fc-m4-audio-coldpop-20261207`（boot `37321134…`，2026-12-07）**：继承 `tb375fc-m4-perf-los-final-20261207`（boot `fa4e0ce9…`，LOS 对齐调频/帧率：主屏 `119.6–124.5 fps`、`<8 ms` `85–88%`、Settings `118.7 fps`、2× 锁屏唤醒 0 下溢）并**修复扬声器冷播放爆音**（[tb375fc_pcm.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/audio/tb375fc_pcm.h)/[tb375fc_afe.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/audio/tb375fc_afe.h) 双阈值环+64 帧淡出+先启全零 DL0 再 `-90 dB` 阶梯淡入，实机 `20261207T090535Z` `raw-1024`/`raw-4800`/`queue-cold` 均 0 断层 0 尖峰、`record-only` 97,280 帧 0 错、`underruns=0`）。
2. **后续可选打磨**：抬起机身复测亮光 30 fps 录像；AW88394 阻抗校准/低电量限幅（`buntos` `0164–0167`）；上游 `02f5fc1e`/`229d8934` 与 `dracen-malimetal` `23212f6`（沙盒 XPC `MTLCompilerService`）；中文拼音输入法（`mix2s-ios`）。

## 冻结 / 后移
- **冻结 / 后移**：**USB3 / DP Alt Mode / DRP / USB-C 模拟耳机（FSA4480）**（用户无拓展坞/外接显示器场景，参考 `buntos` `0258–0264`）；GCE 取指；文件镜像版本化；左滑 `10p` 重帧；`AdrenoMetal 0035` YCbCr 直采；`m2v` 工作线程 QoS。

## 关键位置（wo4 `/root/tb375fc-adb/ipados-port`）
- **默认候选**：`work/artifacts/tb375fc-m4-audio-coldpop-20261207`（boot `37321134…`，root `04826922…`；继承 `fa4e0ce9…` 全量 LOS 对齐调频/音视频/双摄/深睡并合入冷播放无爆音修复；`20261207T090535Z` 实机通过）。回退：`fa4e0ce9…`、`f904bd4e…`。
- **用户态**：profile `work/variants/ipad-pro-105-16.5-20F66`；Data `/private/var/tb375fc-metal/`：插件 `a3315a7f…`、PanVK `20ee157d…`、`tools/tb375fc-audio-test`（`kTCCServiceMicrophone`）、`sapd/`、`weather-mica/`、`metallibs/`；重建 `bash bin/tb375fc-malimetal-build.sh all`。
- **构建**：`bin/ipados-tb375fc-m3-darwin-build.py --userland-tree work/variants/ipad-pro-105-16.5-20F66 --resident --network --touch`，音频需 `TB375FC_AUDIO_ACF`，非音频轮用 `RC_JOBS=$PWD/devices/tb375fc/tests/ipad-quiet.jobs`。
- **27 封存**：内核 `work/uefi/kernel-public-42656815161/kernel/kernel.macho`；候选 `work/artifacts/unixnu-data2-20261109T165931Z`；公开仓 [billyham07/UniXNU-tb375fc](https://github.com/billyham07/UniXNU-tb375fc)。
