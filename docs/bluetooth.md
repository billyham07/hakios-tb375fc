# 原生蓝牙（MT6897 BGFSYS + BEIF v0 → Skywalk H4BC → `bluetoothd`）

参考实现：`work/references/buntos-TB375FC/kernel/tb375fc/patches/0086-Bluetooth-btmtkbeif...`、`0088`、`0190`（MT6897 BGFSYS 上电与 BEIF v0 共享内存 HCI 传输）；`work/references/hakios-xnu-mtk-new` `origin/common:drivers/board/bt_hci.h`、`origin/mtk:xnu/files/bsd/dev/redwood_btsk.c`、`e069a56c`（Skywalk H4BC 桥、Broadcom VSC 翻译、`BlueTool` XPC 注入）。

## 本机硬件事实（TB375FC / MT8792 / MT6897）

- 共享 CONNSYS / MT6637 A-die（由 `tb375fc_wifi.h` 管理 conninfra 上电、VCN13/VRFIO18/VCN33 与 `conninfra` 生命周期）。
- 保留内存 `consys_emi_reserved = 0x8cc00000`（大小 `0xd00000`，来自本机 DT）；LK 开机已将签名 BT 固件预装入 EMI（`fw_ver_ofs` @ `0x8d748024`）。
- **BEIF v0 共享内存环**：位于 `0x8cc00000 + 0xba0000 = 0x8d7a0000`（32 KiB，占 2 页 `io_submap`）；蓝牙驱动全部 MMIO 共 12 段、208 KiB 静态映射，不触碰 8 MiB `io_submap` 上限。
- **时序约束**：`tbbt_start()` 等待 Wi-Fi conninfra 上电就绪后再通过 `MTK_SIP_KERNEL_CONNSYS_CONTROL`（`SUBSYS_BT`）上电 BGFSYS；返回 LOS 时 `tbbt_stop_for_return()` 必须在 `tb375fc_prepare_return()` 设置 `tb_stopping = 1` **之前**执行，确保 `WMT_FUNC_OFF` 与 `tbbt_down()` 时 Wi-Fi 仍持有 conninfra 电源。锁屏 `DISPOFF/SLPIN` 期间保持 BGF MCU 运行（参照 buntOS `0088`/`0190`）。

## 驱动与用户态结构

- 内核驱动：
  - `devices/tb375fc/drivers/bt/tb375fc_bt.h`：BGFSYS 上电、WMT_ANT / WMT_FUNC_ON / WMT_RF_CAL（1020 B 校准数据）、6 项 HCI 自检、`MTK_SetBDAddr`（`0xfc1a`，写稳定地址 = Wi-Fi MAC + 1：`08:3f:21:05:9d:77`）、`/dev/btwake` `/dev/btreset` `/dev/btpoweroff`、kern_ctl `"com.apple.uart.sk.bluetooth"` 与 H4BC↔BEIF 桥接线程。默认 `tbbt=2`，`kern.tbbt_status` 查状态，`kern.tbbt_scan=N` 可做内核态被动 BLE 扫描。
  - `devices/tb375fc/drivers/bt/tb375fc_bt_hci.h`：Broadcom VSC 应答与扫描/广播命令翻译（`0xfe37/0xfe29` → `0x2041/0x2042`、`0x0c5a/0x0c5b`、`0x2035/0x2036`）。
  - `devices/tb375fc/drivers/bt/tb375fc_btsk.h`：Skywalk `NEXUS_TYPE_KERNEL_PIPE`（`com.apple.nexus.tb375fc_bt`）。
  - `devices/tb375fc/drivers/bt/tb375fc_bt_io.cpp`：IOKit `"bluetooth"` 服务（`local-mac-address`、`transport-encoding=3` H4BC、`transport-speed=3000000`）。
- 用户态（`--network` 构建默认开启，`TB375FC_BT=0` 可关闭，`TB375FC_BT_LOG=1` 开调试日志）：
  - `devices/tb375fc/userland/tb375fc_bluetool.c`（注入 `BlueTool`）：响应 `com.apple.BlueTool` XPC 启动查询，返回 `result=0, manufacturer=15, firmware="MT6637"`。
  - 随 `EXTRA_JOBS` 启动 `com.apple.bluetoothd`、`com.apple.BlueTool`、`com.apple.tccd`、`com.apple.mobile.keybagd`。

## 实机验收记录（2026-12-04）

- **R1 硬件与空中扫描（`20261203T180347Z`）**：`BGFSYS IP 0x02080000`，BT 5.4（`hci=14 rev=0x2011 lmp=14 sub=0x2503 mfg=0x0046`），`WMT_RF_CAL 1020B`，6/6 HCI OK；与 Wi-Fi SSH 并行 4 s 被动 BLE 扫描收到 6 条广播、3 台去重设备（RSSI −90…−61 dBm）；返回前 `WMT_FUNC_OFF` + BGFSYS 下电干净，`m1a_state=3`。
- **R2 原生 `bluetoothd` + CoreBluetooth（`20261203T181810Z`）**：`bluetoothd` / `BlueTool` / `tccd` / `keybagd` 全部 0 崩溃；`bluetoothd` 通过 `com.apple.uart.sk.bluetooth` + Skywalk H4BC 发出 45+ 条初始化命令全部 `st=0x00`；`tb375fc-bt-test`（`devices/tb375fc/tests/tb375fc-bt-test.m`）测得 `CBCentralManager state=5 (PoweredOn)`，`bluetoothd` 实收 7 条空中广告事件 0 丢包；设置侧栏显示 `Wi-Fi: AS9808` + `Bluetooth: On`（`work/evidence/bt-20261204/r2-shots/shot-0000.png`）。
- **R3 默认候选验收（`20261203T183931Z`，候选 `tb375fc-m4-bt-default-20261203T182617Z`）**：
  - 设置 → 蓝牙详情页绿色开关开启，实时扫描列出附近真实设备 `Mobile Phone`（`work/evidence/bt-20261204/r3-shots/shot-0000.png`）。
  - 经过 2 次 `DISPOFF/SLPIN` 锁屏/唤醒循环，蓝牙连接保持 `ready=1 ctl=1 ch=1 drop=0`（`tx=76 rx=126 vsc=22`），Wi-Fi SSH 与 SCP 自动旋转暂停/恢复正常，唤醒后设置蓝牙页仍在线（`shot-0001.png`），返回时 `WMT_FUNC_OFF` + BGFSYS 下电、`m1a_state=3`、`restored=true`。

- **R4b 蓝牙 HID 通道与默认设备名（`20261203T190050Z`，候选 `tb375fc-m4-bt-hid-r4b-20261203T190013Z`）**：
  - 移植 `IOHIDResource`（`devices/tb375fc/drivers/bt/tb375fc_hid_io.cpp`）+ `/dev/hakios-hid`（`tb375fc_hid.h`）+ `backboardd` 虚拟 HID 客户端（`tb375fc_hid_client.c` / `tb375fc_hid_parse.h`，参考 HakiOS `e069a56c`/`06ac0061`），同步在 `inject.c` 的 `input_thread` 启用 `QOS_CLASS_USER_INTERACTIVE`。
  - 实机运行 `devices/tb375fc/tests/tb375fc-hid-test.c` 全链路通过：`IOHIDResource` 创建虚拟蓝牙键盘 → `/dev/hakios-hid` → `backboardd`（PID 14 0 崩溃）0.28 ms 内解析并分发 `key 0x7/0x4 down/up` 事件后干净卸载（`adds=1 reports=2 dropped=0`）。
  - `tb375fc-wifid.c` 启动时通过 `SystemConfiguration` 补齐缺失的默认 `ComputerName`/`LocalHostName="iPad"`（不覆盖用户已设名称），设置 → 蓝牙页显示 `This iPad is discoverable as "iPad" while Bluetooth Settings is open.`（`work/evidence/bt-20261204/r4b-shots/shot-0000.png`）。
