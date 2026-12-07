# 2026-11-07：M2c 单次实机 APFS 根已挂载，PID1 SIGBUS，已恢复停止

## 结果与停止决策

**M2c 完整实机验收未通过。** 本次实际进入 XNU，内核挂载了 4 MiB APFS 的 `TB375FC-M2c` 根卷；随后从 `/sbin/launchd` 启动的 PID1 在 hello/读文件验收输出前因 **SIGBUS** 退出，触发 `initproc failed to start` panic。

这不是 M2b 的准入拒绝，也不是正常 8 秒定时到期，更不是用户按键时机问题。确切故障 PC/访问地址与底层原因尚无本轮证据，不把 SIGBUS 自动解释成某种总线权限、APFS page-in 或指令问题。

设备已回到 A 槽 LOS，原 boot_a/完整 misc 恢复核验通过，受保护固件不变，无待恢复项。**仅发出 1 次重启，授权已消费；到此停止，不原样重跑、换候选或追加诊断上板。**

本轮可交付事实是：物理 XNU/APFS 内核根挂载成立，但此候选的完整 PID1 根验收必须拒绝；主机/QEMU 成功不足以批准实机功能完成。主机实现及原通过证据保持不变。

## 授权、候选与预检

用户在明确获知候选、boot_a/misc 范围、一次重启、风险和原分区回退后回复：

> 确认本次 M2c 单次上板

- 候选：`work/artifacts/tb375fc-m2c-20261107-3/offline-stage0/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img`，完整 64 MiB。
- SHA256：`449cf7e8402156db12f2c017fa50f4d2d0d644fb80b9df904fcbfd0af2d9ae92`；未重编译、更换或修改候选。
- 上板前同步检查全一致；真实来源文件/kernel/PID1/root.apfs/payload 哈希、QEMU 和兼容性结果、物理 cp0/普通 rtclock/无 key/无 UFS 驱动 opt-in 标志核对通过。
- 设备 TB375FC，A 槽 LOS、boot_completed=1、root、电量 94%。原 boot_a 与 64 MiB 回退备份哈希匹配；完整 misc 新鲜 512 KiB 初值保存，LK/TEE/init_boot/vbmeta/vendor_boot 配对核验通过。
- 所有文本 root 操作用 `adb shell -T` 并保护整个 `su -c` 参数；先验证 false 返回 1。dd 核对退出码、字节数和分区完整回读。二进制提取才用 exec-out。
- 临时单次操作器采用独立 precheck/execution 目录与排他锁；execution 已存在即拒绝复用。原样归档在 evidence，不加入 bin 或作为下一轮入口。

## 原始证据与真实结果

目录：`work/evidence/tb375fc-m2c-device-20261107-1/`。

- `precheck/summary.json` passed=true，设备分区写入/重启均为 0。
- `execution/summary.json` passed=false，reboots_issued=1，additional_reboots=0，restoration_completed=true，restoration_pending=false。
- `execution/restoration.json` 六项全部通过。
- `execution/read-result.json` 的 UFS 请求身份/消费、CRC/回读及两次既定 stage0 尾区写入通过；`execution/xnu.log` 含完整内核和 panic 记录。
- 独立 `interpretation.json` 明确字段解释及结论边界，未改原始 summary/log。

关键日志：

```text
BSD root: md0, major 1, minor 0
apfs: volume 0 "TB375FC-M2c" of container 0 (at 0 MB): 3 files, 6 directories, 28 blocks of 4096 used
load_init_program: attempting to load /sbin/launchd
pid 1 exited -- exit reason namespace 2 subcode 0xa, description none
panic(...): initproc failed to start -- exit reason namespace 2 subcode 0xa description: none
gic-rtclock: entered=6 completed=6 unhandled=0 single-cpu=1 dist-writes=0
```

- 本树 `bsd/sys/reason.h:89` 定义 OS_REASON_SIGNAL=2，`bsd/sys/signal.h:98` 定义 SIGBUS=10；因此可解释为 PID1 因 SIGBUS 退出。仅此信号码不能定位根因。
- 没有 PID1/UID0 hello、`M2c: root=...`、文件读/符号链接/拒写验收成功输出，不能称实机用户态通过。
- 没有 `--- loader_return_after expired ---`；6/6 个普通 rtclock IRQ 及 GIC/timer 恢复不等于正常 8 秒到期。
- `xnu-return reason=0 code=0` 本轮也出现在 panic 返回中。summary 的 `normal_xnu_return=true` 只匹配该数值，**不是成功验收**；`no_root_test_or_restore_error=true` 也只是未命中特定错误字符串，不能解释成无 panic。总 passed=false 与原 panic 证据为准。
- 原始 precheck/execution 的 SHA256SUMS 分别复算全部通过；操作结束后另封存最终全目录清单，不覆盖旧清单。

## 单次写入、返回与恢复

台北时间 19:53:42 开始候选写入，19:53:45 发出唯一重启；约 **63.79 秒**后新 A 槽 LOS 完成；19:54:52 原分区恢复核验结束。

| 动作 | 字节数 | 目标范围 |
| --- | --- | --- |
| 候选 boot_a | 67108864 | 整分区，16 × 4 MiB |
| 一次性请求 | 4096 | misc 分区内 LBA112 / 448 KiB |
| 原 boot_a 恢复 | 67108864 | 整分区 |
| 原 misc 尾区恢复 | 65536 | 分区内 LBA112–127 |

- 主机只写上述四次；stage0 仍只在既定尾区消费请求和写日志。未写 misc 前 448 KiB、bootctrl、其他分区或用户资料，未切槽/Fastboot/追加重启。
- 原 boot_a SHA256：`eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`，恢复匹配。
- 完整 misc SHA256：`5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，与本次原始 512 KiB 逐字节相同。
- LK/TEE/init_boot/vbmeta/vendor_boot 与初值一致；恢复后 boot_completed=1、A 槽 LOS、root。
- boot_id 从 `2d79b5d4-0f92-4f3a-a6e1-e609abbdd68b` 变为 `06748f50-f116-484b-8eb7-6b36d98cc679`；恢复前后后一个 ID 相同，恢复未引起重启。

## 当前边界

本次只按已确认范围完成一次上板、取证与原分区恢复；没有改实现、生成新候选、刷新实机源码基线或开启根因修复任务。

若后续明确要求继续，只能先有界定位“APFS 根执行 PID1 的 SIGBUS”差异；不猜根因，不把本轮日志当作新设备实验授权。禁止原样重跑或用关闭保护条件替代定位。物理 UFS 根卷、GPT/IOMedia/HFS、其他外设和完整 iPadOS 用户态仍不在本轮范围。
