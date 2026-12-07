# M2b 单次实机：入口拒绝，已完整恢复并停止

日期：2026-11-07（台北时间）。本次依据用户先“确认”、再“就绪”，执行了已说明候选的 **1 次**实验，无追加重启、切槽或 Fastboot。

## 结果与停止决策

**M2b 实机未通过。stage0 的准入函数返回拒绝，XNU 未进入。** 不存在本轮 XNU/PID1 按键事件、普通 rtclock 或新增按键恢复验收。正常返回 LOS 与 UFS 日志成功不能替代目标通过。

原 `boot_a`、`misc` 尾区已按授权恢复，完整 `misc` 和受保护固件哈希匹配；无待恢复项。单次授权已消费。本候选不得自动重跑，不绕过准入检查，也不自动换候选。**本轮交付是有证据的停止决策，不是新增按键能力或精确寄存器根因修复。**

## 候选与前置核验

- 候选：`work/artifacts/tb375fc-m2b-20261107-1/offline-stage0/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img`，完整 64 MiB。
- SHA256：`34bdc9d9638bf798718d8e51f68ea644ccfde9d733fae13595c1406185c0ee93`，未重编译、更换或修改候选。
- 主机源码/payload/kernel 身份、三项 QEMU 结果和物理 key-only/cp0/普通 rtclock 标志均重新核对；`boot_a` 回退备份、当前槽/root/电量/尺寸、LK/TEE/init_boot/vbmeta/vendor_boot 与新鲜完整 misc 初值已核验。
- 之前只读预检的 ADB shell 引号失败原样保留在上级目录；修正临时操作封装后通过，并未因此发生设备写入或重启。
- 本次所有文本 root 操作使用 `adb shell -T`，对整个 `su -c` 命令作 shell 引号保护，先验证远端 false 为退出码 1。每次 dd 还验证退出码、实际字节数与完整分区回读。二进制提取才使用 exec-out。

## 单次执行与原始证据

证据：`work/evidence/tb375fc-m2b-device-20261107-1/execution/`。

- `summary.json`：`passed=false`，`reboots_issued=1`，`additional_reboots=0`，`restoration_completed=true`，`restoration_pending=false`。
- 03:02:24 开始候选写入，03:02:26 候选/请求完整回读通过，03:04:19 发出唯一一次重启；03:05:19 新 A 槽 LOS 完成，约 **60.73 秒**；03:05:22 原分区恢复结束。时间为台北时间。
- 原始 `xnu.log` 实际只有 stage0/UFS 身份及下列拒绝消息：

```text
TB375FC stage0 M1a partition channel OK
seq=0x000000006aee243f token=0x00000000cd0043fd ... tag=tb375fc-m2b-device-20261107-1
gic-return: entry refused; XNU not entered
```

- UFS 请求身份/消费、日志 CRC/回读、两次既定 stage0 尾区写入及宿主恢复通过。精确日志和内容校验在 `read-result.json`。
- 原 `gic_return_prepare()` 的前置条件和新增 `key_ro_prepare()` 共用同一拒绝消息。**本候选没有把失败谓词及入口寄存器值写入日志，不能判断是哪一项拒绝。** 不能据此猜为 KP_EN、时钟、MEM、SPI170 edge/enable/pending/active 或安全权限问题。
- 用户按键提示按前一轮启动计时估算，在本次发出 reboot 后约 21 秒提示一次轻按/松开；`host-key-cue.json` 有原始计时。它不是实时 XNU 存活检测或物理按键事件证据。此次明确未进入 XNU，不能改写为“只是用户错过窗口”。
- `summary.json` 中 `spi170_pending_w1c_branch_count` 是临时脚本固定说明文字，不是本次退出状态通过证据；本次 `checks.key_exit_state_verified=false`。同样，“无 panic 字样”不证明 XNU 稳定，因为 XNU 根本未运行。独立 `interpretation.json` 明确这些边界，原 summary/log 没有修改。

## 写入范围与恢复

| 动作 | 字节数 | 范围 |
| --- | --- | --- |
| 候选 boot_a | 67108864 | 整分区，16 × 4 MiB |
| 一次性请求 | 4096 | misc 分区内 LBA112 / 448 KiB |
| 原 boot_a 恢复 | 67108864 | 整分区，16 × 4 MiB |
| 原 misc 尾区恢复 | 65536 | 分区内 LBA112–127 |

没有写 misc 前 448 KiB、bootctrl 或其他分区。原始 dd stdout/stderr/退出码与回读 SHA 均保存，未发生短写、ENOSPC 或追加重启。

`restoration.json` 的六项全部通过：

- boot_a：`eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`。
- 完整 misc：`5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，与本次新鲜初值逐字节相同。
- misc 前 448 KiB/bootctrl 和 LK/TEE/init_boot/vbmeta/vendor_boot 未变。
- 当前 A 槽 LOS、boot_completed=1、root；恢复前后 boot_id 同为 `2d79b5d4-0f92-4f3a-a6e1-e609abbdd68b`。整个实验仅此一次 boot_id 变化。
- 原始 evidence 的 SHA256SUMS 全部复算通过；之后新增的独立解释文件另有校验，不覆盖原始失败证据清单。
- 临时单次 `operator-script.py` 只作本次原样归档，不纳入 bin、不重跑。主机启动 SSH 曾等待超时；只检查了现有状态，没有重启脚本或重复写入。记录证明首次 host cue 前重启计数仍为 0，最终为 1。

## 当前边界

M2a/原最小设备能力的已有实机证据保留；M2b 源码基线哈希不因本次失败而刷新。

**现在停止设备支线，等待后续明确任务。** 再次提出设备候选之前，须在独立有界任务中解决“准入拒绝缺少具体原因”的诊断缺口，并说明依据与恢复范围；不能直接关闭保护条件或反复上板试错。任何新分区写入或重启均须重新逐次确认。显示、其他输入、根卷、SMP 不展开。
