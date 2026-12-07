# TB375FC 已确认硬件事实

这里只保留当前移植直接使用的稳定事实。完整取证和推导过程见历史归档及 `work/evidence/`。

| 项目 | 当前事实 | 使用边界 |
| --- | --- | --- |
| SoC | MT8792 / MT6897 | 不按 MT6768/MT8183 套用平台代码 |
| DRAM | 8 GiB，物理范围 `0x40000000`–`0x23fffffff`；LOS `MemTotal=7858128 kB`（7.49 GiB） | stage0 交接 4 GiB 连续窗口；XNU 扩容候选实机识别 7.40 GiB |
| 入口 | Non-secure EL1，MMU/缓存关闭；Linux 是 GenieZone 客户机 | 实机采样支持；不等同于完整固件权限 |
| CPU / timer | 首次入口为 Cortex-A510 引导核，CNTFRQ 13 MHz | 当前 bring-up 单核 |
| GIC | GICv3；GICD `0x0c400000/0x40000`，GICR `0x0c440000/0x200000` | cp50/cp51 已实机验证限定路径 |
| GIC 安全视图 | GICD_CTLR `0x12`，DS=0；NS 的 Group/Modifier 读取为零 | 隐藏 Secure 分配不可由 NS 路径读出或恢复 |
| GIC EOI / IRQ | cp21 和已记录普通 rtclock 实机入口 ICC_CTLR_EL1=`0x88402`，配置为 `0x88400`；最近新增显示取证轮普通时钟进入/完成均为 23 次并恢复 | 仅已验证单核短时路径；不代表所有启动的入口值或通用 GIC 上下文切换 |
| 最小用户态 | 实机普通 rtclock、Darwin 22.5.0、PID1/UID0 hello 与定时返回 LOS 通过 | RAM disk 最小用户态，无物理显示或完整 iPadOS 用户态 |
| UFS | 控制器 `0x112b0000`；`misc` 位于 LUN2，从绝对 LBA8 开始，512 KiB | LK 交接时 HCE 已关闭；绝对 LUN LBA 不是分区内 LBA |
| USB device controller | Android UDC `11201000.usb0`，sysfs 驱动 `/sys/bus/platform/drivers/mtu3`（2026-11-08 实读） | 是 MTU3，不是 DWC3；进入 XNU 后尚无已验证的 USB 数据/网络通道，不能沿用 Android ADB |
| misc 通道 | 分区内偏移 448–512 KiB = 分区内 LBA112–127 = LUN2 绝对 LBA120–135（4096 字节块） | 设备 `/dev/block/by-name/misc` 请求/尾区恢复都从 `seek=112` 开始；只按白名单操作 |
| Linux Image | LK 加载/入口 `0x40000000`；原 DTB `0x47c80000` | 新载荷仍需检查内存布局 |
| boot | Android boot header v4，`boot_a` 64 MiB，独立 `init_boot` / `vendor_boot` | 不使用 G85 v2/32 MiB 工具假设 |
| 显示方向/面板 | LK/DRM 2944×1840；Android 逻辑尺寸 1840×2944；LK 选择 BOE `nt36532_dsi_vdo_144hz_boe_lcm_drv` | 不用逻辑方向推定 scanout；型号/atag 不证明当前刷新率 |
| 显示保留内存 | `[0xfc16f000,0xfffff000)`，大小 `0x3e90000`，LK/FDT/当前 iomem 一致 | OVL DMA 数值落入该区不等于 CPU 可写所有权；PA/IOVA 尚未闭环 |
| OVL 配置快照 | 本次实机读回 8 实例/191 配置字；两侧首实例 SRC_CON=3，L0/L1 CON=`0x21ff`、pitch=`0x2e00`，源窗口 1483×1840 | 仅交接后、XNU 前瞬时配置；右侧地址偏移 `0x16d4`，不能直接假设 1472+1472 分屏或扫描正常 |
| 新增显示取证 | 一次实机完成 244 次白名单读取/207 唯一地址，含三轮 FLOW/位置/RDMA 状态；全部八个状态字有差分 | 仅本地状态变化，不证明连续扫描、下游裁剪或面板可见；见 [实机记录](experiments/2026-11-06-display-readprobe-device.md) |
| 显示端口转换控制 | 本次交接时左侧 `0x1440c384/0x1440d380=0`，右侧 `0x1460c384/0x1460d380=1`；两侧 `+0x2d0=0`、`+0x8f0=0x00300010` | 精确驱动字段解码为物理 L0/L1 selector=0/0，bit4 属于未启用扩展层；primary 候选缩小到 LARB0/port1 与 LARB20/port1，但不证明整字路由、全部转换级或 DMA=CPU PA；见 [地址链](display-address-chain.md) |
| DSI 资源 | DSI0 `0x1400d000/0x1000`，DSI1 `0x1420d000/0x1000`；FDT 声明 dual-dsi-slave | 资源地址不是寄存器语义/可访问性证明；准入见 [display.md](display.md) |
| 触控 | Novatek，SPI2 `0x11012000` | 未验证裸机协议，不能套用 G85 TD4160 |
| GPU | Mali-G615 MC5，CSF | 不能套用 Mali-G52 Job Manager 驱动 |
| 看门狗 | TOPRGU `mediatek,mt6897-wdt`（兼容 mt6589-wdt），`0x1c00a000`；LK 交接时已启用：MODE=`0x7d`（EN/EXRST/IRQ/DUAL），LENGTH=`0xf000`（约 30 s）；Android 由 `mtk_wdt.c` 喂狗 | stage0 `wdt.c` 必须保留 LK 模式位，只改 LENGTH/RESTART；写 `KEY|1` 会清掉 EXRST_EN，超时后停在 BootROM `0e8d:0003`，需人工长按电源 |
| 显示 framebuffer | LK 交接时 OVL0（`0x14402000`）SRC_CON=3：L0 `0xfc16f000`（logo 底图）、L1 `0xfd647000`（上层，含 Lenovo logo）；pitch `0x2e00`（2944×4），CON=`0x21ff`；右侧 OVL `0x14602000` 用同一缓冲 +`0x16d4` | MMU 关闭时 stage0 直接写这两块缓冲即可显示（实机 2026-11-07），无 GZ 拦截；坐标 x 向右、y 向下，横屏 |
| 屏幕控制台 | XNU 文本输出走 `tb375fc-fbcon`（stage0 `--display-console`），3× 字体 | 21.6 MB framebuffer 只能在 VM 起来后用 `ml_io_map_unmappable` 映射 |
| 按键 | keypad `0x1c00e000`；FDT `hw-init-map` 只映射 bit0=0x72（音量减）、bit1=0xf9；按音量减时 KP_MEM 还会清掉未映射的 9 步距位（`fdfe f7fb dfef 7fbf 00ff`）；SPI170 在 LK 交接时为电平触发（ICFGR 字段 0） | 只看映射位（同 `mtk-kpd.c`）；不要假设 Android 运行时的边沿配置 |
| UFS 分区坐标 | sdc=LUN2，4 KiB 逻辑块；misc LBA 8–135；boot_a LBA 200704–217087（64 MiB）；boot_b LBA 315264 起；mrdump（sdc81）LBA 31170552–31236087（256 MiB，大根卷） | boot_a 候选 59 MiB 处放 4 MiB APFS 根（LBA 215808–216831），在 AVB 哈希之外 |
| CPU / PSCI | 4×A510 `reg` 0x000–0x300（cpu@0..3），3×A715 0x400–0x600，1×A715 0x700；FDT `psci/method=smc`（不是 hvc） | XNU 第二核：cpu1 `reg=0x100`，CPU_ON 用 smc，返回前 CPU_OFF，Linux 之后正常拉起 0-7 |
| 看门狗复位后的 DRAM | 实测 `0x4bff0000`、`0x60000000` 写入的标记在复位后都没保留 | 不能靠 DRAM 环形缓冲做 postmortem；读 no-map 保留区可能直接挂死 |
| 触控 | NT36532 TDDI（cascade，ID `20 00 04 32 65 03`），SPI2 `0x11012000`（mt6985 兼容，软件 CS），GPIO11–14=SPI，复位 GPIO60（LK 交接时输出低），中断 GPIO9；时钟 perao0 bit14 + CLK_CFG_18 spi2_sel 交接时已开；固件主机下载 `novatek_ts_fw_boe.bin` | stage0 FIFO 32 B/包、SCK≈2 MHz：读 ID、240 KiB 主机下载（≈1 s）、触点读取均已实机通过；事件：GPIO9 拉低时读 `0x125800` 64 B，每指 6 B：`(id<<3)|status`、x=b1<<8|b2、y=b3<<8|b4（单位 1/10 像素，范围 18400×29440）、b5 压力；约 7 ms 一帧，INT 保持低期间 IC 反复给同一帧（1–2 ms 轮询时约九成是重复帧，需按解码结果去重）（按经典 12 位格式解码是错的） |
| Fastboot | `fastboot boot` 返回 unknown command；`flash` 可用但约 320 KB/s | 只作恢复兜底，不作 RAM 启动 |
| pstore | 实测重启后未保留请求/日志 | 当前不用于 loader ↔ Android 通道 |
| 当前系统 | 非官方 LOS / Android 16，A 槽，已解锁，ADB root | 回退镜像与当前精确固件配对使用 |

## 内存（2026-11-20）

原来的 4 GiB 是 stage0 为 XNU 早期启动选的连续窗口 `[0x130000000, 0x230000000)`，不是硬件上限。低地址 DRAM 被固件、Wi-Fi DMA 和显示等保留区切开；不能在 boot args 里直接把窗口扩大到 8 GiB。`m4-extra-ram.patch` 保留原窗口，在 XNU 建好 physmap 后映射并释放 9 段共 3486 MiB 的额外 RAM，跳过保留区。`bin/ipados-tb375fc-m3-darwin-build.py` 对 `iPad7,3` 默认启用 `tbextramem=1`；显式 `--args 'tbextramem=0'` 走 4 GiB 路径。

r1 未完成启动验收（`20261120T035202Z`）；r2 修正页表 VM 对象的物理偏移和分段地址检查。实测 `hw.memsize=7950303232`（7582 MiB / 7.40 GiB）；5.5 GiB 匿名内存的 360,448 个 16 KiB 页首尾读回零误差，测试前后均无压缩或换页记录。Metal 冒烟 0 失败，24 手势 119.62 fps，帧间隔 p95 13.904 ms；主动返回 LOS，Data 卸载 460 ms / `error=0`，`boot_a` 与 misc 尾区恢复通过。容量以 64 位的 `hw.memsize` 为准。

重建版 `work/artifacts/tb375fc-m4-extramem-rebuild-20261120T040809Z` 设为默认。完整回归（`20261120T041229Z`）：容量、Metal、4 轮文件读写、跨重启 Data、24 手势 119.62 fps、主屏与设置均通过；息屏/唤醒由背光 `power=0/1 readback=ok` 日志确认，截图读取的是保留帧。Data 400 ms / `error=0`，三路 SPI 恢复 `mismatch=0`，`boot_a` 和 misc 尾区校验通过。返回后 ADB 曾断开，LineageOS 重新启动后直接补拉四张截图，未重跑。证据 `work/evidence/extramem-20261119/full-r2/20261120T041229Z/`，初测见同目录树 `r2/`；复现用 `work/evidence/extramem-20261119/rebuild.sh`。

## 当前构建/证据位置

- 源码版本：`work/sources.lock.json`
- 主机日志：`work/logs/`
- 实机证据：`work/evidence/`
- 当前状态：`docs/status.md`
- 历史详细资源表：`docs/archive/2026-11-06-development-log.md`
