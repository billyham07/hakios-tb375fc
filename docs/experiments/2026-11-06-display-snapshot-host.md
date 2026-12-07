# 2026-11-06 只读显示配置快照：实现与主机验证

## 本轮完成

从精确本机 LK 的参数构造追踪到 OVL 寄存器写入，并用与设备哈希匹配的 vendor_boot 中的实际显示/时钟/电源模块交叉核验。实现受白名单、电源和时钟守卫约束的被动快照，复用原 M1b/UFS、普通 rtclock 与 LOS 返回路径。

本轮仅做主机分析、构建/QEMU，以及读取设备模块目录、已加载模块名和 vendor_boot 哈希；**设备分区写入 0 次，重启 0 次，显示 MMIO 读取/写入 0 次**。没有挂载 debugfs、唤醒、安装模块或改设置。

## 改动

- 新增 `stage0/display_snapshot.c` / `.h`：真实 FDT 精确 profile 检查；固定 191 个只读地址；电源/时钟不满足时跳过；原始 DMA 地址保持 opaque，不画屏。
- 新增 `stage0/display_snapshot_host_test.c`：真实 FDT、畸形/截断及机型拒绝、只读地址白名单、电源/时钟策略和输出容量检查；ASan/UBSan，无 MMIO mock。
- `stage0/ufs_hce.c` 仅在显式宏下保存 FDT；`stage0/ufs_ro.c` 仅在请求成功消费后、XNU 前追加快照日志。未改 CDB、LUN、LBA、DMA 白名单、写命令数或恢复行为。
- `bin/ipados-stage0-build.py` / `bin/ipados-ufs-m1b-qemu-check.py`：新增显式 `--display-snapshot`，只允许隔离 M1b checkpoint 0 rtclock 且不能混用 next-hook。默认关闭。
- `bin/ipados-stage0-device.sh`：显示候选写入前额外只读核验精确 vendor_boot 哈希；未执行 write/restore 分支，写入前守卫尚未实机执行到该分支。
- 目标对象新增 ABS relocation 拒绝，防止重定位 loader 使用链接地址字符串指针。已验证默认不开快照时 stage0 与上一轮已通过基线逐字节相同；XNU 工作树、内核载荷和 boot_video 未改变。

## 最终候选（仅此版可申请上板）

```text
work/artifacts/ufs-m1b-display-snapshot-20261106-4/
  boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256: 2745c9a841bcdad9d32ea4eeddc56e2cb4b0ea4a84d7bb98ae0e6f5a4e9c3fce
```

完整镜像 64 MiB；stage0 56,963 字节；载荷 footprint `0x325b000`，仍低于原 DTB。XNU payload 与实机 hello 基线完全相同。

- 最终主机汇总：`work/evidence/display-audit-host-20261106-1/final-summary.json`，16 项汇总检查全部通过，`candidate_ready_for_confirmation=true`、`candidate_deployment_approved=false`。
- 候选 `result.json` 的 16 项构建/离线检查通过。
- `work/logs/m1b-display-snapshot-20261106-3/result.json`：14 项真实 QEMU 集成检查通过，包括普通 rtclock、Darwin、PID1/UID0 hello、定时返回、GIC 恢复、尾区外不变和显示 MMIO 明确跳过。
- `current-fdt-final.log`：当前实机只读采集的 FDT 也通过最终解析/策略测试。
- `source-verified/`、`implementation.diff`：最终改动及已有文件的最小差异；嵌套 XNU 工作树状态与开工前一致。
- `exact-module-tables-v2.json`：精确固件模块表核对；SPM/CG 字段顺序、状态偏移及八个 engine 位检查通过。
- `SHA256SUMS`：本轮证据校验清单。

这些结果**不证明物理 MMIO 可访问、扫描活跃、图层地址是 PA 或显示功能通过**。QEMU 不具备本机显示资源，日志明确跳过，不能当作硬件模拟成功。

## 保留的失败与修正

1. 首次 shell 未加载已有 `work/env.sh`，缺少 `ld.lld`。加载既有工具链后重跑，未安装/改写系统工具；第 1 版未产出候选。
2. 第 2 版物理构建用当前 Android 启动后 FDT，已含旧 `tb375fc,ufs-read`，既有“重复属性拒绝”测试按设计终止。改用既有未含该属性的主机基准，未放宽 FDT 编辑或覆盖规则；当前 FDT 的只读 profile 测试单独保留。
3. 第 3 版虽完成主机构建，但审阅发现 `char *const` 字符串表产生 ABS relocation，重定位后的物理 loader 不安全。改为二维字符数组并新增对象检查；**第 3 版不可上板**。第 4 版和最终 QEMU 均重跑通过。
4. 临时 ELF 表解码器两次分别误用 gate shift 偏移及寄存器结构字段顺序；查验精确原始表与固定参考头文件后修正。原 `exact-module-tables.json` / `summary.json` 的失败保留，不修改为成功；现行结论只看 `exact-module-tables-v2.json` 与 `final-summary.json`。这些是临时验证器修正，没有为迎合检查改变实际时钟地址或 engine 位。

## 待确认的一次实机实验

当前没有新授权，未上板。拟申请范围：

- 仅把上述第 4 版完整候选写入 boot_a；仅在 misc 分区末尾 64 KiB 写请求/日志，保留此前所有 CDB、LUN、LBA、长度和 DMA 限制。
- 仅一次重启，进行受守卫保护的配置读取，再运行原短时 XNU hello 并按原路径返回 LOS；不写 framebuffer、显示寄存器、时钟、电源或 SMMU，不新增 IRQ 状态。
- 正常返回后恢复原 boot_a 和 misc 尾部测试区，回读核验 boot_a 与完整 misc，检查 bootctrl/init_boot/vbmeta 未变。
- MMIO 异常或总线阻塞可能发生在 XNU 前，8 秒普通调度返回不覆盖该阶段。若未返回则停止并报告，不自动追加重启或切槽；异常恢复按既定备份入口另行说明和确认。

预期证据是原始配置、有效采样数、跳过/拒绝原因和原 hello/恢复结果，不是屏幕显示文字。准入与风险见 [寄存器审计](../display-registers.md)。
