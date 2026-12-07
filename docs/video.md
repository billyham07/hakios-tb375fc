# TB375FC 视频硬解（MT6897 VCP + VDEC）

TB375FC（MT6897 / MT8792）在 iPadOS 16.5（HakiOS M4）下实现了 **MT6897 RISC-V 视频协处理器（VCP / `mm-proc`）+ 硬件视频解码器（VDEC）** 驱动与 `/dev/hakios-vdec` 字符设备接口，已在真机验证 **H.264 / HEVC (H.265) / VP9 / AV1 四大编码格式 1080p 与 4K 2160p HEVC 全帧位精确（bit-exact）硬件解码**。

## 1. 硬件架构与驱动实现

- **内核驱动**：[tb375fc_vcp.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/video/tb375fc_vcp.h)（挂载于 [hakios.tb375fc_wdt.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/watchdog/hakios.tb375fc_wdt.c) `tbvcp_dev_start()` / `tbvcp_stop_for_return()`，内置 160×128 SMPTE H.264 自测码流 [tb375fc_vdec_sample.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/video/tb375fc_vdec_sample.h)）。
- **用户态评测工具**：[vdec-bench.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/tests/vdec-bench.c)。
- **参考仓**：`work/references/buntos-TB375FC`（`origin/main` 补丁 `0013`/`0053`/`0054`/`0104`/`0211`/`0212`/`0213`/`0216`/`0217`/`0218`/`0220`/`0221`/`0222`）。

### 关键硬件机制

1. **按需上下电与首次复位周期**：
   - 开机阶段零触碰硬件；仅在打开 `/dev/hakios-vdec` 或触发 `kern.tbvcp_probe` 时按需上电 `MM_PROC_DORMANT`、`CLK_TOP_MMUP`、`VDE0`/`VDE1`/`IMGPLL` 并解门控全部 4 个 `vdecsoc`/`vdecsys` CG 寄存器（`0x111`）。
   - LK 首次拉起 `mm-proc` 后被 `tb375fc-lpm` 断电，首次直接发起 `MMDVFS_INIT` 会导致 SoC 锁死；驱动在首次启动时自动执行一次干净停机 + `VCP_CONTROL(RESET_SET)` 复位重启周期（`vcp_reset_cycled`）与 `IOSleep(100) + poll`，使开机后首次解码 100% 成功。
   - 会话 `close()` 或有序返回 LOS 时自动安全停泊 VCP（`parked=1 stopped=1 sta=0x7`）并断电释放全部临时 DMA 页。
2. **DVFSRC 安全初始化**：
   - 严格遵循 `buntOS 0220`：仅调用 `SMC DVFSRC_INIT (0)`（切勿调用 `SW_REQ` VCORE=0 的 `DVFSRC_START (1)` 导致 575 mV 欠压），保持 Vcore 0.775 V / DRAM 8528 Mbps 令 VCP 调压投票正常返回。
3. **三层动态共享 IOMMU DMA 分配器**：
   - 共用 `disp_iommu` + `mdp_iommu` 34-bit L1 页表（配合 ATF `0xC2000514` 保护域初始化与 EL2 `hyp-mmu type 2` `0xbb00ffa7` 影子页表同步），路由 `LARB4`（11 端口 → `mdp_iommu`）与 `LARB5`（9 端口 → `disp_iommu`）。
   - **VCP SHM**：`0x140000000`（4 MiB）。
   - **Tier 1a 小块池**：`16 MiB`（`0x142000000` SW / `0x08000000` HW），承载 2×2 MiB 乒乓码流槽与 `≤256 KiB` 小工作缓冲（如 AV1 50+ 个小缓冲）。
   - **Tier 1b 动态大工作缓冲**：`>256 KiB`（如 14 MiB UBE、4K 参考元数据）按需 `kmem_alloc_contig`，映射至 `0x143000000..0x150000000`（208 MiB SW）/ `0x09000000..0x10000000`（112 MiB HW），`close()` 全量释放。
   - **Tier 2 帧缓冲**：最多 16×16 MiB（`0x10000000 + i*0x01000000`，单帧支持 4K 3840×2176 NV12 = 12.5 MiB），`close()` 全量释放。
4. **MM21 解块与裁切**：
   - 16 字节批量解块 `tbvdec_detile_mm21_crop()`，遵守 `vsi->crop_w`/`crop_h`（解决 H.264 1080p 固件回报 `1920×1088` 裁切至 `1920×1080`），配合 256 项查表 CRC32（`frame_type=0x80000000u` 可跳过 CRC 测纯吞吐）。
5. **字符设备接口 `/dev/hakios-vdec`**：
   - ioctl：`TBVDEC_IOC_OPEN`（`codec=1 H.264 / 2 HEVC / 5 VP9 / 12 AV1`）、`TBVDEC_IOC_DECODE`、`TBVDEC_IOC_DRAIN`、`TBVDEC_IOC_FRAME`（返回解块后 NV12 + 尺寸 + CRC32）、`TBVDEC_IOC_CLOSE`。
   - 内核自测：`sysctl -w kern.tbvcp_probe=3`（160×128 SMPTE H.264 单帧硬解 + 位精确校验）。

## 2. 实机验证记录（R13，`20261203T234929Z`）

候选 `work/artifacts/tb375fc-m4-vcp-vdec-r13-20261203T234855Z`（boot `4c52d3bd…`），对比标准软件解码器（`avdec_h264`/`avdec_h265`/`avdec_vp9`/`av1dec`）逐帧验证 Y/UV 双平面 CRC32：

| 测试流 | 分辨率 | 帧数 | 位精确校验（对比软解） | 端到端吞吐（硬解 + MM21→NV12 + copyout） | 单帧耗时 |
|---|---|---:|---|---:|---:|
| H.264 (`codec=1`) | 1920×1080 | 30 | **30/30 EXACT** | **98.4 fps**（R12 峰值 113.0 fps） | 10.16 ms |
| HEVC / H.265 (`codec=2`) | 1920×1080 | 30 | **30/30 EXACT** | **101.6 fps** | 9.84 ms |
| VP9 (`codec=5`) | 1920×1080 | 30 | **30/30 EXACT** | **97.6 fps** | 10.24 ms |
| AV1 (`codec=12`) | 1920×1080 | 30 | **30/30 EXACT** | **69.8 fps** | 14.33 ms |
| **4K HEVC (`codec=2`)** | **3840×2160** | 15 | **15/15 EXACT**（连续 3 次全过） | **65.6 fps**（超 4K@60fps 实时） | 15.24 ms |
| 内核自测 (`probe=3`) | 160×128 | 1 | **exact=1** (`Y=0xb973a6d0`, `UV=0xe27c3fc9`) | — | — |

- **全系统共存**：同轮实测 `hw.activecpu=8`、`kern.tbidle=255`、`tbpanel_state underrun=0`、BT 5.4（`tx=44 rx=57`）、SCP 三传感器（`samples=4625`）、双摄 I2C 探测（`0x560d42/0xf2/0xd154`）、`analyticsd` 0 崩溃，240 s 常驻后 Data 卸载 `error=0` 并正常返回 LOS（`restored=true`）。

## 3. 系统级 VideoToolbox / AVFoundation 硬件解码接入（VT-VDEC R1，`20261204T000847Z`）

- **用户态插件**：[tb375fc_vt_vdec.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/tb375fc_vt_vdec.c) 编入 `libhakios.media.dylib`（随 `mediaserverd` 加载），通过 `VTRegisterVideoDecoderWithInfo` 将 MT6897 硬件解码器（`CMDerivedObject` + `VTVideoDecoderClass v3`）注册为系统级硬件解码器（`VTIsHardwareAccelerated=true`, `VTRating=1000`），覆盖 `'avc1'`（H.264）、`'hvc1'`/`'hev1'`（HEVC）、`'vp09'`（VP9）与 `'av01'`（AV1）。
  - 自动从 `CMVideoFormatDescription` 提取 H.264/HEVC 参数集并完成 AVCC/HVCC → Annex-B 实时转换，使用 VCP 时间戳透传严格按显示序匹配 B 帧 `VTDecoderFrameRef`，直接向 `IOSurface` 支撑的 `CVPixelBuffer`（NV12 `'420v'`/`'420f'`）零二次拷贝落盘；10-bit 与分块 HEIC 保持回退至 `VCPHEVC.videocodec`。
- **测试工具**：[vt-vdec-test.m](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/tests/vt-vdec-test.m)（调用系统默认 `VTDecompressionSession` 与 `AVAssetReader` 经 `mediaserverd` XPC 实测，候选 `tb375fc-m4-vt-vdec-r1-20261204T000744Z`，boot `e440b56c…`）：

| 系统接口 / 编解码器 | 分辨率 | `hw_accel` | `IOSurface` | 位精确校验（对比软解） | 实测吞吐（含 XPC + IOSurface） |
|---|---|---:|---:|---|---:|
| **`VideoToolbox` H.264 (`avc1`)** | 1920×1080 | **1** | 30/30 | **30/30 EXACT** | **86.6 fps**（11.54 ms/f） |
| **`VideoToolbox` HEVC (`hvc1`)** | 1920×1080 | **1** | 30/30 | **30/30 EXACT** | **86.5 fps**（11.56 ms/f） |
| **`VideoToolbox` VP9 (`vp09`)** | 1920×1080 | **1** | 30/30 | **30/30 EXACT** | **83.8 fps**（11.93 ms/f） |
| **`VideoToolbox` AV1 (`av01`)** | 1920×1080 | **1** | 30/30 | **30/30 EXACT** | **54.1 fps**（18.49 ms/f） |
| **`VideoToolbox` 4K HEVC (`hvc1`)** | **3840×2160** | **1** | 15/15 | **15/15 EXACT** | **49.8 fps**（20.08 ms/f） |
| **`AVAssetReader` 1080p H.264 MP4** | 1920×1080 | HW | 30/30 | `status=2` | **63.9 fps**（含用户态 Y-CRC） |
| **`AVAssetReader` 1080p H.264 B 帧 MP4** | 1920×1080 | HW | 30/30 | `status=2` | **85.8 fps**（含用户态 Y-CRC） |
| **`AVAssetReader` 1080p HEVC MP4** | 1920×1080 | HW | 30/30 | `status=2` | **84.7 fps**（含用户态 Y-CRC） |
| **`AVAssetReader` 4K HEVC MP4** | **3840×2160** | HW | 15/15 | `status=2` | **32.8 fps**（含用户态 Y-CRC） |

- 同轮双摄 `kern.tbcam_probe=1` + `4K HEVC AVAssetReader` 共存无冲突，`SpringBoard`/`mediaserverd`/`analyticsd` 0 崩溃，`tbpanel_state underrun=0`，常驻 240 s 后正常返回 LOS（`restored=true`）。

## 4. MT6897 硬件视频编码器（VENC）与系统级 VideoToolbox 硬编接入（VENC R8 + VT-VENC R2，`20261204T020453Z`）

- **内核驱动**：[tb375fc_venc.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/video/tb375fc_venc.h)（随 `tb375fc_vcp.h` 共用 VCP 邮箱、双 IOMMU 34-bit L1 页表与 `vcp_lock`，暴露 `/dev/hakios-venc` 与 `kern.tbvenc_probe=1..3`），参考 `lenovo-mt8792-modules`（`venc_vcp_if.c`/`venc_ipi_msg.h`/`mtk-scpsys-mt6897.c`/`mtk-smi.c`）与 `buntos-TB375FC`（`0013`/`0054`/`0104`/`0218`）。
  - **硬件电源/时钟/SMI**：`CLK_TOP_VENC` 切 `mainpll_d4`（546 MHz）+ HWV CG22 bit 31，SPM 直控上电 `VEN0`（`0xe5c`）+ `VEN1`（`0xe60`）双核，解门控 `vencsys`/`vencsys_c1`（`0x90000011`），反序释放 `ifrbus_ao_reg_bus`（`0x1002c000`）`MMSYS0`/`MMSYS1` 保护位，按 `mtk_smi_larb_mt6897_bwl/misc` 配置 `LARB7`（`disp_iommu`）+ `LARB8`（`mdp_iommu`）全部 32 端口；不修改已开启的 `MMINFRA_SMI` HWV 投票以保证 VCP 跨会话干净停泊（`parked=1 stopped=1`）。
  - **IOVA 与异步协议**：SW 工作池与输出码流槽（`0x14a000000`）及输入 NV12 帧缓冲（`0x14e000000`）均落入 VCP 256 MiB 共享窗（满足 `eVideoMemMAP`），HW 工作池位于 `0x20000000..0x28000000`；异步模式严格等待 `VCU_IPIMSG_ENC_PUT_BUFFER` 与 `vsi->list_free` 回传真实 `bs_size`/`is_key_frm`。
- **用户态系统级插件**：
  - [tb375fc_vt_venc.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/tb375fc_vt_venc.c) 实现 `VTVideoEncoderClass v3`（对照 `H264H9.videoencoder` 提取虚表与 `VTEncoderSessionEmitEncodedFrame` 原型），通过 `VTRegisterVideoEncoderWithInfo` 注册 `'avc1'`（H.264）与 `'hvc1'`（HEVC）硬件编码器（`VTRating=1000`，分块槽置空以保留 `Camera.app` 分块 HEIC 拍照），支持单分片 H.264 与多分片 HEVC Annex-B → AVCC/HVCC 实时封装及 NV12 零拷贝 / BGRA 回退输入。
  - 同时编入 `libhakios.media.dylib`（`mediaserverd` 远程编码）与独立 `/redwood/lib/libhakios.vt.dylib`（经 `inject.conf` 自动注入 `Camera` / `MobileSlideShow` / `MobileSafari` / `WebKit` / `replayd` / `assetsd` / `vt-venc-test`，使进程内 `AVAssetWriter` / `VTCopyVideoEncoderList` 自动命中 MT6897 硬件编解码）。
- **实机验证记录**（VENC R8 `20261204T014617Z` + VT-VENC R2 默认候选 `tb375fc-m4-vt-venc-r2-20261204T020412Z`，`20261204T020453Z`；评测工具 [venc-bench.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/tests/venc-bench.c) / [vt-venc-test.m](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/tests/vt-venc-test.m)）：

| 接口 / 编解码器 | 分辨率 | 帧数 | 硬件加速 / 校验 | 实测吞吐 | 单帧耗时 |
|---|---|---:|---|---:|---:|
| `/dev/hakios-venc` H.264 (`codec=13`) | 1920×1080 | 30 | 标准 Annex-B（1 SPS+1 PPS+1 IDR+29 P） | **165.7 fps**（纯硬件） | 6.03 ms |
| `/dev/hakios-venc` HEVC (`codec=14`) | 1920×1080 | 30 | 标准 Annex-B + **VDEC 硬件环回 PASS** | **183.5 fps**（纯硬件） | 5.45 ms |
| `/dev/hakios-venc` **4K HEVC** (`codec=14`) | **3840×2160** | 30 | 标准 68-slice Annex-B | **99.2–101.4 fps**（纯硬件） | 9.8–10.1 ms |
| **`VideoToolbox` H.264 (`avc1`)** | 1920×1080 | 15 | `hw=1` + **`VT-DEC` 硬件环回 15/15 PASS** | **111.7 fps**（端到端） | 8.95 ms |
| **`VideoToolbox` HEVC (`hvc1`)** | 1920×1080 | 15 | `hw=1` + **`VT-DEC` 硬件环回 15/15 PASS** | **111.7 fps**（端到端） | 8.95 ms |
| **`VideoToolbox` 4K HEVC (`hvc1`)** | **3840×2160** | 10 | `hw=1`，0 错 | **61.1 fps**（超 4K@60fps 实时） | 16.36 ms |
| **`AVAssetWriter` HEVC 1080p MP4** | 1920×1080 | 15 | 无手动 `dlopen` 自动注入 + `AVAssetReader` 15/15 硬件回读 PASS | 19,989 B / 458 ms | — |

## 5. `Camera.app` 实时硬件录像闭环与 4K60+ 硬解优化（CamFullStill R3 + VDEC-4K60 R1 + CamISP-30fps R1，`20261204T024911Z`）

- **`Camera.app` 实时硬件录像 + 硬解闭环**：
  - 将 `TBVDEC_BS_SLOT_SIZE` 由 2 MiB 扩至 **4 MiB**（覆盖高增益暗光 2.5K/4K 首帧 IDR >2 MiB 场景）、`tb375fc_venc.h` 设 `min_qp=18` 收敛首帧体积（`2452×1840` 首帧 IDR 2.15 MB → **1.14–1.17 MB**，硬件单帧仅 **5.8–6.5 ms**）、`tb375fc_vt_vdec.c` 延迟至 `IOC_DECODE` 成功后置位 `sent_params` 并支持竖屏分辨率与 `CTLFLAG_ANYBODY` 用户态诊断。
  - 原生 `Camera.app` 切换录像后自动命中 MT6897 HW VENC，落盘真实 `2452×1840` `hvc1` `.MOV`（`2.92–3.69 MB`），原生 `AVAssetReader` + MT6897 HW VDEC 全部帧无错回读（`32/32` 与 `53/53`, `status=2`）。
- **4K60+ 硬解与步长零二次拷贝优化**（[tb375fc_vcp.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/video/tb375fc_vcp.h)、[tb375fc_vt_vdec.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/tb375fc_vt_vdec.c)）：
  - `tbvdec_detile_mm21_strip()` 改为 4 列并行 64 字节整缓存行写入 + 32 行 L2 驻留条带即时 `copyout` + 任意 `CVPixelBuffer` 行步长直拷（`frame_type=0x80000001u`），消除整帧 12.4 MB 核内二次往返与非 16 对齐分辨率（如 `2452×1840`）的用户态逐行拷贝；VDEC IPI 忙等窗口扩至 500 µs。
  - **实测结果**（`VDEC-4K60 R1` `20261204T024128Z` + `CamISP-30fps R1` `20261204T024911Z`）：
    - 四格式 1080p（H.264/HEVC/VP9/AV1 `30/30 EXACT`）与 4K HEVC（`15/15 EXACT`）全部维持位精确。
    - **4K HEVC `VTDecompressionSession`** 120 帧稳态 **`110.3 fps`**（`9.07 ms/f`，`hw_accel=1`，`iosurf=120/120`；`/dev/hakios-vdec` `vdec-bench` **`118.1 fps`**），60 帧稳态 **`90.2 fps`**。
    - **1080p `VTDecompressionSession`** 60 帧：H.264 **`198.8 fps`**（`5.03 ms/f`）、HEVC **`122.6 fps`**（`8.16 ms/f`）。
    - **`Camera.app` `2452×1840` HEVC `.MOV` 硬解**由 `53.9 fps` 提至 **`83.5–91.5 fps`**（`+55%~70%`）。

## 6. 原生 `MobileSafari` HTML5 视频硬解与 `AVPlayer` B 帧全帧修复（VT-AVPlayer-Safari R2，`20261204T031540Z`）

- **Safari / WebKit 容器解析服务**：iOS 16 WebKit 将网页 MP4/MOV/HLS 容器解析隔离至 `com.apple.mediaparserd`（`/usr/libexec/mediaparserd`）；在 [ipados-tb375fc-m3-darwin-build.py](file:///root/tb375fc-adb/ipados-port/bin/ipados-tb375fc-m3-darwin-build.py) `EXTRA_JOBS` 补齐 `com.apple.mediaparserd` 后，原生 `MobileSafari` 立即摆脱 `MEDIA_ERR_SRC_NOT_SUPPORTED (err=4)`，完整走通 `WebKit.GPU` → `mediaparserd` → `mediaserverd` → MT6897 HW VDEC。
- **`AVPlayer` 跨 `FinishDelayedFrames` DPB 保持**：对照 `lenovo-mt8792-modules`（`vdec_vcp_if.c` `VDEC_DRAIN`），修改 [tb375fc_vt_vdec.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/tb375fc_vt_vdec.c) 与 [tb375fc_vcp.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/video/tb375fc_vcp.h) 在 `FinishDelayedFrames` 时保持硬件会话打开、空会话跳过 `vdec_flush` 关重开，并缓存最新 IDR AU 在 `VDEC_DRAIN` 清空 DPB 后遇非关键帧时静默重灌（`tag=0`）恢复参考帧。
- **实机验证**（`tb375fc-m4-vt-avplayer-r2-20261204T031456Z`，boot `e2ac3648…`）：
  - **原生 `MobileSafari` HTML5 1080p H.264**：`playing rs=4`，MT6897 HW VDEC **`in=30 out=30`**。
  - **原生 `MobileSafari` HTML5 4K (`3840×2160`) HEVC 循环播放**：`playing rs=4`，MT6897 HW VDEC 连续硬解 **`in=1026 out=1026`**（0 崩溃；并发第二路 `AVPlayer` 在 `EBUSY` 时优雅回退软解不打断 Safari 4K 播放）。
  - **`AVPlayer` HTTP B 帧 4K HEVC / 1080p HEVC**：均由 `1` 帧修复至 **`in=15 out=15`** 与 **`in=30 out=30`**（`iosurf=1`, `err=none`）。

## 7. 全双工并发硬件转码（HW VDEC + 双核 HW VENC，HWTranscode R1，`20261204T033039Z`）

- **VCP 并发 MMDVFS 保护**：在 [tb375fc_vcp.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/video/tb375fc_vcp.h) 加入 `vcp_mmd_inited` 标志（`tbvcp_stop()` 时清零），防止 VDEC 与 VENC 同时开启时重复清零共享 MMDVFS 区。
- **实机全双工并发验证**（`tb375fc-m4-hwtranscode-r1-20261204T033008Z`，boot `6a6e21fc…`）：
  - 单次 VCP 会话内同时运行 `AVAssetReader`（MT6897 HW VDEC 解码 `Camera.app` `2452×1840` HEVC `.MOV` `54/54` 帧）与 `AVAssetWriter`（双核 MT6897 HW VENC 重编码 `1920×1080` H.264 `.MP4`，`1.81 MB`，编码均耗 `7.59 ms` / `131.7 fps`），端到端转码耗时 `2.20 s`（**`24.5 fps`** 含 2.5K→1080p 缩放与 MP4 封装，`err=none`），结束后 VCP 干净停泊（`parked=1 stopped=1 sta=0x7`），转码产物经 HW VDEC 回读 `54/54` 全通过（`status=2`），同轮 `vt-venc-test` `SUMMARY: ALL PASS (fails=0)`（HEVC 1080p `139.0 fps`、HEVC 4K `60.2 fps`）。

## 8. `AVAssetExportSession` 与跨深度休眠恢复验证（`20261204T033609Z` / `20261204T034231Z`）

- **8 应用日用共存压测**（`20261204T033609Z`）：`Preferences`/`MobileTimer`/`MobileNotes`/`MobileCal`/`DocumentsApp`/`MobileSlideShow`/`Camera`（前后摄切换）/`MobileSafari` 4K HEVC（`222/222`）+ 3× 锁屏唤醒（`underrun=0`）+ 唤醒后全双工转码（`26.6 fps`）+ `vt-venc-test` 全通过，温控峰值 `74.4 °C`（`level=0`），0 崩溃。
- **跨 `syssleep=1` 深度休眠 + 原生 `AVAssetExportSession` 验证**（`20261204T034231Z`）：4 次真实 XNU 系统睡眠与唤醒后，系统原生 `AVAssetExportSession`（`mediaserverd` 进程内并发调用 MT6897 HW VDEC + 双核 HW VENC）将 `Camera.app` `2452×1840` `.MOV` 导出为 `1920×1440` H.264（`6.40 MB`, `3.82 s`, HW VENC `79.5 fps`）与 HEVC（`5.20 MB`, `3.65 s`, HW VENC `92.9 fps`）均一次通过（`status=3`, `err=none`, `mov-check 54/54`），`vt-venc-test` 4K HEVC `63.1 fps`，`MobileSafari` 4K HEVC `114/114`，VCP 全部干净停泊（`parked=1 stopped=1 sta=0x7`）。
- **并发与 4K 缓冲池加固 + 全栈 144 Hz Metal 总验收**（`20261204T050756Z`，`tb375fc-m4-fullstack-metal-default-20261204T050701Z`）：
  - `tb375fc_vcp.h` / `tb375fc_venc.h` 新增 `vdec_shm_inited`/`venc_shm_inited` 保护（防 VCP 保活期间连续开新会话清零共享区），并移除 `tbvenc_encode_frame_locked()` 在 `PUT_BUFFER` IPI 到达前的过早 `list_free` 轮询竞态（消除偶发 `r=0 len=0`；连续 3 轮 `vt-venc-test` `fails=0`）；
  - `tb375fc_vt_vdec.c` 加入带 `kCVPixelBufferPoolAllocationThresholdKey` 实时步调（4K 8 帧/32 ms）的复用缓冲池，配合 `HakiosMetal` `7256152b` 在 144 Hz Mali-G615 Metal 下实现原生 `MobileSafari` 4K HEVC **稳态连续 210 帧 `0` 掉帧**（`316` 帧，同轮 `AVAssetExportSession`、`hw-transcode-test`、`vt-venc-test`、`Photos` 相册库 `assetsd`/`nebulad` 21 项入库全通过，峰值 `79.3 °C` `level=0`，0 崩溃）。
- **4K 300 ms 步调、Photos 硬件播放重试与全彩视频合成验证**（`20261204T064941Z` / `20261204T071412Z` / `20261204T073318Z`，`82c2c63b…` + `HakiosMetal 2f06e72e…`）：
  - [tb375fc_vt_vdec.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/tb375fc_vt_vdec.c) 将 `>=2K/4K` `alloc_from_capped_pool` 步调延长至 `300 ms`（`150` 次 × `2 ms`），并增加 `open("/dev/hakios-vdec")` `EBUSY` 500 ms 重试，解决 `Photos.app` 点击视频时 190 ms 缩略图会话挤掉主 `AVPlayer` 硬解的问题（实测 `2452×1840` 主播放命中 HW VDEC `in=29 out=29`）。
  - 配合 `HakiosMetal 2f06e72e`（`AdrenoMetal 397283c` + 默认 `M2V_YCBCR_FILTER=device`），干净冷启实拍验证：Safari 4K HEVC 仅分配 **8 个 `64800 KiB` 缓冲**（40 s / `852/852` 帧无 OOM，稳态连续 `375` 帧 `0` 掉帧）且全彩 SMPTE 彩条清晰输出，原生 `Photos.app` `2452×1840` 录像实拍全彩流畅播放。
