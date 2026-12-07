# 2026-11-07：最小配置单次实机回归通过

## 交付与范围

**TB375FC / MT6897 最小设备配置已完成既定实机回归。** 同一 0 个可选驱动、单 CPU、RAM disk 内核真实执行普通 rtclock、Darwin/PID1/UID0 hello、8 秒 XNU 返回及 GIC/UFS 恢复，并回到 LOS。不是通用 MT6897 驱动、长期运行、显示、SMP 或完整 iPadOS 用户态验证。

本次是用户对修正后方案重新回复“确认”的**独立单次授权**，不是延续上一轮授权。只发出 1 次重启；无额外重启、切槽或 Fastboot 操作，授权已消费。本轮到此结束，不自动安排下一外设或下一实验。

## 既有失败与修复没有被覆盖

上一轮偏移错误和 ENOSPC 原始失败保持在 `work/evidence/tb375fc-minimal-device-20261107-1/`，记录见 [失败与主机修复](2026-11-07-tb375fc-minimal-device-failed.md)。本次证据使用全新 `...-2` 目录，不把前次 `passed=false` 改成通过。

本次采用共用几何函数：misc 起点是 LUN2 绝对 LBA8，绝对 LBA120–135 对应分区内 LBA112–127。请求及恢复从分区内 `seek=112` 开始；所有文本写入使用 `adb shell -T`，检查远端状态、dd 实际字节数以及分区回读；二进制读取才使用 `exec-out`。执行前还验证 shell-v2 的远端 `false` 返回 1。

## 精确候选及前置条件

- 候选：`work/artifacts/tb375fc-minimal-20261107-1/offline-stage0/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img`。
- 候选 SHA256：`1ee811ab67ec25340b74ed7e4453413f07012aa93b246fba188e1f69ae6ede64`，完整 64 MiB，与前次相同，未重新编译/变更内核或 stage0。
- cp0 普通 rtclock，单 CPU，0 个可选驱动，无显示探针，无 XNU 外部块设备。
- 写入前重新核对 A 槽、Android 启动完成、root、boot_a/misc 大小与原始哈希、LK/TEE 配对及 init_boot/vbmeta/vendor_boot；主机候选、备份、修复输入和已验证 stage0 哈希均通过。
- 使用新的 sequence/token/tag；原始请求、正确 armed 镜像及完整 misc 初值都保存在本次目录。

## 真实实机验收

| 项目 | 证据结果 |
| --- | --- |
| 请求位置 | 分区内 LBA112 / 448 KiB，完整 misc 回读与共用函数预期字节一致；请求块以外未改 |
| 请求消费 | sequence/token/tag 对应；M1a state=3，consume/log 两次写入均完成，CRC/内容校验通过 |
| 物理平台 | Non-secure EL1、物理 reset profile、CNTFRQ 13 MHz；不是 QEMU |
| 实际配置 | 日志 `hakios-kernel: 0 drivers built in (.config):`，`GenericARMPE: platform "TB375FC"` |
| 内核/用户态 | Darwin 22.5.0、`Hello from user space on Darwin!`、`I am process 1, uid 0, console fd 0.` |
| 普通时钟 | normal-handler=1、probe=0、single-cpu=1、return-after=8；entered=24 / completed=24 / unhandled=0 |
| GIC 恢复 | NS RAZ 视图正确；ICC EOI entry=`0x88402`、configured=`0x88400`、combined=1；PPI27/ICC/EOI 恢复、timer quiesce 通过，Distributor writes=0 |
| XNU 返回 | `loader_return_after expired`，reason=0 / code=0；日志中未出现 panic 或 PID1 退出 |
| LOS 返回 | 新 boot_id，A 槽 Android 启动完成；从发出重启到启动完成的有界观察约 69.68 秒，不把 XNU 的 8 秒误写为完整设备启动耗时 |
| 写入边界 | misc 前 448 KiB、bootctrl 与实验前相同 |
| 完整恢复 | 原 boot_a 与完整 misc 字节/哈希恢复；LK/TEE/init_boot/vbmeta/vendor_boot 与实验前相同；恢复期间 boot_id 不变，无追加重启 |

### 写入命令状态与实际字节数

四次分区写入均 shell-v2 返回 0，并独立核对原始 dd 日志：

| 动作 | 实际传输 |
| --- | --- |
| boot_a 候选 | 67108864 字节，16×4 MiB |
| misc 请求 | 4096 字节，分区内 LBA112，仅 1 块 |
| 原 boot_a 恢复 | 67108864 字节，16×4 MiB |
| misc 尾区恢复 | 65536 字节，分区内 LBA112 起共 16 块，恰好到分区末尾 |

没有 ENOSPC 或短写。最终回读的 boot_a SHA256 为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`；完整 misc 为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，且 misc 与本次原始快照字节完全相同。

## 证据位置

- 总结果：`work/evidence/tb375fc-minimal-device-20261107-2/summary.json`，`passed=true`。
- 协议/目标日志：`read-property.bin`、`read-result.json`、`xnu.log`。
- 恢复与身份：`restoration.json`、`state-before/candidate/after/final.json`、`misc-before/armed/after/final.bin`。
- 授权与实现：`approval.json`、`plan.json`、`geometry.json`、`operator-script.py` 原样临时操作脚本。
- 每个动作的 `.stdout` / `.stderr` / `.exit.json`、`events.log`、`transport.json` 和原始 `SHA256SUMS`；归档后逐项复算 SHA256SUMS 全通过。
- 主机执行日志：`work/logs/tb375fc-minimal-device-20261107-2.log`。

这里只把可复用平台配置、修复后的请求桥接及其真实完整路径回归作为交付；没有据此宣称新外设、物理显示或完整 iPadOS 已运行。下一能力须另定有界目标；本轮不自动开始。
