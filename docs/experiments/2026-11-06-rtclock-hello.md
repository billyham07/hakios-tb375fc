# 普通 rtclock → Darwin / hello 候选（2026-11-06）

## 当前结论与授权

**用户确认“授权操作”后，已完成一次实机实验：普通 rtclock、Darwin 横幅、PID1/UID0 hello、调度定时返回及恢复全部通过。** 原 boot_a 和完整 misc 已精确恢复，仅一次重启，无待恢复项。本次授权已用完，不延续到下一轮。

以下主机准备结果及其 `candidate_deployment_approved=false` 保留当时快照；真实授权与实机结果见本文末和实机证据目录。

本次唯一已验证候选：

```text
work/artifacts/ufs-link-reset-read-m1b-rtclock-20261106-3/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 5ebfb1609a9d09963b032d644abebb26b2982057d4d878a70c2aaeac7f3b4038
大小 67108864 字节（64 MiB），boot v4，完整未签名 AVB footer
XNUP work/artifacts/xnu-rtclock-20261106-3/payload.bin
XNUP SHA256 67224992bac6281d2e512c3b9519a9792b38c80b39140724b575c781a93b3663
```

前两版仅为本轮主机中间产物，不再作为待上板候选。汇总、源码快照、精确差异和参数拒绝日志：`work/evidence/rtclock-host-20261106-1/`；修改前快照：`work/evidence/rtclock-prechange-20261106-1/`。未清理、提交或重放既有第三方源码改动。

## 实现与新增状态分析

- 新增显式 `--xnu-rtclock` 构建选项，仅接受 M1b checkpoint 0；检查器对应 `--checkpoint 0 --rtclock`。未指定时保留原行为，其他实机候选仍默认只读预检，不能靠删门禁放行。
- Apple DT 的 `tb375fc,rtclock-return=1` 合约要求 NS、单核、checkpoint 0、`loader_return_after=8` 且无 `bootcpu`。IRQ handler 真正调用普通 `rtclock_intr(TRUE)`，不执行 cp21 的早期 IRQ probe，也不在 cp21 返回。
- 复用已实机通过的 GIC 初始化与隔离：保留 DS=0 firmware Group，PPI27 priority=0 / PMR=0x90，临时屏蔽外来本地 IRQ，只读检查竞争 SPI；不写 Distributor、WAKER 或隐藏 Secure Group。
- 新模式在 SPI attach/mask/unmask/detach、SGI 和 CPU shutdown 入口拒绝超范围操作；意外外来 IRQ 不由通用 handler 清 pending/active，无法恢复时 stage0 停驻。不是完整外设或多核上下文切换。
- 在普通 rtclock 调用前后分别计数，仅启用显式单核模式时采样，退出日志证明中断确实反复进入并完成普通时钟路径。
- **线程态定时返回先屏蔽 DAIF、关闭 CNTV，再完成自有 IRQ 和清理日志**，防止仅依赖物理返回桩而在清理日志期间被后续 tick 重入；正常泛用平台路径不改其行为。
- stage0 物理返回桩、`gic_return_prepare/restore/verified` 扩展到显式普通时钟模式，复用 cp21 的 PPI27 active/pending、全部本地 enable、优先级、ICC_CTLR/PMR/BPR/IGRPEN/AP1 恢复；timer 系统寄存器仍走既有保存恢复。恢复失配不交接 LOS。
- 源码分析：本候选 DT 只枚举一个 CPU 和 GIC，无 UART、virtio、UFS、GPU、触控或网络设备节点，video 为零；根文件系统是原 XNUP 中未变的 RAM disk。当前 `.config` 仅启用四个 virtio 驱动，无对应 DT 设备；`GenericARMPE` 不在单核路径启动 PSCI CPU_ON/SGI，Framebuffer 无地址时拒绝。没有新增物理设备驱动的寄存器或 DMA 所有权。UFS 请求、CDB/LUN/LBA/DMA 白名单和 boot 打包协议未改。
- 实际修改六处：`stage0/{xnu_boot.c,gic_return.c,start.S}`、`bin/{ipados-stage0-build.py,ipados-ufs-m1b-qemu-check.py}`、真实参与编译的 `work/sources/hakios-xnu-kernel/xnu-src/xnu-8796.121.2/osfmk/arm64/gic_v3_irq.c`。

## 最终版本真实验证

| 证据 | 结果 |
| --- | --- |
| `work/logs/rtclock-kernel-20261106-3.log` | 重新编译链接；构建封装器通过，仅接受既有 kext symbol-set/export 步骤失败，不宣称所有 make 步骤零错误 |
| `work/logs/m1b-rtclock-20261106-3/result.json` | 13 项通过：Darwin、PID1/UID0 hello、反复普通 rtclock、定时返回、GIC 恢复、CRC、测试区外不变和 Linux 返回关机 |
| `work/logs/m1b-rtclock-ns-final-20261106-2/result.json` | 真实 DS=0 NS 四例全部通过，详情如下 |
| `work/logs/m1b-cp21-rtclock-final-20261106-2/result.json` | cp21 两次 IRQ、恢复等 8 项回归通过 |
| `work/logs/m1b-cp51-rtclock-final-20261106-2/result.json` | cp51 初始化、恢复等 7 项回归通过 |
| `work/artifacts/ufs-link-reset-read-m1b-rtclock-20261106-3/result.json` | 14 项离线检查通过，`candidate_deployment_approved=false` |
| `work/evidence/rtclock-host-20261106-1/summary.json` | 汇总通过；3 个不合法参数组合均退出 2 且不创建输出目录 |

NS 使用原 QEMU `virt,secure=on,virtualization=off,gic-version=3` 和调试接口建立真实 Secure Group1NS，再恢复 NS EL1；Secure Group=0xffffffff、NS Group=0、NS CTLR=0x12。未改 QEMU 模型或伪造内核读值。固件夹具仅用于 QEMU，不进入实机候选。

1. 正常路径：58 次普通 rtclock 进入/完成，Darwin/hello 和 8 秒调度定时返回通过。
2. 外来 PPI28 pending：59 次普通 rtclock 完成；PPI28 的 pending、enable、priority 保留/恢复。
3. 竞争 SPI32：初始化前拒绝；rtclock 计数 0，未出现 Darwin、hello 或定时返回成功标志，状态恢复并返回 Linux。
4. 返回前调试注入自有 PPI27 active：58 次 rtclock 完成，残留 active 清理和恢复通过。注入为测试故障，不冒充自然故障。

四例均保留原始 serial、XNU 日志、协议结果及总线 trace；受控内核/恢复区间无 Distributor 写入，redistributor 写入限定于本地 enable 和 PPI27 priority/pending/active。调试注入在夹具中单列。

早期 `m1b-rtclock-ns-20261106-1` 中竞争 SPI 的“reason=0 不应出现”断言失败：现有 panic 也通过 `loader_return()` 给出 reason=0/code=0，不能据此判定功能通过或失败。改为核对明确拒绝日志、rtclock=0、目标成功标志缺失；`...ns-20261106-2` 和上述最终四例通过。原失败记录不改写。前两版结果保留；最终只使用第 3 版载荷。

## 复验入口（仅主机）

```bash
cd /root/tb375fc-adb/ipados-port
source work/env.sh
export IPADOS_XNU_PAYLOAD="$PWD/work/artifacts/xnu-rtclock-20261106-3/payload.bin"
python3 bin/ipados-ufs-m1b-qemu-check.py --checkpoint 0 --rtclock --out work/logs/m1b-rtclock-<新目录>
python3 bin/ipados-stage0-build.py --variant ufs-link-reset-read-m1b --xnu-checkpoint 0 --xnu-rtclock --out work/artifacts/m1b-rtclock-<新目录>
```

## 本次已授权并执行的范围

目标：普通 rtclock、Darwin/hello、8 秒调度定时返回及状态恢复。仅向 A 槽 `boot_a` 写入上列唯一候选，使用既定 misc 尾部 64 KiB 请求/日志区，**仅一次重启**。不切槽、不改其他分区或用户数据；实施前重新核对精确固件、LK/TEE、备份、槽位及测试区初值。

正常返回 LOS 后恢复原 boot_a（SHA256 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`）和实验前 misc 尾区并回读，核对完整 misc、bootctrl、init_boot/vbmeta 不变，不为恢复追加重启。失联、超时或恢复失配时停止，不自动 Fastboot/重启。

**8 秒返回依赖普通内核调度，不是独立硬件 watchdog；若到达调度器前卡住、IRQ 不工作或状态失配，不能保证自动返回 LOS。** 本次实机已验证下述短时路径，不据此推广为长期稳定性、完整 iPadOS 或平台驱动可用。

## 实机结果（16:41–16:42）

证据：`work/evidence/ufs-m1b-rtclock-device-20261106-1/`；操作日志：`work/logs/rtclock-approved-device-run-20261106-1.log`。

- 用户明确授权“授权操作”，记录于 `approval.json`。16:41:37 武装唯一 seq=9、token=0x4d314237 请求，只改 misc 尾部首个 4 KiB 请求块；候选 boot_a 完整回读匹配后，16:41:39.340 发出唯一重启。
- `group-view=nonsecure-raz ds=0 allocation=firmware`，`gic-eoi: entry=0x88402 configured=0x88400 combined=1`。
- `gic-rtclock: normal-handler=1 probe=0 single-cpu=1 return-after=8`；出现 `Hello from user space on Darwin!`、`I am process 1, uid 0, console fd 0.` 和 `Darwin Kernel Version 22.5.0`。
- 调度器执行 `--- loader_return_after expired ---`，`gic-rtclock: entered=24 completed=24 unhandled=0 single-cpu=1 dist-writes=0`。不是 cp21 probe：普通 rtclock 真实调用并完成，进入了 BSD 和最小 PID1 用户态。
- `xnu-return reason=0 code=0`，`gic-return: verified=1 scope=ppi27-icc-eoi timer-quiesced=1`；请求消费、身份和日志 CRC 正确。成功由目标日志共同判定，不只看 reason=0 或回到 LOS。
- 16:42:50.183，新 Android 在 A 槽启动完成，距获准重启 70.84 秒；16:42:52.472 原 boot_a 和完整 misc 精确恢复并回读校验。恢复仅写 boot_a 和 misc 尾部 64 KiB，misc 前缀/bootctrl/init_boot/vbmeta 未变，没有追加重启。
- `summary.json` 的 19 项目标/安全检查和 `restoration.json` 的 6 项检查全部通过；`status.json` 无失败、无待恢复项，reboots_issued=1、additional_reboots=0。
- USB 协商 480 Mbps，Wi-Fi 局域网可达但无现有 Wi-Fi ADB 入口；本次单个 64 MiB 镜像/回退使用现有 USB，没有开启临时服务、并发写分区或 Fastboot 操作。

本次达到的是**TB375FC 实机最小 Darwin 用户态**，不是完整 iPadOS。显示、触控、GPU、Wi-Fi、多核及长期负载均未由本次验证。下一目标转入本机显示输出适配准备，先只读核验交接和内存，新的设备写入或重启需重新确认。
