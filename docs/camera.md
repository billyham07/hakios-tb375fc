# TB375FC 相机 ISP 与双摄驱动

TB375FC（MT6897 / MT8792）在 iPadOS 16.5（HakiOS M4）下实现了**后置 + 前置真实双摄**硬件采图与系统 `Camera.app` 实时预览/前后摄切换。

## 1. 硬件拓扑与寄存器通路

| 项目 | 后置摄像头（Back, `sensor=1`） | 前置摄像头（Front, `sensor=2`） |
|---|---|---|
| 传感器 | OmniVision **OV13B10**（13 MP，ID `0x560d42`） | SmartSens **SC820CS**（8 MP，ID `0xd154`） |
| I2C 总线 / 地址 | `i2c-4` (`0x11b71000`, `imp-en` `0x11b74000`), `0x36` | `i2c-9` (`0x11cc1000`, `imp-es` `0x11cc4000`), `0x36` |
| 电源 / 复位 / MCLK | VSIM2 1.8 V（SPMI SID5）、AVDD GPIO36、DVDD GPIO38、AFVDD VIBR 2.8 V（SPMI SID5 `0x1c31`/`0x1d99`）、RST GPIO116、`CAMTG2` → GPIO124 (`CMMCLK1`) | VSIM2 1.8 V（共用）、AVDD GPIO36（共用）、DVDD GPIO37、RST GPIO118、`CAMTG4` → GPIO126 (`CMMCLK3`) |
| 对焦马达（VCM） | **GT9772B**（`i2c-4`, 7-bit `0x0c`, ID `0xf2`, 10-bit `0..1023`, 软斜坡定位） | 固定焦距（`HAKIOS_CAMERA_NO_FOCUS`） |
| MIPI CSI-2 端口 | **CSI Port 1**（`0x11c88000`，4-lane D-PHY，`CLK_TOP_SENINF1_SEL` = 312 MHz） | **CSI Port 0**（`0x11c80000`，4-lane D-PHY，`CLK_TOP_SENINF_SEL` = 312 MHz） |
| SENINF 路由 | `SENINF_3` (`0x1a010000`, `TOP_CTRL2` bit 1, `MUX1_SRC_SEL=2`) → `MUX1` → `CAM_MUX0` | `SENINF_1` (`0x1a00e000`, `TOP_CTRL2` bit 0, `MUX1_SRC_SEL=0`) → `MUX1` → `CAM_MUX0` |
| DMA / IOMMU | `CAMSV1` (`0x1a100000`) → `SMI LARB14` (`0x1a002000`) → **`mdp_iommu` (`0x1e810000`)** | 同左 |
| 输出模式 | 预览 **2104×1560 @ 30 fps**（2×2 binned, `stride=2640`, `4.12 MB`）；全像素 **4208×3120 @ 30 fps**（13 MP, `stride=5264`, `16.42 MB`）；MIPI RAW10 BGGR (`OB=64`) | 预览 **1632×1224 @ 30 fps**（2×2 binned, `stride=2048`, `2.51 MB`）；全像素 **3264×2448 @ 30 fps**（8 MP, `stride=4080`, `9.99 MB`）；MIPI RAW10 BGGR (`OB=65`) |
| 模组 EEPROM | `i2c-4` 7-bit `0x50`（Wingtech 格式，2048 B：AWB `0x1f..0x3c`、AF `0x3d..0x46` `inf=328 / mac=643`、LSC `0x47..0x794` 15×15×4 Q13） | `i2c-9` 7-bit `0x50`（Wingtech 格式，2048 B：AWB `0x1f..0x3c`、LSC `0x47..0x794` 15×15×4 Q13） |

> **供电互斥**：AVDD（GPIO36）与 DOVDD（VSIM2）为前后摄共用。驱动按需上电（启动阶段零硬件触碰），切换或开启任一传感器时将另一传感器保持复位拉低并关闭其独立 DVDD；关闭设备或有序返回 LOS 时完整断电并恢复 LK 初始时钟/电源。

## 2. 关键硬件机制：`mdp_iommu` 与 EL2 `hyp-mmu type 2`

- MT6897 `CAMSV1` 经 `SMI LARB14` 写内存，且 `LARB14` 具备硬件 `SKIP_CFG_PORT`，强制经过 **`mdp_iommu` (`0x1e810000`)**（而非 `disp_iommu` `0x1e802000`）。
- 设备运行 EL2 `GenieZone` hypervisor（`SMC 0xbb00ffa4` 返回 `1`，即 `hyp-mmu type 2`）：
  1. 在物理连续 64 KiB 对齐内存中构建 35-bit ARMv7s L1 页表，将两块 4.12 MB 乒乓 DMA 缓冲映射至 IOVA `0x04000000` 与 `0x04800000`（各 5×1 MiB Section）。
  2. 写 `ttbr` 至 `mdp_iommu + 0x000`（EL2 截获后读回影子页表地址 `0xf9f00000`），并调用 `SMC(0xbb00ffa7, 0x04000000, 0x04cff000, 0)` 同步影子页表（`inv=0`），随后全量刷 TLB。
  3. **退出保护**：绝不将 LK 复位默认值 `0xc0000007` 写回 `PT_BASE_ADDR (0x000)`（否则触发 EL2 panic）；仅在 `tbcam_stop_for_return()` 清零映射项并再次 `SMC(0xbb00ffa7)` 同步与刷 TLB。
  - 已知现象：因 EL2 锁存 `mdp_iommu` 状态至冷重启，本轮若触碰过相机 DMA，有序返回 LOS 时 Linux `mtk_iommu` 会触发一次干净软重启后进入 LOS（`m1a_state=4`，总耗时 ~81 s，`restored=true`）。

## 3. 内核与用户态实现

- **内核驱动**：[tb375fc_cam.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/camera/tb375fc_cam.h)（挂载于 [hakios.tb375fc_wdt.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/watchdog/hakios.tb375fc_wdt.c) `tbcam_start()` / `tbcam_stop_for_return()`）。
  - 暴露字符设备 `/dev/hakios-camera`（`RWFRAME1` 协议，兼容 HakiOS `userland/src/camera_device.c` 与 `camera_isp.c`），支持 header 探测、乒乓帧采集、动态 `HAKIOS_CAMERA_EXPOSURE`（OV13B10 Group Hold AE/增益 + SC820CS 曝光/增益）、后置 `HAKIOS_CAMERA_FOCUS`（GT9772B 软斜坡 VCM 对焦，停流回零防撞限位）与动态 `HAKIOS_CAMERA_SENSOR`（`1` 后置 OV13B10 ↔ `2` 前置 SC820CS 无缝切换）。
  - 诊断 sysctl：`kern.tbcam_probe`（`1`=双摄 I2C ID，`2/3`=前置实景/测试图，`4/5`=后置实景/彩条）、`kern.tbcam_status`、`kern.tbcam_frame`。
- **构建解耦**：[ipados-tb375fc-m3-darwin-build.py](file:///root/tb375fc-adb/ipados-port/bin/ipados-tb375fc-m3-darwin-build.py) 将 `TB375FC_CAMERA`（`--network` 默认启用）与 `TB375FC_AUDIO_ACF` 解耦，在 `root.apfs` 中加载 `libhakios.media.dylib` 与 `mediaserverd` 而不启用扬声器驱动。
- **参考仓**：`work/references/buntos-TB375FC`（`0054`/`0211`/`0243`/`0246`/`0249`/`0253`）与 `work/references/lenovo-mt8792-modules`（`ov13b10_mipi_raw`、`mtk_cam-seninf-hw_phy_3_0.c`、`clk-mt6897.c`）。

## 4. 实机验证记录

- **R6 (`20261203T202239Z`)**：前置 SC820CS 首次实机 RAW10 硬件全帧落盘（`1632×1224`, `changed=2506247/2506752`, `pix=[62..68]`, `err=0x0`；原始帧 `work/evidence/cam-20261204/sc820cs-live.raw10`）。
- **R8 (`20261203T203754Z`)**：系统 `Camera.app` 首次实时预览跑通（`mediaserverd` 驱动 `184` 帧，实时 AE 收敛至 66.6 ms / 16×，截图 `work/evidence/cam-20261204/r8-shots/shot-0000.png`）。
- **R10 (`20261203T210353Z`)**：**后置 OV13B10 + 前置 SC820CS 真实双摄与 `Camera.app` 实时切换一次通过**：
  - 后置 OV13B10 彩条（`mode=5`）：`mux=2104x1560 wcnt=1 err=0x0 changed=4118400/4118400 pix=[0..1023]`，解码 [ov13b10-colorbar.png](file:///root/tb375fc-adb/ipados-port/work/evidence/cam-20261204/ov13b10-colorbar.png) 呈现清晰无错位 8 色 SMPTE 彩条（白/黄/青/绿/品红/红/蓝/黑），证实 CSI1→SENINF3→CAMSV1→RAW10 打包与 BGGR 相位完全正确。
  - 后置 OV13B10 实景（`mode=4`）：`mux=2104x1560 changed=4118394/4118400 pix=[58..468]`（`ov13b10-live.raw10`）。
  - 前置 SC820CS 实景（`mode=2`）：`mux=1632x1224 changed=2506544/2506752 pix=[62..67]`。
  - `Camera.app` 实测：启动自动切换后置 OV13B10 连续出帧（59 帧），点击右上角翻转按钮 `(0.956, 0.408)` 实时热切至前置 SC820CS（`1 -> 2`）继续出帧，锁屏时自动安全停流断电。

- **R11 (`20261203T211232Z`，默认候选 `tb375fc-m4-dualcam-af-default-20261203T211149Z`)**：**后置 VCM 对焦马达 GT9772B + 双摄 + 全套无声子系统验收通过**：
  - `mode=1` 三芯片全通过：`rear(ov13b10@0x36)=0x560d42 vcm(gt9772b@0x0c)=0xf2 front(sc820cs@0x36)=0xd154 restored=1`。
  - `Camera.app` 启动后置 OV13B10 + GT9772B（`pos=320`，接收反差式 AF 指令）连出 94 帧，翻转热切前置 SC820CS 继续出帧（总计 174 帧），锁屏/退出前 VCM 软斜坡归零并恢复 VIBR/VSIM2/GPIO。
  - 同轮无声子系统：MT6685 RTC NTP 写回 0 s 误差、BT 5.4（`tx=50 rx=85`）与 SCP 三传感器 HID 2× 息屏唤醒保持、电池读数与触控唤醒恢复正常。

- **CamFull-EEPROM R1 (`20261204T001729Z`)**：**双摄原厂 EEPROM（`0x50`）读取 + 13 MP / 8 MP 全像素硬件采图一次通过**：
  - 后置 OV13B10 EEPROM：`awb_ok=1 (u=386/675/676/458 g=396/683/684/459)`、`af_ok=1 (inf=328 mac=643)`（GT9772B 启动自动采用原厂校准中点 `pos=485`）、`lsc_ok=1`；前置 SC820CS EEPROM：`awb_ok=1 (u=462/690/688/433 g=463/687/685/441)`、`lsc_ok=1`；导出 sysctl `kern.tbcam_eeprom_{rear,front}`。
  - 前置 SC820CS **8 MP (`3264×2448`)**：`err=0x0, changed=9962377/9987840`；后置 OV13B10 **13 MP (`4208×3120`)**：彩条 `err=0x0, changed=16423680/16423680`（8 色 SMPTE 彩条 `[0..1023]` 位精确）、实景 `changed=16423646/16423680 pix=[56..482]`；动态乒乓 IOMMU 映射位于 `0x04000000` / `0x05400000`（严格低于 VCP `0x08000000`）。
- **VT-VDEC + CamTuning R2/R3 (`20261204T002804Z` / `20261204T003334Z`)**：**原厂 5 色温 CCM + 单机 EEPROM 15×15×4 LSC 调音与真实 `Camera.app` HEIC 拍照验收通过**：
  - [tb375fc-cam-tuning.py](file:///root/tb375fc-adb/ipados-port/bin/tb375fc-cam-tuning.py) 从本机厂商 SQLite ISP 库（`ISP_param.db` `fwccm` 13-bit Q9 5 色温 3×3 CCM）与本机双摄 EEPROM（15×15×4 Q13 LSC 重采样至 17×13×4 + AWB 曲线）生成 [camera-wide.isp](file:///root/tb375fc-adb/ipados-port/work/evidence/cam-tuning/camera-wide.isp) 与 [camera-front.isp](file:///root/tb375fc-adb/ipados-port/work/evidence/cam-tuning/camera-front.isp)（各 3868 B），由构建脚本自动装入 `/redwood/fw/`。
  - `Camera.app` 实机点按快门 `(0.956, 0.496)` 成功拍摄并落盘真实 **1.7 MB HEIC** 照片（`/private/var/mobile/Media/DCIM/.MISC/Incoming/`）。

- **CamFullStill R1–R3 + CamISP-30fps R1 (`20261204T021219Z`–`20261204T024911Z`)**：**原生 `Camera.app` 实时硬件录像闭环 + ISP 管线 3.7× 降耗提速验收通过**：
  - 证实 `iPad7,3` 原生 `Camera.app` 仅挂载 `PrimaryScaler`（`2452×1840 420f`）以 ZSL 环拍 `4032×3024` 分块 `.HEIC`（不启用 `StillImage` 输出）；切换录像后直接调用 MT6897 HW VENC 录制 `2452×1840` `hvc1` `.MOV` 并经 `AVAssetReader` + HW VDEC 全部无错回读（`53/53`, `status=2`, `91.5 fps`）。
  - 优化 [camera_isp.c](file:///root/tb375fc-adb/ipados-port/work/variants/ipad-pro-105-16.5-20F66/userland/src/camera_isp.c) 放大路径为「按源行缓存 Bayer 解码 + 1D LSC 预计算 + 整型定点双线性放大」（每帧 RAW10 解包减少 88×、LSC/CCM/Gamma 减少 5.5×）：`Camera.app` 实时预览与硬件录像期间 `mediaserverd` CPU 占用由 **`591.0%` 降至 `159.5%`（-73%）**，暗光 `vts=6392`（硬件上限 15.0 fps）下录像帧率由 `11.5–12.3 fps` 提至 **`14.9 fps`**（零掉帧）。

  - **CamISP-NEON R1 (`20261204T032357Z`)**：在 [camera_isp.c](file:///root/tb375fc-adb/ipados-port/work/variants/ipad-pro-105-16.5-20F66/userland/src/camera_isp.c) 为 `nv12_pair()` 引入 ARM64 NEON 16 像素并行向量化 + 线程局部缓存 `tls_isp_ctx`，并在 [camera_device.c](file:///root/tb375fc-adb/ipados-port/work/variants/ipad-pro-105-16.5-20F66/userland/src/camera_device.c) 对 `AF_WATCH` 稳态抽样 1/4：`Camera.app` 实时预览期 `mediaserverd` CPU 进一步降至 **`93.0%`**（较优化前 `591%` 降低 **6.4×**），全程 SoC 实时 **`72.1 °C`** / 峰值 `86.9 °C`（`level=0`，**零温控降频**），连续录得 `2452×1840` `14.9 fps` HEVC `.MOV`（`54/54` HW VDEC 回读通过）。

## 5. 双摄标定调音加载修复与后续可选增强

- **修复标定 `.isp` 未加载（`2026-12-07`，`20261207T065718Z`/`072705Z`）**：此前 `camera_device.c:load_tuning()` 按上游红米代号查找 `camera-s5khm2sd.isp`/`camera-ov16a1q.isp`，漏加载本机 `/redwood/fw/camera-wide.isp` 与 `camera-front.isp`。已改为优先加载本机标定文件，实机日志证实后置 OV13B10（`camera-wide.isp`，`16.3 ms / 1.0x / 4126 K`）与前置 SC820CS（`camera-front.isp`，`16.0 ms / 1.0x / 3013 K`）均正式加载原厂 CCM/LSC，并完成 `IMG_0022/0023.HEIC`（`2.42 MB`）及 `IMG_0024.MOV`（`4.80 MB`）落盘（平放桌面时后摄贴桌仍处暗光档 `vts=6392`，后续抬起机身可复测亮光 30 fps 满帧录像）。
- 按需通过 `HAKIOS_CAMERA_SENSOR b=1` / `kern.tbcam_probe=6..9` 启用 13 MP / 8 MP 全像素采图。
