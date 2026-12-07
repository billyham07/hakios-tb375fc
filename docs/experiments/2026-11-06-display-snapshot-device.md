# 2026-11-06 被动显示配置快照：实机结果与恢复

## 结论

用户明确确认“可以，授权操作”后，第 4 版候选完成一次实机实验：**8 个 OVL 实例的 191 个白名单配置字全部读回，原 XNU Darwin/hello、普通 rtclock、定时返回和 LOS 返回通过，原 boot_a 与完整 misc 已恢复校验。**

本实验只验证被动配置读取，不验证显示输出、CPU 可写 framebuffer、DMA 地址转换或持续扫描。

## 执行范围与恢复

- 候选：`work/artifacts/ufs-m1b-display-snapshot-20261106-4/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img`
- SHA256：`2745c9a841bcdad9d32ea4eeddc56e2cb4b0ea4a84d7bb98ae0e6f5a4e9c3fce`
- 授权：`work/evidence/ufs-m1b-display-device-20261106-1/approval.json`
- 结果：同目录 `summary.json`，24 项目标/安全检查全部通过。
- 恢复：同目录 `restoration.json`，6 项检查全部通过。

17:53:02 发出唯一一次获准重启；17:54:09 观察到新的 A 槽 Android 完成启动，约 66.682 秒；17:54:12 完成原分区恢复与回读。

原 boot_a 与完整 524,288 字节 misc 精确恢复；实验期间 misc 前 448 KiB 和 bootctrl 未变，init_boot、vbmeta、vendor_boot、LK、TEE 未变。没有切槽、Fastboot 或追加重启。`status.json` 为 `phase=completed`、`restored=true`、`recovery_required=false`、`functional_checks_passed=true`。授权已经用完，不延伸到新实验。

## 原始快照

日志明确保留边界：

```text
display-snapshot-v1: phase=consumed-request-pre-xnu writes=0 dma-addresses=opaque
display-snapshot: sampled-engines=0x08 scanout-verified=0 physical-fb-verified=0
```

- 8 个 OVL 实例、191 个地址均完成读取，没有入口拒绝或跳过；地址全部属于既定白名单，记录完整。
- 不写 framebuffer、显示、时钟、电源或 SMMU 寄存器，不新增 IRQ。8 个实例可读不表示它们都在扫描。
- 原始快照：`display-snapshot.json`；协议解码：`read-result.json`；完整日志：`xnu.log`。

两个首实例 `0x14402000`、`0x14602000` 的 SRC_CON 均为 3；L0/L1 的 CON 为 `0x21ff`，pitch 为 11,776 字节，ROI/SRC_SIZE 为 1483×1840。L0/L1 两侧 DMA 原始值分别相差 `0x16d4`。按 4 Bpp 算术对应 x=1461，两个 1483 像素源窗口相交 22 像素；这只是已采集配置的派生算术，不是最终裁剪/重叠机制结论。详见 `configuration-analysis.json`。

## 原用户态路径回归

同一候选中，普通 rtclock 进入/完成均为 24 次，unhandled=0；Darwin 横幅、PID1/UID0 hello、调度定时返回和 GIC/timer 恢复均通过。配置读取发生在 XNU 前，原 XNU 载荷未因快照功能改变。

这仍不覆盖快照 MMIO 阶段的总线停滞风险；8 秒定时返回不是硬件 watchdog。当前也未验证 SMP、长期运行、复杂负载或外设状态切换。

## 下一离线目标

基于现有快照闭合双路裁剪/重叠、DMA→CPU 地址关系、像素/alpha 和 16 KiB 页映射边界，形成最小可逆可见图案的准入方案。上述地址落在显示保留区不能单独证明 CPU 可写所有权，不能直接填入 boot_video 或开始绘制。

任何后续设备写入或重启都需要新的明确授权。

## 证据与文档

- 构建/历史失败：[主机记录](2026-11-06-display-snapshot-host.md)
- 准入方案：[display.md](../display.md)
- 精确寄存器审计：[display-registers.md](../display-registers.md)
- 当前状态：[status.md](../status.md)

原始证据 SHA256SUMS 在增加派生分析和文档快照后重新生成；既有 summary、日志和恢复文件未修改。
