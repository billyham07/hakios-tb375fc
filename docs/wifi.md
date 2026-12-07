# 原生 Wi-Fi（mt6897 CONNSYS → XNU，2026-11-10）

用户决定：联网走 Wi-Fi，USB 网络（CDC-ECM/NCM、隧道）不做；USB 实时日志保留。

## 结论

扫描、设置列表、WPA2 和原生上网已实机通过；实现基于公开 gen4m/conninfra、LK 预装固件和 HakiOS MT6768 参考。当前结果与复现命令见末尾「第 3 阶段实机通过」。

| 项目 | 情况 | 位置 |
| --- | --- | --- |
| gen4m Wi-Fi 驱动，**含 mt6897** | GPL，`Kbuild.6897`：`WLAN_CHIP_ID=6897`、`CONNAC2X2_SOC7_0`、HIF=axi、模块名 `wlan_drv_gen4m_6897`（和 LOS 加载的模块同名）；`chips/soc7_0/soc7_0.c` 2845 行，`0x6897` 有专门分支；全树约 145 万行 | MiCode/MTK_kernel_modules `bsp-rodin-v-oss`（2025-02）→ `work/references/mtk-connectivity-rodin/connectivity/wlan/core/gen4m` |
| conninfra **mt6897 平台** | `conn_drv/connv2/platform/mt6897/`（约 3.9 万行），两套 ops：直接写寄存器版和 **ATF 版**（`MTK_SIP_KERNEL_CONNSYS_CONTROL` SMC，上电/A-die/PLL/低功耗都在安全世界做） | MiCode `bsp-duchamp-u-oss`（Redmi K70E/POCO X6 Pro，同为 Dimensity 8300，2024-01）→ `work/references/mtk-connectivity-duchamp/conninfra` |
| connfem / wlan adaptor | 都有 | 同上两个目录 |
| Lenovo TB375FC 内核源码 | Lenovo 开源门户没有；不需要 | — |
| 非 Linux 移植 | gen4m 自带 `os/none`（约 1.2 万行，无 OS 的 KAL 层，`Makefile.none`/`none_sta`）、`os/uefi`、`os/windows` 存根。**HakiOS mt6768（Infinix Hot 20）已在 XNU 里跑通 gen4m**：扫描、设置里 WPA2 连接、Safari 上网（`redwood_mtkwifi.c` 1912 行，2026-11-03～05）。HakiOS 主线已有上半层：`drivers/wifi/hakios.sta.c`、`hakios.apple80211.c`、`net/hakios.net.c`（`CONFIG_HAKIOS_WIFI`，`struct hakios_sta_ops`） | `work/references/hakios-mt6768/docs/wifi-x6826b.md`、`work/references/hakios-xnu-main/drivers/wifi` |

## 本机事实（LOS 只读，2026-11-10）

- 模块：`conninfra`、`connfem`、`connadp`、`wmt_chrdev_wifi_connac2`、`wlan_drv_gen4m_6897`、`bt_drv_6897`、`gps_*`。
- `persist.vendor.connsys.chipid=0x6897`，A-die **MT6637**（`vendor.connsys.adie.chipid`），固件 `t-neptune-main-soc7_0-2104-PONSOT_SOC7_0_E1_ASIC-20250320113502`。
- DT：`consys@18000000`（`mediatek,mt6897-consys`）、`wifi@18000000`（reg 0x18000000 大小 0x700000）、`connfem`（`mediatek,mt6897-connfem`）。保留内存 `consys_emi_reserved` **0x8cc00000+0xd00000**，`wifi-reserve-memory` DMA 池 **0x8d900000+0x1400000**。XNU 用 0x130000000 起的 4 GiB，不重叠。
- **Wi-Fi 固件不在 /vendor/firmware**：在 `connsys_wifi_a` 分区（8 MiB，MTK 镜像头 0x58881688，`connsys_wifi` 1.6 MB + cert1/cert2 签名）。LK 有 `app_load_connsys` / `connsys_pmic_setting` / `consys_emi_reserved`，即 **LK 每次开机校验签名并把它装进 consys EMI**。我们的链从 LK 出发，所以 iPadOS 下这块 EMI 里应当已有固件（阶段 0 验证）。只读副本：`work/firmware/connsys/connsys_wifi_a.img`（sha256 `7b128ae4…9303`）。/vendor/firmware 里只有 `soc7_0_ram_mcu_1_1_hdr.bin`（147 KB，WM MCU）、`soc7_0_ram_bt_*`、`wifi.cfg`、`conninfra.cfg`（`co_clock_flag=1`）。
- gen4m 还会找 `WIFI_RAM_CODE_soc7_0_1_1.bin` 和 `soc7_0_ram_wmmcu_1_1_<eco>_hdr.bin`，文件系统里都没有，说明这台机器走 EMI 预装路径（`CFG_POWER_ON_DOWNLOAD_EMI_ROM_PATCH`），阶段 1 要对着 LOS 驱动行为确认。

## 和 mt6768 的差别

mt6768 是 CONNAC1（WMT/BTIF/STP 命令通道、主机下载 ROM patch 和 RAM code），HakiOS 花了大部分时间在 STP/补丁上。mt6897 是 CONNAC2X（conninfra + WFDMA，固件由 LK 预装进 EMI，上电大部分走 ATF SMC），这些步骤要么没有，要么更短。上半层（扫描、加入、apple80211、en0、WPA2）和 gen4m 的 CMD/EVENT 格式可以直接参考。

## 分阶段计划（原始拆分，实际结果见后文）

| 阶段 | 内容 | 写什么 | 估计 |
| --- | --- | --- | --- |
| 0 | 只读：从 XNU 读 conninfra 芯片 ID/IP 版本、上电状态（LK 留下的）、consys EMI 头（找 0x58881688 / 固件版本串），确认 LK 已预装固件。注意 EMI MPU 可能挡住 AP 读，读挂会走看门狗 → LK → LOS | 不写 | 1–2 轮 |
| 1 | conninfra 上电（ATF SMC 路径优先，PMIC VCN 经 SPMI，co-clock）→ WFSYS on（`wf_pwr_on_consys_mcu`）→ driver own → WFDMA 环放在 0x8d900000 DMA 池 → WIFI_START → `NIC_CAPABILITY`（芯片 ID、MAC）。**每轮返回前完整下电**，保证 LOS conninfra 正常重新初始化 | CONNSYS/SPM/PMIC 寄存器、SMC（需用户同意） | 1–2 周 |
| 2 | 扫描：BSS 激活、`SCAN_REQ_V2`、beacon 事件 → `hakios_sta_ops.scan/heard`，设置里列出网络 | 同上 | 约 1 周 |
| 3 | 加入 + 数据：BSS_INFO / STA_REC / 信道特权、auth/assoc、WPA2（HakiOS `lx_wpa`/`redwood_wpa`）、TXD/TXP、省电模式；userland 加 configd、mDNSResponder、trustd、securityd 等（HakiOS `WIFID=1`） | 同上；Wi-Fi 密码由用户提供 | 1–2 周 |

总计约 3–5 周的轮次（mt6768 从源码到 Safari 用了约 8 天，其中一半在 STP/补丁上，这里没有这部分）。

## 风险

- 第一次写 CONNSYS/SPM/PMIC：不涉及分区，但要保证每轮都下电后再返回；挂死会走看门狗 → LK → LOS（已验证的恢复路径）。
- ATF SMC 是否对 XNU 开放：PSCI CPU_ON 已经从 XNU 用 smc 成功调用过，SiP SMC 大概率可用，阶段 1 第一项验证。
- 中断：WFDMA 中断是 GIC SPI，受 rtclock-return 约定限制，所以先用轮询（mt6768 也是轮询）。
- 树里的 `Kbuild.6897` include 的 `Kbuild.main3760` 在 rodin 分支缺失（有 `Kbuild.main`）。只作参考阅读，不在 Linux 下编译，影响不大。

## 第 0/1 阶段结果（2026-11-10）

- **第 0 阶段（只读，`20261110T014104Z`）**：LK 交接时 conn_infra_on 已上电（CONN_PWR_CON=0xc200000d，未隔离、未复位、AP2CONN 总线保护已放开），CONN_CFG_IP_VERSION=0x02050400（等于 mt6897 期望值）。A-die 电源 VCN13/VRFIO18 关着。consys EMI 0x8cc00000 的 0x680000 只读区有 2.2 M 个非零字，找到 3 处 Wi-Fi 固件版本串 `t-neptune-main-soc7_0-2104-PONSOT_SOC7_0_E1_ASIC-20250320113502`（和 connsys_wifi 分区一致）。LK 已经把固件按段装进 EMI（没有 MTK 镜像头 0x58881688，说明是解包后的布局）。
- **第 1 阶段（用户批准的写入 + SMC，`20261110T015925Z`，`devices/tb375fc/drivers/wifi/tb375fc_wifi.h`，tbwifi=1，100 s 开始）**：
  - SMC 通路正常：SMCCC_VERSION=0x10002（1.2）。
  - 时钟类型：MT6685（SPMI sid 9）0x7f4=0x07 → 52M co-TMS。
  - INIT_ATF_DATA 返回 0xffffffff（可能 ATF 已由 LK 初始化过；其后的调用都成功，暂不影响）。
  - MT6363：VRFIO18 设 1.7 V 并打开，VCN13（1.35 V）打开，回读一致。
  - 接口 pinmux 打开（MODE24/25、IOCFG_RT），MTCMOS 已由 LK 打开，跳过。
  - POLLING_CHIPID=0，EMI_REMAP=0，D_DIE_CFG=0，SPI_MASTER_CFG=0，**A_DIE_CFG=0，A-die 版本 0x66378a01（MT6637）**。
  - 完整下电：总线保护打开、MTCMOS 关（0xc200000d→0x02000012），pinmux/IOCFG 恢复到 LK 值，LDO 恢复（0x1d07/0x1bcd=0，0x1f2c=0x0c），回读一致。全程 75 ms。
  - 设备按时返回 LOS（393.6 s，restored）。
- **还没做**：conninfra 后半段（AFE patch/WBG cal/PLL/低功耗设置）、WFSYS MCU 上电（soc7_0 `wf_pwr_on_consys_mcu`，约 300 行寄存器序列）、固件启动确认，以及通过 WFDMA 命令读 MAC（需要 TX/RX 环和事件处理）。下一步：先上电 MCU，读 ROM/固件就绪标志，然后再接 WFDMA。

## 第 1b 阶段：WF MCU 上电（`20261110T021925Z`，tbwifi=2）

- conninfra 后半段 SMC：AFE_SW_PATCH 返回 0xffffffff（同 INIT_ATF_DATA，可能 LK 已做过），WBG_CAL、PLL、SUBSYS_STATUS_UPDATE(1,3)、LOW_POWER(0,8) 都返回 0。
- `w_wf_mcu_on`（soc7_0 `wf_pwr_on_consys_mcu` 移植）：唤醒 conninfra，CONN IP 0x02050400；WF top_on 上电，总线保护放开，WF_TOP_CFG_IP_VERSION=**0x02040200**，remap、mailbox 设置后放开 CPU 复位，**226 ms 后 ROM READY（0x18060b10 = 0x1D1E）**。
- 下电：睡眠保护、top_on 关、CPU 复位保持、SUBSYS_STATUS_UPDATE(0,3)，然后 conninfra/LDO/pinmux 和第 1 阶段一样完整恢复，err=0，回读一致。按时返回 LOS（restored）。
- 下一步：LK 已经下载了固件（CFG_WLAN_LK_FWDL_SUPPORT），ROM ready 之后驱动只需通过 WFDMA 发 INIT_CMD_ID_FW_IMAGE_START，再等 INIT_EVENT_ID_CMD_RESULT（`fw_dl.c` 的 `wlanFwImageSendStart`）。要建 WFDMA TX/RX 环（DMA 内存在 EMI 里）。之后才能查 MAC。还没开始。

## 第 1c 阶段：WFDMA + FW_IMAGE_START + NIC 能力（`20261110T032813Z`，tbwifi=3，11:28 台北时间）

- driver own：LPCTL 0x18060010 写 2，0x4 → 0x0。
- LK 留下的 WFDMA：GLO_CFG 0x1010b870，所有环 base=0、cnt=0x200，INT 全 0（LK 下载固件后已清空环）。
- DMA 内存：LOS 的 wifi-reserve-memory 起始 0x8d900000（no-map，LK 已设 EMI MPU），XNU 不用这段。TX15 4 个描述符，RX0-3 各 8 个，手动 prefetch，GLO 0x5430bc7d。
- FW_IMAGE_START（TX15，72 B：TXD 32 + INIT_HIF_TX_HEADER 32 + {override, address} 8）：TX 被消费，**534 ms 后 RX2 收到 INIT 事件 eid=0x01 status=0**，CONN_ON_MISC=0x3（固件就绪）。所以 LK 下载的 RAM 固件可以直接启动。
- NIC_CAPABILITY_V2（CMD 0x8A）：596 B 事件 0xEC，24 个 TLV（tag 0/4/5/6/7/8…0x1c）。
- **MAC（tag 7）= 00:00:00:00:00:00**：efuse 里没有 MAC。gen4m 遇到全 0 会用 NVRAM（LOS 的 nvdata WIFI 文件）里的地址，所以以后要从 NVRAM 取 MAC，或者用一个本地管理地址。
- 拆除：DMA 停（idle），环/ext/GLO 恢复为 LK 值（glo 0x1010b870，base 0），FW own OK（lpctl 0x4），然后 MCU/conninfra/MTCMOS/LDO/pinmux 和 1b 一样完整下电，err=0，回读一致。按时返回 LOS（restored）。
- 小问题：TLV 解析在最后 3 个元素读到越界数据（tag 0x10000 之后），只影响打印，后面要按事件长度截断。
- 下一步：从 NVRAM 取 MAC（只读 LOS 的 nvdata），然后是 wlan 初始化命令序列（chip config、band、扫描）。

## 第 2 阶段：NVRAM MAC + 初始化命令 + 被动扫描（2026-11-10，12:05–12:41 台北时间）

- MAC：从 LOS `nvdata` 只读拷贝 WIFI 文件（6146 B，`work/fw-wifi/`，nvdata 未写），字节 4–9 = **08:3f:21:05:9d:76**，通过 boot-arg `tbwifi_mac` 传入；NVRAM 编译进 `tb375fc_wifi_nvram.h`。
- 能力解析越界已修：按事件长度截断，24/24 个 TLV，560 B，无越界。A-die 0x6637。
- `040525Z`（tbwifi=4）：BASIC_CONFIG、BSS_ACTIVATE(BSS0, AIS, own MAC)、SCAN_REQ_V2 被动全信道扫描（TX 槽扩到 0x800）→ 3.1 s 后 SCAN_DONE，56 信道完成，**0 帧**。
- `041453Z`（tbwifi=6）：扫描计数器 + NVRAM 22 个分片（SET_NVRAM_SETTINGS，全部被接收）后再扫 → beacon/probe、MDRDY 计数全为 0。
- `042511Z`（tbwifi=7）：FW 启动前 PHY action（gen4m pre_cal：COM_FEM nofem status 0，ePA/eLNA 280 B；FORCE_CAL 事件 0x81 status 0，445 ms）→ 扫描仍 0。
- `043436Z`（tbwifi=7 + MT6368 只读转储）：MT6368（SPMI sid 5，HWCID 0x6830）在 LK 状态、上电后、扫描前、下电后都是 **VCN33_1 EN(0x1cc0)=0、VCN33_2 EN(0x1cce)=0**（VOSEL 0x0d），VANT18 关。LOS 开 Wi-Fi 时 VCN33_1/2 都是 3.3 V 开启。**结论（假设）：RF 3.3 V 电源没开，射频收不到任何帧（MDRDY=0）**。另外 conninfra 还会把 rt6160 buckboost 设为 3.45/3.65 V。
- 每轮都完整拆除（WFDMA 恢复 LK 值、FW own、MCU/MTCMOS/LDO/pinmux 下电，err=0），按时返回 LOS。
- 设置界面集成：要等扫描有结果。工作量：不带 ath11k 文件启用 hakios.sta/apple80211，按 mt6768 `redwood_sta_ops` 注册 ops，加 WIFID 用户态 job。
- `044452Z`（12:44，**用户批准后**）：Wi-Fi 上电时按 LOS conninfra（`mt6897_pmic.c` wifi_power_ctrl）开 MT6368 VCN33_1/VCN33_2：VOSEL 13（ldo_volt_table4 = 3.3 V，LK 已是此值）、SW_OP_EN、EN=1/LP=0；下电在 MCU/MTCMOS 之后、MT6363 之前按 LK 快照逐寄存器写回（VCN33 关后等 1 ms），回读 6/6 一致。rt6160 buckboost：LOS DT 无节点、rt6160 驱动未绑定设备，LOS 的 `devm_regulator_get_optional` 同样拿不到，本机没有这颗，跳过。结果：固件计数 24/54 个 beacon，但主机 0 帧。
- `045443Z`：加 SET_RX_FILTER 和按环/类型计数：RX0/RX1 数据环硬件 DIDX 始终 0，事件环 RX2 的包数 ≈ beacon 数。
- `050407Z`（13:04）：**根因**：扫描期间固件把 beacon/probe response 作为 SW 帧（RXD DW0 高 16 位 & 0x380F = 0x3801，gen4m `u2RxSwPktFrame`）放在事件环上，正常 RXD + 分组；按它解析后 **scan-bare 25 BSS、scan-nvram 42 BSS**，SSID/BSSID/信道/RSSI 都对（如 "GUEST7" e6:60:4d:99:75:f8 ch36 −19 dBm，"CMCC-2F44" ch1 −66 dBm，"Xiaomi_8865_5G" ch157 −85 dBm）。
- `051850Z`（13:18，tbwifi=8）：**设置列出网络**。HakiOS 的 `drivers/wifi/conf` 拆出 `WIFI_STA`（hakios.sta.c + hakios.apple80211.c + hakios.wlan.cpp，不带 ath11k；WIFI 改为 requires QMI WIFI_STA），构建脚本给 tb375fc 打开 `CONFIG_HAKIOS_WIFI_STA=y`，并把 stubs 里 apple80211_ioctl/HakiosWLANStart 两个空桩改到 `#ifndef HAKIOS_WIFI_STA`，另补 `hakios_wifi_tell`。驱动在 28 s 时 `hakios_net_attach`（en0，wireless，transmit 一律丢弃）+ `hakios_sta_attach`（ops：power 只记状态；scan = 一整轮 w_run：上电→FW→NVRAM→被动扫描→完整下电，只在 tbwifi_at..tbwifi_until（100..290 s，上限 300）窗口内，20 s 内复用上次结果；join 返回 EOPNOTSUPP；channels 2.4 GHz 1–13 + 5 GHz 36–64/149–165，全部 passive）。wifid 每 ~28 s 由 Preferences 发 SCAN_REQ，共 6 轮扫描（125–274 s），每轮 19–27 个 BSS，每轮都完整下电并回读一致；wifid 日志 359 条 WiFiScanObserverNetwork。截图 `work/logs/devloop/20261110T051850Z/shots/shot-0002.png`（设置 → Wi-Fi 开，网络列表 206 / 307-iot / 701-5g / … / Leris056-5G，带锁和信号）。jobs：`devices/tb375fc/tests/ipad-wifi-scan.jobs`（`app-launch url prefs:root=WIFI`）。
- 用法：`tbwifi=8 tbwifi_at=100 tbwifi_until=290 tbwifi_mac=083f21059d76`（不在默认 ARGS 里）。不关联、不发数据帧；被动扫描不发 probe request。
- 第 3 阶段暂停交接（历史，11-10 14:04 批准，SSID AS9808，ch36 5 GHz，BSSID e4:60:4d:99:75:f8 约 −19 dBm）——**14:17 因配额暂停，未写代码、未跑任何设备轮次**。已完成调研：
  - 口令只在 wo4 `work/secrets/`（600，`.gitignore` 的 `/work/` 已覆盖，不进镜像）。方案：主机端 PBKDF2 算 PMK，经 USB EP0 厂商请求 0xf6（wValue 2 字节、wIndex 块号 0..15，0x100 提交带校验）送入内核 RAM；0xf6 不进 `g_setups` 日志；PMK 不打印、不进 boot-args，下电时清零（连同 lx_wpa 状态、TX DMA 缓冲）。用 `hakios_sta_ask_join`（非 standing，避免 hakios.sta.c 常驻 PMK）。
  - CONNAC2x 结构核对（rodin gen4m，AX=1）：CMD_SET_BSS_INFO 120 B、CMD_UPDATE_STA_RECORD 200 B，字段偏移与 mt6768 版一致（rate 44、StaRecIdxOfAP 48、RLM 68、ucDBDCBand 90、Nss 93；StaState 20、Version 23、RCPI 50、WlanIdx 54/55）；CH_PRIVILEGE 24 B，EVENT_ID_CH_PRIVILEGE 0x10；ADD_REMOVE_KEY 64 B；CMD ID 0x05/0x07/0x12/0x13/0x14/0x16/0x1c 不变。
  - TXD v2（nic_connac2x_tx.h）：DW0 字节数=32+帧长、EtherType 偏移 16-22（PSE 头 8 B：mgmt 16、以太 10）、包格式 23-24（mgmt=2 走 TX15）、队列 25-31（MCU Q0=0）；DW1 wlan 0-9、VTA 10、802.11 头长 11-15、头格式 16-17（802.11=2，以太=0+bit15 ETHERNET_II）、bit31 长格式；DW2 子类型 0-3/类型 4-5、bit31 固定速率；DW3 bit1 加密、重试 11-15、SN 16-27+bit31；DW6 速率码 16-29（OFDM6M 0x4b）；DW7 类型 16-21。soc7_0 管理帧走 TX15，数据和 EAPOL 走 TX0（TXD+TXP 64 B，TXP：MSDU ID|0x8000 @+32，指针 @+40，长度|0x8000 @+44）；TX0 需要新增环（DMA 池扩到 0x2d000，LK 寄存器快照/恢复）。RXD v2：DW1 wlan 0-9、sec 16-20、错误 23-27；DW2 bit13 头转换。
  - 待做：0xf6 内核处理 + `bin/tb375fc-usb-pmk.py`；tbwifi=9 会话模式（不每次下电、互斥锁、290 s 前离开+完整下电）；join（BSS_ACTIVATE→CH_PRIVILEGE→BSS_INFO→STA_REC→auth→assoc→STA_REC 3/BSS 连接→PM_BSS_CONNECTED→CAM→EAPOL lx_wpa→ADD_KEY→link up）；数据收发接 en0；`app-launch net`（IP/网关/ping/DNS/HTTP）+ Safari 截图；lx_wpa.c/.h 拷入驱动并加入构建拷贝表。

## 第 3 阶段实机通过（2026-11-10，Pi 接续）

**AS9808 的 WPA2、DHCP、网关 ping、DNS、HTTP、HTTPS 和 Safari 页面均已实机通过。** 参考 HakiOS MT6768 `redwood_mtkwifi.c` 的关联/WPA2、当前 HakiOS `wifi/lx/src/lx_wpa.c` 和 gen4m CONNAC2x 描述符实现；不是整仓升级。

- `tbwifi=9`：100 s 上电并扫描，固件/DMA 保持在线；扫描、join、TX、RX 用同一 mutex；290 s 离开网络、清除密钥与 DMA 缓冲、完整下电，随后正常返回 LOS。TX0 发 TXD v2 + host-v2 TXP，按 MSDU report 回收 token 后才复用缓冲，TX15 发管理帧和 EAPOL；RX 同时处理固件转发管理帧、原始/已转换的以太帧。
- 首轮 `20261110T065401Z` 漏带 USB 参数，未注入 PMK；`070412Z` 全信道扫描漏掉目标，join 返回 ENOENT。旧扫描轮次 AS9808 也只在 6 次中的 2 次出现。增加 `tbwifi_channel=36`、300 ms 被动驻留和找不到目标时重扫后，稳定收到目标 beacon。
- `20261110T071126Z`：auth/assoc status=0、WPA2 message 1/3 均应答，1178 ms 联网；运行至 290 s，TX token 回收 11936 个。设置页 AS9808 有勾，Safari HTTP 页面可见，截图在该轮 `shots/`。
- `20261110T072208Z`：真实 en0 地址 **192.168.20.70**，网关 **192.168.20.1**，ping reply，DNS 解析成功，HTTP 200；HTTPS 为 NSURLErrorDomain -1202，设备日历还在 1970-01-01。
- `20261110T072853Z`：通过 USB 0xF8 调用 XNU `clock_set_calendar_microtime` 同步 wo4 的 UTC，HTTPS **200 / 577 B / 0.11 s**，标题 Example Domain；Safari 地址栏有锁并画出网页（215 s 的 `shots/shot-0002.png`）。该轮已恢复 LOS，boot/misc 校验通过。**当前校时由 USB 主机完成**，硬件 RTC 后续接入。
- 用户态 `--network` 增加 configd、mDNSResponder/Helper、trustd、securityd、nsurlsessiond、cfnetworkagent；自动编译、签名并打包 `app-launch net` 与上游 `net_test`。WebKit.GPU 使用与 backboardd 相同的兼容层（MT6768 run 460 的处理）。`kern.tbwifi_note` 把设备内网络诊断同步到 `usb-stream.log`。
- 凭据仍仅在 wo4 `work/secrets/`。主机 PBKDF2 后通过 0xF6 的 16 个 setup word + 校验提交 PMK；setup 日志跳过 0xF6，内核用非 standing join，返回前清零。0xF7 只读阶段/错误/token 计数；启动参数、源码和日志均无口令/PMK。
- `20261110T073628Z`：TX0 从 4 槽扩大至 **32 槽**，独立 2 KiB MSDU 缓冲，DMA 总窗口 0x35000（仍在 LOS 预留池内）。WPA2 1184 ms，DHCP/网关 ping/DNS/HTTP/HTTPS 再次通过（HTTPS 200 / 577 B / 0.12 s）；290 s 时 TX token 回收 400，整轮发送丢弃计数 0，完整下电并恢复 RF 供电。**本次 6 轮均 returned/restored**；末轮 Data 卸载 error=0（760 ms），原 boot SHA256 回读一致。活动候选 `work/artifacts/tb375fc-m4-wifi-tx32-20261110T073436Z`。
- 后续：重连/断线恢复、电源状态切换、脱离主机的校时/凭据流程、长时运行。当前仍使用 330 s 的开发循环。

### 复现（wo4）

```bash
source work/env.sh
OUT=work/artifacts/tb375fc-m4-wifi-$(date -u +%Y%m%dT%H%M%SZ)
RC_JOBS="$PWD/devices/tb375fc/tests/ipad-wifi-join.jobs" REST=1 \
python3 bin/ipados-tb375fc-m3-darwin-build.py --network \
  --userland-tree work/variants/ipad-pro-105-16.5-20F66 --touch --return-after 330 \
  --args "tbshot=900 tbdata=1 var_hfs=tbdata0 tbusb=6 tbusb_at=10 tbusb_until=310 tbdvfs=1 tbwifi=9 tbwifi_at=100 tbwifi_until=290 tbwifi_mac=083f21059d76 tbwifi_ssid=AS9808 tbwifi_channel=36" --out "$OUT"
python3 bin/tb375fc-mrdump-root.py --super "$OUT/system.apfs"
python3 bin/devloop.py "$OUT/offline-stage0" --wait 450 --note "Wi-Fi Internet regression" &
LOOP=$!
python3 bin/tb375fc-usb-pmk.py --ssid AS9808 --passphrase-file work/secrets/as9808.psk
wait "$LOOP"
```

改 jobs 或诊断程序时不要用 `--skip-userland`；只改内核可复用已打包根卷。上面是旧限时回归命令；当前常驻入口如下。

## 常驻、设备凭据与自动重连（2026-11-10）

> 已被下节「系统 Wi-Fi 流程」取代：`tbwifi_ssid`/`tbwifi_channel` 不再是默认参数，`tb375fc-wifid` 只做校时，不再保存或注入凭据。本节保留作历史记录。

- 构建 `--resident --network`：`loader_return_after=0 tbresident=1`，USB、Wi-Fi、电池/充电、按键和 DVFS 默认无截止时刻；各驱动仍可显式指定 `*_until`。GIC 保持现有 timer/SGI 路径，移除“必须定时返回”的准入条件。
- `tb375fc-wifid` 随 jobs 后台启动：SSID/PMK 保存到 Data 的 `/private/var/db/tb375fc-wifi`（0600，原子替换 + fsync）；后续启动不再需要 USB 注入。首次仍可用 `tb375fc-usb-pmk.py` 配置一次，凭据不进入源码或镜像。
- 设备恢复 Data 中的 UTC 下限，联网后自行 NTP 校时（`pool.ntp.org`），每小时重校；HTTPS 不再依赖每轮 USB 主机校时。
- 连接流程复用 HakiOS `hakios.sta.c` / MT6768 `redwood_mtkwifi.c` 的 standing join；关联失败每 10 s 重试，主动断开/固件掉线事件后自动重连，Wi-Fi 关闭期间不抢连、重新开启恢复连接。
- 信标丢失使用厂商 gen4m `wsys_cmd_handler_fw.h` 的 `EVENT_ID_BSS_BEACON_TIMEOUT=0x13`（BSS index + reason），处理参考 `nic_cmd_event.c:nicEventBeaconTimeout`；参考仓 `mtk-connectivity-rodin@26e64cd4`。固件不会持续向主机转发信标，不能把“30 s 没收到转发信标”当成断线。
- USB 返回会先停各驱动、Wi-Fi 完整下电、充电/DVFS 恢复 LK 值，再卸载 Data 和返回。内核继续喂 TOPRGU；USB poll worker 卡住时停喂，硬件复位后一次性请求机制回 LOS。

```bash
source work/env.sh
OUT=work/artifacts/tb375fc-ipad-resident-$(date -u +%Y%m%dT%H%M%SZ)
RC_JOBS="$PWD/devices/tb375fc/tests/ipad-wifi-resident.jobs" REST=1 \
python3 bin/ipados-tb375fc-m3-darwin-build.py --resident --network \
  --userland-tree work/variants/ipad-pro-105-16.5-20F66 --touch \
  --args "tbshot=900 tbdata=1 var_hfs=tbdata0 tbusb=6 tbusb_at=10 tbdvfs=1 tbwifi=9 tbwifi_at=100 tbwifi_mac=083f21059d76 tbwifi_ssid=AS9808 tbwifi_channel=36" --out "$OUT"
python3 bin/tb375fc-mrdump-root.py --super "$OUT/system.apfs"
python3 bin/devloop.py "$OUT/offline-stage0" --resident --note "resident development"
# 另一终端：只看状态 / 结束本次运行（均在 wo4 执行）
python3 bin/tb375fc-usb-control.py status
python3 bin/tb375fc-usb-control.py return
```

**实机验收**：`20261110T082659Z` 完成首次配置和 Data 凭据落盘；`083241Z` 无注入自动联网并在 480 s HTTPS 200；最终 `084124Z` 使用系统 MobileWiFi 开关（裸驱动 power 请求会被 wifid 的 on 首选项立即覆盖），关闭 15 s 后再开、64 ms 完成 WPA2，主动断线后 60 ms 重连。169/480/660 s HTTPS 都为 200；714 s 仍 joined=1、keyed=1、TX dropped=0，719 s 主机 USB 返回；Data 卸载 error=0（660 ms），boot/misc 恢复通过，零 panic、USB 日志 ovf=0。210/480/660 s 截图均为正常 SpringBoard。活动候选 `work/artifacts/tb375fc-m4-resident-systemwifi-20261110T083939Z`；证据 `work/logs/devloop/20261110T084124Z/`。

`devloop --resident` 默认一直监视并收实时日志；`--run-for 780` 仅用于有限时长的主机验收，到时由主机发 USB 返回命令，不设置内核退出定时器。返回后仍自动收日志、恢复并校验 boot/misc。主机检测心跳失败后走既有 watchdog/fastboot 恢复链。

## 系统 Wi-Fi 流程：设置里选网、系统保存凭据、开机自动加入（2026-11-11）

**状态：已通。** 启动参数里没有 SSID/信道（`NETWORK_ARGS = 'tbwifi=9 tbwifi_at=100 tbwifi_mac=…'`），也没有 USB PMK 注入：设置里扫描、选网络、在系统密码键盘输入口令，wifid 自己关联、把口令存进系统钥匙串；之后冷启动由 wifid 的 Unified Auto-Join 自己连回。

- **设置加入**（`20261110T163326Z`）：真实扫描（48 BSS）→ 设置列表 → 密码页 → wifid `ASSOCIATE` → WPA2/DHCP/DNS/HTTP 通过。已知网络写入 `/private/var/preferences/SystemConfiguration/com.apple.wifi.plist`（`List of known networks`），口令写入 `/private/var/Keychains/keychain-2.db`：`genp` agrp `apple`、pdmn `ck`、**sync=1**，`svce`/`acct` 列存的是 SHA-1 摘要（`SHA1("AirPort")`/`SHA1("AS9808")`），跨多次重启都在。
- **诊断陷阱**：按明文 `svce='AirPort'` 查表永远是 0 条；`SecItemCopyMatching` 不带 `kSecAttrSynchronizableAny` 会漏掉 sync=1 的条目，测试程序不在 `apple` 组也看不到。之前"系统钥匙串没保存"的结论是这两个假阴性。MiniAppleKeyStore 回答的锁状态是对的（`MKBGetDeviceLockState=3`、`MKB{Device,User}UnlockedSinceBoot=1`，root/mobile 都一样）；wifid 启动时那条 "Device not unlocked since boot. Not querying family circle" 只是 first-unlock 标志置位前的竞态。
- **根因**：wifid 在设备初始化时 `Apple80211CopyValue(RSSI_BOUNDS=106)`，把 `RSSI_MIN/RSSI_MAX/RSSI_THRESHOLD` 存进 WiFiDevice（`+0xf0/+0xf8/+0x100`，日志 "Device RSSI bounds (%ld, %ld) with treshold (%ld)"）。`+0x100` 就是 `__WiFiDeviceManagerGetAutoJoinThreshold` 的默认最小 RSSI。驱动拒绝 106 时它停在 `WiFiDeviceCreate` 的占位值 **7 dBm**，CoreWiFi 找到 AS9808（-19 dBm）后判 `Join candidate … is not allowed (error=(1 'Below minimum RSSI threshold'))`，旧日志里只显示为 "auto-join failed with no network found. Unsuitable network count:0"。
- **修复**：IO80211 对 106 发 16 字节 `{uint32 version=1, int32 min, int32 max, int32 threshold}`（`IO80211` 0x1d27b23c4 起：模板 `{1,0,0,0}`，+4/+8/+12 → 三个键）。构建脚本给 `hakios.apple80211.c` 的 `get()` 幂等加 `case 106`，回答 `{1, -90, -50, -80}`。场景阈值（wifid 常量 -70/-65）不受影响。
- **验收**：`20261110T175332Z`（候选 `work/artifacts/tb375fc-m4-systemwifi-rssibounds-20261111-10`，`--args "tbshot=900 tbdvfs=0 tbwifi_at=40"`）：35 s `gets 106 … answered`，67 s wifid 自行 `ASSOCIATE`（钥匙串口令），WPA2 keyed，DHCP 192.168.20.70，`net_test fetch https://example.com/` 200，SSH 全程无注入；wifimanager 日志 "Device RSSI bounds (-90, -50) with treshold (-80)"。`20261110T175916Z` 同候选再冷启动，67 s 再次自行加入、HTTPS 200。修复前同条件 `171738Z` 到 250 s 仍未关联。
- **wifid 内部日志的打开方式**（诊断用，用完删掉）：`/private/var/Managed Preferences/mobile/com.apple.MobileWiFi.debug.plist` 写 `WiFiManagerLoggingEnabled="true"`（字符串）→ wifimanager 日志落在 `/private/var/mobile/Library/Logs/CrashReporter/WiFi/`；CoreWiFi 的 AUTO-JOIN 细节需要 FeatureFlag `CoreWiFi/DebugLogging`（`/private/var/preferences/FeatureFlags/Domain/CoreWiFi.plist`），再用 `launchctl bootout`+`bootstrap` 一个带 `StandardErrorPath`、`OS_ACTIVITY_DT_MODE=YES` 的 wifid plist（bootout 后要等服务消失再 bootstrap）。`kern.tbwifi_control=3` 断链但内核不重连，可在线复现 auto-join。
- **仍开放**：wifid 每秒重试 `COUNTRY_CODE`（51）设置并被拒绝（"Error setting locale -3903"），ioctl 383 也一直 REFUSED；目前不影响加入。驱动的 ioctl 日志只打前 800 条，后段需要时再改成错误总是打印。


