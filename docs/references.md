# 参考仓与按能力取用索引

**规则：做任何新能力、修任何失败前，先打开这里对应的源码；开新阶段先 `git fetch` 相关仓看 `HEAD..origin`，结论在本文件记一行。**（`PROJECT-RULES.md` §1）

压缩前全文（各次 fetch 记录、GPU 文件同步/中断/呈现逐次对照、M5 根认证专项）：[archive/2026-11-21-references-full.md](archive/2026-11-21-references-full.md)。

构建基线是 `work/sources.lock.json`。参考仓只放远端 `work/references/<名字>/`，固定提交记在 `work/references/lock.json`；fetch 不移动工作检出，不覆盖 `work/sources/`。新 MTK 分支与旧 mtk 无共同历史，不在旧检出上 `git pull`。

## 参考仓

**同机 / 同 SoC（优先看）**

| 本地名 | 仓库 | 固定提交 | 取什么 |
| --- | --- | --- | --- |
| `buntos-TB375FC` | `blackmallangcow/buntos-TB375FC` | `11e37ff` | **同机 Linux**：蓝牙 BEIF、麦克风、s2idle、显示 idle 修复；补丁在 `kernel/tb375fc/patches/`，实测清单 `docs/tb375fc/bringup-checklist.md` |
| `tb375fc-linux` | `u0n0u/tb375fc-linux` | `a887fcc`（稀疏） | 同机主线 Linux 7.2：MT6897 scpsys 电源域 + GPUEB、mfgcfg 时钟、mt6685/mt6375 充电、`mt6897-lenovo-tb375fc.dts` |
| `mtk-kernel-modules-6.1` | `LosSantosPro/android_kernel_device_modules_6.1` `lineage-23.2` | `1bcac49` | 本 SoC 厂商 Linux 驱动：kpd、wdt、disp、ufs、spi、pmic、rtc、gpueb/gpufreq、sound、cmdq |
| `lenovo-mt8792-modules` | `lenovo-mt8792-devs/android_kernel_lenovo_mt8792-modules` `lineage-24.0` | `60283c0` | 本机 LOS 24 厂商模块：aw883xx、bt/mt66xx、scp、sensor、mtkcam、键盘盖 |
| `tb375fc-backlight` | `kquieter-debug/android_kernel_modules_tb375fc` | `a98f4c8` | 本机定制模块：`sgm37604a*.c` 背光、cmdq mailbox 交叉核对（远端只放两份快照） |
| `hakios-xnu-duchamp` / `hakios-device-duchamp` | `TheFormidable/…` | `6b05fb4` / `9014076` | 同 SoC HakiOS 16.5：GPUEB/CSF 上电、MFG/SPM 寄存器图、`docs/porting-mt6897.md`（GPU 进度落后本机） |
| `ipocos` | `zeroninefourfour/iPocOS` | `42013df` | 同 SoC MT6897 裸机 iOS 16/18：`hakios.mtk_scp.c`（本机自动旋转已移植）、`hakios.mtk_bt.c`/`mtk_conn.c`、`hakios.mtk_audio.c`/`mtk_mic_ring.h`、`57f1908` VSync 修复 |
| LOS 设备树 / vendor | `LosSantosPro/android_device_lenovo_TB375FC` / `android_vendor_lenovo_TB375FC` | `5a808ef` / `f057b45` | Camera HAL、模块清单、传感器配置 |

**XNU 移植上游**

| 本地名 | 仓库 / 分支 | 固定提交 | 取什么 |
| --- | --- | --- | --- |
| `hakios-xnu-mtk-new` | `oosexgang/hakios-xnu-kernel` `mtk` | `3f31f34`（origin `a962798`） | MTK loader 显示交接、keypad、PSCI SMP、Wi-Fi、MT6631 蓝牙、电池、G52 Metal，最接近本机 |
| `hakios-xnu-main` | 同仓 `main` | `63fc2b4` | XNU 移植主线（构建基线停在 `87bf485`） |
| `hakios-mt6768` | `oosexgang/hakios-mt6768` | `4711c19`（origin `ad65e1f`） | gen4m Wi-Fi/WPA2/connsys、BTIF/STP 蓝牙、EOImode/Timer/PSCI |
| `hakios-xaga` | `lizi600jin/hakios-xaga` | `687f9d6` | MT6895 + MT6368：音频上电/耳机时序笔记、裸机 SPMI PMIF、GPUEB IPI 协议 |
| `heliodarwin` | `squeeeezy/HelioDarwin` `x676c` | `e04035e` | MT6789 显示、按键、UFS、Mali，带 wiki |
| `ios-sweet` | `dipa-studio/ios-sweet` | `45263be` | 软件 framebuffer、UFS root、HID、SMP、用户态启动 |
| `unixnu` 及设备仓 | `UniXNU/UniXNU`、`UniXNU-sheng/-uke/-tb371fc/-j716f/-tb365fc/…` | 见 `lock.json` | 模块化 GIC/显示/UFS/HID 组件、IOMedia 发布、GPU dcvs（sheng `GpuPowerProbe.cpp`）、USB CDC（j716f）、持久 Data（tb371fc） |
| `ShengNovatekTouch` | `UniXNU/ShengNovatekTouch` | 见 `lock.json` | NT36532(E) 识别、固件下载、帧读取（本机已用其识别流程） |
| `hakios-x6739` / `hakios-beryl` | MT6893 / MT6855 HakiOS | `9eeec2d` / `2fccec0` | 亮度、触控排错文档（优先级低） |

**GPU 栈**

| 本地名 | 仓库 | 固定提交 | 取什么 |
| --- | --- | --- | --- |
| `ken-mali` | `Ken-u/Mali` | `7167b67` | XNU/IOKit CSF 驱动（本机 `tb375fc_mali.cpp` 的来源）、`docs/notes.zh-CN.md` 坑 |
| `ken-malimetal` | `Ken-u/MaliMetal` | `ed4d549` | NativeMaliMetal 插件、metal2vulkan、PanVK 补丁、`darwin-drm` 垫片；`build-bridge.sh` 的 Fat LTO |
| `UniXNU-evb10` / `-rk3588-common` | `Ken-u/…` | `8ae5c74` / `10df4ce` | 显示零拷贝和 fence（`NativeLegacyDisplay.cpp`）；`evb10_range_is_file_backed()` 是 Mali 文件页导入的必需依赖（本机移植在 `tb375fc_host_memory.c`） |
| `linux-panthor` | `torvalds/linux` | `067c5c2`（稀疏） | `panthor_fw/sched/devfreq.c`（中断、SYNC_UPDATE 合并、调频记账）、`mtk-mfg-pmdomain.c`（GPUEB） |
| `mesa-panfrost` | `mesa/mesa` | `f2ccbe6`（origin `788dde6`） | PanVK CSF、G615 型号、genxml |
| `AdrenoMetal` | `UniXNU/AdrenoMetal` | `088e4bf`（origin `cc0a4e8`） | 通用 Metal 前端；`fix/main-runtime-development-d923` 分支的 `0045` 是新运行时累积补丁 |
| `metal2vulkan` | `steelbrain/metal2vulkan` `development` | `7ef17497`（origin `244fa022`） | 新栈运行时（实测不如旧栈，见 [gpu](gpu.md)） |
| `scion-hackios-xnu` | `Scion-Project/hackios-xnu-kernel` | `13c4fce` | HakiosMetal 接 16.5 的 QuartzCore 变体选择 |
| `panvk-kbase-android`、`dracen-*`、`viva-gpu` | — | 见 `lock.json` | G615 kbase profile、G52 JM 后端、AIR→NIR mock；仅对照 |

M5（iPadOS 27）根认证专项加入的 `VerifiedRoot`、`ShengUfs`、`UniXNU-zeta(-framework)`、`UniXNU-a04br3`、`UniXNU-tb128fu`、`UniXNU-fuxi`、`UniXNU-merlinx`、`UniXNU-cupid`、`uefi-malachite` 随 M5 封存，用法见归档全文。

## 按能力取用：当前目标

- **低功耗 / 温控**：深度空闲看 buntOS `0193–0195`（origin/main 编号；`0191` 是 GPU 上电后重提 OPP，不是 idle）：`0194` 在 EL3 首次 CPU_SUSPEND 置 MCUPM 邮箱 AP_READY（`0x0c0bf600` + mbox3）后写时间基准，否则 EL3 拒绝全部 CPU_SUSPEND；`0195` 本地定时器在 idle 态停走，需 MT6765 型 systimer 唤醒；DT 只有 cpu-off `0x00010000` / cluster-off `0x01010001` 两个掉电态（`mt6897.dtsi` idle-states）。另有 s2idle 记录（其 s2idle 仍非深睡，维持显示域和 BT MCU，主要作故障对照）；buntOS `0197`：CPU idle 唤醒延迟会让双 OVL 过早 flip、下半屏粉帧，开 idle 后出花屏先借其“等两路确认工作寄存器已载入再退役旧表面”的判据。DRAM：厂商 `drivers/memory/mediatek/` DVFSRC/DRAMC（3 档挂死查 HRT 投票与低频切换）。温控现实现仿 Linux `step_wise`；GPU 调频参考 `panthor_devfreq.c` 与 UniXNU-sheng `GpuPowerProbe.cpp`（含 `abfc15a`）。
- **自动旋转**：FDT 无直连加速度计，传感器在 SCP 后面；LOS 识别 `icm4n607_acc/gyro`、`game_rotvec`，加载 `scp.ko`/`sensorhub.ko`。看 Lenovo 模块 `drivers/misc/mediatek/{scp/rv,sensor/2.0}` 的 SCP/IPI 与 `hf_manager`，首验三轴读数和横竖屏阈值。暂无同机非 Android 实现。
- **音频**：麦克风用 buntOS `0162/0163`（MT6368 模拟采集 + MT6897 AFE / machine driver，含链路相位校准），同机验证 AIN0/2/3、试听选 AIN0、UCM 48 kHz 2 声道；先 AIN0 → AFE capture DMA → PCM，再接 CoreAudio 输入。功放保护对照 `0164–0167`（喇叭 ID、低电量限幅、阻抗未知限音量）。耳机/数字麦不在 `0162` 范围，耳机时序看 `hakios-xaga` `MT6368-HP-SEQUENCE.md`。已通的扬声器链：Lenovo `aw883xx_{bin_parse,device,pid_2049_init}.c`（ACF、DSP 字节序、OSC RAM 时钟）、厂商 `mtk-afe-fe-dai.c` DL0、`mt6897-afe-*`/`mt6897-dai-i2s.c`；上层沿用 `hakios.audio.c/.h` 与根卷 `HakiosAudio.driver`，`mediaserverd` 需在 jobs 中加载（[audio](audio.md)）。
- **蓝牙**：LOS 确认 `bt_drv_6897.ko`、A-die MT6637 / soc7_0。buntOS `0085/0086` 是 BEIF（共享内存双 ring + 门铃 + IRQ）上的 H4，`0088/0190` 记录 Wi-Fi 在线时的 BGF/MCU 生命周期与休眠后拿不回 ownership 的取舍；板级对照 Lenovo `bt/mt66xx/btif/btmtk_beif{,_plat}.c`、`platform_6897.h`。iOS 接口用 HakiOS `c36d664` 的 `redwood_mtkbt_skel.c`/`redwood_btsk.c`/`RedwoodBluetooth.cpp`，不照搬 MT6631 的 STP 字节流；iPad bluetoothd hook 先核 UUID。步骤：复用 CONNSYS 上电 → HCI Reset/版本等六项 → bluetoothd → BLE 扫描与 Wi-Fi 共存 → 配对/音频。LOS 取证 `work/evidence/bluetooth-reference-20261118/`。
- **相机（长期）**：LOS vendor 清单查 Camera HAL，连到 Lenovo `drivers/media/platform/mtkcam` 的 SENINF/ISP；先核实前后 sensor ID 再做 RAW 首帧。buntOS 未做相机。

## 按能力取用：已完成能力（修 bug 时回看）

- **调试/恢复**：看门狗 `mtk_wdt` + HakiOS mtkloader → stage0 `wdt.c`；用户态自动化看 HakiOS `battery_test.c`、`inject_app.c`、`rc.jobs.*`、`rwtouch`；USB 设备端看厂商 `drivers/usb/mtu3/`（HelioDarwin `0072–0077` 是 DWC3，只借分层）。见 [debug-channels](debug-channels.md)。
- **根 / 用户态**：HakiOS `libmini/start.S`（PID1 对齐 SP）、`sysimage/unpack.sh`、`select-system.py`、`xnuloader/mkidentity.*`、`userland/build.sh`；ios-sweet `0028` 只取结构；unixnu `ShengUfs`/`Root*.h`。
- **内存**：HakiOS `xnuloader/loader.c:choose_window()` 与 UniXNU `devicetree.py` 都只交接单段；本机扩容放在 XNU physmap/pmap/VM（[hardware](hardware.md)）。
- **按键**：HakiOS `redwood_mtkkeys.c`、HelioDarwin `0175`、ios-sweet `0058/0060`、厂商 `mtk-kpd.c`。
- **显示 / 背光**：HakiOS `mtkloader.c display_find()`；厂商 `mediatek_v2/mtk_disp_ovl.c`（MT6897 无 shadow 提交）、`mtk_dsi.c`（视频模式 FRAME_DONE bit4，W0C 清除；本机 DSI SPI 368/412 → INTID 400/444）；GCE 事件 `disp_dsi0/1_eof` = 451/579（取指未通，已冻结）。背光 SGM37604A：0x10 使能、0x11[6:5] 模式、0x19/0x1a 12 位亮度，LK 的 0x75 是 I2C×PWM。
- **SMP / Wi-Fi**：HakiOS `psci_smp.c`、ios-sweet `0065/0078`；Wi-Fi `hakios-mt6768` `redwood_mtkwifi.c`/`redwood_wpa.c`/`redwood_connsys.c`（[wifi](wifi.md)）。
- **RTC**：厂商 `rtc-mt6685.c::__mtk_rtc_read_time()`/`mtk_rtc_write_trigger()` 与 `hakios-xaga` `pmif-shared.c`；本机 SID 9 / base `0x580`，写回待做时照厂商写时间流程。
- **GPU**：链路与坑见 [gpu](gpu.md)。中断/合并用 Panthor `panthor_job_irq_handler()`、`sched_process_csg_irq_locked()`、`sched_queue_work(sync_upd)`；文件页刷新对照 XNU `VNOP_WRITE`、`ubc_map/ubc_unmap`、`kIOMemoryPersistent`；GPUEB 选档依据厂商 `gpufreq/v2/gpufreq_mt6897.c`（OPP24 = 1013 MHz）。

## 本机差异（抄的时候要换掉的）

- GIC、UFS 控制器、misc 坐标、boot v4 布局、显示保留区等以 [hardware](hardware.md) 为准，不沿用 G85/MT6768/MT6789 的值。
- GPU 是 Mali-G615 CSF，不能套用 G52 Job Manager 驱动；触控是 Novatek SPI，不是 TD4160；蓝牙是 BEIF，不是 STP/BTIF。
- 参考仓 README 写「works」不代表本机能跑，以实机日志为准——但这不是不抄的理由，抄了上板试就知道。

## 2026-12-07 fetch 与新仓

- **本地参考仓 fetch（不移动检出）**：`buntos-TB375FC` `origin/main` 更新到 `d538323`（新增合并 `feat/tb375fc-usb3`：`0258`–`0264` USB3 SuperSpeed 选路 + USB-C DP Alt Mode 外接显示器 + USB-C DRP + 单管线 commit 写入；另有 `2ebebfb` 记录 144 Hz 下手写笔停报为面板硬件限制）；`mesa-panfrost` `origin/HEAD` 更新到 `5c23a0a`（含 `141f953` `panvk/csf: preserve FBDs across tiler OOM`、`c1584b1` tiler OOM FBD 计数修复、`6b7d6f7` descriptor buffer YCbCr stride、`3305d8e` utrace 偏移溢出；核对本机 `work/metal-ios/src/` 当前未合入 `141f953`，`panvk_host_copy.c` 上游无新提交）；`dracen-malimetal` 更新到 `de64f6e`（新增 `de64f6e`/`9145168` `replaceRegion`/`getBytes` `purgeHold` + `IOSurfaceLock` 防内存压力竞态崩溃、`23212f6` iOS 16 沙盒进程经 XPC 调 `com.apple.MTLCompilerService` 避开进程内 LLVM `SIGKILL`、`6730e21`/`42b2e68` `AGXCompilerCore` `targetData` 12B 头 + G10 `0x1000a`）；`AdrenoMetal` 含 PR #77（`35f60e8` iOS 线性纹理对齐钳制 64 B）、PR #78（`e14b5d0`/`8ae847d`/`364b42f` failed-CB scheduled 回调、view `parentRelative`、紧凑 descriptor pool/slab、Dawn Metal 扩展）及 PR #84（compositor worker interactive 调度）；`metal2vulkan` `origin/development` 到 `ea3ae5c09`（`RGB10A8_2P_XR10` 双平面视图与 simdgroup shuffle 树）；`unixnu` 到 `f383c9f` / `UniXNU-sheng` 到 `1dea4c6`（VM pageout/idle compressor 调优、UI-critical thread-group、`IOGLBundleName=AppleMetalOpenGLRenderer`）；`tb375fc-modules-6.18` 到 `4fb417a4`（AW883xx 回调与固件/MT6681 阻抗/SCP mailbox 编译整理）；`hakios-xnu-mtk-new`/`ipocos`/`scion-hackios-xnu`/`hakios-xaga`/`duchamp`/`ken-*` 无新提交（已核对 `hakios-xnu-mtk-new` `origin/common` 的 `ea3a10b7` PAT 拒签与 `5dcb7027` UFS `buf_unmap` 本机均已覆盖，剩 `529d602e` completion waiter user-interactive、`02f5fc1e` IOSurface 写时快照保护、`229d8934` SpringBoard 退卡裁剪修复未合入）。
- **新发现外部仓（未纳入固定检出）**：`otti83/hackiOS-TB375FC-pub`（`c9bd6841`，2026-12-06 封仓，**同机 TB375FC iPadOS 17.7.11** 完整源码/笔记/日志，含 `0100-ycbcr-skip-unchanged-conversion.patch`、`docs/knowledge/tb375fc-wdt-expiry-hangs.md` TOPRGU `0x2200007D` 与 `widgets-bindfs-cause.md`；已核对本机 `work/metal-ios/src` 已含其 rebased `0007`/`0012`）；`mulinwu1/tb375fc-17`（同机 UniXNU 17.7.11 设备树镜像）；`kiwiiiii-eth/hakios-fajita`（2026-12-04 Beta 0.9，iOS 16.5 `Files`/USB）；`maxx123884/mix2s-ios`（2026-12-06 iOS 16.5 日用归档，含中文输入补丁配方）；`defixoff/hakios-onyx`（2026-12-06 iOS 16.5 SM8735，SPI 触控与预烘焙 shader cache）。
- **2026-12-07 UFS I/O 对齐 LOS 专项 fetch 与参考**：复拉 `hakios-xnu-mtk-new`/`mtk-kernel-modules-6.1`/`heliodarwin`/`liimagination-UniXNU-tb375fc`/`unixnu`/`tb375fc-modules-6.18`（无新增 UFS 提交）；参考本地 `hakios-xnu-kernel/drivers/storage/hakios.ufshc.c`（32 槽常驻 `VM_WIMG_WCOMB` UTRL、多槽流水线与 `hakios_ufs_quiesce`）、`mtk-kernel-modules-6.1/drivers/ufs/{ufs-mediatek.c,vendor/xiaomi/ufshcd.c}`（Write Booster `0x0e/0x10` 查询与 `UTRIACR` 语义）及 `ios-sweet/xnu/patches/0069-sweet-ufs-faster.patch`（读写方向分离缓存维护），在 [hakios.tb375fc_ufs_ro.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/storage/hakios.tb375fc_ufs_ro.c) 落地实机验收。
- **2026-12-07 复拉与打磨合入**：浅克隆 `work/references/mix2s-ios`（移植其 `keyboard-fix-20261205` 57 个 `LinguisticData` 离线拼音文件）；`dracen-malimetal` 拉至 `4474578`（已移植 `23212f6` XPC `com.apple.MTLCompilerService`）；`linux-panthor` 恢复拉通至 `v7.4-rc5`（核对并移植 `9a96e169c926` `asDisable` 先 `UPDATE(UNMAPPED)` 后 `GPU_FLUSH_CACHES`）；`hakios-xnu-mtk-new` 已移植 `229d8934`（SpringBoard `_SBFActualClippingView` 退卡裁剪保持 + `rwtouch flick`），核实 `02f5fc1e`（仅用于 `BoardGPU` shadow snapshot，本机走零拷贝宿主内存导入无 `snapshot` 字段）与 `529d602e`（本机 `NativeBridgeMetalFrontend.mm` 线程/队列已设 `QOS_CLASS_USER_INTERACTIVE`）均无需重复移植；`buntos-TB375FC` `0166/0167` 与 `lenovo-mt8792-modules` `aw883xx_pid_2049_init.c` 的 DSP CRC32、`vcalb`、工厂 `cali_re` 及 VBAT→Vmax 5 档限幅已全部移植实机验收。

## 2026-12-04 fetch 与新仓

- **桌面滑动闪烁专项 fetch 与移植**：`scion-hackios-xnu` `origin/main` 更新到 `8accc9ca`（iOS 27 `LazySurface.h` 与 PanVK footprint 诊断）；`AdrenoMetal`/`ken-malimetal`/`ken-mali`/`hakios-xnu-mtk-new` 无新增。实机排查桌面小组件滑动闪烁直接命中并移植 `hakios-xnu-mtk-new` `MiniIOMobileFramebuffer.cpp` 的 `fb_inuse=1`/`fb_queue=3`（`m4-fb-swap-inuse.patch`）与 `ipocos` `ios16/kernel-hardware.patch`（trial 139）的苹果原生 `SwapWait` 退役语义（`m4-fb-swapwait.patch`），实机重叠率 `78.6% → 0%`。
- **本地参考仓 fetch（不移动检出）**：`hakios-xnu-mtk-new` / `-main` `origin/common` 更新到 `e72c3edd`（新增 `8637bd1a` `syssleep=1` 系统睡眠、`529d602e` Metal completion waiter 走 user-interactive 调度、`aae6e8b9` `IOReportHub`，以及既有 `drivers/board/{orientation,sensor_axes}_core.h` + `userland/src/hid_orientation.h`）；`tb375fc-modules-6.18` 到 `96db2512`（6.18 编译清理，含 MT6897 audio/vow/lpm）；`AdrenoMetal` 到 `bfb49d4`（PR #84 compositor worker 调度、PR #79 command buffer monitor 死锁修复、PR #77 linear texture 对齐；**已移植 `76c5eed` + `88c2867` MSAA `singleSample`/延迟 store action、`397283c` 命令缓冲级 `IOSurface` 计数、`a38e12a` `_MTLDevice` `fillBaseLimits` 及 `externFunctionNames` 至本机 `HakiosMetal 886395c9…`**，`7841a9f`/`0035` YCbCr 平面直采留待后续评估）；`unixnu` 到 `1377404` / `UniXNU-sheng` 到 `9a69dc2` / `metal2vulkan` 到 `dfbc15746` / `scion-hackios-xnu` 到 `93ee333e`（均以 iOS 27/新栈为主）；`buntos-TB375FC` `origin/main` 仍为 `cf23135`（其下 `7920ba6e` 含 PR #8 `0256` PMF/WPA3 Wi-Fi 修复）；`hakios-xnu-duchamp` `origin/main` `2b5834f` 已含 `xnu/ipocos/bluetooth/hakios.mtk_bt*.{c,cpp,h}`，不含 SCP；`xaga`/`liimagination`/`ken-*` 无新提交。
- **新发现外部仓（未纳入固定检出）**：`SuperProgramer64/iPocOS`（上游原仓 `0d5bc041`，`zeroninefourfour/iPocOS` 为其 fork 并多了 `57f19084` VSync 补启动与 `42013dfe`）；`nyxianglyph/linux_xiaomi_degas` + `linux_tools_xiaomi_degas`（同 SoC MT6897 小米 14T 主线 Linux，2026-12-02 仍在更新显示/时钟/mminfra）；`djpallax/tb375fc-boot-manager`（同机 UEFI+GRUB 引导器，UFS 启 Arch Linux）；`emptinens/hakios-klimt`（MT6991 HakiOS 16.5，早期燃料计/分区阶段）；`Egzotyczny12/UniXNU-cannong`（MT6853 UniXNU，早期 loader）。

## 2026-12-02 fetch 与新线索

- 开锁屏面板 `DISPOFF/SLPIN` 阶段前 fetch：buntOS `cf23135`（仅桌面 Dock，核心驱动同前：核实 `0084` `tb375fc_off_sequence` 发 `0x28`+20 ms、`0x10`+120 ms，`0135` `mt6897` `reg_cmdq_off=0xd00` 与 `mtk_dsi_stop_links`/`mtk_dsi_host_send_cmd_polled`/`mtk_dsi_start_video`，`0133/0138` LPM 发包，`0153/0188` 保留 display 电源域常开，`0183` NT36532 为 TDDI 不断 reset/供电以保触控固件）；HakiOS `common` 更新到 `a5f7baeb`（无新增显示休眠）；duchamp/xaga/liimagination 无新提交。
- 发现同 SoC 外部仓 [zeroninefourfour/iPocOS](https://github.com/zeroninefourfour/iPocOS)（MT6897 POCO X6 Pro 裸机 iOS 16/18）：`ios16/kernel-hardware.patch` 已包含 MT6897 `hakios.mtk_scp.c`（SCP SensorHub，地址与本机一致）、`hakios.mtk_bt.c`/`mtk_conn.c`（A2DP 已通）、`hakios.mtk_audio.c`/`mtk_mic_ring.h`，后续做自动旋转/音频/蓝牙时直接引入参考。

## 2026-12-01 fetch 与新线索

- 已更新远端分支引用（未移动固定检出）：buntOS `06b61c1`（`charge-sleep` 电源键入睡/唤醒竞态，Wi-Fi `0254/0255` RX 卡死恢复，CAMSV RAW10 DMA + libcamera）；xaga `23cee09`（`e6c8d11` 的 `sleepd` 查询风暴定位，`671a522` 的 A2DP HAL 挂载修复）；duchamp 内核 `2b5834f` / 设备 `1db5b6d`（MT6897 BEIF，`userland/ipocos/system/` 的 `hal_hide` 和 `telephony_quiet`）；HakiOS `common` 仍为 `62e09f8`；liimagination `feat/mali-panvk-m2v2` `200084e`（同机 AFBC/BGRA8 和 macOS 27 Wi-Fi 记录，公开树无完整 CONNSYS 实现）。
- 候选参考（未纳入固定检出）：[iPocOS fork `57f1908`](https://github.com/zeroninefourfour/iPocOS/commit/57f190846) 修 VSync 回调先到、通知端口后到时的补启动；本机 `MiniIOMobileFramebuffer.cpp` 同样缺这条路径。 [tb375fc-linux-utils](https://github.com/Villode/tb375fc-linux-utils) 的 `test_pm`、`emi_peek`、`conn_probe` / `conn_watch` 可作为同机功耗探针参考。

## 2026-11-26 fetch 与新仓

- **新加入 `work/references/`**（`lock.json` 已登记）：`liimagination-UniXNU-tb375fc`（同机 macOS 27.3：NT36532、UFS 持久化、双 DSI 120 Hz、GPUEB+G615 CSF，分支各一项）；`tb375fc-modules-6.18` / `tb375fc-kernel-6.18`（kquieter-debug，同机厂商模块移植 6.18，后者 blobless）；`tb375fc-linux-inquiry`（SeoulStation，同机 Linux 第二次点亮显示后竖向亮度条带，未解决，含日志与代码；照片未取）——息屏/唤醒做故障对照。
- **自动旋转**：HakiOS `hakios-xnu-mtk-new` 的 `origin/common`（`62e09f8`）有 IMU→Darwin：`07e4555d`（`userland/src/hid_gyro.h`、`hid_motion.h`、`drivers/board/sensor_axes_core.h`、`workbench/backboard_input_test.c`）、`14b82bc7`（BMI160）。他们是 I²C 直连，本机取其 Darwin/backboardd 上报半边，底层换成 SCP。`mtk` 分支自 11-10 无更新。
- **低功耗**：scion `b424532b`：backboardd 空闲 20–28 % 来自自带 profiler，关掉降到 5 %——本机先量 backboardd 空闲 CPU。buntOS 新提交（swap、终端、`eb00994` 面板默认 120 Hz）无深度空闲进展。
- **音频**：hakios-xaga 90 个新提交是 MT6895 TFA9873/I2S3 外放，不含麦克风/耳机。
- **GPU**：metal2vulkan +1929、Mesa +497、viva-gpu ISA/混合修复、dracen-malimetal Mesa 26.3.1：整栈更新时再评估。
- **失效**：`oosexgang/hakios-mt6768` 上游已删（404），本地快照保留；linux-panthor 仍 fetch 失败；UniXNU-merlinx 分支已删（M5 封存）。

## 上游未采用的新提交（2026-11-19/20 fetch）

- metal2vulkan `244fa022`（encoder 合并进同一 VkCommandBuffer、commit 不等占用队列）与 AdrenoMetal `0045`：新栈三次实测都低于旧栈，整栈更新时再评估。
- Mesa `a2de331`（VT 自等待）、`8e0f6be`/`596ae46`（uTrace 分配修复）：留待整栈更新或重开 uTrace。
- ShengNovatekTouch `4d6133c`（空闲重校准）、UniXNU-sheng `002ad09`（Wi-Fi 睡醒恢复流程）：做低功耗/休眠时回看。
- linux-panthor 上次 fetch 失败（bad pack header），MMU/cache 顺序修复 `9a96e169c926` 未核对。
