# 参考仓与按能力取用索引

**规则：做任何新能力、修任何失败前，先打开这里对应的源码。**（`PROJECT-RULES.md` §1）

构建基线仍是 `work/sources.lock.json`。参考仓只放 `work/references/<名字>/`，不覆盖 `work/sources/`。新 MTK 分支与旧 mtk 无共同历史，不在旧检出上 `git pull`。

## 参考仓（远端 `work/references/`）

上游 HEAD 于 2026-11-07 用 `git ls-remote` 核对。**2026-11-07 已全部克隆**，提交记录在远端 `work/references/lock.json`。2026-11-08 已 fetch：`hakios-xnu-mtk-new` 远端到 `620c775`（MTK 相机骨架 `redwood_mtkcam_skel.c`），`unixnu` 到 `5dc00d2`；工作检出仍在上表提交。已实际采用：`mtk_wdt.c` + mtkloader → stage0 `wdt.c`；`libmini/start.S` → M2c PID1 `_start`。

| 本地名 | 仓库 / 分支 | 固定提交 | 主要价值 |
| --- | --- | --- | --- |
| `hakios-xnu-mtk-new` | `oosexgang/hakios-xnu-kernel` 分支 `mtk` | `3f31f3428528ca4435cdc4826ea97dc9415225b5` | MTK loader 显示交接、keypad、PSCI SMP、Wi-Fi，最接近本机 |
| `hakios-xnu-main` | `oosexgang/hakios-xnu-kernel` 分支 `main` | `63fc2b4633bac3af8e57dadab9f5a8d4cb940438` | XNU 移植主线（构建基线 `work/sources/hakios-xnu-kernel` 停在 `87bf485`） |
| `hakios-mt6768` | `oosexgang/hakios-mt6768` `main` | `4711c19068e5bb8b1ff6898e83add5392e40dd61` | MTK gen4m Wi-Fi/WPA2/connsys，EOImode/Timer/PSCI（基线停在 `b60346c`） |
| `heliodarwin` | `squeeeezy/HelioDarwin` 分支 `x676c` | `e04035ebe905a7d41926ee4582a601cb114f8bc4` | MT6789 显示、按键、UFS、Mali 实装，带 wiki |
| `ios-sweet` | `dipa-studio/ios-sweet` `main` | `45263bee51df4a0f55cdf9c649af886399488ddb` | 软件 framebuffer、UFS root、HID、SMP、用户态启动 |
| `unixnu` | `UniXNU/UniXNU` `main` | `b6de3eb11f0b0118dfc14fad6eefc884a3b69737` | 模块化 GIC/显示/UFS/HID/SMMU 组件与 IOMedia 发布 |
| `ShengNovatekTouch` | `UniXNU/ShengNovatekTouch` | 见远端 `work/references/lock.json` | **NT36532(E) 触控协议**：识别、主机固件下载、帧读取，`nvt_bus` 抽象（本机已用其识别流程） |
| `UniXNU-tb371fc` | `xiuyityer/UniXNU-tb371fc` | `8cee569d1c279981d0f854580a60ecbd653fc1fc` | 联想 TB371FC（SD870）：iPadOS 17.7.11 桌面、触摸/HID 生命周期、**持久 Data 写入**、`RootLog`/`UfsProducerGate`；平板参考（2026-11-08 克隆） |
| `UniXNU-j716f` | `Denis0x00/UniXNU-j716f` | `febe0adc5f91135ba90c2abf9c249232b5923d4d` | 联想 J716F（SD870）：**实机 USB CDC-ACM 调试**（`package/UsbDebugCdc.*`，DWC3）、GT7386 触控跟踪 ID 修复（2026-11-08 克隆） |
| `UniXNU-tb365fc` | `LittleStar-OuO/UniXNU-tb365fc` | `b13016b` | 联想 TB365FC（**MT6835**）：原厂 LK 从 `boot_a` 加载 UEFI FD（同本机 stage0 位置），已到 UniXNU 菜单，XNU 未启动；`uefi-tb365fc`、`UniXNU-mt6835-common` 在同作者下 |
| `uefi-malachite` | `ghidgdsr/uefi-malachite` | `0eb4514` | MT6878 UEFI + UFS 可用、XNU rootfs 已加载 |
| `mtk-kernel-modules-6.1` | `LosSantosPro/android_kernel_device_modules_6.1` 分支 `lineage-23.2` | `1bcac4979590ed94bd13589483cf900fe3aef89b` | **本 SoC 系厂商 Linux 驱动**：kpd、wdt、disp、ufs、spi、pmic 寄存器语义 |

克隆示例（远端）：

```bash
cd /root/tb375fc-adb/ipados-port && mkdir -p work/references && cd work/references
git clone --filter=blob:none -b mtk https://github.com/oosexgang/hakios-xnu-kernel hakios-xnu-mtk-new
git -C hakios-xnu-mtk-new checkout 3f31f3428528ca4435cdc4826ea97dc9415225b5
```

更新参考：`git fetch` 后在本表更新提交并注明日期。也鼓励搜新仓（关键词：MT6897、MT8792、MediaTek XNU、GenieZone、UFS root、MTK keypad）。

## 按能力取用

### 非连续 DRAM（2026-11-20）

- HakiOS `63fc2b4` 的 `xnuloader/loader.c:choose_window()` 选一个连续窗口（上限 6 GiB）；UniXNU `5dc00d2` 的 `scripts/unixnu/devicetree.py` 也要求 ADT 交接为单段。TB375FC 保留这条启动路径，扩容放在 XNU 的 physmap/pmap/VM，范围来自本机 LOS `/proc/iomem`、FDT 和 LK 保留区，见 [硬件](hardware.md#内存2026-11-20)。

### 调试/恢复基础设施（M0）

- 看门狗：`mtk-kernel-modules-6.1` 中 `mtk_wdt` / toprgu 驱动；HakiOS MTK `mtkloader/` 如有 WDT 处理一并对照。地址取本机 FDT。
- 用户态 fault / panic 输出：`hakios-xnu-main` 与 `ios-sweet` 的 panic/serial 日志路径；XNU `osfmk/arm64/sleh.c` 的 user abort 分支。
- 自动应用调试：HakiOS `userland/src/battery_test.c` 的 SpringBoardServices 启动、`inject_app.c` 的 stderr/信号栈、`rc.jobs.*` 和 `rwtouch`。本机复用入口见 [调试通道](debug-channels.md)。
- 实时 USB：厂商 `mtk-kernel-modules-6.1/drivers/usb/mtu3/`（core、EP0、QMU、gadget、寄存器）；HelioDarwin `0072`–`0077` 与 `tools/sweet-usbnet.sh` 只参考分层/ECM/主机连接流程，底层是 Qualcomm DWC3，不是本机 MTU3。

### 只读根 / 用户态（M2c）

- `ios-sweet`：`0028-sweet-ufs-root-device.patch`（只取结构，不用其 userdata 写流程）、用户态启动补丁。
- `unixnu`：`ShengUfs`、`RootCommands.h`、`RootLayout.h`、`RootPublication.h`。
- `hakios-xnu-mtk-new`：eMMC root 的设备配置组织。
- HakiOS `sysimage/unpack.sh`、`select-system.py`、`xnuloader/mkidentity.{sh,py}`、`userland/build.sh`：独立 iPad profile 继续复用这些流程，只适配真实清单成员、可选身份节点、缓存及编译地址，不另造解包/根卷格式。

### 按键（M2b）

- `hakios-xnu-mtk-new`：`xnu/files/bsd/dev/redwood_mtkkeys.c`。
- `heliodarwin`：`xnu/patches/0175-x676c-mtk-keypad-and-focaltech-i2c-with-unlock-swipe.patch`。
- `ios-sweet`：`0060-sweet-keys-touch-drivers.patch`、`0058-sweet-hid-event-services.patch`。
- `mtk-kernel-modules-6.1`：`drivers/input/keyboard/mtk-kpd.c`。

### 显示（M2）

- `hakios-xnu-mtk-new`：`mtkloader/mtkloader.c` 的 `display_find()`、`display_alpha_off()`；`mtkloader/mtkdbg.h` 小块文字/矩形。
- `heliodarwin`：`x676c/shim/display.h/.c`（层选择；它的 command-mode frame push 不适用于本机 video-mode 面板）、`wiki/Display-Pipeline.md`。
- `unixnu` `GopFramebuffer`、`ios-sweet` 软件 framebuffer：XNU 控制台阶段。
- `mtk-kernel-modules-6.1`：`drivers/gpu/drm/mediatek/` 的 OVL/RDMA/DSI 寄存器定义。

### 背光 / 亮度（2026-11-10）

- **本机定制厂商源码**：[kquieter-debug/android_kernel_modules_tb375fc](https://github.com/kquieter-debug/android_kernel_modules_tb375fc)，固定提交 `a98f4c8810aabf14b6abcc0fe59ccf5774b44af6`；`kernel_device_modules-6.1/drivers/misc/mediatek/gate_ic/sgm37604a.c` / `sgm37604a_second.c`。两个文件的固定快照放在远端 `work/references/tb375fc-backlight/`；现有通用 MTK 参考仓不含这两个本机驱动。
- [SG Micro SGM37604A datasheet](https://www.sg-micro.com/rect/assets/1f66017e-4812-4ca8-bead-8b30d6abce5b/SGM37604A.pdf)：寄存器 0x10 设备使能、0x11[6:5] 亮度模式、0x19/0x1a[3:0] 12 位亮度；LK/厂商的 0x75 是 I2C × PWM，不能把它误当纯 I2C 模式。
- 系统电源请求：当前 `MiniIOMobileFramebuffer.cpp` selector 12（0=关、1=开）；20F66 `BackBoardServices` 原生亮度 API 用于诊断和桥接，保留原有 ALS 等待及 HID 初始化时序。

### SMP

- `hakios-xnu-mtk-new`：`xnu/files/osfmk/arm64/psci_smp.c/.h`；`ios-sweet`：`0065-sweet-smp-psci.patch`、`0078-sweet-smp-8-cores.patch`。

### Wi-Fi

- `hakios-mt6768`：`kernel/bsd/dev/redwood_mtkwifi.c`、`redwood_wpa.c`、`redwood_connsys.c`、`docs/wifi-x6826b.md`；`hakios-xnu-mtk-new` 同名文件。

### GPU（Mali-G615 CSF，计划见 [gpu](gpu.md)）

2026-11-11 克隆到远端 `work/references/`（`--filter=blob:none`；linux/mesa 为 depth 1 稀疏检出）：

| 本地名 | 仓库 | 提交（日期） | 取什么 |
| --- | --- | --- | --- |
| `ken-mali` | `Ken-u/Mali` | `7167b67`（11-07） | **XNU/IOKit CSF 驱动**（`Mali.cpp` 单文件，G610）：固件、MMU、CSG、tiler heap、Panthor 风格 user client；`docs/notes.zh-CN.md` 实测与坑 |
| `ken-malimetal` | `Ken-u/MaliMetal` | `ed4d549`（11-06） | NativeMaliMetal 插件、metal2vulkan、PanVK（Mesa 26.1 + 11 补丁）、`darwin-drm` libdrm 垫片、usertest |
| `UniXNU-evb10` / `UniXNU-rk3588-common` | `Ken-u/…` | `8ae5c74` / `10df4ce`（11-08） | 驱动集成、gpu addon 投递、显示零拷贝和 fence、移植记录 |
| `linux-panthor` | `torvalds/linux` | `067c5c2`（11-10） | `drivers/gpu/drm/panthor`、`tyr`、`include/uapi/drm/panthor_drm.h`、`drivers/pmdomain/mediatek/mtk-mfg-pmdomain.c`（MT8196 GPUEB） |
| `mesa-panfrost` | `mesa/mesa` | `f2ccbe6`（27.0-devel，11-11） | `src/panfrost`（含 G615 型号、PanVK CSF、genxml）、`src/gallium/drivers/panfrost` |
| `panvk-kbase-android` | `zenithblue-oss/panvk-kbase-android` | `cf70e02`（10-31，3.8 GB） | G615 v11 profile、PanVK 在 kbase 上的补丁；LOS 侧基准对照 |
| `AdrenoMetal` | `UniXNU/AdrenoMetal` | `088e4bf`（11-11；已 fetch 到 `73d582f`） | 通用 Metal 前端与插件（MaliMetal 的来源）；`73d582f` 桥接补丁可干净打在 metal2vulkan `555b13d5` 上，但需配套其前端（见 gpu.md「555b13d5 移植尝试」） |
| `dracen-malimetal` / `dracen-mali-g52` | `Dracen-W/…` | `f06c00d` / `2f279e1`（11-04） | MT6768 G52 的 `pan_kmod` 后端拆分、NativeMali ABI（JM，未跑通） |
| `viva-gpu` | `Nik300/viva-gpu` | `54011de`（11-07） | AIR→NIR→Gallium panfrost（iOS 16，仅 mock） |
| `metal2vulkan` | `steelbrain/metal2vulkan` 分支 `development` | `7ef17497`（11-12） | 新栈运行时上游；`555b13d5` 之后 +1037 提交的 CPU 路径优化。升级尝试见 gpu.md「7ef17497 升级尝试」 |
| `scion-hackios-xnu` | `Scion-Project/hackios-xnu-kernel` | `13c4fce`（11-10） | PR #87：HakiosMetal 的 `METAL=vk`（metal2vulkan 接 16.5） |

**Mali 文件页导入必需依赖（2026-11-13 review 接续）**：`UniXNU-evb10` 固定 `8ae5c74f52aff52adab778561c7e6dac9d31dc78` 的 `patches/tools/evb10-thread-sample.c.inc` 末尾 `evb10_range_is_file_backed()`。它虽放在诊断文件里，却是 `ken-mali/Mali.cpp::boCreateHost()` 避免长期锁定 vnode 文件页的运行依赖；只有 weak 返回 0 空桩会令 `LegibilityMemoryPool-*` 等临时文件在回收/卸载时卡住。已独立移植到 `devices/tb375fc/drivers/gpu/tb375fc_host_memory.c`，从 osfmk 编译，Mali 改为强依赖；匿名/IOSurface 仍直接导入。第二次 review 将本机入口扩为 `tb375fc_host_range_info()`，遍历整个范围并返回文件/可写/共享/COW 位；原函数仍是上游参考。另对照当前 `MiniIOSurface.cpp` 的 `addRef/dropRef` 与参考 `NativeLegacyDisplay.cpp` 的原分配持有，增加任务/VA 映射登记：Mali BO 单独 retain 原 IOSurface 描述符，而不是只锁定一个新 VA 描述符，防止普通缓存和预留池提前复用。

**2026-11-13 文件更新接续**：读取当前 XNU `bsd/vfs/vfs_subr.c::vnode_writecount()`、`bsd/kern/ubc_subr.c::ubc_is_mapped()`，在锁住 VM object、其 pager 仍存活时只读取字段，不反向获取 vnode 锁；`inheritance == VM_INHERIT_SHARE` 仅作为继承属性统计，不再把 `entry->is_shared` 当作 `MAP_SHARED`。同步实验参考 `iokit/Kernel/IOMemoryDescriptor.cpp::initWithOptions()` / `memoryReferenceCreate()` 的 `kIOMemoryPersistent` 命名内存引用：保持原对象身份、每次短暂 prepare/read/complete，不长期 pin 文件页。`tests/host-file-refresh.c` 的真实 CSF STORE 命令取自 `ken-mali/Mali.cpp::testProgram()`；子进程 pwrite 与原 VA 复用均由 GPU 执行结果验证。实验吞吐与默认取舍见 [gpu](gpu.md#第三次-review-接续文件更新与同步实验2026-11-13)。

**2026-11-13 事件同步接续**：实际对照当前 XNU `bsd/vfs/kpi_vfs.c::VNOP_WRITE/VNOP_SETATTR/VNOP_MMAP` 与 `bsd/kern/ubc_subr.c::ubc_map`，在写入/改大小前后记录代数、可写 mmap 保守刷新；VM helper 仅保存桶编号，不长期持有 vnode。对照 `ken-malimetal@ed4d549/darwin-drm/drm_darwin.c::ioctl_group_submit` 的多队列循环，补 ABI2 continuation，文件镜像按整个 DRM 批次更新，避免 queue 0/1 的等待挡住 queue 2 的信号提交；固定参考仓不动，补丁落在构建目录副本。实现、失败复现和实机结果见 [GPU 第四次接续](gpu.md#第四次-review-接续事件同步与真实提交批次2026-11-13)。

**2026-11-13 非阻塞刷新接续**：对照固定 `ken-mali/Mali.cpp::testProgram()` 与 `mesa-panfrost/src/panfrost/genxml/v10.xml` 的 `CS SYNC_WAIT32/SYNC_SET32`，增加真实跨批次 wait-before-signal 回归；忙镜像保留已发布版本，不等待旧组，空闲后补刷。刷新先读暂存副本，VFS 代数校验成功才发布。镜像读者结束按 `groupSubmit()` 的 CALL → WAIT(all) → post-flush → syncobj 判定；ring-extract 可在 fence 后才更新，只继续用于槽位回收，不再挡住镜像补刷。对照当前 XNU `bsd/kern/ubc_subr.c::ubc_map/ubc_unmap` 的 `UI_MAPBUSY/UI_MAPPEDWRITE` 生命周期，首次可写映射加桶计数，最后 UBC 映射释放时减计数并递增代数；不是每次 mmap 加一次、每次 munmap 减一次。`m4-host-file-lifecycle.patch` 接在事件补丁之后，同时覆盖 `VNOP_EXCHANGE` 两个 vnode。

**2026-11-13 独立补刷接续**：复用本机 `tb375fc_mali.cpp::gpuActivityTick` 的 `thread_call` 结构，并核对当前 XNU `osfmk/kern/thread_call.h` 的 `thread_call_cancel_wait()`：停机先在 Mali 锁内设停止标志并释放源，解锁后再等待回调退出，避免和回调的同一把锁互等。独立线程按写入代数检查所有文件 BO，显示 `mali_fence_done()` 在完成观测时也尝试补刷待更新镜像；仍复用既有全组 fence 读者判据。`m4-host-file-events.patch` 现已合并 VFS 写入/resize/exchange 与 UBC 首次可写映射/最终解除的净改动，构建不再叠加 `m4-host-file-lifecycle.patch`；旧补丁保留供历史候选追溯。

**显示时序参考补充**：固定厂商 `mtk-kernel-modules-6.1/drivers/gpu/drm/mediatek/mediatek_v2/mtk_disp_ovl.c::mt6897_ovl_driver_data` 明确 `support_shadow=false / need_bypass_shadow=false`；不能把 OVL_EN bit22 当成本机可用的影子提交开关。接续应对照厂商 `write_phy_layer_addr_cmdq()` / `mtk_crtc_wait_frame_done()`；`include/dt-bindings/gce/mt6897-gce.h` 给出 OVLSYS/OVLSYS1 的 OVL0_2L FRAME_DONE 候选事件 29/93，需再和本机 FDT 的 GCE 域、实际使用的 OVL 组件对应。本次实际读取 `mtk_drm_crtc.c::get_path_wait_event/get_comp_wait_event`：等待事件来自路径的**输出组件**；DSI 帧触发模式选 `EVENT_STREAM_EOF`，DSI 视频模式反而选 `EVENT_CMD_EOF`，`EVENT_VDO_EOF` 是 DP_INTF0 分支，不能凭变量名猜。`mtk_crtc_get_event_name()` 把 `EVENT_CMD_EOF` 转成 `disp_<输出组件名>_eof`；`mtk-cmdq-helper-ext.c::cmdq_dev_get_event()` 实际按 `gce-event-names` 的索引解析 `gce-events` phandle / `#gce-event-cells`。接下来应核实本机 DTS 的这组映射及 GCE 域，而非直接把 OVL0_2L 的 29/93 当作已定的翻页时机。`write_phy_layer_addr_cmdq()` 的厂商顺序为低地址后 MSB 的低 4 位掩码写；顺序仍须结合本机消隐窗口验证。已从本机 LOS FDT `work/evidence/gpu-g0-20261111T024806Z/los.dts` 解析：显示的 phandle `0x10a` 指向 **GCE `0x1e980000` / 0x4000**；`disp_dsi0_eof=451`、`disp_dsi1_eof=579`，targetline 为 490/618。这是后续视频模式 EOF 探针的本机候选，尚需验证事件在 LK 交接后的运行状态；解析清单 `work/evidence/gpu-autorefresh-20261113/los-display-gce-events.json`。

**2026-11-13 硬件帧同步接续**：已读取固定厂商 `cmdq/mailbox/mtk-cmdq-mailbox-ext.c` / `mtk-cmdq-helper-ext.c`，并通过本机定制仓 `kquieter-debug/android_kernel_modules_tb375fc@a98f4c8810aabf14b6abcc0fe59ccf5774b44af6/kernel_device_modules-6.1/drivers/misc/mediatek/cmdq/mailbox/mtk-cmdq-mailbox-ext.c` 交叉核对：MT6897 为 GCE v5，32 线程，PC/END 编码 `(addr + BIT(30)) >> 3`、线程槽周期 0x3200。真机 `451/579` 清零后持续置位，同事件周期约 6.9 ms；`490/618` 清零后 50 ms 未重触发。EOC 取指仍 `irq=0x10`，普通/低位物理内存、DDR 请求和核心复位均未打通，IOMMU fault=0；取指根因未定，改用 DSI ISR 翻页继续推进。暂存探针已从生产头文件移除，完整证据在 `work/evidence/display-cmdq-20261113/`。

**实际采用的中断翻页参考**：同一厂商仓 `drivers/gpu/drm/mediatek/mediatek_v2/mtk_dsi.c::mtk_dsi_set_interrupt_enable()` 在视频模式启用 **FRAME_DONE bit4**，而非仅凭名字选 `VM_DONE bit3`；`mtk_dsi_irq()` 对 INTSTA 用 `~status` 的 W0C 清除。结合本机 FDT `dsi@1400d000` / `dsi@1420d000` 的 SPI **368/412**，得到 GIC **400/444**。本机在各侧 EOF 的 ISR 中提交 LARB 物理端口与 OVL low/MSB，并用原有表面 hold/drop 保护退役读者；左右 IRQ 与提交回读、主屏/设置/息屏唤醒、跨重启和干净卸载已实机通过。另核对本机 `gic_v3_irq.c::gic_v3_spi_attach/detach/quiesce` 的快照生命周期，补解绑时的保留标记、排空及原配置恢复，避免 slot 提前释放后 quiesce 丢失快照；两条 SPI 最终回读 mismatch=0。实现与当前候选见 [GPU](gpu.md)。

**2026-11-20 剩余纹理拷贝**：已 fetch Mesa `05eb1dc`、Ken-u/MaliMetal `ed4d549`、metal2vulkan `053e789a`。Mesa `pan_mod_linear_init_slice_layout()` 仍检查同一行距对齐。metal2vulkan `135df836` 给运行时自管、声明 padding 不可观察的缓冲区扩展独占放置范围并前置对齐；`8d617591` 是 dma-buf 导入线。两者不能直接改写 QuartzCore 已分配的 no-copy 缓冲区布局，`linear_plan::aliases()` 仍要求绑定对齐和足够空间。

**2026-11-20 渲染阶段计时**：Mesa 更新到 `1d75a60`。`596ae46` 在 uTrace 缓冲分配失败时避免空指针，`8e0f6be` 改为按需分配 copy heap，两者未消除之前遇到的跟踪池耗尽。metal2vulkan 仍为 `053e789a`；`c2aedcd6` 可按着色器标签定位重 pass，`09a3f050` / `92a77c70` 只续接相邻、附件兼容且依赖允许的 pass。历史手势样本的全屏 pass 常被离屏 pass 隔开，先实测各阶段耗时和可合并覆盖，不直接回移整套代码。

**2026-11-20 双路 EOF 诊断**：重新 fetch 厂商驱动、Ken-u/Mali 和 MaliMetal（仍为 `1bcac497`、`7167b67`、`ed4d549`）。厂商 `mtk_dsi_irq()` 在 `FRAME_DONE_INT_FLAG` 分支用 `ktime_get()` 记录视频模式 EOF；本机同样在 ISR 采样，打印移到呈现线程，沿用 MaliMetal 的 uptime 同步对齐 CB 日志。

**2026-11-14 Mali 完成中断接续**：实际采用固定 `linux-panthor@067c5c2` 的 `panthor_fw.c::panthor_job_irq_handler()`（清 JOB 状态）与 `panthor_sched.c::sched_process_csg_irq_locked()` / `panthor_fw.h`（CSG SYNC_UPDATE bit28 应答、全局门铃），中断号取本机 FDT JOB SPI586 → INTID618。本机 ISR 只屏蔽/清除并排队，worker 与提交共用 Mali 锁；等待用 epoch 闭合检查/睡眠竞态，锁忙单独短重查。停止沿用本机 GIC detach 排空/快照恢复、`thread_call_cancel_wait()` 锁外排空。GCE 另对照 `cmdq-util.c::cmdq_util_enable_dbg/mmuen_devapc_disable`、`mtk-mminfra-debug.c::mtk_mminfra_gce_sram_en` 进行了三轮取证，仍未解决首条取指；细节见 [GPU](gpu.md)。

**2026-11-14 完成通知合并**：继续采用同一 Panthor `csg_slot_sync_update_locked()` / `sched_queue_work(sync_upd)` 的合并工作结构；本机在 JOB mask=0 期间用 `thread_call_enter_delayed()` 延迟 100 µs 应答 SYNC_UPDATE，由 worker 释放驱动锁后单次唤醒 fence。独立 2/10 ms 文件定时与显示 fence 空闲窗口保留，移除逐作业补刷 kick；`tbmali_irq_us=0` 保留原即时路径作同源码 A/B，实机 IRQ/直扫降 56.8%、kernel 降 1.80 个百分点，详见 [GPU](gpu.md)。

**2026-11-14 呈现流水线 / 单节拍**：重新读取固定 `UniXNU-evb10::NativeLegacyDisplay.cpp` 的 `fenceNote/fenceClear` 与刷新通知、Ken-u/Mali 的撕裂/先快照后等待说明，以及当前 MiniIOMobileFramebuffer `present/presenter/show`。沿用到达时快照和表面持有；在本机 DSI FRAME_DONE 两侧都提交后，直接释放呈现排队槽，避免再等独立软件节拍。新 `m4-frame-pipeline.patch` / `m4-dsi-frame-pacing.patch` 用 `--fuzz=0` 验证；直扫单节拍实机平均 SwapEnd→翻页降21%，回退路径保留软件节拍。GPU 等待和窗口/有效间隔统计见 [性能](performance.md)。

**2026-11-14 命令缓冲与性能档**：实际读取`ken-malimetal@ed4d549`的`NativeBridgeMetalFrontend.h/.mm::native_bridge_metal_timeline`、`NativeMaliMetalPlugin.mm::timelineThread/bootArgValue`与`m2v bind/plan/slots.rs::ycbcr_variant`；硬件时间语义核对当前运行时`CommandBuffer::gpu_start_time/gpu_end_time`。本机MALI_LOG只有160B，按完整CB记录限长输出，并用uptime同步对齐内核窗口。厂商`gpufreq/v2/include/gpufreq_mt6897.h`给出OPP24=1013MHz，实际由GPUEB选档并读回0.825V。进度诊断沿用本机/参考的`Group.serial`实例身份，避免ID重用继承旧计时。完整uTrace的32MiB clone耗尽失败保留但已撤出最终插件；实际结果见[性能](performance.md)。

**2026-11-15 CPU 出帧链接续**：已 fetch `ken-malimetal`（仍 `ed4d549`）和 `AdrenoMetal`（远端仍 `73d582f`），读取前端 `NBCommandBuffer::commit/submit/finish/waitUntilScheduled`、Ken 笔记 d31–d34 的跨进程 IOSurface 调度等待，以及本机 `mali_fence_take/done`。现有 group fence 看不到尚在 CPU 编码队列中的 CB；本机增加提交前登记、真实完成后有序退休的 CB 票号，覆盖离屏/compute/blit，保持原始 scheduled/completed 回调，实验仅提前 CA 线程的等待返回。固定参考源码上的补丁 dry-run（`--fuzz=0`）通过；另发现参考 `metal-plugin/build-bridge.sh` 默认 `lto="fat"`、`codegen-units=1`，本机构建漏了这两项，已按其 `PROFILE_EXTRA` 机制移植（空串可退回快编）。实机结果见 GPU 专题。

另：`hakios-xnu-mtk-new` 的 `origin/mtk`（`a962798`）已有 G52 的 `bsd/dev/redwood_mali.c`、`iokit/Kernel/RedwoodMali.cpp`、`userland/src/redwoodmetal.m`、`tools/mesa/air*`、`docs/metal.md`、`docs/metal-x6826b-plan.md`（16.5 上 Metal 走 Mali）。厂商 `mtk-kernel-modules-6.1` 的 `drivers/gpu/mediatek/{gpueb,gpufreq/v2/gpufreq_mt6897.c,ged}` 是本机上电/调频依据（kbase 源码只有 r25–r32，本机 r44 只有模块）。

## 本机差异（抄的时候要换掉的）

- GIC、UFS 控制器、misc 坐标、boot v4 布局、显示保留区等以 `docs/hardware.md` 为准，不沿用 G85/MT6768/MT6789 的值。
- GPU 是 Mali-G615 CSF，不能套用 G52 Job Manager 驱动；触控是 Novatek SPI，不是 TD4160。
- 参考仓 README 写「works」不代表本机能跑，以实机日志为准——但这不是不抄的理由，抄了上板试就知道。

## 2026-11-11 上游新提交（只 fetch，工作检出不动）

- `hakios-xnu-mtk-new` `origin/mtk` → `a962798`：MT6631 蓝牙、电池真实百分比（`redwood_mtkbatt.c`）、`docs/mtk-porting.md`（其他 MTK 手机首启）、`docs/from-a-clone.md`。
- `hakios-mt6768` → `ad65e1f`：蓝牙（BTIF 上 STP HCI）、S5K JN1 主摄。
- `unixnu` → `bcd0246`（+78）、`UniXNU-sheng` → `f3e60ca`（+72）：macOS 27.3 GPU 栈/内存池、AdrenoMetal 缓存、GPU 空闲保持最低档。
- `ShengUfs` → `57f031c`：完成等待自旋、写后保留缓存、验证根表页缓存（性能）。
- `UniXNU-merlinx` → `dbd3589`：MT6768 显示（OVL0 L3 层、去掉 PLL 直写）。
- `UniXNU-j716f` → `bf2d0f3`（GPU DCVS、AMP/cpufreq）、`UniXNU-cupid` +48、`Mu-Silicium` +14、`UniXNU-tb371fc` → `e6eeb91`。其余无新提交。

## 新系统版本现状（2026-11-08 盘点）

- HakiOS / HelioDarwin / ios-sweet：iOS 16.5–16.7.16，xnu-8796，arm64（本机当前路线）。
- UniXNU（`unixnu` `5dc00d2`，`profiles/os/`）：iPadOS 17.7.11（iPad7,1，**带 Home 键**，xnu-10063）；iPadOS 26.5.2 / 27.0.1（**iPad17,3 全面屏**，xnu-12377，**arm64e**，经 UEFI 启动）。27.0.1 在 SM8550 sheng 上已到桌面并有 GPU 加速。
- UniXNU 目录里的 MTK 机型都用 17.7.11 profile，最远到 MT8167 主屏、MT6835/MT6878 UEFI；没有 MTK 跑 26/27 的先例，也没有 MT6897 UEFI。

## 2026-11-09 根认证专项核查（含新提交与新仓）

本轮对既有参考仓只 `fetch`，不移动固定工作检出、不升级当前构建。完整提交与新增仓位于远端 `work/references/lock.json`；`commit` 是实际检出，`fetched_head` 是本次观察到的远端提交。原始清单在 `work/logs/reference-refresh-20261109.json`。

### 新提交

- `UniXNU-sheng`：`6894001 → a68ee4e`。新增主要是键盘盖、UFS benchmark 和日志/存储性能；`SourceRootPolicies.cpp`、`SourceRootBinding.cpp`、27 defconfig 在此区间没有变化。
- `unixnu`：`5dc00d2 → 8ec13bb`，含 arm64 用户 PAC、AppSync、内存转换修复及存储文档。当前构建仍固定旧版，不整仓升级。
- `ShengUfs` 新参考仓最新 `a901555`（含 `fd420df`、`676deab` 的并发/队列/DMA改进）；框架 catalog 仍固定 `99d8bcd`。只复用验证层，不把 Qualcomm 传输层套到 MT6897。
- `VerifiedRoot` 最新仍为 `974f043d0c71ba2e60331483a41c6c6d35274ee3`；签名/哈希表/逐块校验协议没有因上述性能提交更换。
- `UniXNU-tb371fc` 到 `e6eeb91`（V135 构建说明），`UniXNU-j716f` 到 `bf2d0f3`（USB、Wi-Fi/BT、存储等）；不是本机 27 根认证通过的证据。HakiOS MTK `620c775`、MT6768 `84b0252` 的新增重点为相机；ios-sweet、HelioDarwin、TB365FC、malachite 本轮无新默认分支提交。

### 新加入并实际阅读的参考

| 本地名 | 固定提交（短） | 本次价值与边界 |
| --- | --- | --- |
| `VerifiedRoot` | `974f043` | `vr_open` 验 RSA3072 签名和完整哈希表，`vr_verify_block` 验每个 4 KiB 读；不自造认证格式 |
| `ShengUfs` | `a901555` | `NativeUfs.cpp`：真实块校验和完整性失败计数；最新队列改进与认证逻辑分开看 |
| `UniXNU-a04br3`（mouseos，MT8167/eMMC） | `a8905ba` | `scripts/build-a04br3-root-key.py` / `make-a04br3-root-policy.py`：独立公钥锚、真实 C 验证器、自测、私钥不入仓；17 线，不是 MTK 27 实测。另 fetch `wip/display` 到 `a7e6895`，不把 README 旧推荐提交当作当前分支头 |
| `UniXNU-tb128fu`（xVanTuring，SM6225） | `a9c3863` | `scripts/check-boot-inputs.py`：上板前核对签名、镜像大小/哈希、真实 APFS UUID 与系统卷搭配；参考认证链，不沿用其 userdata 刷写布局 |
| `UniXNU-zeta`（none24smu，SM8350/iOS26） | `eb48928` | README 记录同一个 `rootvp not authenticated after mounting`，随后 owner root 授权到 PID1 的进展；不是本机或 27 的实测 |
| `UniXNU-zeta-framework`（`ios26-ufs-owner-root` 分支） | `a8b90c0` | `scripts/ufs-owner-root.cpp` 与 `patches/xnu-12377/native-ufs-owner-root.patch`：保留 Apple ioctl；mounted dev_t 必须等于 rootdev、唯一只读 IOMedia、真实 UFS 祖先、签名 UUID 匹配，任何完整性失败都拒绝；只借认证桥，不移植其非 PAC 用户态改写路线 |
| `UniXNU-fuxi`（matejkoo217，SM8550/27） | `b76a167` | 同版本 source-storage/policy 组织参考；构建描述不等于硬件验收 |
| `UniXNU-merlinx`（Dracen-W，MT6768/6769Z） | `947f7a7` | 新 MTK 仓，17.7.11 profile 也开 OWNER_ROOT_AUDIT/TRUST；不作为 27 已跑通的证据 |
| `UniXNU-cupid`（obaosp，SM8450/iOS27） | `8c237cc` | 最新 arm64e/iOS27 profile、AppleImage4 绑定；README 明确存储/设备实测仍 planned，不能当根认证已解决 |

### 对 TB375FC 的采用结论

保留现有 MT6897 只读传输与诊断共锁，复用 VerifiedRoot 的签名策略与逐块校验；参考 sheng 的策略加载/设备绑定，再采用 zeta 的 mounted/rootdev 一致、只读媒体、唯一性和完整性失败闭锁条件。公钥锚可入源码，私钥留 wo4；无签名/错误 UUID/坏块均拒绝。不能只开配置位，更不照搬 ios-sweet 的 `0029-sweet-unsealed-root-volume.patch` 继续忽略认证错误。当前恢复卷只能用于阶段验证，不能标成完整 OS/SystemOS 或 launchd 已通过。

## 2026-11-15 上游新提交（只 fetch，工作检出不动）

- 全部参考仓已 fetch。与卡点相关的只有 **metal2vulkan** `555b13d5 → 7ef17497`（上表）。
- AdrenoMetal 前端的"提交时触发完成回调 + 扫描端等待"（`fireEarly` / `NBWaitInFlight`）已被上游关闭：模糊通道读到未完成的帧。旧栈让 `waitUntilScheduled` 提前返回前，fence 要先按命令缓冲覆盖离屏中间 pass。
- `unixnu` → `0c1bac3`（macOS VM、IPSW 下载；`c34f018` Turnip 跨 pipeline cache 共享着色器可对照到 PanVK 冷启动）、`UniXNU-sheng` → `6880068`（数字化仪属性）、`UniXNU-j716f` → `c91d5cd`（文档/电源探针）、`UniXNU-cupid` → `6ea9884`（SM8450 UFS）、`viva-gpu` → `ae12bec`（BO 映射须在 GEM_CLOSE 前解除）、`mesa-panfrost` → `d4d193a`（仅 CI）、`Mu-Silicium` → `fb4efb3`。HakiOS 两仓、Ken-u 两仓、AdrenoMetal 无新提交。

## 2026-11-16 上游新提交与新参考仓

全部参考仓已 fetch（工作检出不动），`work/references/lock.json` 已更新。

### 新提交

- `AdrenoMetal`：`main` → `9f6a887`（纹理优化策略跨桥保留、函数缺失报错、后台着色器预热 `PrimeShaders.h`）。分支 `origin/fix/main-consumer-optimizations-555b`（`402b4e4`）带 `bridge/patches/0046-main-optimizations-on-development-555b13d5.patch`。**已核对，不是新优化**：它是打在干净 `555b13d5` 上的累积补丁，内容等于本机新栈已用的 `0002`–`0041` 十二个补丁（其中 10 个可在 0046 树上原样反向应用），与 `work/metal-ios-m2v555/m2v` 的差异只有 `lower/arith/{chunk,divide,fma,math,narrow}.rs` 约 33 行的 half 浮点舍入/除法缩放（A740 精度修正）和本机两处改动。不涉及编码/提交路径，未构建、未上板。真正带新运行时的是分支 `origin/fix/main-runtime-development-d923`（`1a241f2`）：`bridge/patches/0045-main-runtime-on-development-d9236a8a.patch` 是上游自己做好的、打在 metal2vulkan `d9236a8a`（RUNTIME 2342，含 2261/2268/2293/2302）上的累积消费补丁，`fix/sync-development-d923` 另有 `0044-unixnu-runtime-on-development-d9236a8a.patch`；升级新栈时直接用它，不必像 `7ef17497` 那次手工解冲突。**已实测（2026-11-16）**：构建一次通过，暖缓存 80.4 fps，不高于 `7ef17497` 的 82.1，未启用；见 gpu.md「d9236a8a 升级尝试」。
- `metal2vulkan` `development` → `244fa022`（RUNTIME 2397，+1397）：2302 连续 render encoder 录进同一 VkCommandBuffer、2293/2268 blit/compute 同样合并、2261 commit 不等被占用队列即返回、2379/2380 提交线程 CPU 时间计数。`7ef17497` 升级尝试时还没有这批。
- `linux-panthor` → `aebb727`（v7.4-rc3），panthor 目录差异未读。`unixnu` → `71400b5`、`UniXNU-sheng` → `3469d19`、`UniXNU-uke` → `215a788`、`UniXNU-cupid` → `ab8d7e9`、`ShengUfs` → `9d527ae`：macOS 27、QCA 蓝牙跟踪、UFS 介质标识、文档，与 16.5 线卡点无关。`mesa-panfrost` → `13baeb7` 无 panfrost 改动。HakiOS 两仓、Ken-u 两仓、HelioDarwin、ios-sweet、厂商内核无新提交。

### 新参考仓（2026-11-16 克隆）

| 本地名 | 仓库 | 提交 | 取什么 |
| --- | --- | --- | --- |
| `hakios-xnu-duchamp` | `TheFormidable/hakios-xnu-duchamp` | `6b05fb4` | **同 SoC（MT6897 / Mali-G615）HakiOS 16.5**：`redwood_mtkgpu.c`（GPUEB 上电、CSF 固件、MCU 启动）、`hakios_Panthor.cpp` user client 第一阶段、`redwood_mtkufs.c`。GPU 进度落后于本机 |
| `hakios-device-duchamp` | `TheFormidable/hakios-device-duchamp` | `9014076` | `mtkloader/mtkgpu.h`（MFG/GPUEB/SPM 寄存器图与只读探针顺序）、`docs/porting-mt6897.md`（CPU 频率表、HS-G4、与本机公开仓的地址核对） |
| `tb375fc-linux` | `u0n0u/tb375fc-linux` | `a887fcc`（depth 1、稀疏检出） | **本机主线 Linux 7.2**：MT6897 scpsys 电源域 + GPUEB（`c5c79f641`）、mfgcfg 时钟（`a85293bd3`）、mt6685/mt6375 充电、`mt6897.dtsi` / `mt6897-lenovo-tb375fc.dts`（SPMI 上 mt6363/mt6368/mt6685）。显示、音频、摄像头它未做 |
| `hakios-xaga` | `lizi600jin/hakios-xaga` | `687f9d6` | MT6895 + MT6368 HakiOS 16.5：`docs/headset-wip/findings/` 下 `AUDIO-PATH-MINIMAL.md`（MT6368 上电与内置正弦发生器验证）、`MT6368-HP-SEQUENCE.md`、`TRIAL-709-MT6685-SID9-READ.md`、`pmif-shared.c/.h`（裸机 SPMI PMIF）、`GPUEB-IPI-PROTOCOL.md`。GPU 落后于本机 |
| `hakios-x6739` / `hakios-beryl` | `Xia-s-Projekt/hakios-x6739` / `aditya-dumps/hakios-beryl` | `9eeec2d` / `2fccec0` | MT6893 / MT6855 的 HakiOS 移植（亮度、触控排错文档）；优先级低 |
| `lenovo-mt8792-modules` | `lenovo-mt8792-devs/android_kernel_lenovo_mt8792-modules` 分支 `lineage-24.0` | `60283c0` | 本机 LineageOS 24 厂商模块，与 `kquieter-debug/android_kernel_modules_tb375fc` 互补（键盘盖 `keyboard_tn` 等） |

### 按能力取用补充

本机 LOS FDT（`work/evidence/gpu-g0-20261111T024806Z/los.dts`）：4 个 `awinic,aw883xx` 功放、`mediatek,mt6368-sound`、`mediatek,mt6897-sound`（AFE）、`mediatek,mt6685-rtc`、`mediatek,bt`。

- **硬件 RTC（2026-11-16 已接入启动校时）**：实际读取固定厂商 `mtk-kernel-modules-6.1@1bcac497` 的 `drivers/rtc/rtc-mt6685.c::__mtk_rtc_read_time()` / `mtk_rtc_write_trigger()`、`include/linux/mfd/mt6685/{rtc,registers}.h`，以及 `hakios-xaga@687f9d6` 的 `pmif-shared.c` / TRIAL-709。本机 FDT 确认 SID 9 / base `0x580`；移植 MCLK/32K 门控、16 位 RELOAD/WRTGR、回绕重读和 1968 年偏移，独占启动阶段 SWINF2 后接 `clock_set_calendar_microtime()`。本阶段已重新 fetch：厂商远端 `fe0672bf5dc6`，这三个 RTC 文件无差异；xaga 无新提交，固定检出不动。实现及离线实测见 [daily-use](daily-use.md#硬件-rtc-启动校时2026-11-16)。
- **音频**（2026-11-16 接续已 fetch，HakiOS `a962798` / Lenovo `60283c0` 无新提交）：实际采用 Lenovo `aw883xx_bin_parse.c` / `aw883xx_device.c` / `aw883xx_pid_2049_init.c` 的 ACF 目录、Music 三段、DSP 字节序与 OSC RAM 时钟；4颗寄存器和DSP全读回通过。AFE 下一步对照 `mt6897-afe-{clk,pcm}.c`、`mt6897-dai-i2s.c`、`mt6897-misc-control.c`、`clk-mt6897{,-adsp,-peri}.c` 与 `mtk-scpsys-mt6897.c`；本机 FDT 指定 I2S4 四槽。现已采用 `mtk-afe-fe-dai.c` 的DL0地址/S16LE配置并实机打通DMA，用户态直接复用当前基线 `hakios.audio.c/.h` 的sink/音量ABI及根卷现成 `HakiosAudio.driver`；Apple `com.apple.mediaserverd.plist` 确认AudioSession/AudioQueue服务属该守护进程，精简jobs需补加载。功放是 AW883xx（I2C + I2S），不是耳机通路。`hakios-xaga` 只借 MT6368 上电、26 MHz DCXO 前置和 PMIF；AFE 与功放对照厂商 `sound/soc/mediatek/mt6897`、`lenovo-mt8792-modules`，上层仍按 `hakios-xnu-mtk-new` 的 `redwood_audio.c` / `audio_plugin.c`。
- **GPU 调频（2026-11-16 已做）**：实际采用 `UniXNU-sheng@3469d19 package/GpuPowerProbe.cpp` 的 gpu-dcvs 规则（含 `abfc15a`）与 `linux-panthor` `panthor_devfreq.c` 的忙/闲记账；换档沿用本机已有的 GPUEB `CMD_COMMIT`。进一步参考：`tb375fc-linux` 的 GPUEB 电源域、`hakios-xaga` 的 `GPUEB-IPI-PROTOCOL.md`、`hakios-device-duchamp/mtkloader/mtkgpu.h`，配合 UniXNU-sheng `abfc15a`。
- **自动旋转、相机**：本轮未找到新参考；FDT 里没有直连加速度计节点，传感器在 SCP 后面。

## 2026-11-18 复查：同机 Linux 有可直接借鉴的蓝牙、麦克风实现

新固定 [blackmallangcow/buntos-TB375FC](https://github.com/blackmallangcow/buntos-TB375FC) `11e37ff30ab187f21bd2e6646da6a09dba07573e`（`work/references/buntos-TB375FC`）。它是 **TB375FC / MT6897 同机** Linux 实现，与此前锁定的 `u0n0u/tb375fc-linux@a887fcc` 不同。README 和 `docs/tb375fc/bringup-checklist.md` 有 AirPods、BLE 键盘、内置麦克风和 s2idle 实测。具体移植入口（补丁在 `kernel/tb375fc/patches/`）：

- **蓝牙（优先）**：LOS 确认 `bt_drv_6897.ko`、A-die **MT6637 / soc7_0**。buntOS `0085/0086` 是 BEIF（共享内存双 ring + 门铃 + IRQ）里的 H4，`0088/0190` 记录 Wi-Fi 仍在线时的 BGF/MCU 生命周期、休眠后拿不回 ownership 的现象与当前取舍。板级交叉核对 Lenovo 模块的 `bt/mt66xx/btif/btmtk_beif{,_plat}.c`、`platform_6897.h`。HakiOS `c36d664` 的 `redwood_mtkbt_skel.c` / `redwood_btsk.c` / `RedwoodBluetooth.cpp` 用于 iOS 16.5 接口，不照搬 MT6631 的 STP 字节流；iPad 的 bluetoothd hook 先核 UUID。先复用现有 CONNSYS Wi-Fi 上电，实测 HCI Reset/版本等六项，再接 bluetoothd，测 BLE 扫描和 Wi-Fi HTTPS 共存，最后做配对/音频。LOS 取证：`work/evidence/bluetooth-reference-20261118/`。
- **麦克风、扬声器**：`0162/0163` 是 MT6368 模拟采集 + MT6897 AFE / machine driver（含链路相位校准）；同机验证 AIN0/2/3，试听选 AIN0，UCM 用 48 kHz、2 声道。先跑 AIN0→AFE capture DMA→PCM，再接 CoreAudio 输入。功放保护可对照 `0164–0167` 的喇叭 ID、低电量限幅、阻抗未知时限制音量；耳机/Digital Mic 不在 `0162` 范围。
- **显示/低功耗**：`0197` 在同机复现 CPU idle 唤醒延迟导致双 OVL 过早发 flip、下半屏粉帧；改成提前写、等两路确认工作寄存器已载入再退役旧表面。若本机后续开 idle 后出花屏，先借其完成判据，不重启 GCE 取指线。buntOS 的 s2idle 尚非深睡，维持显示域及 BT MCU 的做法主要当作故障对照；`0206–0208` 可参考 RTC 闹钟/中断，RTC 写回仍看厂商驱动。
- **旋转/相机**：LOS 已识别 `icm4n607_acc/gyro` 和 `game_rotvec`，加载 `scp.ko` / `sensorhub.ko`；从 Lenovo 模块 `drivers/misc/mediatek/{scp/rv,sensor/2.0}` 查 SCP/IPI 和 `hf_manager`，首验三个轴及横竖屏阈值。新增 [LOS 设备树](https://github.com/LosSantosPro/android_device_lenovo_TB375FC/tree/5a808ef00ab0) 与 [vendor 清单](https://github.com/LosSantosPro/android_vendor_lenovo_TB375FC/tree/f057b45d99e8) 可查 Camera HAL/模块，连到 Lenovo `drivers/media/platform/mtkcam` 的 SENINF/ISP；先核实前后 sensor IDs 再做 RAW 首帧。buntOS 明列相机未做，没有找到同机非 Android 可用相机/旋转实现。

**既有仓**：HakiOS MTK/MT6768、duchamp、Lenovo 模块、rodin 和 Ken-u 无新提交。AdrenoMetal `cc0a4e8` 含 `6e80735` R2507 累积集成（基于 `46e7cc96`），`d2e5c3f` 提供提交分段和 pipeline eviction 计数；metal2vulkan `053e789a` 含 R2404 同 target render-pass 合并、R2423 compute bind-state 复用及后续调度改动。先借分段计数流，再用独立插件做同场景 A/B（旧栈约 94 fps，旧三次新栈仅 80–82 fps），不换默认。ShengNovatekTouch `4d6133c` 有无触摸时跟随参考/空闲重校准，UniXNU-sheng `c8f92b2` 记录热漂验证、`002ad09` 是 Wi-Fi 睡醒恢复（Qualcomm；只借流程）。HelioDarwin `89a52b1` 有触控 slot 解码及 GPU 计时拒绝时继续出图；Xaga `2fbc0c0` 为 UFS READ(10)，均不挡当前主线。linux-panthor 拉取失败（bad pack header）；GitHub 路径查到 MMU/cache 顺序修复 `9a96e169c926` 等，未据此更新固定检出。

**2026-11-19 Mesa 复查**：`mesa-panfrost` 已 fetch 至 `788dde663df1`，固定检出不变。`1fe05a7`（CSE 移到 load/store 向量化前）与 `aa0c651`（小常量及 2 的幂次 `fpow` 改为乘法链）可无 fuzz 回移，先独立测 GPU 耗时；`a2de331` 在其他子队列也依赖 VT 时保留 VT 自等待；提交说明指出旧栈的 Vulkan render pass 不会走到该依赖组合，修复随出现在 compute 子队列的 GS/XFB 路径引入，留待整栈更新，不单独上板。`8e0f6be` / `596ae46` 是 uTrace 分配及空指针修复，留作重新启用 uTrace 时参考。

