# 2026-11-06 显示新增只读取证：实机结果与恢复

## 结论

用户明确确认“可以，授权继续”后，固定第 4 版 `--display-readprobe` 候选完成一次实机实验：**244 次固定白名单读取、207 个唯一地址、三轮状态采样全部完成，无拒绝/跳过；Darwin/hello、23 次普通 rtclock、定时返回和 LOS 返回通过，原 boot_a 与完整 misc 已恢复校验。**

关键新增事实是四个候选端口的本地转换位左右不对称：**左侧两个为 0，右侧两个为 1**。不能假设全端口旁路，更不能把 DMA 数值认作 CPU PA。本次没有读取像素、SMMU 或页表，没有绘制或改显示状态；局部状态变化不等于完整显示功能通过。

## 执行范围与时间

- 候选：`work/artifacts/ufs-m1b-display-readprobe-20261106-4/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img`
- SHA256：`2523701ed567c272f0ea9b9116b2e2897cfcc51c543aca1dffdf4368ffdab0f7`
- 证据目录：`work/evidence/ufs-m1b-display-readprobe-device-20261106-1/`
- 本次授权及范围：`approval.json`。只允许临时写 boot_a、misc 末尾 64 KiB、一次重启和原分区恢复，不允许绘制或自动追加重启。
- 20:58:30 完成只读准备，保存完整 misc、末尾 64 KiB 和固件状态；boot_a/回退备份与精确 LK/TEE/vendor_boot 全部匹配，测试尾区为空。
- 20:58:46 候选写入及回读匹配；唯一 seq=11 请求仅修改 misc 偏移 448–452 KiB，并发出唯一重启。
- 20:59:55 观察到新 A 槽 LOS 启动完成，约 68.880 秒；20:59:58 原分区恢复与校验完成。没有第二次重启、切槽或 Fastboot。

临时操作和离线核验脚本仅放主机 `/tmp`，不纳入项目源码。未修改 stage0、XNU、UFS、设备脚本或构建固定候选。原构建元数据的 `candidate_deployment_approved=false` 是当时主机记录，不反向改写；本次真实授权另存于本轮证据。

## 采集与离线核验

`summary.json` 的 18 项原路径/安全检查、`analysis-validation.json` 的 17 项离线采集检查和 `restoration.json` 的 6 项恢复检查均通过，合并结果在 `final-summary.json`。这不是 41 个独立显示功能测试，而是分层证据检查。

- 基础快照 191 次读取，新增 53 次，总计 244 次；完整顺序和重复次数与精确白名单一致。新增唯一地址仅 16 个，总唯一地址 207 个。
- 每轮 5 个 SPM/2 个 CG 守卫均通过，含 SMI bit24；配置/端口各读一次，8 个状态地址各读三次。
- 基础配置与前轮一致，只有四个 RDMA_CTRL 动态高位有差异，enable bit0 始终为 1；没有把 FIFO 占用变化当作配置失配。
- 显示段 6523 字节，小于既有 9464 字节声明上界；完整日志 20833 字节，小于 60 KiB 减头部。请求/日志身份、CRC 和 UFS 协议均通过。

### 新增配置与端口控制

| 对象 | 左侧 | 右侧 | 可证明范围 |
| --- | --- | --- | --- |
| OVL `CLRFMT_EXT +0x2d0` | `0x00000000` | `0x00000000` | 原始格式扩展字，不证明像素内容或 alpha |
| OVL `SMI_2ND_CFG +0x8f0` | `0x00300010` | `0x00300010` | 原始路由配置，不按相邻机型或 layer 奇偶直接判定活跃路由 |
| 第一候选端口 | `0x1440c384=0` | `0x1460c384=1` | 仅所读本地转换控制 bit0 |
| 第二候选端口 | `0x1440d380=0` | `0x1460d380=1` | 仅所读本地转换控制 bit0 |

本地端口 bit0 语义来自既有精确模块 RMW/enable 审计。Linux FDT 引用和候选端口表不是 LK 瞬时 layer→端口选择的完整证明；右侧两个候选为 1 也不能单独证明正在走哪级转换或存在非恒等映射。**本轮足以否定“四个候选本地开关全为关”的前提，不足以判定最终 DMA→CPU 关系。**

### 有界状态差分

| 轮次 | 相对起点（ms） | 串行采样持续（ms） | late 标志 |
| --- | --- | --- | --- |
| 0 | 0.000308 | 0.423077 | 0 |
| 1 | 2.147692 | 0.412231 | 0 |
| 2 | 4.140615 | 0.402769 | 0 |

计数器为既有 13 MHz；相对目标为 0/2/4 ms，实际时间保留，不伪装严格等间隔。每轮是串行 MMIO，不是同时/原子采样。两个位置字及全部八个 FLOW/位置/RDMA 状态地址均至少出现一次差分，只能支持局部模块状态发生变化，不能证明连续 scanout、双路最终裁剪、DSI/DSC/面板可见。

原始字和时间戳见 `xnu.log` / `display-readprobe.json`，完整协议见 `read-result.json`。

## 原用户态路径与恢复

同一候选运行到 Darwin 22.5.0、PID1/UID0 hello，普通 rtclock 进入/完成均为 23 次、unhandled=0；8 秒调度返回与 GIC/PPI27/ICC/timer 状态恢复通过。本次入口 `ICC_CTLR_EL1=0x88402`，配置 `0x88400`，不推广为所有启动。

原 boot_a 与完整 524,288 字节 misc 精确恢复；实验前后 misc 前 448 KiB、bootctrl、init_boot、vbmeta、vendor_boot、LK、TEE 未变。恢复过程无额外重启。`status.json` 为 `phase=completed`、`restored=true`、`recovery_required=false`，没有待恢复项。原始日志、状态、校验和及分区快照保留，不覆盖前轮证据。

读取成功不消除未来入口的 NS 可见性、异步断电或总线停滞风险；8 秒返回依赖 XNU 调度器，不覆盖 XNU 前 MMIO 停滞，不是独立硬件 watchdog。

## 下一目标与授权边界

离线闭合精确 LK 的活跃 layer→LARB/port 路由及其 DMA→CPU 地址/权限链，以本轮不对称控制和原始路由字为约束；不假设四端口全旁路，不盲读保护页表，不直接试写 framebuffer。像素/混合、下游可见性、CPU 有效权限和一致性仍是独立门槛，绘制不准入。

本次授权已用完。当前目标见 [status.md](../status.md)，实施和准入见 [display-readprobe.md](../display-readprobe.md) / [display-admission.md](../display-admission.md)。任何新的设备分区写入或重启均需另行说明并取得单次确认。
