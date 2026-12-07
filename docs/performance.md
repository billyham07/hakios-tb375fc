# 性能、功耗与温控

压缩前全文（2026-11-10 只读调查、逐轮提频/温控/CPU 占用/GPU A/B 明细）：[archive/2026-11-21-performance-full.md](archive/2026-11-21-performance-full.md)。GPU 合成与帧率见 [gpu](gpu.md)。

## 当前默认（2026-11-21）

| 项 | 默认 | 代码 / 开关 |
|---|---|---|
| CPU | A510 / A715 / A715 超大核 **2000 / 2800 / 2800 MHz**；开机 15 s 起每 5 s 升约 300 MHz，55 s 满频（LK 交接为 1300/1300/1200） | `drivers/cpufreq/tb375fc_dvfs.h`，`tbdvfs=1`，`tbdvfs_at` / `tbdvfs_step_s` / `tbdvfs_l/_b/_u` |
| AMP | cpu0-3 E 簇、cpu4-7 P 簇（stage0 ADT `cluster-type` + `patches/m4-amp-topology.patch`） | 编进内核 |
| 温控 | step_wise：实时最热核 ≥85 °C 且未下降 → 每档降 200 MHz（CPU 4 s、GPU 2 s 判决），≥90 °C 降两档；低于 trip−5 °C 持续 15 s 回升一档；≥100 °C 或电池过热 → 恢复 LK 时钟并有序返回 LOS | `drivers/thermal/tb375fc_therm.h`，`tbtherm_trip/_warn/_max` |
| 传感器 | therm_sram 0x00-0x1c 为实时每核温度；0x220-0x228 是 MCUPM 峰值保持（不回落，不能用来判断降温） | 同上 |
| GPU | 按负载 265–1400 MHz（13 级 OPP 梯子，温控从 1400 起降） | `drivers/gpu/tb375fc_gpu.h`，`tbmali_freq`、`tbmali_dvfs` |
| DRAM | DVFSRC 开机 INIT+START，下限随 GPU 负载在 4↔9 档切换（窗口忙 ≥30 % 或 GPU ≥600 MHz 立即到 9） | `drivers/memory/tb375fc_dvfsrc.h`，`tbdvfsrc_auto`、`tbdvfsrc_dram` |
| 充电 | 1500/2000 mA、80/75 % 保护、温控限充 | `drivers/power/tb375fc_batt.h`（[daily-use](daily-use.md)） |
| UFS | HS-G4 x2，32 槽常驻 uncached UTRL + 零拷贝 SG DMA（512 KiB/槽）+ GIC SPI 200 中断 + 写缓存/Write Booster + 异步空闲延迟 L3；文件顺序读 1,211–1,633 / 裸盘 1,604–1,793 / 顺序写 697–1,069 MiB/s，4K 随机读 QD1 16.2k / QD16 115–117k IOPS | `hakios.tb375fc_ufs_ro.c` |

## 历史功耗读数（`tbchg=0` 保留 LK 输入状态，电池净电流不等于整机功耗）

| 场景 | 电流 | 热点峰值 | 证据 |
|---|---|---|---|
| LK 交接档空闲（2026-11-10） | −710 mA | 47 °C | `20261110T030752Z` |
| CPU 8 核满载 2000/2200/2100 | −1056 mA | 60 °C 后节流 | 同上 |
| 主屏空闲：LK DRAM / 固定 9 档 / **DVFSRC 自动** | −1233 / −1350 / **−1126 mA** | — | `work/evidence/dvfsrc-20261118/power/` |
| 48 手势：LK DRAM / 固定 9 档 / **DVFSRC 自动** | −1692（94 fps）/ −1886（114 fps）/ **−1729 mA（115 fps）** | 71 / 79 / **74 °C** | 同上 |
| GPU 1400 MHz 手势（2026-11-14） | 约 −900 mA（1013 MHz 约 −600） | 72 °C | `work/evidence/gpu-ab-20261114/` |

结论与依据：
- 2800 MHz 满频、144 Hz 手势实测峰值 66–84 °C，均未触发降档；原厂 3.2/3.35 GHz 档热点 0.5 s 内 65↔90 °C 且不提帧，不用。
- DRAM 固定高档只多耗电不多出帧；自动档空闲比 LK 状态还省约 110 mA（DRAM 3094 Mbps + vcore 降档）。
- 主屏静止时 CA 仍以约 12 Hz 合成（Dock 时钟），backboardd 约 6 % CPU、GPU 每帧约 3.5 ms（265 MHz）。

## 低功耗待办（status 当前目标第 1 项）

1. **深度空闲**：CPU idle 状态 / SoC 睡眠，参考 buntOS `0193–0195`（同机 Linux：MCUPM 时间基准、systimer 唤醒，见 [references](references.md)），开工前按 [references](references.md) 先 fetch 相关参考仓；目标是空闲电流明显低于 −1126 mA。
2. **DRAM 3 档挂死**：DVFSRC 运行中下限撤到 0/3 档立即无响应，4↔9 正常；查 HRT 带宽投票与低频切换前置条件（参考 `drivers/memory/mediatek/` DVFSRC/DRAMC）。现在自动档只在 4–9 间切。
3. **CPU 按负载调频**：现在固定满频；接 XNU 性能控制器或按簇负载降档，空闲回 LK 档。
4. **主屏 12 Hz 空闲合成**：查 Dock 时钟触发；静止时降到更低节拍或按损伤区合成。
5. **GPU 调频省电量**：265–1400 MHz 自动调频的实际省电未单独测。
6. **温控**：现有 step_wise 已覆盖持续负载；补电池温度/充电联动的长时验证，以及息屏状态下的温度与电流记录。

### 2026-11-27 CPU 按负载调频 A/B（待办 3）

`tb375fc_dvfs.h` 加了负载调速器（`tbdvfs_gov`，默认 0），用 schedutil 规则，20 ms 窗口，按 Recount 空闲时间计算负载，高负载直跳上限；运行时 sysctl 有 `kern.tbdvfs_gov`、`kern.tbdvfs_cap_*`、`kern.tbdvfs_floor_*`、`kern.tbdvfs_hispeed`，状态看 `kern.tbdvfs`。同一次启动内的 A/B（`work/evidence/lowpower-20261127/`，轮次 `20261126T160946Z`、`20261126T162216Z`），主屏空闲 90–120 s：

| 配置 | 空闲电流 | 手势 fps |
|---|---|---|
| 固定 2000/2800/2800（默认） | −1118 / −1119 mA | 123–135 |
| 固定 LK 档 1300/1300/1200 | −1057 mA | — |
| 调速器，下限 480/700/400 | −1375 mA | 47 / 104 |
| 调速器，下限 LK 档 | −1186 mA | 53–128 |
| 调速器，只有 E 簇有下限 | −1431 mA | — |

结论：**CPU 频率不是空闲耗电的主因**。降到 LK 档只省约 60 mA。降频后 SpringBoard 主线程（tid 0x102）的工作量随之上涨（`ps` 显示从 50 % 涨到 110–125 %），P 簇负载跟着升高，最终更费电、帧率更差。调速器保持默认关闭。主屏空闲时全系统 CPU 负载约 0.5 核（`tbcpuacct` busy 47–57 %），所以空闲 −1100 mA 的大头在 CPU 之外：屏幕、DRAM、GPU 域和 SoC 常开的电源轨。下一步：在 LOS 相同亮度下量主屏空闲电流作为对照，然后按 buntOS `0193–0195` 做深度空闲（XNU 已有 `resume_idle_cpu` → `arm_init_idle_cpu` 恢复路径，缺的是 systimer 唤醒）。MCUPM 邮箱 `0x0c0bf600` 在 XNU 下 AP_READY=0（XNU 尚未发过 CPU_SUSPEND），mbox0 的内容像随机数据，偏移要再对照 buntOS 核实。

### 2026-11-27 LOS 对照与深度空闲（待办 1）

- **LOS 对照**：主屏亮屏静止，背光码 1938，`/sys/devices/platform/charger/enable_power_path=0` 断开 USB 输入后，电池电流 **−232 mA**（`work/evidence/lowpower-20261127/los-idle.txt`）。iPadOS 同场景是 −1000 至 −1150 mA，而且 LK 的 500 mA 输入还开着，实际差距超过 5 倍。
- **深度空闲已跑通**（`patches/m4-deep-idle.patch`，`kern.tbidle`=核掩码，默认 0）：
  - **掉电**：除 CPU0 外的空闲核，只要 5 ms 内没有定时器，就发 PSCI `CPU_SUSPEND` `0x00010000`（cpu-off）。
  - **恢复**：走 XNU 的 `resume_idle_cpu` → `arm_init_idle_cpu`，再调 `psci_deep_idle_resume()`：重设 GIC CPU 接口、清 `ICC_CTLR_EL1` 的 EOImode/CBPR，并重新编程定时器。
  - **唤醒**：CPU0 不掉电，通过 `cpu_idle_notify`/`idle_timer_notify` 在其他核的截止时间用 IPI 叫醒它们。
  - **MCUPM**：照 buntOS `0194`，首次调用被拒（−2）、AP_READY 置位后写一次时间基准，此后 EL3 接受调用。
- **关键坑**：核热复位后 `ICC_CTLR_EL1` 读到 `0x88402`，EOImode=1。本内核只写 EOIR1 不写 DIR，结果第一个中断停在 active，此后这个核再也收不到中断（r3–r5 卡死、看门狗复位的原因）。清掉之后，cpu1 在 18 s 内完成 3458 次掉电和恢复。
- **实测**（轮次 `20261126T173523Z`）：1–7 号核全开约 180 s，共约 47 万次掉电，手势 121–135 fps（首个窗口 66 fps），有序返回 LOS。空闲电流**没有下降**：关 −998 mA，开 −1113 mA，各 7 个样本。大部分空闲周期因为 5 ms 内有定时器只做 WFI（`short` 计数远大于进入次数），cpu-off 也不关簇、DSU 和 Vproc。所以默认保持关闭。
- **结论**：CPU 频率和核掉电都不是 −1100 mA 的来源。下一轮在同一次启动里逐项开关做分项测量：GPU 域与电源轨、Wi-Fi 省电、DRAM 下限、背光与显示刷新率、UFS hibern8、USB；同时查 SpringBoard 主屏静止时约 50–100 % 的 CPU 占用。

### 2026-12-01 上游空闲负载复核

- 默认 144 Hz 候选（`20261201T022257Z`，`work/evidence/upstream-board-20261201-r1b/`）：iPad 16.5 的 `sleepd` 程序和 plist 都不在系统卷；`launchctl` 未注册 `sleepd` 或 `CommCenter`。三个连续静止主屏窗口按进程累计 CPU 时间算，SpringBoard **30.7 / 47.1 / 63.4%**，launchd **0.20 / 0.14 / 0.18%**，backboardd 约 **5–6%**。没有复现 xaga 的 launchd 高负载特征，不能只照搬它的 plist；本轮未取得 XPC 查询频率。
- 只关两路背光后仍约 **12 fps** 合成，与开背光相同；默认充电策略下 USB 输入仍打开，不能用本轮电池净电流算背光功耗。为后续对照，`devices/tb375fc/drivers/power/tb375fc_batt.h` 新增 `tbchg=2`，按 LOS `mt6375_enable_buck()` 只清 `CHG_TOP1.BUCK_EN`，不关 USB 数据，返回前恢复 LK 状态。默认策略不变。

### 2026-12-01 纯电池显示分项 A/B

`20261201T023308Z`；证据 `work/evidence/upstream-board-20261201-r3/`。MT6375 `CHG_TOP1=0xa1`（`BUCK_EN=0`），USB 继续抓日志；四段各约 60 s、各 5 个 MM8013 样本。亮度请求为 2463/4095。

| 场景 | 电池电流中位数 | 电池功率中位数 | 合成 |
|---|---:|---:|---:|
| 亮屏主屏 | −1579 mA | 6.46 W | 12.01 fps |
| 只关双背光，主屏仍合成 | −894 mA | 3.67 W | 12.03 fps |
| 系统锁屏、背光关闭 | −764 mA | 3.15 W | 0 fps |
| 唤醒回主屏 | −1580 mA | 6.45 W | 12.02 fps |

此档背光约占 **2.8 W**；系统锁屏再省 **0.53 W**，但仍耗约 **3.15 W**。这里的 0 fps 是合成计数，不表示面板停止扫描。锁屏后无合成，`ps` 累计 CPU 显示 SpringBoard 在 60 s 内只跑 0.01 s；launchd 在亮屏各段也不到 1%。分项测量继续从锁屏余量入手，不把上游 `sleepd` 修法当成本机解释。设备已回 LOS，boot_a 和 misc 尾区已恢复；默认候选不改。

- **锁屏 Wi-Fi 同次下电对照**（`20261201T024300Z`，`work/evidence/upstream-board-20261201-r4/summary.json`）：`tbwifi_until=210` 在锁屏中关闭关联、确认 Wi-Fi MCU 下电并恢复 RF 电源轨。各 7 个样本，中位数由 **−787 mA / 3.24 W** 降至 **−710 mA / 2.92 W**，Wi-Fi 全链路在此场景约 **0.32 W**。USB 继续采样，有序返回 LOS。

- **无 Metal 客户端的锁屏 GPU 对照**（`20261201T025158Z`，`work/evidence/upstream-board-20261201-r5/summary.json`）：265 MHz、DRAM 固定 9 档。GPUEB `POWER_CONTROL(OFF)` 成功，RPC `0x01ff8122→0x01ff8120`、隔离位变化，`XPU_PWR` 仍为 `0x3`。各 7 个样本，中位数 **−941→−940 mA（3.862→3.852 W）**，没有可分辨收益。仅限此 GPUEB 转换，不代表整套 GPU 电源轨都关闭；下一轮继续测 DRAM。设备正常返回 LOS。

- **原生 GPU + Wi-Fi，锁屏 DRAM 4→9→4**（`20261201T030006Z`，`work/evidence/upstream-board-20261201-r6/summary.json`）：4 档读回 3094 Mbps / Vcore 1，9 档 8528 Mbps / Vcore 5；整机中位数 **2.933 → 3.445 → 2.909 W**（−714 → −840 → −709 mA）。4 档在此场景省约 **0.52 W**；实机唤醒、回主屏、返回 LOS 均正常。默认自动下限仍为 4，没试已经挂死过的 3 档。

- **锁屏与唤醒画面复核**（`20261201T030947Z`，`work/evidence/lock-scanout-20261201/`）：两次锁屏双背光读回关闭，48 次只读采样中两路 DSI VFP 指示与 OVL 状态均无变化，唤醒后两者恢复变化。两份 2944×1840 锁屏扫描缓冲逐像素全黑；两份唤醒锁屏及最后主屏抓帧正常。DSI 统计 `timeouts=0 mismatches=0`。未观测到抓帧花屏；此方法不覆盖物理面板瞬态，也未验证面板进入低功耗状态。诊断入口 `kern.hakios.tb_dsi_activity`，设备已回 LOS。

### 2026-12-01 SoC/GPU 自动低功耗落地与实屏花屏修复（R1–R8 + 默认验收）

参考 `work/references/mtk-kernel-modules-6.1`（`lpm_dbg_logger.c`、`ufs-mediatek.c`、`clk-mt6897-peri.c`、`mtk-dvfsrc-start.c`、`mtk_dsi.c`、`mt6897-larb-port.h`）与 `work/references/buntos-TB375FC`（`0054` SPM 域与 VLP/IFR 总线保护、`0191` GPUEB 唤醒首拍 OPP 丢失、`0195` `systimer@1cc10000` SPI 330），实现并默认启用 **`tblpm_auto=1`**（开机 65 s 且背光就绪后自动启用，可 `sysctl -w kern.tblpm_auto=0/1` 热切）：

1. **UFS L3 深度休眠**（`drivers/storage/hakios.tb375fc_ufs_ro.c`）：`DME_HIBERNATE_ENTER/EXIT`（`0x17/0x18`）+ `MTK_SIP_UFS_CONTROL` RefClk 关断 + `SRAM_PWR_CTRL` + `UFSCFG_AO/PDN` 时钟门控，每次 I/O 自动唤醒/复入并暂停空闲 0.5 s 心跳写；R4 实测单拆 UFS 省 **−157 mA（~0.65 W）**，R7/R8/默认验收累计 **327–987 次往返 0 错**（L4 MTCMOS 断电无主机重初始化会报 `device not configured`，不使用）。
2. **全 8 核 `systimer` PSCI `system-vcore` 深睡 + CPU 负载调速 + 静音轮询降频**（`patches/m4-deep-idle.patch`、`tb375fc_dvfs.h`、`tb375fc_lpm.h`、`tb375fc_pcm.h`）：挂接 `systimer@1cc10000`（INTID 362）放开 CPU0 全 8 核深睡（`mask=0xff, param=0x020100ff`）+ EL3 `VALIDATE_PWR_STATE_CTRL` + `d_gov=1`（480/400/400 MHz）+ 关 6 个 LK 残留未用 SPM 域（`pextp-mac0/phy0`、`audio`、`adsp-top/ao`、`mm-proc`）与未用外设时钟（锁屏再关 SPI2，触控线程锁屏不轮询 SPI2）；修复 `tb375fc_pcm.h` 静音时 500 Hz `IOSleep(2)`（改事件驱动，带音频锁屏 22 s 内 `Idle AP`/`rc[0]` 由 0 → **4415 次**）；修复 `tb375fc_therm.h` 全核掉电瞬间传感器无效值误报 `-100000 mC`；补齐 `loader_return.c` 第二返回路径 `tb375fc_stop_usb_now()`，有序返回稳定恢复 `m1a_state=3`（12.3 s 回 LOS）。
3. **可逆 Mali/GPUEB 锁屏自动断电与唤醒**（`tb375fc_mali.cpp`、`tb375fc_gpu.h`）：锁屏空闲 ≥2 s 自动停 MCU、软复位并 `ACTIVE_SLEEP_CONTROL(OFF)` + `POWER_CONTROL(OFF)`（真断 `mt6368 vbuck2`/`mt6363 vsram_mdfe`，清 `MFGPLL` 解锁 EL3 `rc[0] vcore`）；亮屏首帧提交自动 **2.5–2.6 ms** 恢复并重装固件/AS，移植 `buntOS 0191` 检测 `m_shm+0xcc` 清零后复提交 OPP。
4. **实机纯电池功耗（`tbchg=2`，证据 `work/evidence/soc-gpu-lpm-20261201/`，R8 `20261201T111059Z` 同轮 A/B）**：

| 场景（全 144 Hz Metal 栈） | 电流 | 功率 | 最热核 | 备注 |
|---|---:|---:|---:|---|
| 亮屏主屏（2463/4095，Wi-Fi 开） | −1458 → **−1303 mA** | 6.46 → **~5.35 W** | 37.7 → **33.4 °C** | 自动 LPM 亮屏亦省 ~1.1 W |
| 锁屏 + Wi-Fi 开（同轮 `tblpm_auto=0` 对照） | −614 mA（原基线 −764） | 2.54 W（原 3.15 W） | 34.4 °C | 同轮关 LPM 立即回升 |
| **锁屏 + Wi-Fi 开（`tblpm_auto=1`）** | **−380 mA** | **1.57 W** | **29.7 °C** | 较原 3.15 W 降 **50%** |
| **锁屏 + Wi-Fi 关（`tblpm_auto=1`）** | **−308 mA** | **1.27 W** | **29.0 °C** | 较原 2.92 W 降 **56%**（双 DSI 面板仍在线） |

5. **实屏左条纹/右灰花屏根因与修复**（11-16→11-20 二分 + 20 ms 寄存器抓取，`20261201T152959Z` / `153457Z` / `154600Z` / `155054Z`）：11-18 引入的 `tbdvfsrc=1` 在无显示 HRT/OVL 黄金握手下做运行时 DRAM 切频，于 `backboardd` 首帧负载期触发 `DSI_INTSTA` bit12/14（`0x5000 = BUFFER_UNDERRUN | INP_UNFINISH`），令双 OVL 卡死在 `flow=0x6804ad00`（实屏花屏而 RAM 截图正常）。改为默认 **`tbdvfsrc=0`**（保持 LK 3094 Mbps）、同步清 Layer 1 对应的 `LARB1/LARB21` port 0 `MMU_EN`，并在 `tbDsiStop()` 输出最终 `sta`/`flow`。最终默认候选 `tb375fc-m4-soc-gpu-lpm-default-20261201T155020Z`（`6ffebe35b237`，验收 `20261201T155054Z`）：实屏清晰正常、全程 0 下溢（`sta=0x80000780/82`、`flow=0x8003020`）、唤醒 2.57 ms 后 12 手势 **141.4 fps / p50 6.95 ms / p95 7.18 ms**、UFS L3 609/609 零错、Data 卸载 340 ms `error=0`、`m1a_state=3`（12.3 s 回 LOS）。锁屏剩余约 1.27 W 大头为仍在线的双路 144 Hz DSI/OVL 面板扫描（下一步可用 `buntos 0082/0135` 接 `DISPOFF/SLPIN`）。

### 2026-12-02 锁屏面板 `DISPOFF/SLPIN` 与 Mali L2 缓存刷出修复（R1–R4 + 新默认验收）

参考 `work/references/buntos-TB375FC`（`0084` `tb375fc_off_sequence`/`display_on`、`0127` MIPI TX PHY PLL、`0133/0138` LPM 发包、`0135` MT6897 `reg_cmdq_off=0xd00` 与双链路停启、`0153/0188` 保留 display 电源域常开、`0183` TDDI 不断 reset/供电保触控固件）与厂商 `mtk_dsi.c`（`DSI_PHY_LCPAT=0x55`），在 `tb375fc_scanout.h` / `tb375fc_backlight.h` 实现并默认启用 **`tbpanel_lpm=1`**（`kern.tbpanel_lpm` 可热切 `0/1/2`，`kern.tbpanel_state` 读态，`kern.tbbatt` 读实时功率）：

1. **锁屏顺序**：关双 SGM37604A 背光 → `tbScanToBoot()` → 在 `FRAME_DONE` 处双 DSI 切 `CMD_MODE`、停 `DSI_START`、关 `LC_HS_TX_EN`（LPM）→ 双链路同步发 DCS `0x28`（`DISPOFF`）+ 20 ms → `0x10`（`SLPIN`）+ 120 ms（全程约 156–160 ms；不断 reset/AVDD/AVEE，保留 NT36532 触控 SRAM 与面板配置）。
2. **亮屏顺序**：`tb375fc_display_power(1)` 立即 `thread_wakeup` 唤醒背光线程（零 200 ms 轮询延迟），并行唤醒触控 SPI2 与 LPM → 双链路 LPM 发 `0x11`（`SLPOUT`）+ 150 ms → `0x29`（`DISPON`）+ 20 ms → 重启双 DSI 视频流并核验双路各 2 帧 `FRAME_DONE` 且 `underrun=0`（全程约 184–186 ms）→ 再点亮背光。有序返回 LOS 时自动从睡眠态唤醒并恢复 LK 现场。
3. **顺带修复 Mali 唤醒 CSG stall**：R2/R3 暴露 `mali_suspend()` 在 `groupStop(g, true)`（MCU 写 CSG suspend buffer）后未刷 GPU L2/LSC 即直接 `softReset()` + GPUEB 断电致唤醒首帧 scoreboard stall；在 `tb375fc_mali.cpp` 补齐 `GPU_CMD FLUSH_CACHES`（L2+LSC clean+invalidate）与 `L2_PWROFF`（`0x1e0`），并在 `tb375fc_gpu.h` 无条件执行一次 `buntOS 0191` 唤醒后 OPP 重提交。R4 连续 4 次 Mali 挂起/唤醒与默认验收 2 次均 0 stall（唤醒 2.38–2.65 ms）。
4. **实机纯电池同轮 A/B（`tbchg=2 tbbatt_ms=5000`，证据 `work/evidence/panel-slpin-20261202/`，R4 `20261201T164955Z`）**：

| 场景（全 144 Hz Metal + `tblpm_auto=1` + `mali_off=1`） | 电池电流（中位数） | 电池功率 | 备注 |
|---|---:|---:|---|
| 锁屏 + Wi-Fi 开（同轮 `tbpanel_lpm=0` 基线） | −460 mA | 1.91 W | 双 DSI 144 Hz 在线 |
| **锁屏 + Wi-Fi 开（`tbpanel_lpm=1` `DISPOFF/SLPIN`）** | **−202 mA** | **0.84 W** | 较同轮基线省 **1.07 W（−56%）**，较最初 3.15 W 降 **73%** |
| 锁屏 + Wi-Fi 开（`tbpanel_lpm=2` + 双 MIPI TX PLL 关） | −209 mA | 0.87 W | 无额外收益且 DSI 寄存器读数异常，不作默认 |
| **锁屏 + Wi-Fi 关（`DISPOFF/SLPIN`）** | **−125 ~ −134 mA** | **0.52 ~ 0.56 W** | 较 1.27 W 再降 **58%**，较最初 2.92 W 累计降 **82%** |

新默认候选 `tb375fc-m4-panel-slpin-default-20261201T165705Z`（boot `2dbd5f108126`，验收 `20261201T165741Z`）：2 次锁屏/唤醒 `panel=2/2/0`（0 下溢、`flow=0x8003020`），唤醒后 12 手势 **141.6 fps / p50 6.95 ms / p95 7.38 ms**（1423/1423 全直扫），UFS L3 769/769 零错，Data 读写通过，`m1a_state=3`（12.2 s 回 LOS）。

### 2026-12-04 真 XNU 系统睡眠（`syssleep=1`）、AMP 调度激活与 `MiniIOReport`

参考 `hakios-xnu-mtk-new` `origin/common`（`8637bd1a` 真系统睡眠、`aae6e8b9` `IOReportHub`）与 `ipocos` `57f1908`（VSync 补启动）：

1. **AMP 调度与报告总线**：`GenericARMPE.cpp` 修正 `setCPUState(kIOCPUStateUninitalized)` 注册顺序并新增 `cpusReady()` 在 8 核全在线后调用 `ml_cpu_init_completed()`（正式激活 XNU 4P+4E AMP Edge 调度策略）；新增 `devices/tb375fc/drivers/iokit/MiniIOReport.cpp` 注册 `IOReportHub`（`Display/Swaps` 频道，`analyticsd`/`powerd`/`wifid` 正常订阅，0 崩溃）；`MiniIOMobileFramebuffer.cpp` 补齐通知端口后到时的 `armVSync()`。
2. **真 XNU 系统睡眠（`syssleep=1`，默认按上游惯例保持关闭，启动参数开启）**：`gic_v3_irq.c`（`gic_cpu_up[]`、从核休眠不清共享 SPI、`gic_v3_irq_sleep_enter/exit` 仅放行 VTIMER 唤醒）、`psci_smp.c`（`psci_smp_cpu_sleep`、`psci_smp_sleep_boot_cpu` 100 ms WFI + 5 s 喂狗 + MT6363 `0x1e` 电源键/定时唤醒 + `arm_init_cpu(cdp)`；并修复 `psci_deep_idle()` 检查 `ml_is_quiescing()` 与 `di_sleep_quiesce()` 停 MT6897 `systimer`）、`GenericARMPE.cpp`（`haltCPU()` 含 bootCPU 统一走 `processor_exit()`、`hwSeconds()` 跨睡时钟、`WakeRelativeToSleep`/`AutoWake` 注册）、`hakios.tb375fc_wdt.c`（防唤醒时间基回拨 `b_uptime_ms() - g_health_ms` 无符号下溢）及测试工具 `devices/tb375fc/tests/pm_test.c`。
3. **实机验证**：
   - `SysSleep R3b`（`20261203T220024Z`，`9b27eb295f69`，`syssleep=1 sleep_wake_after=12` + 全 `tblpm_auto=1` / `tbidle=255`）：单次启动连续 **7 次**真系统睡眠与唤醒（含 `pm_test debugwake 12` 定时唤醒、`sleep_wake_after` 与 `powerd` 自主空闲睡眠），7 个从核 2.4 ms 内 `PSCI_CPU_OFF`，CPU 0 精准 WFI 12.0 s（0–1 early），25.9 ms 内全 8 核 `PSCI_CPU_ON` 回归，SSH 首试即重连，墙钟精准推进，DSI/触控 `mismatches=0`，有序返回 LOS。
   - 新默认候选 `tb375fc-m4-syssleep-ioreport-default-20261203T220615Z`（`10280ab00007`，验收 `20261203T220651Z`）：全 8 核 AMP、`IOReportHub`、双摄 OV13B10/GT9772B+SC820CS、Settings/Camera/Safari/Photos/Clock 共存、2× 锁屏唤醒（162/186 ms，0 下溢）、BT/SCP/RTC NTP（0 s 误差）、Data `unmount error=0`（660 ms），全部通过。
   - **`SysSleep-Coexist R1`（`20261204T034231Z`，`2e063f05a2a6`，`syssleep=1 sleep_wake_after=12`）**：单次启动连续 **4 次**真实 XNU 系统睡眠与唤醒（`155s` Software Sleep + `168s` Idle Sleep + `227s` Software Sleep + `240s` Idle Sleep）；跨休眠后全子系统零异常恢复——双 DSI `RESUMED ms=185/184 underrun=0`、Wi-Fi SSH 两次均首试重连、后置 OV13B10 + GT9772B VCM 连续出 204 帧、原生 `AVAssetExportSession` 2.5K→1080p H.264/HEVC 全双工硬解+硬编导出（`79.5/92.9 fps`，`54/54`）、`vt-venc-test` `ALL PASS`（4K HEVC `63.1 fps`）、`MobileSafari` 4K HEVC `114/114`、BT 5.4（`tx=44 rx=65 drop=0`）与 SCP 三传感器（`accel=8408`）全程不断链，温控峰值 `75.0 °C`（`level=0`），0 崩溃，`Data unmount error=0`（400 ms）。
   - **`Metal-SysSleep R1`（`20261204T051439Z`，`06000a426bd4`，全栈 `144 Hz Mali-G615 Metal + syssleep=1`）**：在 Mali-G615 Metal + GPUEB + CSF 全开下连续 **3 次**真实 XNU 系统睡眠与唤醒（`105s`/`118s`/`166s`）；跨休眠后 `metal-smoke --bridge`（睡前/睡 1 后/睡 2 后 3 轮均 `failures=0`）、`angle-test` OpenGL ES 3.0 精确像素、Safari 4K HEVC（稳态 0 掉帧）、`Camera`、全双工转码（`27.4 fps`）、4K63.4 硬编、双 DSI（`commits=2565 timeouts=0 mismatches=0 underrun=0`）、BT 5.4（`drop=0`）与 SCP 全部无错恢复，峰值 `81.8 °C`（`level=0`），0 崩溃，`Data unmount error=0`（620 ms）。

## 已排除 / 历史结论

- GPU 1013 → 1400 MHz：旧栈 85 → 94 fps，零降档，设为默认；`mali-postflush=0` 无收益。
- CPU 3.2 GHz 对照仅约 96 fps，峰值 86 °C，不上调默认。
- 软件合成时 backboardd 190 %、约 27 fps 是因为系统卷缺 Metal 插件链接（已修，构建缺链接会硬失败）；GPU 合成后 backboardd 降到约 31 %，零拷贝后 kernel_task 51.7 % → 18.5 %。

### 2026-12-05 无逐帧日志扰动基线与触控瞬时升频（`tbdvfs_boost_ms=300`）

1. **移除默认逐帧日志扰动**：去掉 `tbfb_timeline=2 mali-timeline=1` 后 USB 日志由 `5.87 MB` 降至 `394–448 KB`（`-92%`）。同轮无扰动 8 手势实测（`20261204T162130Z`）暴露 `gov=1`（`75.14 fps`，冷滑 `g0=49.0 fps`）与 `gov=0`（`93.11 fps`，`g0=82.2 fps`）存在 **+23.9%** 差距，源于 20 ms 窗口冷启爬坡滞后。
2. **触控瞬时升频（`m4-touch-dvfs-boost.patch` + `tb375fc_dvfs.h`）**：在 `hakios.input.c:touch_post()` 的 `DOWN/MOVE` 路径即时拉升 P 核（d1/d2）至温控上限并保持 `kern.tbdvfs_boost_ms=300` ms。同轮三向实测（`20261204T163255Z`，`tb375fc-m4-p0-boost`）：`gov=1 boost=0` **`78.24 fps`**（`g0=56.6`）→ `gov=1 boost=300` **`88.97 fps`**（`g0=78.7` +39%，频率抖动 `346→111` 降 68%）vs `gov=0` **`91.84 fps`**（`g0=80.3`），追平 79% 差距且空闲 2 s 后自动回落 `480/400/400 MHz`（`batt=+274..280 mA`，零空闲功耗代价）。

### 2026-12-07 真 XNU 深睡期 USB EP0 心跳与远程唤醒/返回（`20261207T072705Z`）

- 在 [tb375fc_usb_probe.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/usb/tb375fc_usb_probe.h) 新增无锁无中断的 `tb375fc_usb_sleep_poll()`，由 [hakios.tb375fc_wdt.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/watchdog/hakios.tb375fc_wdt.c) `tb375fc_sleep_alive()` 在 `psci_smp_sleep_boot_cpu()` 100 ms 节拍内轮询：支持深睡态应答 `0xfa` 心跳（附 `sleeping=1`）、`0xfb/0x574b`（[tb375fc-usb-control.py](file:///root/tb375fc-adb/ipados-port/bin/tb375fc-usb-control.py) `wake`）直接唤醒 CPU0 不退出 iPadOS，以及 `0xf9/0x4c4f`（`return`）唤醒后由 `wdt_thread` 有序返回 LOS。
- 实机 `20261207T072705Z`（`tb375fc-m4-full-20261207` `f904bd4e…`）：连续 2 次真深睡（`6.1 s` 后由 USB `wake` 唤醒；`118.3 s` / 1,183 节拍 / `0 early` 后由 USB `return` 唤醒），双 DSI `RESUMED ms=186 underrun=0`，全程零物理按键干预自动有序返回 LOS 并恢复 `boot_a`/misc。

### 2026-12-07 滑动帧率与 CPU/GPU/DRAM 调频调度对齐 LOS（`20261207T075011Z` / `080407Z` / `081123Z`）

- **LOS 实机基线**：`policy0/4/7` `480–2200` / `400–3200` / `400–3350 MHz`（`sugov_ext`），Mali-G615 `265–1400 MHz`（65 OPP），DRAM `mtk-dvfsrc` 空闲 `4212 Mbps`、负载 `8533 Mbps`，显示 `120 Hz`。
- **同轮瓶颈拆解（`20261207T075011Z`，旧默认 `f904bd4e…` 11 组在线 A/B）**：旧默认主屏 `84.88 fps`（冷滑 `56.49 fps`、Mali fence `4.43 ms`、约 55% 帧跨拍至 `13.9 ms`）；关亮屏深睡 + 延长触控升频 `1200 ms` + 拉高 E 核下限升至 `96.35 fps`（冷滑 `+27.4 fps`）；锁屏 `DISPOFF/SLPIN` 停流期间切 DRAM 至 `8528 Mbps` 后跃升至 **`125.2–125.7 fps`**（Mali fence `4.43→3.30–3.46 ms`，丢拍率 `55%→12%`，12,955 次翻页 0 下溢）。
- **代码落地**：
  1. [tb375fc_dvfsrc.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/memory/tb375fc_dvfsrc.h) + [tb375fc_scanout.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/display/tb375fc_scanout.h)：默认 `tbdvfsrc=1 tbdvfsrc_dram=9 tbdvfsrc_auto=0`（开机静态期锁定 `8528 Mbps`，亮屏绝不做扫描期动态切频杜绝 `DSI_INTSTA 0x5000`）；经 `tb375fc_dvfsrc_panel_sleep()` 严格绑定面板 `DISPOFF/SLPIN` 停流后降回 `3094 Mbps`（保锁屏 `0.52 W` 省电）、唤醒重启 DSI 视频流前恢复 `8528 Mbps`；新增可热写 `kern.hakios.tbfb_timeline`。
  2. [tb375fc_lpm.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/power/tb375fc_lpm.h)：`lpm_set_profile()` 在亮屏自动切普通 WFI（`tbidle=0` 消除深睡唤醒抖动），锁屏自动启用 `tbidle=255`（`0x020100ff`）。
  3. [tb375fc_dvfs.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/cpufreq/tb375fc_dvfs.h) + [tb375fc_gpu.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/gpu/tb375fc_gpu.h) + [m4-touch-dvfs-boost.patch](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/patches/m4-touch-dvfs-boost.patch)：CPU 上限升至 `2200/3000/3100 MHz`（避开 3.2/3.35 GHz 温控拐点）、`10 ms` 调频窗口、`d_hispeed=600`；触控 `DOWN/MOVE/UP` 同步拉升全 3 簇（含 AMP 内核线程所在的 E 簇）+ GPU `1400 MHz`（`d_gpu_boost_hook`，`g_thread` 优先级 90，`m_rest_ms=200`）并维持 `1200 ms` 覆盖惯性减速。
  4. [TB375FCMaliMetal.mm](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/TB375FCMaliMetal.mm)（`HakiosMetal a3315a7f…`）：`backboardd` 自动设置 `NATIVE_METAL_ENCODE_PRIORITY=54`（匹配 QuartzCore，避免 AMP 下编码线程被挤往 E 核）；VSync 相位重扫确认 `tbvsync_us=1000` 为 `8528 Mbps` 最优。
- **冷启全量验收（`20261207T081123Z`，新默认 `tb375fc-m4-perf-los-final-20261207` `fa4e0ce9…`）**：主屏 16 手势 `119.57 / active 123.02 fps`（`<8 ms` `85.1%`、Mali fence `3.30 ms`）、2× 锁屏唤醒（`8528↔3094 Mbps`、`underrun=0`）后 8 手势 **`124.49 / active 126.86 fps`**（右滑均 `130.04 fps`、`p50=6.950 ms`、`<8 ms 88.0%`）、Settings 实景竖滑 **`118.66 fps`**、`backboardd` 确认 `encode thread priority: ... now 54`、38 手势滑动 0 降频（仅后续 Maps 3D + Photos + Metal Smoke 压测时平滑温控降档）、8,520 次翻页 `ov_q=0/ov_s=0`、`SwapWait late=0`、DSI `timeouts=0 mismatches=0 relatch=0`、`METAL-SMOKE failures=0`、Data `unmount error=0`。

### 2026-12-07 UFS I/O 性能对齐 LOS（`20261207T113040Z` / `114805Z` / `115516Z` / `120100Z`）

- **问题根因**：旧驱动在 65 s 开启 `auto_hib=3` 后亮屏也对**每条 I/O 同步关中断进出 L3 HIBERN8**（1.1 ms/次，实测吞吐从 145 掉至 12–27 MB/s，单轮进出 11,711 次）；且为单槽 QD=1 + 全局互斥锁 + 64 KiB BSS bounce + 每条切换 stage0 UTRL + Data 全写 FUA + 缺少 `DKIOCGETFEATURES`/`DKIOCGETMAXBYTECOUNT*` 导致 VFS 退回小块默认。
- **架构升级**（参考 `hakios.ufshc.c`、`mtk-kernel-modules-6.1/drivers/ufs/{ufs-mediatek.c,ufshcd.c}`、`ios-sweet 0069`）：
  1. [hakios.tb375fc_ufs_ro.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/storage/hakios.tb375fc_ufs_ro.c)：常驻 32 槽 `VM_WIMG_WCOMB` uncached UTRL + 4 KiB/槽 UCD（192 PRDT），`ro_strategy` 走零拷贝多槽流水线 SG DMA（默认 `pipe_kb=512`，单次最高 1 MiB，`dc ivac` 读后失效），32×256 KiB bounce 槽供字符设备流水线读；无锁原子槽位/PM 热路径；GIC SPI 168（INTID 200）中断完成 + 低 QD 自适应自旋（`spin_qd=2, spin_us=80, iac=0`）；常规写走 Write Booster（实测 `wb_en=1 wb_flush_h8=1 ufs_sel_mux=7` 458.3 MHz）+ `DKIOCSYNCHRONIZE` 发真实 `SYNCHRONIZE CACHE(10)`；补齐全部 `DKIOC*` VFS 属性；退出时 `hakios_var_save_on_return()` / `hakios_ufs_quiesce()` 精准恢复 stage0 UTRL（`ba=42419000 rsr=1 dbr=0 ie=0 is=0 cnr=0`）。
  2. [tb375fc_lpm.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/power/tb375fc_lpm.h)：L3 HIBERN8 改为后台异步空闲延迟（亮屏 `200 ms` / 锁屏 `20 ms`，`tb375fc_ufs_set_awake()` 联动），活跃 I/O 突发期零休眠开销，空闲即进 L3 保持锁屏 0.52 W 低功耗。
- **同工具（[tb375fc-io-bench.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/tests/tb375fc-io-bench.c)，`O_DIRECT` / `F_NOCACHE`）实机对标**（Micron `MT128GBCAV2U31` UFS 3.1 HS-G4 x2，R3 `20261207T115516Z` & 最终默认 `tb375fc-m4-ufs-perf-20261207` `351e6202…` 冷启回归 `20261207T120100Z`）：

| 指标（128 MiB） | 旧 iPadOS（65 s 后） | LOS（F2FS / `/dev/block/sdc`） | 新默认 iPadOS（文件 / `/dev/rtbufs0`） |
|---|---:|---:|---:|
| `seq-read-4M` | 12–27 MiB/s | 1,507 / 1,212 MiB/s | **1,211–1,633 / 1,604–1,767 MiB/s** |
| `seq-read-1M` | 12–27 MiB/s | 683 / 584 MiB/s | **1,327–1,443 / 1,749–1,751 MiB/s** |
| `seq-read-64K` | 12–27 MiB/s | 100 / 101 MiB/s | **757–1,043 / 1,023–1,112 MiB/s** |
| `seq-write-1M` (+fsync) | ~15–25 MiB/s | 736 MiB/s | **697–933 MiB/s**（`256K` **778–1,069 MiB/s**） |
| `rand-read-4K-qd1` | ~750 IOPS (1.3 ms) | 1,831 (544 µs) / 3,695 (270 µs) | **16,208–16,397 (61 µs)** / **12,774 (78 µs)** |
| `rand-read-4K-qd8` | ~750 IOPS | 63,326 / 109,800 IOPS | **76,868–78,807** / **63,155 IOPS** |
| `rand-read-4K-qd16` | ~750 IOPS | 131,975 (max 0.9 ms) / 199,074 | **114,972–117,460 (max 0.8–1.7 ms)** / **98,440** |
| `rand-write-4K-qd1 / qd16` | — | 1,696 / 1,212 IOPS | **3,239–3,324** / **8,572–8,672 IOPS** |

- **回归结论**：12 项对标中 11 项超越 LOS，单 SPI 200 传统 UTRL 下 `rand-read-4K-qd16` 达 LOS 7 队列 MCQ 的 89% 且最大尾延迟更低（`0.8 ms`）；冷启 Metal 注册 `31.93 s`，异步空闲 L3 `enters=12 exits=12 errs=0`，Data 卸载 340 ms `error=0`、`sync=0`，`SwapWait late=0`、`afe underruns=0`。
