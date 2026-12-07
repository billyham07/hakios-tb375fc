# hakios-tb375fc

面向 **Lenovo TB375FC**（联想小新平板 / MediaTek MT8792 / MT6897，Mali-G615 GPU）的 **iPadOS 16.5 / XNU（HakiOS）** 裸机移植项目。

本项目包含完整的 `stage0` 链式引导器、MT6897 / TB375FC 裸机外设驱动层（显示、GPU、音视频、双摄、Wi-Fi、蓝牙、触控、传感器、调频温控、UFS 持久存储、看门狗自救）、用户态兼容/Metal/VideoToolbox 桥接层、构建与自动化实机回归脚本，以及完整的技术文档。

> [!IMPORTANT]
> **开源与版权边界**：本仓库**仅包含开源驱动代码、补丁、构建脚本与文档**，**不分发**任何 Apple 明文固件/IPSW、混合内核二进制、厂商专有固件（如 `mali_csffw.bin`、`aw883xx_acf_*.bin`、Wi-Fi/BT/触控/VCP 固件、设备 NVRAM 校准数据）或任何私钥/凭据。构建时需从合法持有的本机 Android/LineageOS 分区与 Apple IPSW 自行提取所需固件（详见下文「构建前置」与各专题文档）。

另：已封存的 iPadOS 27 / UniXNU 试验线源码位于 [billyham07/UniXNU-tb375fc](https://github.com/billyham07/UniXNU-tb375fc)。

---

## 实机已跑通能力（iPadOS 16.5 / iPad7,3）

最新进展与详细指标以 [docs/status.md](docs/status.md) 为准：

| 子系统 | 实机状态 | 专题文档 |
| --- | --- | --- |
| **引导 / 内存 / 存储** | `stage0` 链式引导、TOPRGU 看门狗自动回退 LOS、8 核 AMP、7.40 GiB 内存扩容、UFS HS-G4 只读系统卷 + 40 GiB 持久 HFSX `/private/var` | [hardware.md](docs/hardware.md) |
| **系统与原生应用** | 真实 `launchd`/`backboardd`/`SpringBoard`（iPad7,3 16:10 布局），16+ 原生应用（AppStore/Podcasts/Weather/Maps 3D/Files/Notes/Photos Edit/Safari/Sileo 等）、Split View 分屏、全宽对称键盘、`pasted` 剪贴板、`sapd-ios` FairPlay SAP 签名 | [daily-use.md](docs/daily-use.md) |
| **显示与 Mali-G615 GPU** | 双 OVL 零拷贝、144 Hz DSI 中断节拍、`SwapWait` + 3 缓冲、`MaliMetal → PanVK → Mali-G615 CSF`（动态 `CS_TILER_OOM` 堆扩展）、Metal 3.0 / ANGLE GLES 3.0 / WebGL 1&2（60 fps）、`CoreImage`/`SceneKit`/`SpriteKit`/`RenderBox`、双背光（SGM37604A）与真息屏唤醒 | [gpu.md](docs/gpu.md)、[display.md](docs/display.md) |
| **性能与低功耗** | LOS 对齐 3 簇 CPU 调频（`2200/3000/3100 MHz`）+ 触控联动升频 + GPU `1400 MHz` + 面板门控 DRAM（亮屏 `8528 Mbps` / 锁屏 `3094 Mbps`）；主屏手势 `119.6–124.5 fps`（`<8 ms` `85–88%`）、Settings `118.7 fps`；锁屏功耗 `0.52–0.84 W`、真 XNU 深睡（`syssleep=1`）+ USB 远程唤醒、电池/充电管理与温控 | [performance.md](docs/performance.md) |
| **触控 / 按键 / 传感器** | NT36532 10 指 SPI 物理触控（中位延迟 `13.82 ms`）、物理音量/电源键、MT6897 SCP SensorHub 三传感器 HID 与自动旋转 | [touch.md](docs/touch.md) |
| **Wi-Fi / 蓝牙 / 调试** | MT6897 CONNSYS gen4m Wi-Fi（系统 `wifid` 选网/自动加入/NTP/MT6685 RTC 写回）、BT 5.4 BEIF（Wi-Fi 共存与锁屏保持）、Wi-Fi SSH、MTU3 USB 实时日志与远程返回 | [wifi.md](docs/wifi.md)、[bluetooth.md](docs/bluetooth.md)、[debug-channels.md](docs/debug-channels.md) |
| **音频** | 四喇叭立体声（AFE DL0 → ETDM OUT4 → 4×AW88394，左右分轨精确、双阈值环形缓冲与阶梯淡入淡出消除冷播放爆音）+ MT6368 模拟麦克风全通（80 ms HPF 去直流，`AudioQueueNewInput` 0 short reads） | [audio.md](docs/audio.md) |
| **相机** | 后置 OV13B10 + GT9772B VCM 对焦、前置 SC820CS、EEPROM/CCM/LSC 校准、CAMSV1 + NEON 高速 ISP，支持实时预览/热切/AF/HEIC/HEVC 录像入库 `Photos` | [camera.md](docs/camera.md) |
| **视频硬编解码** | VCP + VDEC + 双核 VENC + 系统级 `VideoToolbox` 桥接（Safari/`Photos`/`Weather`）；硬解 1080p H.264 `198.8 fps` / 4K HEVC `110.3 fps`，硬编 4K HEVC `60–63 fps` | [video.md](docs/video.md) |

---

## 目录结构

```text
README.md       项目说明与致谢
AGENTS.md       无人值守真机迭代工作约定
stage0/         TB375FC 链式引导器、UFS 只读装载、TOPRGU 看门狗与 XNU 交接
devices/
  tb375fc/
    drivers/    MT6897 / TB375FC 裸机内核驱动（audio/bt/camera/cpufreq/display/gpu/
                input/iokit/memory/power/rtc/sensor/storage/thermal/touch/usb/video/
                watchdog/wifi）
    patches/    XNU 与用户态兼容补丁
    userland/   Metal/PanVK 前端补丁、VideoToolbox 编解码桥接、Audio 兼容、sapd 等
    configs/    内核 defconfig
    tests/      实机回归脚本、launchd jobs 与测试工具
    unixnu/     封存的 M5 iPadOS 27 / UniXNU 补丁与配置
bin/            构建器、镜像打包、UFS 写入、devloop 自动化上板与 USB/SSH 调试工具
docs/           现状、路线、硬件事实、参考仓索引、实验边界与各子系统专题文档
docs/archive/   历史过程归档
```

---

## 文档导航

- 当前进度与默认候选：[docs/status.md](docs/status.md)
- 项目路线图：[docs/roadmap.md](docs/roadmap.md)
- 硬件寄存器与地址事实：[docs/hardware.md](docs/hardware.md)
- 参考仓索引与按能力对照：[docs/references.md](docs/references.md)
- 设备实验边界与自动恢复链：[docs/experiment-policy.md](docs/experiment-policy.md)
- 调试通道（USB 实时日志 / SSH / Profile）：[docs/debug-channels.md](docs/debug-channels.md)

---

## 构建前置（本机提取、不随仓库分发）

`work/` 目录被 `.gitignore` 忽略，本地构建需自行准备以下非公开材料：

1. **上游源码基线**：`hakios-xnu-kernel`、PanVK / Mesa、`metal2vulkan` 与 iOS 16.5 SDK（详见 [docs/gpu.md](docs/gpu.md) 与 [bin/tb375fc-malimetal-build.sh](bin/tb375fc-malimetal-build.sh)）。
2. **Apple iPadOS 16.5（20F66 / iPad7,3）IPSW**：由 [bin/ipados-tb375fc-ipad-profile.py](bin/ipados-tb375fc-ipad-profile.py) 解包生成本地系统卷。
3. **本机 Android / LineageOS 专有固件**：
   - GPU CSF 固件：从设备 `/vendor/firmware/mali_csffw.bin` 转为 `devices/tb375fc/drivers/gpu/tb375fc_csffw.inc`；
   - Wi-Fi NVRAM：从设备 `/mnt/vendor/nvdata/APCFG/APRDEB/WIFI` 转为 `devices/tb375fc/drivers/wifi/tb375fc_wifi_nvram.h`；
   - 扬声器 ACF：提取 `/vendor/firmware/aw883xx_acf_yc.bin`，构建时通过 `TB375FC_AUDIO_ACF` 传入，由 [bin/tb375fc-audio-acf.py](bin/tb375fc-audio-acf.py) 生成私有头文件；
   - 触控、Wi-Fi/BT CONNSYS、VCP 与相机相关固件从本机 `/vendor/firmware/` 提取至 `work/`。

---

## 致谢 / Acknowledgments

本项目的硬件 bring-up、XNU 移植、GPU/Metal 栈与应用兼容大量学习并移植了开源社区的卓越成果，在此向以下仓库与作者致以诚挚感谢（详细提交哈希与模块对照见 [docs/references.md](docs/references.md)）：

### XNU / HakiOS / iOS 裸机移植上游
- **[oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel)**（`main` / `mtk` / `common`）及 `oosexgang/hakios-mt6768`：XNU 移植基线、MTK loader 显示交接、gen4m Wi-Fi/WPA2/CONNSYS、音频 HAL 插件（`HakiosAudio.driver`）、`syssleep=1` 休眠、IMU HID 与用户态工具链
- **[SuperProgramer64/iPocOS](https://github.com/SuperProgramer64/iPocOS)** & **[zeroninefourfour/iPocOS](https://github.com/zeroninefourfour/iPocOS)**：同 SoC MT6897 裸机 iOS 16/18 移植参考（`SwapWait` 显示同步、SCP SensorHub、MT6897 音频/麦克风与 VSync 修复）
- **[TheFormidable/hakios-xnu-duchamp](https://github.com/TheFormidable/hakios-xnu-duchamp)** & **[TheFormidable/hakios-device-duchamp](https://github.com/TheFormidable/hakios-device-duchamp)**：同 SoC MT6897 GPUEB/CSF 上电、MFG/SPM 寄存器图与移植文档
- **[lizi600jin/hakios-xaga](https://github.com/lizi600jin/hakios-xaga)**：MT6895 + MT6368 音频/PMIF/SPMI/GPUEB IPI 参考
- **[squeeeezy/HelioDarwin](https://github.com/squeeeezy/HelioDarwin)**、[dipa-studio/ios-sweet](https://github.com/dipa-studio/ios-sweet)、[Scion-Project/hackios-xnu-kernel](https://github.com/Scion-Project/hackios-xnu-kernel)、[Xia-s-Projekt/hakios-x6739](https://github.com/Xia-s-Projekt/hakios-x6739)、[aditya-dumps/hakios-beryl](https://github.com/aditya-dumps/hakios-beryl)：MTK 显示/按键/UFS/SMP/QuartzCore 变体与排查经验
- **[otti83/hackiOS-TB375FC-pub](https://github.com/otti83/hackiOS-TB375FC-pub)**：同机 TB375FC 移植笔记与技术对照
- **[UniXNU/UniXNU](https://github.com/UniXNU/UniXNU)**、**[UniXNU/ShengNovatekTouch](https://github.com/UniXNU/ShengNovatekTouch)**、**[UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng)**、**[UniXNU/VerifiedRoot](https://github.com/UniXNU/VerifiedRoot)**、**[UniXNU/ShengUfs](https://github.com/UniXNU/ShengUfs)**，以及各设备移植仓（[liimagination/UniXNU-tb375fc](https://github.com/liimagination/UniXNU-tb375fc)、[xiuyityer/UniXNU-tb371fc](https://github.com/xiuyityer/UniXNU-tb371fc)、[Denis0x00/UniXNU-j716f](https://github.com/Denis0x00/UniXNU-j716f)、[LittleStar-OuO/UniXNU-tb365fc](https://github.com/LittleStar-OuO/UniXNU-tb365fc)、[Allenwdk/UniXNU-uke](https://github.com/Allenwdk/UniXNU-uke)、[none24smu/UniXNU-zeta](https://github.com/none24smu/UniXNU-zeta)、[mouseos/UniXNU-a04br3](https://github.com/mouseos/UniXNU-a04br3)、[xVanTuring/UniXNU-tb128fu](https://github.com/xVanTuring/UniXNU-tb128fu)、[matejkoo217/UniXNU-fuxi](https://github.com/matejkoo217/UniXNU-fuxi)、[obaosp/UniXNU-cupid](https://github.com/obaosp/UniXNU-cupid)、[ghidgdsr/uefi-malachite](https://github.com/ghidgdsr/uefi-malachite)）：NT36532 触控协议、GPU DCVS、持久化 Data 分区与模块化 XNU 组件参考

### 同机（TB375FC）与同 SoC（MT6897）Linux / 厂商驱动参考
- **[blackmallangcow/buntos-TB375FC](https://github.com/blackmallangcow/buntos-TB375FC)**：同机 Linux 补丁集（蓝牙 BEIF、MT6368 麦克风、AW88394 保护、面板 `DISPOFF/SLPIN`、MCUPM 深度空闲与显示 idle 修复）
- **[u0n0u/tb375fc-linux](https://github.com/u0n0u/tb375fc-linux)**：同机主线 Linux 7.2（`mt6897-lenovo-tb375fc.dts`、scpsys/GPUEB、mfgcfg 时钟、MT6685/MT6375 充电）
- **[lenovo-mt8792-devs/android_kernel_lenovo_mt8792-modules](https://github.com/lenovo-mt8792-devs/android_kernel_lenovo_mt8792-modules)**：本机 LineageOS 24 厂商模块（AW883xx、MT66xx 蓝牙、SCP/SensorHub、mtkcam）
- **[LosSantosPro/android_kernel_device_modules_6.1](https://github.com/LosSantosPro/android_kernel_device_modules_6.1)**、**[LosSantosPro/android_device_lenovo_TB375FC](https://github.com/LosSantosPro/android_device_lenovo_TB375FC)**：MT6897 厂商内核模块（DISP/OVL/DSI、UFS、PMIC、RTC、GPUEB/gpufreq、AFE/ETDM、VDEC/VENC/VCP、DVFSRC）与设备树
- **[kquieter-debug/android_kernel_modules_tb375fc](https://github.com/kquieter-debug/android_kernel_modules_tb375fc)** & **[kquieter-debug/android_kernel_modules_tb375fc_6.18](https://github.com/kquieter-debug/android_kernel_modules_tb375fc_6.18)**：SGM37604A 双背光驱动与同机 6.18 驱动对照
- **[SeoulStation/TB375FC-Linux-inquiry](https://github.com/SeoulStation/TB375FC-Linux-inquiry)** & **[Villode/tb375fc-linux-utils](https://github.com/Villode/tb375fc-linux-utils)**：同机显示唤醒与功耗探针参考

### GPU / Metal / PanVK 图形栈
- **[Ken-u/Mali](https://github.com/Ken-u/Mali)**、**[Ken-u/MaliMetal](https://github.com/Ken-u/MaliMetal)**、**[Ken-u/UniXNU-evb10](https://github.com/Ken-u/UniXNU-evb10)**、**[Ken-u/UniXNU-rk3588-common](https://github.com/Ken-u/UniXNU-rk3588-common)**：XNU/IOKit Mali CSF 驱动核心架构、NativeMaliMetal 插件、文件页导入与零拷贝显示参考
- **[Mesa / PanVK](https://gitlab.freedesktop.org/mesa/mesa)**（`panfrost`/`panvk`）与 **[Linux Panthor](https://github.com/torvalds/linux)**：Mali-G615 CSF Vulkan 驱动、tiler OOM FBD 保护、调度与中断语义参考
- **[UniXNU/AdrenoMetal](https://github.com/UniXNU/AdrenoMetal)**、**[Dracen-W/MaliMetal](https://github.com/Dracen-W/MaliMetal)**、**[steelbrain/metal2vulkan](https://github.com/steelbrain/metal2vulkan)**、[zenithblue-oss/panvk-kbase-android](https://github.com/zenithblue-oss/panvk-kbase-android)、[Nik300/viva-gpu](https://github.com/Nik300/viva-gpu)：Metal 前端、`IOSurfaceLock` 防护、`parentRelative*`、MSAA 与运行时修复参考

### 工具与用户态生态
- **[majd/ipatool](https://github.com/majd/ipatool)** & **[unicorn-engine/unicorn](https://github.com/unicorn-engine/unicorn)**：`sapd-ios` 机载 FairPlay SAP 签名服务依赖
- **[apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu)** & **Procursus / Sileo**：XNU 开源基础与用户态工具链
