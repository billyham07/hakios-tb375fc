# 16.5 日用缺口盘点与电池读数（2026-11-10）

限定条件：不改主机网络，不改交还 LOS 的路径。依据：USB 实时日志、截图，以及 LOS 只读查看（`/sys/class/power_supply`、`/proc/bus/input/devices`、i2c/spmi 设备树）。参考源码在 `work/references/mtk-kernel-modules-6.1`。

## 排序（价值/成本）

| # | 项目 | 硬件 | 成本 | 状态 |
| --- | --- | --- | --- | --- |
| 1 | 电池电量/充电读数 | MM8013 电量计（i2c-7 `0x11d02000`，0x55）；MT6375 充电芯片（i2c-5 `0x11f01000`，0x34） | 低：LK 已把 I2C 控制器配好，只读 | **已完成**（见下） |
| 2 | 电源键 + 音量加/减 | mt6363 PMIC keys，SPMI `0x1cc04000`（PMIF SWINF 通道 2，sid 4，TOPSTATUS 0x1e）；DT：home=KEY_VOLUMEUP，power=KEY_POWER；音量减在 keypad | 中 | **已完成**（注入、内核合成及物理短按已验证，见下） |
| 3 | 屏幕休眠/唤醒 | 电源键 → IOMFB selector 12 → 双 SGM37604A 设备使能 | 中 | **背光关闭与唤醒已通**（见下） |
| 4 | 亮度调节 | SGM37604A ×2（i2c-13 和 i2c-3，0x36），I2C 调光 | 中 | **设置原生亮度条已通**（见下） |
| 5 | 充电速度 | LK 给 AICR 500 mA / ICHG 500 mA / CV 4.35 V；LOS 在同一根线上给 1500 mA | 写 2 个寄存器（电池安全），**需用户同意** | LOS 对照和写入方案已出（见下「充电对照」） |
| 6 | 旋转/加速度计 | SCP 传感器中枢（`/dev/hf_manager`） | 高 | 固定横屏暂可接受 |
| 7 | 音频 | aw883xx 功放 ×4（i2c-6）+ MTK AFE/ADSP | 很高 | — |

## 电池读数（`devices/tb375fc/drivers/power/tb375fc_batt.h`）

- 由 `hakios.tb375fc_wdt.c` 包含（和 USB 驱动一样）。构建打开 `CONFIG_HAKIOS_BATTERY`，用上 HakiOS 现成的 `HakiosBattery`（IOPMPowerSource）。它自带的高通 loader 缓存轮询器要 `battery=1` 才启动，这里不开。
- **I2C**：MT6897 i2c regs_v2，FIFO 模式 WRRD（写 1 字节寄存器地址，重复起始后读 1–2 字节）；中断屏蔽为 0，靠轮询（不碰 GIC）。不做 DMA，不改时序/时钟寄存器。只有 LK 留下的 TIMING≠0 且控制器空闲时才使用。
- **只读**：电量计读 0x06 温度（0.1 K）、0x08 电压、0x0a 标志、0x0e 满充容量、0x10 剩余容量、0x14 平均电流（有符号）、0x2a 循环次数、0x2c 电量百分比、0x3c 设计容量（与 Linux `mm8013.c` 一致，和 LOS 读数逐项对得上）。充电芯片读 0x1e0（bit0 电源就绪）、0x134（IC 状态）、0x120、0x122、0x126。
- 每 20 s 读一次（`tbbatt_ms`），如果下一次读会越过 `tbbatt_until`（默认 320 s）就停止，保证返回时没有 I2C 传输在进行。boot-arg：`tbbatt=0` 关，`=1` 只打印控制器寄存器，`=2` 再读一次并打印寄存器转储，`=3`（默认）发布电源。
- **验证**
  - `20261109T225416Z`：电量 77%、4147 mV、25.25 °C、77 次循环，与 LOS 一致（LOS 77%、25.3 °C）；状态栏从「空电池红条」（`223142Z`）变成 **76%**。
  - `20261109T230628Z`（加充电芯片）：`on a charger, not charging`，状态栏 **77% + 闪电**。充电芯片读数：PWR_RDY=1、IC_STAT=4（快充）、CHG_EN=1、HZ=0，但输入限流低，iPadOS 负载下电流为 −0.5…−0.7 A（每 5 分钟约掉 1%）。
  - 两轮 SpringBoard、设置、深色模式都正常，均在 390.6 s 回到 LOS。

## 电源键与音量键（`devices/tb375fc/drivers/input/tb375fc_keys.h`，2026-11-10）

- **路径**：内核驱动发出 `HAKIOS_BUTTON_*` 记录到 `/dev/hakios-touch`。HakiOS 在 backboardd 里的代码（`userland/src/inject.c`）建了「HakiOS buttons」consumer-control 服务，把记录转成 HID consumer 键（0x30 锁定键、0xe9 音量加、0xea 音量减）。这条通路本来就有（rwtouch 的 `button home` 一直在用），这次加的是硬件来源。
- **只读**：
  - mt6363 走 PMIF AP 软件通道 2（`spmi-mtk-pmif-core.c` 的 mt6xxx_regs：ACC 0x880 / RDATA 0x894 / VLD_CLR 0x8a4 / STA 0x8a8，命令 `3<<30 | sid<<24 | addr`），只写读命令字和 valid-clear。
  - 音量减读 keypad KP_MEM0 bit0（KP_EN 必须为 1）。
  - 每 20 ms 轮询，连续两次相同才算变化；开机时读成按下、而且从没见过松开的键不认（第一轮的错误映射就是这样挡住的）。限时轮到 `tbkeys_until`（默认 320 s）停止，常驻默认无截止、随有序返回停止；停止前把仍按着的键补发松开，所以返回时没有 SPMI 传输在进行。
- **寄存器检查**（`20261109T231900Z`、`232716Z`）：PMIF init_done=1，通道空闲；mt6363 0x09/0x0b = 0x63（芯片 ID）；TOPSTATUS 空闲值 0x1e，bit2 = 充电器（接着线，和 MT6375 读数一致）。两轮共约 13.8k 次 SPMI 读，0 错误。
  - 第一轮按 mtk-pmic-keys.c 的掩码把 bit0 当电源键，结果开机就是「按下」，被「没见过松开不认」的规则挡住，没有发出事件。
  - 取 **bit1 = 电源、bit3 = 音量加**，1 表示松开；已由 `20261110T145333Z` 的物理短按确认：音量加 `0x1e↔0x16`、电源 `0x1e↔0x1c`。`tbkeys_raw=1`（默认）记录 TOPSTATUS 每次变化。
- **合成事件验证**（截图 `work/logs/devloop/20261109T232716Z/shots/`）：
  - 内核发 3 次音量加（`tbkeys_test=127`）→ tag2 出现音量条，约 69%（3 × 6.25% 加在 50% 上）。
  - 注入音量减 → tag3 显示音量 HUD，约 62.5%。上一轮内核加 1 次、注入减 1 次后回到 50%，数值一致。
  - 注入锁定键 → tag4 黑屏（锁屏、显示关闭）；再按一次锁定键 → tag5 锁屏「78% Charged 8:02 / Press home to open」；Home → tag6/7 回到主屏。
  - backboardd 和 SpringBoard 存活，两轮都正常回到 LOS（390.6 / 393.6 s）。
- **电源键不会破坏定时返回**：
  - 锁屏时 IOMFB 的电源请求是空操作，不碰显示硬件；
  - HakiOS 的 IOPMrootDomain 拒绝系统睡眠（`gSleepDisabledFlag`）；
  - 长按出现关机滑块，滑动关机会走 `halt_all_cpus()` → `loader_return()`，也就是提前回到 LOS，不会断电；
  - PMIC 硬件长按复位（DT long-press-mode=2，电源 + 音量加）会重启进 LOS（devloop 请求是一次性的）；
  - 限时轮默认在 320 s 停止轮询；常驻随有序返回停止。
  - 实测锁定、唤醒、解锁之后仍在 393.6 s 回到 LOS。
- **物理短按验收（`20261110T145333Z`）**：547–567 s 用户操作；音量加 3 对、音量减 2 对、电源 6 对 down/up，均正常松开。电源单键 `0x1e→0x1c→0x1e`，音量加 `0x1e→0x16→0x1e`；有一次相邻键短暂同时按下为 `0x14`，各自松开也被正确识别。用户完成锁屏/唤醒步骤后返回，Data 卸载 error=0（940 ms），boot/misc 恢复通过。本轮未做长按。原始日志：`work/logs/devloop/20261110T145333Z/usb-stream.log`。

## 背光、系统亮度与真正息屏（2026-11-10）

- **硬件**：`drivers/display/tb375fc_backlight.h`，i2c13 `0x11cc3000` / i2c3 `0x11f00000`，均为 SGM37604A `0x36`。原厂驱动固定提交与 datasheet 见 [references](references.md)。LK 两颗均为 `10=1f 11=75 19=db 1a=f6`；调光时把 0x11[6:5] 清零改为纯 I2C，12 位亮度上限取每颗 LK 的 `0xdb6=3510`。最大 LED 电流、升压配置不改。独立 I2C worker 串行写与读回，不共用电池驱动的可变总线状态。
- **系统亮度**：`tests/tb375fc-display.c` 每 100 ms 从真实 `BKSDisplayBrightnessGetCurrent()` 读取原生亮度，变化时写 `kern.tbbl_level`（16–4095）；设置 → 显示与亮度的原生条直接生效，系统最小档仍保留微亮。无 ALS 等待/HID 初始化改写。构建自动编译、签名、打包并在 jobs 启动桥，与联网无关。
- **息屏/唤醒**：`m4-backlight-power.patch` 将 IOMFB selector 12 的 0/1 请求接到背光 worker。关屏时两颗 0x10 都从 `0x1f` 变成 `0x1e`（设备关闭），亮度请求保留；唤醒恢复 `0x1f` 与当前亮度。息屏仍运行 Wi-Fi、SSH、USB 与温控；SoC 深睡另做。
- **在线调试**：`/redwood/bin/tb375fc-display get|status|level N|mode N`。`tbbl=2` 默认控制；`tbbl=1` 只读，SSH `mode 2` 在线启用；`tbbl=0` 不启动。`status` 报请求/应用状态、两颗芯片读回的亮度码和使能、最后错误。启动 60 s 后映射/读取，使首次访问可在 USB 日志观察；限时轮用 `tbbl_until`（默认 320 s），常驻无截止。返回前停止 worker，恢复并读回 LK 四个寄存器。
- **实机**：`20261110T155143Z` 在线从只读切到控制；系统条 0/25/70/100% 对应硬件码 14/888/2461/3510，两颗一致、error=0。10 轮完整解锁/锁定/唤醒、连续息屏 60 s 的 SSH/HTTPS 通过（`backlight-cycles-settled-host.log`）；早先短间隔一轮关屏后 0.2 s 又收到系统亮屏请求，用户同阶段有触屏操作，原始记录保留。证据：该轮 `backlight-system-slider-bridge.log`、`backlight-slider-extremes.log`、`backlight-cycles-settled.log` 与 `usb-stream.log`。**全默认候选** `work/artifacts/tb375fc-m4-backlight-default-20261110T155956Z`，复验 `20261110T160556Z`：无需在线设置，60% 系统亮度跨重启保留、原生条 25/70/60% 与双芯片读回一致、锁屏 SSH/HTTPS 与唤醒通过；148 s USB 有序返回，LK 背光恢复 r=0，Data 卸载 error=0（580 ms），boot/misc 恢复通过。

## 充电对照（LOS vs LK/iPadOS，2026-11-10，只读）

条件：用户现在的 USB-C 对 USB-C 线，接 wo4 的 C 口。iPadOS 一侧数据来自 `20261110T011452Z`（一次性只读转储，PMU 0x34 + TCPC 0x4e，在 LK 留下的状态上读，393.6 s 回到 LOS）。LOS 一侧数据来自 sysfs `primary_chg`、`tcpc`、`typec` 和 dmesg。

**电源能力**：wo4 端口只提供 **5 V / 1.5 A**。PD 源能力只有一档 5000 mV/1500 mA；Type-C Rp 也是 1.5 A（iPadOS 下读 TCPC CC_STATUS=0x12，CC1=SNK.Rp1.5A）。VBUS 5.06–5.09 V，BC1.2 识别为 SDP（0x151=0x0d）。所以这根线/口最多 7.5 W，不需要 PD 也能合法取 1.5 A。

| 项目 | 寄存器 | LK 留下（iPadOS 读到） | LOS | 建议在 iPadOS 写入 |
| --- | --- | --- | --- | --- |
| 输入限流 AICR | 0x122[6:0] | 0x12 = **500 mA**（ILIM_EN=0） | 充电时 **1500 mA**（`mtk_basic_charger.c` 的「C to C」分支：取 PD 源最大电流、封顶 1500 mA；之前 LOS 在 74–77% 时实测电池 +0.93…+1.45 A）；现在停充所以读到 500 | **0x3a = 1500 mA**（bit7 保持 0）。上限取 TCPC CC 状态解出的 Rp 电流，绝不超过 |
| 充电电流 ICHG | 0x126[5:0] | 0x0a = 500 mA | 寄存器 3000 mA，实际被 AICR 和温控票数限住 | 0x28 = 2000 mA（实际仍受 1.5 A 输入限制） |
| 充电截止电压 CV | 0x125[6:0] | 0x2d = **4350 mV** | 4500 mV（dmesg `cv:4500000`，电池 max 4530） | 第一步保持 4350（更保守，少约 5–7% 容量）；要和 LOS 一样就写 0x3c = 4500 |
| 输入电压门限 MIVR | 0x123 | 0x06 = 4500 mV | 4400 mV | 不改 |
| 截止电流 IEOC / TE | 0x128 | 150 mA，TE=0 | 300 mA | 不改 |
| 充电芯片看门狗 | 0x12A | 0x01，**WDT_EN=0** | — | 不改（关着，写入值不会被芯片复位） |
| CHG_EN / BUCK / HZ | 0x120 | 0xa3：1/1/0 | 1/1/0 | 不改（80% 保护除外，见下） |
| 状态 | 0x134 / 0x1e0 | IC_STAT=4（快充），PWR_RDY=1 | — | — |
| TCPC | 0x4e | VID/PID 29cf/6375，ROLE_CTRL=0x0a（双 Rd，sink），POWER_STATUS=0x0c（VBUS 在），FAULT_STATUS=0x80（复位后没人初始化过：LK 没跑 PD） | Linux TCPC 栈谈好 PD 3.1，5 V/1.5 A | 不碰 TCPC |

**预期效果**：iPadOS 整机负载约 5 W。现在输入 2.5 W，所以净放电 0.5–0.7 A。改到 7.5 W 输入后大约收支平衡到 +0.3–0.5 A 慢充；这个口本身就只有 7.5 W，再高要换 PD 充电器。

**风险与对策**
1. **PD**：这个口不需要 PD。换成更大的充电器时，没有 PD 栈只能用 Type-C Rp 电流（最多 5 V/3 A，Rp3.0 时）；9 V 以上必须在 XNU 里实现 PD 协商，不在这次范围内。按 CC_STATUS 选 AICR：Rp default 用 500，Rp1.5 用 1500，Rp3.0 用 3000（但先封顶 1500）。
2. **温度/JEITA**：iPadOS 下没有 LOS 的软件 JEITA 和温控。对策：用电量计温度，<5 °C 或 >45 °C 就写回 LK 值（500/500）；芯片自带的硬件保护不变。
3. **Lenovo 80% 保护**：LOS 开了欧盟电池保护（80% 停充、75% 复充，dmesg `wtchg_is_batt_protection_setting_eu`）。iPadOS 要不要照做（CHG_EN 置 0/1）由用户决定，默认照做。
4. **I2C 写**：要给轮询驱动新增单字节写传输。只写 0x122/0x126（还有可选的 0x125）这几个寄存器；写完回读校验，不一致就恢复 LK 值并停止写。
5. **交还 LOS**：在停止轮询时（≤310 s）先写回 LK 值，再走定时返回；就算没写回，Linux 的 mt6375 驱动和 LK 也会重新设置，而且这些值都不超过 LOS 自己用的值。

## 硬件 RTC 启动校时（2026-11-16）

- **硬件/实现**：MT6685，SPMI SID 9，RTC base `0x580`；`devices/tb375fc/drivers/rtc/tb375fc_rtc.h`。对照厂商 `rtc-mt6685.c::__mtk_rtc_read_time()`，打开 MCLK/32K 访问门控、16 位 BBPU RELOAD + WRTGR、按秒回绕重读七个日历字段，年份按 **1968 + YEA** 解码；退出恢复 `0x514` 原门控位，实机 `0x46→0x46`。只读取日历，不写时间/闹钟。
- **接入**：BSD 启动中、USB/按键/Wi-Fi/GPU worker 启动之前同步读取，独占 PMIF SWINF2；用 `clock_set_calendar_microtime()` 设置系统 UTC，启动后不再访问总线。`tbrtc=0` 关闭；`/var/jb/usr/sbin/sysctl kern.tbrtc` 保留本次硬件时间、旧系统时间、校正值、uptime 和门控恢复记录。原 NTP 服务继续负责联网后的精调。
- **实机**：`20261116T023350Z` 从系统第 28 秒校正到 `2026-11-16T02:34:29Z`；禁用 Wi-Fi 的离线轮 `20261116T023717Z` 从第 28 秒校正到 `02:37:55Z`，Metal backboardd/SpringBoard 分别在 34.95/37.61 s 注册，用户态日志也已取得正确时间。在线轮 `20261116T023931Z` 在 NTP 启动前从第 28 秒校正到 `02:40:09Z`；SSH UTC 与 wo4 相差约 1 s，主屏/设置截图及 Metal/AIR/compute/triangle/host-import 冒烟通过（`failures=0`）。三轮均恢复 boot_a/misc；离线/在线 Data 卸载 320/400 ms、error=0。没有主机 USB 设时；LOS `/sys/class/rtc/rtc0` 为 `mt6685-rtc`，与 wo4 UTC 对齐。候选 `work/artifacts/tb375fc-m4-rtc-20261116T023307Z`；构建、离线/在线轮和 LOS 对照集中在 `work/evidence/rtc-20261116/`。

## 充电策略（用户批准，2026-11-10，`tb375fc_batt.h`，tbchg=1 默认开）

- 规则：AICR = min(Type-C Rp 档位, 1500 mA)，ICHG 2000 mA，CV 保持 LK 的 4350 mV；电池 <5 °C 或 >45 °C 暂停，回到 7-43 °C 恢复；**80% 停充、75% 恢复（同 LOS 欧盟保护）**；每次写入都回读校验，不一致就恢复 LK 值并停用；310 s 前恢复 LK 的 AICR/ICHG/TOP1。
- `20261110T014859Z`：Rp 1.5 A → AICR 0x3a（1500 mA）、ICHG 0x28（2000 mA）。电池电流 −491 mA（放电）→ **+292 mA（充电）**。310 s 恢复 LK 值，r=0。LOS 在同一根线上约 +1.4 A：iPadOS 系统负载大（CPU 软件渲染，GPU 域空转上电），见 [performance](performance.md)。
- `20261110T015925Z`：50 s 时电量到 80%，**充电关闭**（TOP1 0xa3→0xa2），310 s 恢复。

## Files.app `"On My iPad"`、Sileo 2.5.1 与 iPadOS 原生 Split View（2026-12-04）

- **`Files.app` `"On My iPad"` 本地卷（`tb375fc_fp_shim.c`）**：
  - 根因：`select-system.py` 原先裁剪了 `>4 MiB` 的 `LocalStorageFileProvider` 与 `DocumentManager` 插件；补齐写入 `system.apfs 04826922…` 并重建 LaunchServices `.csstore` 后，`fileproviderd`（`FPDVolumeManager`）仍以 `R/O volume` 拒绝 `/`、以 `non-apfs` 拒绝 HFSX 的 `/private/var`，导致有效卷数为 0、`LocalStorage` 永久 `(disabled)`。
  - 修复：将 50 行 [tb375fc_fp_shim.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/tb375fc_fp_shim.c) 编入 `libhakios.dylib` 并经 `kern.exec_inject` 仅对 `fileproviderd` 生效（`inject.conf` `492 B < 512 B`），在 `statfs`/`fstatfs`/`getfsstat` 内将可写本地 `hfs` 挂载点报告为 `apfs`；同时 `EXTRA_JOBS` 补齐 `profiled`/`revisiond`/`apsd`/`accountsd`/`cache_delete`。
  - 实机（`20261204T094213Z` / `20261204T094733Z`）：`LocalStorageFileProvider.appex` 与 `PhotosFileProvider.appex` 正常拉起，`fileproviderctl domain list` 挂出 `Local Storage`（`<GroupContainers>/9D665979-…/File Provider Storage`）并在 `0.04 s` 内枚举，`Files.app` 侧边栏原生显示并打开 **`On My iPad`**（零报错）。
- **`Sileo.app` 2.5.1 与 iPadOS Split View（`20261204T085526Z` / `20261204T090057Z`）**：
  - 经 `/var/jb/usr/bin/uicache -p /Applications/Sileo.app` 注册后，`Sileo.app` 完整展示 Featured、Sources（Procursus 69 包）与 4 列已安装 Packages（`apt`/`dpkg`/`ElleKit`/`bash`）；
  - 点击顶部 `•••` 胶囊（归一化坐标 `0.50 0.015`）弹出 `Full Screen / Split View / Slide Over`，实拍 `Maps.app`（左 75% Metal 3D）与 `Notes.app`（右 25%）原生同屏分屏。
- **`Files.app` `"On My iPad"` 真实文件枚举/写入/QuickLook 预览与 `pasted` 跨进程剪贴板（`594741c4…`，`20261204T102004Z` / `20261204T102728Z`）**：
  - 定位 `LocalStorageFileProvider` 在 HFSX `/private/var` 上枚举为空的根因：`FileProvider.framework` 的 `_fpfs_fgetfileattrs` / `_fpfs_pkg_dirstat` / `_fpfs_is_evictable` / `_fpfs_track_document` 对 APFS `'J'` 组 `ffsctl` 期望成功（`APFSIOC_GET_PARENT_SYNCROOT` `0x40084a4a` / `APFSIOC_GET_SYNCROOT` `0x40044a48` 返回 0）、`EINVAL`（`APFSIOC_SET_DIR_STATS` `0x80084a02`）或 `ENOTSUP`（45），而 XNU `hfs_vnop_ioctl` 默认返回 `ENOTTY`（25）；
  - 在 `xnu-8796.121.2/bsd/hfs/hfs_readwrite.c` 补齐 10 行 APFS `'J'` 组兼容分支并清理 `tb375fc_fp_shim.c` 探针后，`fileproviderctl ls -v -e com.apple.FileProvider.LocalStorage` 完整列出 `TB375FC-Docs`、`Welcome-TB375FC.txt` 与实时新建的 `LiveNote.txt`（`39.86 GB available`，`cap:rw-t`），实拍 `Files.app` 原生图标网格、新建文件夹按钮与 QuickLook 全屏文本预览（`Created live on TB375FC iPadOS 16.5`）；
  - 同轮通过 `pb-test`（带 `com.apple.Pasteboard.background-access`/`paste-unchecked`）实测 `pasted` 跨进程剪贴板精确往返（`PB-WRITE` -> `PB-READ` `TB375FC-CLIPBOARD-IPC-OK`，`changeCount=1`）。
- **多原生应用 Metal 扩展与共存收尾（`6d725eb9…` + `HakiosMetal e1339043…`，`20261204T111133Z`）**：补齐 Data `/private/var/tb375fc-metal/metallibs/` 第二批框架库（`VideoToolbox`/`CameraUI`/`WeatherMaps`/`WeatherUI`）；实测 `Freeform`、`Weather`（经 `allow.txt` 接入 `Mali-G615 MC5` Metal）、`Photos`、`Calendar`、`Clock`、`Books` 同轮 `result=0` 启动共存、`backboardd` `172 MiB`、DSI `954 commits / 0 timeouts`、0 崩溃。
- **P0 补丁收口、`Files` 非弹出纠偏与键盘/应用取证（`tb375fc-m4-p0-apps` `68c70a00…`，`20261204T162130Z` / `163255Z` / `164351Z`）**：
  - 将 HFS APFS `'J'` 组 ioctl 兼容提取为正式补丁 [m4-hfs-fp-ioctl.patch](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/patches/m4-hfs-fp-ioctl.patch)，新增 [m4-exec-inject-size.patch](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/patches/m4-exec-inject-size.patch) 将 `kern_exec.c` `exec_inject_conf` 从 `512 B` 扩至 `4096 B`（消除 `504/512 B` 溢出风险）；
  - `fp-eject-probe` 证实 `/private/var` 的 `NSURLVolumeIsEjectableKey=0`、`IsInternalKey=1`、`IOMedia` 为空，根因在 `fileproviderd` 侧将非默认卷的 `LocalStorage` 设为 `ejectable=YES`；在 [tb375fc_fp_shim.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/tb375fc_fp_shim.c) 对 `fileproviderd` 增加 `FPDVolume`/`FPProviderDomain` ObjC 纠偏，实机日志确认命中 `FPProviderDomain setEjectable(LocalStorage) YES->NO`；
  - `Notes` 屏键像素测量（`work/evidence/p0-clean-20261204T162130Z/shots/shot-0008.png`）：左侧空出 `115 px`（正好等于 `(1472-1366)/2 = 53 pt` 居中偏移 + 边距）而键宽按 `1472 pt` 拉伸导致最右列 `delete/return` 溢出 `~98 px`；`Freeform` 画板网格与 `All Boards` 持久化正常；`EXTRA_JOBS` 已补 `com.apple.weatherd`。

## `Files` 侧栏无 `⏏` 核验、`UIKeyboard` 全宽适配与 `Weather`/`Maps` 实时天气（2026-12-07）

- **`Files` 侧栏无 `⏏` 截图验收（`20261206T180639Z`）**：关闭 QuickLook 后实拍 [shot-0014.png](file:///root/tb375fc-adb/ipados-port/work/evidence/kbd-files-20261206/shots/shot-0014.png)，`Locations → On My iPad` 仅显示 iPad 图标且无 `⏏` 弹出图标，目录下 `LiveNote`/`TB375FC-Docs`/`Welcome-TB375FC` 正常持久可见。
- **`UIKeyboard` `2944×1840` 全宽对称适配（[tb375fc_kbd_shim.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/tb375fc_kbd_shim.c) v6，`libhakios.kbd.dylib`）**：
  - **根因**：`UIKBKeyplaneView` 已按全屏 `1472 pt` 排版全部 60 键，但 `+[UIKeyboardLayoutStar keyboardSizeForInputMode:screenTraits:keyboardType:]` 将容器宽度上限截断至 12.9" iPad Pro 的 `1366 pt`，使 `UIKeyboardAutomatic` 在 `_UIKBCompatInputView(1472 pt)` 内居中于 `x = +53 pt`（`+106 px`），造成左偏留空与右侧 `delete`/`return` 截断。
  - **修复**：精简显式挂钩 `UIKeyboardLayoutStar`/`UIKeyboard`/`UIKeyboardImpl` 8 个类型安全 `CGSize` 类方法，在 `UIScreen.mainScreen.bounds.width > 1400` 时将 `1360..1372 pt` 放宽至 `1472 pt`；零布局递归。
  - **实机**：`20261206T182709Z` 与 `20261206T184612Z`（`work/evidence/kbd-v6-weather-20261206/shots/shot-0006/0008/0009.png`、`work/evidence/m4-daily-20261207/shots/shot-0002.png`）确认左右边距完全对称，`delete`/`|\`/`return`/收起键完整显示，输入与最右侧 `delete` 点击命中准确。
- **`Weather` 实时预报/动画天空与 `Maps` 天气角标（`sapd-ios` + [inject_mescal.m](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/sapd/inject_mescal.m)）**：
  - **根因**：① `Weather` 与 `com.apple.weatherkit.authservice` 依赖 `AMSMescal` FairPlay SAP 签名（`X-Apple-ActionSignature`）；② 获取实时预报后，`WeatherUI` `MicaLoader` 试图加载被 `select-system.py` 裁剪的 99 张 `WeatherUI.framework/Mica/*.heic`（2.5 MB）贴图导致 `CFRetain(NULL)` 崩溃；③ `Weather` 未在 `libhakios.vt.dylib` 列表且缺 `RenderBox.framework/default.metallib`。
  - **修复**：参考 `hakios-xnu-mtk-new`（`origin/common:tools/sapd` 与 `components/apple-id/src/inject_mescal.m`）在 Linux 交叉编译 `sapd-ios`（Go + Unicorn 2.1.4 + ipatool v2.7.0）及 SAP 资产至设备 `/private/var/tb375fc-metal/sapd/` 并接入开机自启；在 `libhakios.mescal.dylib` 内附加 `WeatherUI.framework/Mica` `NSBundle` 重定向指向 `/private/var/tb375fc-metal/weather-mica/`；在 `inject.conf` 将 `Weather` 加入 `libhakios.vt.dylib`，并补齐 `/private/var/tb375fc-metal/metallibs/RenderBox.framework/default.metallib`。
  - **实机**：新默认候选 `tb375fc-m4-daily-20261207`（`f457e4ee…`，`20261206T184612Z`）冷启动自动拉起 `sapd-ios`，`Weather` 完整显示 Cupertino `53° Sunny` / New York `48° Cloudy`、动画阳光/云层、小时与 10 天预报、空气质量/UV/日落/风向/降水（[shot-0000.png](file:///root/tb375fc-adb/ipados-port/work/evidence/m4-daily-20261207/shots/shot-0000.png)），`Maps` 右下角同步显示实时 `55°` 天气角标（[shot-0003.png](file:///root/tb375fc-adb/ipados-port/work/evidence/m4-daily-20261207/shots/shot-0003.png)）。
- **`AppStore` 实时全目录浏览（`tb375fc-m4-appstore-20261207` `fc0a0e1b…`，`20261206T191128Z`）**：
  - 将 `com.apple.amsaccountsd`/`com.apple.appstored`/`com.apple.itunesstored` 加入 `EXTRA_JOBS`、将 `Files`/`AppStore` 加入 `libhakios.kbd.dylib`，叠加自启 `sapd-ios`（签发 47 字节 storefront token）+ `libhakios.mescal.dylib` + `HakiosMetal 7a2eb7f1…` 的 CA 无纹理变体修复后，无需移植 `inject_store.c` 即在 iPadOS 16.5 完整打开 `AppStore` 全部四页签（`Today` / `Games` / `Apps` / `Search` 及全宽搜索键盘，[shot-0001..0004.png](file:///root/tb375fc-adb/ipados-port/work/evidence/appstore-v2-20261207/shots/shot-0001.png)）与 `Files` 全宽搜索键盘（[shot-0005.png](file:///root/tb375fc-adb/ipados-port/work/evidence/appstore-v2-20261207/shots/shot-0005.png)），零崩溃。
- **扩展原生应用巡检、`Podcasts` 实时目录与深睡恢复回归（`tb375fc-m4-media-20261207` `a5fe0e53…`，`20261206T191723Z` / `192232Z` / `193214Z`）**：
  - 将 `Stocks`/`Books`/`Podcasts`/`Music`/`News` 并入 `libhakios.mescal.dylib` 与 `libhakios.kbd.dylib`；实拍验收 `Safari` 全宽键盘、`Calendar`、`Clock`、`Reminders`、`Contacts`、`Books`、`Shortcuts`、`Music`、`Stocks`（解除 `"Stocks Unavailable"`）、`AppStore` 应用详情页（[daily-sweep-20261207](file:///root/tb375fc-adb/ipados-port/work/evidence/daily-sweep-20261207/shots/shot-0004.png)）、`Weather` 全屏北美交互降水雷达图（[shot-0005.png](file:///root/tb375fc-adb/ipados-port/work/evidence/daily-sweep-20261207/shots/shot-0005.png)）与 `Podcasts` 实时 Browse 目录（[m4-media-20261207/shot-0001.png](file:///root/tb375fc-adb/ipados-port/work/evidence/m4-media-20261207/shots/shot-0001.png)）。
  - 真息屏深睡唤醒回归（`20261206T192232Z`）：面板 `RESUMED ms=184 underrun=0`，唤醒后 `sapd-ios`（原 `pid 29`）立即正常签发 `Weather`（20 B）与 `AppStore`（47 B）签名，`METAL-SMOKE failures=0`，`ov_q=0/ov_s=0`，`SwapWait late=0`。
- **简体中文离线拼音输入法与 SpringBoard 退卡裁剪保持（`tb375fc-m4-polish-20261207` `af5ba35e…` / root `790c90ce…`，`20261207T104808Z` / `110244Z`）**：
  - **中文拼音**：参考 `maxx123884/mix2s-ios`（`keyboard-fix-20261205`），在 [ipados-tb375fc-ipad-profile.py](file:///root/tb375fc-adb/ipados-port/bin/ipados-tb375fc-ipad-profile.py) 与 `select-system.py` 补回 `System/Library/LinguisticData/{Info.plist,RequiredAssets_{root,zh,zh-Hans}.bundle}` 共 57 个离线拼音词库与语言模型文件（107.44 MiB 未压缩，新系统卷 `790c90ce…` `599,109` 块），并在 [ipados-tb375fc-m3-darwin-build.py](file:///root/tb375fc-adb/ipados-port/bin/ipados-tb375fc-m3-darwin-build.py) `EXTRA_JOBS` 注册 `com.apple.TextInput.kbd`；经 `cfprefsd` 持久化 `AppleKeyboards`（含 `zh_Hans-Pinyin@sw=Pinyin-Simplified;hw=Automatic`）后，实机 `MobileNotes` 唤出全宽对称简体中文拼音键盘、`kbd` 正常加载离线词库，键入拼音实时生成完整中文候选栏并空格上屏「奥」及后续联想词（`拉 会 美 多 运会 运`，[shot-0001.png](file:///root/tb375fc-adb/ipados-port/work/logs/devloop/20261207T110244Z/shots/shot-0001.png)、[shot-0002.png](file:///root/tb375fc-adb/ipados-port/work/logs/devloop/20261207T110244Z/shots/shot-0002.png)）。
  - **SpringBoard 退卡裁剪与 `rwtouch flick`**：移植 `hakios-xnu-mtk-new` `229d8934` 至 [tb375fc_sb_clip_hold.c](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/tb375fc_sb_clip_hold.c)（随 `libhakios.sb.dylib` 编入，在 `_SBFActualClippingView` 缺少 presentation modifier 时短时保持原 bounds/position 防快速退出半截裁切，可用 `/private/var/tmp/hakios-no-clip-hold` 关闭）与 [m4-rwtouch-flick.patch](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/patches/m4-rwtouch-flick.patch)（`rwtouch flick` 加速离手手势），实机快速开闭 `Settings` 正常。
