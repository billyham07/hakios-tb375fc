# 16.5 线联网：Wi-Fi 评估与 USB 设备通道（2026-11-10）

## Wi-Fi 芯片与路径（LOS 只读查看）

- SoC mt6897（`ro.hardware` mt8792）。Wi-Fi 由 SoC 内集成的 **CONNSYS** 提供，DT 节点 `/wifi@18000000`（`mediatek,wifi`），没有独立的 SDIO/PCIe Wi-Fi 芯片。
- LOS 加载的模块：`wlan_drv_gen4m_6897`、`wmt_chrdev_wifi_connac2`、`conninfra`、`connfem`、`connscp`、`connadp`，以及 BT/FM/GPS 同族模块；固件 `soc7_0_ram_mcu_1*_1_hdr.bin`、`soc7_0_ram_bt_*`、`wifi.cfg`、`conninfra.cfg`；`wlan0` 在 LOS 下正常工作。
- 本地参考里**没有** gen4m/conninfra 源码：`mtk-kernel-modules-6.1` 的 connectivity 目录只有 power_throttling。hakios-mt6768 的 MTK connsys Wi-Fi 也只有计划，没有实现。HakiOS 现有的 Wi-Fi 栈是 Qualcomm WCN6750，不能复用。
- 结论：原生 Wi-Fi 必须移植 conninfra、WMT、gen4m 和固件下载，并接入 HakiOS 的 `hakios.net` 链路 API，属于多周的工作，而且要先拿到 MTK connectivity 源码。现在不做。
- 通过调试通道代理网络也不可行：iPadOS 运行时 LOS 不在跑，UFS 日志只能在返回后读取，没有实时通道。
- **选定 USB 设备通道**：SSUSB（MTU3）走 USB 2.0 设备模式，路线是 EP0 → bulk → CDC-ECM/NCM（或自定义 bulk 协议）→ `hakios.net` en0。

## SSUSB 由 LK 留下的状态（`20261109T201133Z`，tbusb=3，只读）

- 时钟：`clk_cfg_7=0x01010101`，usb_sel 与 ssusb_xhci_sel 均开启；`perao1_cg=0`，frmcnt 开启。
- IPPC：设备端已上电（`pw_ctrl2=0`），`pw_sts1=0x1013d0f`（PLL 稳定、复位已释放），`u2_ctrl_0p=0x48`。
- MAC：`device_conf=0x2000000`（地址是 LK 留下的 2），`power_management=0x60a1`（SOFT_CONN 关、HS_ENABLE 开），`misc_ctrl=0x80000003`（VBUS 强制有效）。
- **xsphy u2port0（0x11e40000）**：`dtm0=0x2be00d4`，即 LK 退出时的 savecurrent 状态，FORCE_SUSPENDM、DP/DM 下拉、XCVRSEL 和 TERMSEL 都被强制。正因如此，只打开 SOFT_CONN 时主机完全看不到设备（`20261109T202209Z`：resets=0，主机 dmesg 无连接事件）。

## 已通：XNU 内 USB 2.0 设备枚举（`20261109T203147Z`，tbusb=5）

代码在 `devices/tb375fc/drivers/usb/tb375fc_usb_probe.h`，由 wdt 驱动 include，同时由构建脚本同步进 xnu-src `bsd/dev/`。

启动步骤：
1. 复现 xsphy 的 `u2_phy_instance_init`、`power_on` 和 `set_mode(DEVICE)`（FORCE_IDDIG|RG_IDDIG，VBUSVALID|AVALID）。
2. 在 IPPC U2 端口强制 device IDDIG，关闭 USB3_EN，打开 HS_ENABLE。
3. 设置 SOFT_CONN|SUSPENDM，然后每 0.2 ms 轮询一次 EP0（不用中断）。

结果：
- wo4 枚举出 `1209:0001 HakiOS "TB375FC iPadOS"`，**High Speed 480 Mbps**，描述符与 `lsusb -v` 完全一致，SET_ADDRESS 和 SET_CONFIGURATION 都成功。
- vendor IN 请求 0xF0 三次都读到 `TB375FC iPadOS XNU uptime=95s setups=13 resets=2` 之类的状态行。
- 内核计数：resets=2，setups=15，stalls=2（主机查询 device_qualifier 和 BOS 时按预期 stall），bad=0。
- 设备在 tbusb_until 到点后断开，主机 dmesg 记录 disconnect，随后整轮正常返回 LOS。

说明：
- 主机侧只用 `work/usbnet/host-watch.py`，它只读 sysfs，用 usbdevfs 发控制请求；vendor class 设备不会绑定任何主机驱动，wo4 的网络配置没有改动。
- 保存的 msgbuf 只覆盖返回前约 60 s，所以摘要（寄存器前后快照、事件序列）放在断开时一次性打印。
- boot-args：`tbusb=5 tbusb_at=60 tbusb_until=335`。

## 已通：PIO bulk 端点、回环与实时内核日志流（2026-11-10，tbusb=6）

**设备端**（同一个头文件，level 6）：
- 描述符：vendor 接口，三个 bulk 端点：EP 0x01 OUT 和 EP 0x81 IN（回环/source/sink），EP 0x82 IN（实时 msgbuf）。
- **PIO 模式**，不用 QMU/DMA：
  - TX 和 RX 的 CSR0 写最大包长 512，不置 DMAREQEN。CSR1 写 slot 2、类型 bulk；CSR2 写 FIFO 地址和段大小 9（512 B）。
  - 每个 TX 端点占 3 个 slot，即 3×512 B，所以 EP1 TX 在 FIFO 地址 0，EP2 TX 在 2048；RX EP1 在 0。
  - 数据端口是 `0x300 + ep*0x10`。参考：旧 mu3d 驱动（`android-mtk-3.18 ssusb/mu3d`）的 `mu3d_hal_write_fifo`、`mu3d_hal_read_fifo` 和 `mu3d_hal_ep_enable` 的非 QMU 分支，以及 mtu3 的 `mtu3_config_ep`。
- 实测的寄存器语义：
  - `RXnCSR3[31:16]` 是收到的字节数（13 字节包读出 0xd0000）。
  - **TXPKTRDY 写入后立即读回 0**（只要还有空 slot），**真正的忙标志是 FIFOFULL（bit 25）**。用 TXPKTRDY 判忙会覆盖 FIFO：`205359Z` 中 source 测试出现 8183 处序列错误，日志也在主机没读的时候被「送出」。
  - EP0 的 TX/TX_END 要等到看见 EP0ISR 才推进，与 mtu3 `mtu3_ep0_isr` 的顺序一致。否则短的控制 IN 偶发超时：`205359Z` 和 `210135Z` 各 1 到 2 次，`210929Z` 为 0。
- 由主机用 vendor OUT 0xF2 开启 bulk 引擎，wValue 0x100|模式：0 回环（16 KiB 环形缓冲）、1 source（递增的 32 位计数）、2 sink；再或上 0x10 打开 msgbuf 流。
  - msgbuf 流先发整个缓冲区，再跟随新写入的内容，跳过 NUL；被追圈时计入 ovf。
  - vendor IN 0xF3 读统计，0xF4 读寄存器诊断。
- 轮询：有 bulk 工作就不 delay，空闲时每 20 µs 一次；断开时打印全部统计。

**主机端**：`work/usbnet/host-bulk.py OUTDIR [秒]`。
- 纯用户态：ctypes 调 usbfs ioctl（CONTROL、BULK、CLAIMINTERFACE）。vendor class 设备，没有内核驱动绑定，不创建网络接口，不改 wo4 的网络配置。
- 输出 `bulk.log`、`result.json` 和 `kernel-stream.log`。

**结果（`20261109T210929Z`，第 4 轮，全部正确）**：

| 测试 | 结果 |
| --- | --- |
| 回环 | 309 次传输（1 B 到 12000 B，含 511/512/513 边界和 200×8 KiB），2.22 MB，**全部逐字节一致**；同步往返 4.96 MB/s（每个方向） |
| source（设备 → 主机） | 16 MiB，**14.3 MB/s**，序列错误 0 |
| sink（主机 → 设备） | 16 MiB，**7.6 MB/s**；设备计数 rx=18997236 B 与主机发送量一致 |
| 实时 msgbuf 流 | 171180 B，1609 行，从约 30 s（缓冲区起点）一直到 333 s；设备计数 171180 = 主机收到 171180，ovf=0；devloop 保存的 xnu.log 中 334 s 以前的 15 行全部出现在流里。**iPadOS 运行时就能实时看内核日志，不必等返回 LOS**，覆盖范围也比只保留最后约 60 s 的 msgbuf 尾部大得多 |
| EP0 | 6 次 vendor 请求全部成功，0 次超时 |

各轮（每轮都自动返回 LOS 并恢复，约 390 s）：
- `20261109T204529Z`：bulk 引擎配置后立即运行，控制 IN 超时，主机脚本中止。
- `205359Z`：改为主机门控并加诊断后 PIO 可用，但 TX 用 TXPKTRDY 判忙（source 有 8183 处序列错误，回环超时）。
- `210135Z`：改用 FIFOFULL 判忙、EP2 FIFO 移到 2048 后，回环、source、sink 都正确，剩 EP0 偶发超时。
- `210929Z`：EP0 按 EP0ISR 推进后全部通过。

## 常驻控制（2026-11-10）

`--resident` 取消内核定时退出，`tbusb_until=0` 表示持续运行。主机调用 `bin/tb375fc-usb-control.py status` 查看状态、`return` 有序结束；`devloop --resident` 负责持续日志、心跳监视和返回后的恢复。首次配置后的 Wi-Fi/校时由设备自行完成，见 [wifi](wifi.md)。

| EP0 vendor 请求 | 作用 |
| --- | --- |
| OUT 0xF9，wValue=0x4c4f | 在返回线程停止驱动、恢复硬件、卸载 Data，再回 LOS |
| IN 0xFA | 返回 uptime、resident、stopping，供主机监视 |
| IN 0xF7 | Wi-Fi 会话状态 |

USB poll worker 自行更新内核健康时间；常驻时线程卡住超过 30 s 就停喂 TOPRGU。该判断不依赖 USB 线是否连接，拔线不会自行结束健康的 iPadOS。

## 默认开启的实时日志 + devloop 采集 + 空闲时睡眠（2026-11-10，`211935Z`）

- **默认开启**：主机一配置设备，就打开 bulk 引擎和 msgbuf 流（模式 0x10，回环也就绪）；`tbusb_log=0` 可以关掉。`work/datavol/build-cand.sh` 的默认 boot-args 现在带 `tbusb=6 tbusb_at=10 tbusb_until=340`。
- **devloop 采集项**：`bin/devloop.py` 在重启前启动 `bin/tb375fc-usb-logcap.py`（纯用户态 usbfs，不绑定驱动，不建网卡），把 EP 0x82 的数据写进轮次目录的 `usb-stream.log`；回到 LOS 后终止采集，摘要写入 `usb-stream.log.json` 和 `result.json` 的 `usb_log`。`--no-usb-log` 关闭采集（例如要用 `work/usbnet/host-bulk.py` 做测试时，因为两者会争同一个接口）。
- **不再忙等**：每次轮询读取 EPISR/U2 中断状态寄存器（已置位的状态标志），EP1/EP2 TX 和 EP1 RX 的状态位通过 EPIESR 打开。有标志或端点有工作时按 20 µs 步进自旋；约 4 ms 没有任何标志/工作，就改成 `IOSleep(1)`，让出 CPU 核，每 1 ms 醒来检查一次标志。还没有接 GIC 中断（SPI 160）。
- 实测：
  - `211935Z`（默认配置加采集）：SpringBoard 正常，124 s 主屏，设置 → 显示与亮度 → 深色仍选中，主屏仍是深色（本轮 seq 0–3 截图；`--all` 还会拉出共享区里前几轮留下的旧图）。
    - 采集 183515 B、1778 行（内核时间 29.9 s 到 337.0 s），等于设备计数 log=183515，ovf=0；设备在 uptime 45 s 出现。
    - 循环计数 spins=105307（约 2 s 自旋）、sleeps=255610（约 255 s 睡眠），即这段时间约 99% 在睡眠。
  - `212721Z`（同一候选，host-bulk 回归）：回环 309/309 全部一致；source 10.7 MB/s（之前 14.3），sink 6.9 MB/s（之前 7.6），序列错误 0。吞吐略降，可能是传输间隙进入了睡眠；可以调高进入睡眠的门槛或接真正的 IRQ。

## 吞吐找回、自适应等待、GIC 中断尝试（2026-11-10）

- **吞吐「下降」的真正原因**：不是睡眠，而是测试时刻不同。默认配置改成 `tbusb_at=10` 后，host-bulk 在 uptime 约 45 s 就开始测试，那时系统还在开机、负载很重；之前的 14.3 MB/s 是在 uptime 约 95 s 测的。
  - 证据：新增 vendor IN 0xF5（循环计数），source 和 sink 测试期间 waits 增量为 0。
  - 同一候选只把测试推迟 50 s（`host-bulk.py OUT 400 50`，`20261109T220356Z`）：**source 15.8 MB/s**（反而高于原来的 14.3），sink 7.7 MB/s，回环 5.1 MB/s（309/309 一致）。
- **热路径精简**（`214938Z` 起）：
  - EPISR 一次读、一次 W1C；TXCSR0 直接写 `512|TXPKTRDY`，不做读-改-写（这个 SoC 上 MMIO 读很慢）。
  - 每趟最多连发 3 个 TX slot；流式传输期间 EP0 和总线复位只在每 8 趟处理一次。
  - LV1ISR/PHY 诊断采样改为每 1024 趟一次；EP1/EP2 的 EPIESR 位只在 `tbusb_irq=1` 时打开。
  - 开机期间测得的 source 从 9.5 提到 11.7 MB/s（`214129Z` → `214938Z`）。
- **自适应等待**：没有工作后先按 20 µs 步进自旋 `tbusb_spin` 次（默认 2000，约 40 ms），之后用 `assert_wait_timeout` 每次等 1 ms；一有活动就回到自旋。
  - 默认轮 `221049Z`：spins=780881（约 16 s）、waits=234659（约 235 s），约 94% 时间在睡（门槛为 200 时是 99%），代价可以接受。
- **GIC SPI 160（INTID 192，电平）**：用 `gic_v3_spi_attach()` 挂上（中断处理只做 LV1IECR 静默 + `thread_wakeup`，线程阻塞前再重新打开 LV1IESR）。
  - `20261109T213722Z` 失败：主机第一次 GET_DESCRIPTOR 超时（`device descriptor read/64, error -110`），约 44 s 时 cpu 4 走 panic 路径返回 LOS（「psci: cpu 4 ends the system」）。panic 文本没有进日志：loader 日志尾部里的内核消息是乱码，flight record 魔数不对。
  - 代码保留在 `tbusb_irq=1` 后面，**默认关闭**。根因已查明，见下一节。
- 默认轮 `221049Z`：SpringBoard 在 123.5 s 进主屏，设置 → 显示与亮度 → 深色仍选中，主屏仍是深色（seq 0–3）；usb-stream.log 183660 B、1780 行（29.9 s 到 336.8 s），与设备计数一致，ovf=0。

## panic 文本进崩溃记录，GIC SPI 160 根因（2026-11-10）

- **panic 文本**（`devices/tb375fc/patches/m4-panic-text.patch`，作用于 `osfmk/arm64/loader_return.c`，构建脚本按标记 `loader_log_panic_text` 幂等打补丁）。
  - 根因：返回日志的 panic buffer 段原样拷贝 `debug_buf`，里面有二进制头，文本后面还跟着二进制数据（stackshot）；stage0 只保留 console 和日志最后 8 KiB，结果留下来的全是二进制（`213722Z`）。
  - 改法：只取可打印字节，放两份：在 `--- kernel message buffer ---` 前放 3 KiB（落在 console 段尾部），在日志最末放 7.5 KiB（含回溯）。两份都用 `--- panic text ---` / `--- end of panic text ---` 包住。正常返回没有 panic buffer，不受影响。
  - 验证 `20261109T222058Z`（故意 panic，`return_panic=1`，330 s 时触发）：xnu.log 里有完整的 `panic(cpu 1 ...): return_panic: the panic that was asked for`、boot-args、各核 PC/LR 和回溯；393.6 s 自动回到 LOS 并恢复。
  - 关于 flight recorder（misc LBA 128）：panic 时它的线程已经停了。panic 能回到 loader 时 DRAM 里的返回日志就是崩溃记录；直接死机或看门狗复位时仍然只有 flight record。
- **GIC SPI 160 根因**（`20261109T222930Z`，`tbusb_irq=1`，和 `213722Z` 配置相同，75 s 回到 LOS）：`panic(cpu 0): gic: SPI attach outside rtclock return contract @gic_v3_irq.c:251`。
  - devloop 的定时返回（`tb375fc,rtclock-return`）有一份约定：**不写 distributor**（`dist-writes=0`），PMR=0x90，只放行定时器 PPI27 和两个 SGI；任何 SPI 都会 panic（`unexpected IRQ in rtclock return`）。约定的目的是让 stage0 把 GIC 原样交还给 LK/LOS。
  - 所以在这种模式下，SPI 的打开、路由、优先级都要写 distributor，路由/静默/唤醒这几项检查还没轮到就先被约定挡住了，问题不在这几项。
- **现状**：新增 `gic_v3_spi_attach_allowed()`（`patches/m4-gic-attach-allowed.patch`）。`tbusb_irq=1` 时驱动先问它，不允许就打印 `irq refused: rtclock-return contract (dist-writes=0); adaptive wait instead`，继续用自适应等待，不再 panic。
  - 验证 `20261109T223142Z`（默认参数加 `tbusb_irq=1`）：44 s 拒绝 attach，SpringBoard 主屏、设置正常，深色模式保持；usb-stream 184083 B、1784 行，ovf=0；390.6 s 回到 LOS。
  - 默认候选：`work/artifacts/tb375fc-m4-ipados-default3-20261109T223900Z`（`tbusb_irq` 关闭）。
- **使用 SPI 160 的实现路径**（自由区内可直接迭代）：先扩展返回状态保存/恢复：
  - stage0 在进入时快照 SPI 160 的 distributor 状态（ISENABLER 位、IPRIORITYR、ICFGR、IROUTER、pending/active），返回前恢复；
  - XNU 侧的优先级必须能通过 PMR 0x90（DS=0 时非安全侧写入的优先级会被换算）；
  - `gic_irq_handler` 和 quiesce 要放行并清理这个 SPI。
  - 这会改动已经验证过的「交还 LOS」路径。现在的自适应等待约 94% 时间在睡，所以这一项优先级不高。
  - 同日补记：上面这条 stage0 路径实际走不通（Kimi 版两轮失联），改用下面的内核路径实现。

## 常驻模式下 SPI 160 中断已通（2026-11-10）

- **GIC**：`m4-resident-gic.patch` 只在常驻时（`tbresident=1` 且没有定时返回）生效。允许挂接 SPI，PPI/SGI 优先级保持 0，PMR 0xff 只校验高 4 位（DS=0 时 NS 读回的是移位值）。每个 SPI 挂接时保存原优先级、配置和路由，`gic_v3_irq_quiesce()` 在每条返回路径上恢复并保持关闭。stage0 不改。限时模式仍拒绝挂接。
- **中断源**：上游 `mtu3_irq()` 里，EPISR（EP0 和 PIO 端点）走 **BMU_INTR（bit 0）**，**EP_CTRL_INTR（bit 5）只对应 `U3D_DEV_LINK_INTR`（0x854，速度变化）**。入口时读到 LK 留下的 `dev_link_intr=0x1 enable=0x1 lv1ier=0xff`。之前启用的是 EP_CTRL|MAC2，电平线一直拉高：每次等待都立即被唤醒（约 3.4–7 万次/s），其中 EPISR&EPIER=0（`20261110T124137Z`）。现在等待时启用 BMU|MAC2，开局对 0x854 做一次 W1C（同 `mtu3_intr_status_clear()`）：300 s 内 460 次中断，全部对应真实事件（`130411Z`）。
- **吞吐**（`131025Z`，uptime 约 95 s，与轮询基线 `220356Z` 同一时刻）：回环 5.42 MB/s（基线 5.1），source 16.2 MB/s（基线 15.8），sink 8.3 MB/s（基线 7.7），309/309 一致，序列错误 0。
- **默认**：常驻模式下 `tbusb_irq` 默认为 1（启动参数可覆盖）；限时模式挂接被拒，回到自适应等待。

## 下一步

1. ~~Bulk 端点、回环和日志流~~（已通，见上）。可选：把 msgbuf 流改成开机默认打开、给 devloop 加一个「实时日志」采集项；用 EP0ISR 或 EPISR 代替忙等，降低 CPU 占用；需要更高吞吐时再上 QMU。
2. CDC-ECM/NCM 加 `hakios.net` en0 链路驱动。主机 `cdc_ether` 会自动出现一个 usbX 接口，给它配 IP（以及 NetworkManager 是否自动接管它）属于**改动 wo4 主机网络**，需要用户先确认。不配 IP 的替代方案：主机用户态通过 bulk 隧道转发。
3. 之后再做 shell 或 SSH。
