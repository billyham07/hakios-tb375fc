# 2026-11-07：最小配置单次实机失败与主机坐标修复

## 结果与授权边界

用户对已说明的 boot_a 候选、misc 尾区请求、一次重启及原分区恢复回复“确认”。本次仅发出 **1 次重启**，无额外重启、切槽或 Fastboot 操作。**目标失败：XNU 未被调用，不能判定新内核实机通过或失败。**

设备正常返回 A 槽 LOS。最终原 boot_a 与完整 misc 哈希完全恢复，LK/TEE/init_boot/vbmeta/vendor_boot 与实验前一致。授权已消费；随后仅分析已有证据和修复/验证主机代码，没有追加设备写入或重启。

## 原始证据

目录：`work/evidence/tb375fc-minimal-device-20261107-1/`。

- `approval.json`：本次精确确认；`operator-script.py`：当时实际执行的临时操作脚本原样副本。
- `summary.json`：原始目标总结果 `passed=false`，`reboots_issued=1`，`restoration_completed=true`。
- `read-result.json`：UFS 协议和内容校验通过，但 M1a 为 `idle`，`write_sent=0`、`write_completed=0`。这是通道空闲检查通过，不是请求消费或 XNU 启动通过。
- `misc-before.bin`、`misc-armed.bin`、`misc-after.bin`、`misc-final.bin`：完整原始快照；`read-property.bin`：592 字节原始属性；`xnu.log` 为空。
- `arm-request.stdout`、`restore-tail.stdout`：实际 dd 输出；`state-before/candidate/after/final.json`、`restoration.json`：设备状态和分区校验。
- `analysis.json`、`SHA256SUMS-analysis`：后续追加根因说明和校验清单；原 `summary.json`、`SHA256SUMS` 及失败日志没有改写。

候选：`work/artifacts/tb375fc-minimal-20261107-1/offline-stage0/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img`，SHA256 `1ee811ab67ec25340b74ed7e4453413f07012aa93b246fba188e1f69ae6ede64`，64 MiB、cp0 普通 rtclock、无显示探针。

## 根因：操作脚本混淆 LUN 与分区坐标

这是本次操作脚本错误，不是取得了内核启动失败证据。

| 坐标 | 正确值 |
| --- | --- |
| misc 起点 | LUN2 绝对 LBA8 |
| misc 大小 | 512 KiB，128 个 4096 字节块 |
| 既有请求/日志白名单 | LUN2 绝对 LBA120–135 |
| 换算为 misc 内位置 | 分区内 LBA112–127，即 448–512 KiB |
| 分区路径请求写入 | `bs=4096 seek=112 count=1` |
| 分区路径尾区恢复 | `bs=4096 seek=112 count=16` |

操作脚本错误地用 `seek=120` 写 `/dev/block/by-name/misc`，因此请求被写到分区内 480 KiB，即绝对 LBA128，比正确请求位置晚 32 KiB。实际写入的一个请求块仍在已授权尾区内，但 stage0 在绝对 LBA120 读取到全零头，按 `m1a_process()` 的现有准入规则返回 `idle`，没有调用 `xnu_boot_run()`。

原始快照证明：

- armed 的分区内 LBA112 仍为原始全零请求头；M1AR 请求实际位于分区内 LBA120。
- `misc-after.bin` 与 `misc-armed.bin` 字节完全相同；stage0 未消费请求或写日志。
- M1a idle / 零次写入与上述代码分支一致。空 XNU 日志不能证明新配置发生 panic，也不能用空日志中“没有 panic 字符串”证明内核无 panic。

此前 QEMU 工具在原始 LUN 文件的 LBA120 写请求是正确的；错误是把它的原始 LUN 坐标直接复制到 Android 分区路径。修复因此针对主机坐标桥接，不改 loader/UFS/XNU 状态机或白名单。

## 同源恢复错误及传输状态问题

尾区恢复也误用了 `seek=120 count=16`，起点为 480 KiB，尝试覆盖至 544 KiB。`restore-tail.stdout` 明确记录 `No space left on device`，实际只写了 8 块 / 32768 字节。该命令并未成功完成 64 KiB 恢复，不把它改写成成功日志。

操作脚本使用 `adb exec-out`，主机返回码没有暴露远端 dd 错误，因而未在命令层捕获该失败。最后仍然能够证明恢复，是因为原尾区全零且本次只改变了其中后半部的一个块：最终**完整 misc 字节与原始快照相同，boot_a 与原始备份哈希相同**。这不抵消命令错误；已单独记录，后续不能只靠传输返回码。

只读验证确认 `adb shell -T su -c false` 正确返回 1。后续文本写入必须使用 shell-v2 返回状态、检查实际 dd 字节数/错误并回读校验，不能复用原临时脚本。

## 根因修复及真实主机验收

- `devices/tb375fc/platform.json` 增加已验证 misc 起始 LBA8 / 大小 512 KiB，明确两种坐标。
- 新增 `bin/ipados-misc-request.py`：仅主机工具，统一计算相对 LBA112；准备/验证完整分区快照中的请求位置；拒绝错误几何、错误 CRC、错位 armed 镜像；提供 dd 文本结果/短写校验函数。**不连接设备、不授予设备授权。**
- `bin/ipados-tb375fc-build.py` 配置预检复用该几何核验。
- `bin/ipados-ufs-m1b-qemu-check.py` 使用同一函数先放置分区请求，再映射到原始 LUN 文件，而不再让两个路径各自手算位置。
- `docs/hardware.md`、设备层 README 明确绝对 LBA 与分区 LBA、请求和恢复的相同起点。

验收：`work/evidence/tb375fc-misc-offset-host-20261107-1/validation.json`，所有检查通过。使用的是本次真实失败快照，不是替代实机的 mock：

1. 原错位 armed 镜像被实际 CLI 拒绝，且拒绝前不创建输出目录。
2. 正确位置为分区内 LBA112；请求块之外所有字节不变；恢复范围恰好到 512 KiB 分区末尾。
3. 错 CRC、错误分区起点均被拒绝。
4. 对本次真实 ENOSPC/32 KiB 输出，即使传入返回码 0 也拒绝；对本次真实成功 4 KiB 输出则通过。
5. 远端 `--check-only` 配置预检通过：`work/logs/tb375fc-config-offset-fixed-20261107-1/`。
6. 新共用放置路径的真实 QEMU cp0 普通 rtclock/Darwin/hello/恢复/返回通过：`work/logs/tb375fc-offset-fixed-qemu-20261107-1/`。

stage0、内核、载荷和物理候选均未改变，因此没有为了主机坐标修复重复编译内核或扩大到新的硬件行为。此前 cp21/cp51 的内核路径没有变更，本次不为该主机修复追加无关回归。

## 停止与待办

本轮交付了原始失败证据、明确操作根因、可复用主机修复及真实主机/QEMU 验收；**最小配置实机目标仍未完成**。

后续唯一目标仍是同一候选的单次普通 rtclock/hello 实机回归，但必须采用修复后的坐标和文本状态校验，重新核对当前设备，并取得新的精确单次授权。旧预检 plan 和原临时操作脚本仅保留作历史，不再作为可执行指令。不继续显示、GZ/SMMU、输入、XNU 块设备或 SMP。
