# 显示最小新增只读取证：审计与实现

更新：2026-11-06。**默认关闭的 `--display-readprobe` 已实现，通过离线物理构建、真实 QEMU 和一次获准实机取证；原 boot_a/完整 misc 已恢复，仍不准绘制。** 本次实机使用既有固定候选，仅一次重启；未修改 XNU、硬件返回模型、设备脚本或 UFS 存储白名单。实机事实见 [本轮记录](experiments/2026-11-06-display-readprobe-device.md)。

离线设计证据：`work/evidence/display-readprobe-audit-host-20261106-1/`（21 项静态检查）；实现证据：`work/evidence/display-readprobe-impl-host-20261106-1/`。后者包含 17 项物理构建检查、16 项 QEMU 检查、9 种非法参数拒绝及默认/旧快照的字节兼容比较。完整实现记录见 [本轮主机记录](experiments/2026-11-06-display-readprobe-implementation-host.md)，当前目标见 [status.md](status.md)。

## 1. 本轮补齐的静态链

只解包已有、精确匹配 vendor_boot 的两份 LZ4 ramdisk，提取 `mtk-smi.ko`、`mtk-smi-dbg.ko`、`mtk_iommu.ko`、`iommu_debug.ko`、`iommu_secure.ko`，没有安装模块或新增下载。原包清单、模块 SHA256 和来源见 `inputs.json`、`extracted-modules.json`。

FDT 的八个 OVL 节点已解析到 LARB/IOMMU provider，而不是只搜索名称。既有快照启用物理 L0/L1 的两个实例对应：

| OVL | `mediatek,larb` 参数 | LARB / port | 已取证 NON_SEC_CON 地址 |
| --- | --- | --- | --- |
| `0x14402000` | `0x1` / `0x20` | 0/1、1/0 | `0x1440c384`、`0x1440d380` |
| `0x14602000` | `0x281` / `0x2a0` | 20/1、21/0 | `0x1460c384`、`0x1460d380` |

- 精确 `mediatek-drm.ko:mtk_ddp_comp_init` 的 `.text+0xb3248..0xb3268` 使用 `port=arg&31`、`larb=(arg>>5)&63`，地址为 **所解析 LARB 资源基址 + 0x380 + 4×port**；已解析重定位，属性名确为 `mediatek,larb`。
- 精确 `mtk-smi.ko:mtk_smi_larb_config_port_gen2_general` 的 `.text+0x4014..0x404c` 对该字普通读取、OR bit0 后写回；DRM 的 IOMMU enable 路径亦按 mask=1 控制此位。这支持本地端口转换控制语义，不是全部转换级 bypass 证明。
- 两个实例的 `iommus` provider 均解析为 `/soc/iommu@1e802000`，不是根据右路地址机械推定第二个 IOMMU。它是 Linux 静态声明，不能冒充 LK 交接时实际路由。
- 既有精确 LK `0x4a2d0` 初始化路径只展示对左侧两组各 16 个字清 bit0；不能把它泛化为右路也已关闭转换。

## 2. 新读取范围与守卫

保持现有 191 字配置快照不变，避免重新设计已通过路径；**新增唯一地址仅 16 个**：

| 新增对象 | 精确范围 | 取证意义 |
| --- | --- | --- |
| 两个已配置 OVL 的格式扩展 | 各 `+0x2d0`，共 2 字 | 补 CFMT 之外的格式位；不读像素 |
| 两个 OVL 的 SMI 路由选择 | 各 `+0x8f0`，共 2 字 | 补 per-layer 第二 SMI 路由配置 |
| 四个 LARB 端口控制 | 上表四地址，共 4 字 | 补交接时本地转换位，不翻页表 |
| 两个 OVL 的状态 | 各 `+0x240/+0x244/+0x24c/+0x250`，共 8 字 | FLOW、位置和两个 RDMA 的有界时序差分 |

普通读取证据：精确 `mtk_ovl_dump` 在 `0x36834..0x3683c` 读取 `+0x8f0`，在 `0x36a20` 起将 `+0x2d0` 交给串行 dump；`mtk_ovl_analysis` 在 `0x36e84..0x36e88` 读取位置、`0x37080..0x3714c` 读取 RDMA、`0x37438..0x3743c` 读取 FLOW。其 `readl` 内为普通 `ldr` 加读屏障。这里只复用已辨认的单字读取，不调用厂商 dump、复位或诊断入口。

`stage0/display_readprobe.c` 已实现以下守卫；旧快照策略仍由 `display_snapshot.c` 负责：

1. 仍要求原有完整有界 FDT、NS EL1、MMU/缓存关闭、一次请求成功消费及隔离单核 rtclock 合约；额外验证四个 LARB 的资源、ID、电源/时钟 provider 及 OVL 引用。不能只匹配可重编号的 phandle，也不能从 FDT 接受任意读取地址。
2. 只扩展上述两个 OVL；当前配置指纹变化就停止扩展。指纹覆盖已有实例的启用/源/扩展层与所需配置；**RDMA_CTRL 只比较 enable bit0，不能把动态 FIFO 占用当配置常量**。
3. 扩展开始及每个延时状态采样前，重新读五个已有 SPM 守卫及两个已有 CG 状态。沿用电源掩码与 OVL bit0/bit4 守卫；失败只跳过，不开电源/时钟。
4. **LARB 另要求对应 CG bit24=0**。本机精确时钟模块两个 `ovlsys*_cg0_smi_com0` 记录的 shift 都为 24；不能仅凭 OVL engine bit4 已开就访问 LARB。表位置及原始记录见 `exact-smi-clock-records.json`。
5. 不读 SMMU、保护页表、framebuffer、EL2 寄存器；不发 AT/HVC/SMC，不改显示状态、debug selector、IRQ、固件 Group 或 UFS 白名单。

普通驱动读取和 RMW 是可审计依据，不是对全部硬件状态的无副作用保证。一次实机已成功读取上述四个 LARB 端口，但仅覆盖本次入口；短时守卫仍不能消除固件异步断电或单次 MMIO 总线停滞风险，未来新实验授权仍须说明。

## 3. 有界采样和日志设计

- 全部取样位于请求消费后、XNU 前，不在 IRQ 中采样、不改变 XNU/LOS 返回模型。
- 状态采三轮，目标相对时间为 0、2、4 ms；只复用已有 `cntpct_el0`/`cntfrq_el0`，13 MHz 对应 0、26000、52000 ticks。等待必须有迭代上限；记录实际计数器时间，迟到不伪装等间隔。
- 每轮新读 5 SPM + 2 CG + 8 状态；只在首轮读 4 配置及 4 端口。最坏 **191 + 3×(7+8) + 4 + 4 = 244 次读取**，其中新增操作 53 次，唯一地址 207 个。守卫拒绝时只减少。
- 每条 `0xAAAAAAAA=0xVVVVVVVV ` 为 22 字节，244 条为 5368 字节；根据真实输出字符串、循环和所有拒绝分支的保守并集，非字数据上界为 3116 字节，总上界 **8484 字节**，低于声明上界 9464 和既有 12288 字节 cap。证据见 `log-budget-validation.json`。入口在容量不足时直接返回且不访问 MMIO，每次新增读取前另核对白名单、次数和余量；内部契约失配停驻，不静默扩大访问。
- QEMU 不存在物理显示模块，只能验证明确跳过、参数拒绝、预算和原 rtclock/hello/返回集成；不得伪造“读取成功”。

## 4. 结果该怎样解释

| 可能结果 | 允许结论 | 仍不允许的结论 |
| --- | --- | --- |
| 端口 bit0=0 | 被读端口该本地转换开关为关 | DMA=CPU PA、所有转换级旁路、CPU 可写 |
| 端口 bit0=1 | 本地转换已启用，需要更多地址链证据 | 自动翻保护页表或尝试写 framebuffer |
| 位置/RDMA 状态变化 | 时间戳之间本地模块状态有变化 | 连续 scanout、最终裁剪、DSI/面板可见 |
| 状态未变化或守卫拒绝 | 本次差分无结论/没有足够样本 | 证明显示关闭，或自动重配/重启重试 |
| 格式/路由配置读回 | 缩小格式与端口路由的歧义 | 已知每像素 alpha、最终混合和像素所有权 |

已采四层 PITCH 高 16 位均零、CON=`0x21ff`；新增实机两侧 `CLRFMT_EXT=0`、`SMI_2ND_CFG=0x00300010`。左侧两个候选端口 bit0=0，右侧两个 bit0=1；三轮全部八个局部状态字均有差分。后续精确模块审计已确认物理层 selector 为 bit0/bit1（均为 0），bit4 属于未启用扩展层 0；按驱动字段＋本机 FDT，primary 候选缩小为 LARB0/port1 与 LARB20/port1。不能把该软件解释当作总线实际路由/全部转换级证明，bit20/21 完整语义仍待确认；也不能套用 Linux 默认奇偶分配代替捕获值。没有读取像素，不能推定上层不透明。GenieZone 的 CPU 有效权限、DMA 地址关系、下游裁剪与出屏、缓存一致性仍是首次绘制的独立门槛。

## 5. 交付与下一目标

独立选项 `--display-readprobe` 隐含基础配置快照，与 `--display-snapshot` 互斥；仅 M1b checkpoint 0、显式 rtclock 且无 next-hook 可用。结果元数据保留 `display_snapshot_readonly=true`，使既有设备脚本的精确 vendor_boot 校验继续适用；不改该设备脚本。

```bash
cd /root/tb375fc-adb/ipados-port
source work/env.sh
export IPADOS_XNU_PAYLOAD="$PWD/work/artifacts/xnu-rtclock-20261106-3/payload.bin"
# 输出目录必须是新目录；以下命令均不连接设备
python3 bin/ipados-stage0-build.py --variant ufs-link-reset-read-m1b \
  --xnu-checkpoint 0 --xnu-rtclock --display-readprobe \
  --out work/artifacts/display-readprobe-<新目录>
python3 bin/ipados-ufs-m1b-qemu-check.py --checkpoint 0 --rtclock \
  --display-readprobe --out work/logs/display-readprobe-<新目录>
```

默认和旧快照的 stage0 字节/内存占用与修改前一致。QEMU 明确跳过物理 MMIO，同时验证真实 Darwin/hello、普通 rtclock、GIC 恢复、UFS 通道和 Linux 返回；不把跳过算成新增硬件读取通过。带 ASan/UBSan 的策略检查使用真实 FDT 与固定哈希的历史配置，覆盖资源引用变更、重复 phandle/属性、截断、缺失/重复配置字、动态 FIFO 掩码、SMI bit24 和容量拒绝；没有模拟 MMIO 成功结果。

候选和主机校验值见 [实现记录](experiments/2026-11-06-display-readprobe-implementation-host.md)。随后用户明确授权的一次实机已完成：244 次读取/207 个唯一地址、三轮采样均通过；实际相对起点约 0.000308 / 2.147692 / 4.140615 ms，每轮串行采样约 0.403–0.423 ms。显示段 6523 字节，完整 UFS 日志 20833 字节，CRC/预算通过；Darwin/hello、普通 rtclock 23 次进入/完成、LOS 返回及分区恢复通过。证据在 `work/evidence/ufs-m1b-display-readprobe-device-20261106-1/`，本次授权已用完。

精确字段与 LK/GZ 静态链已进一步审计，见 [display-address-chain.md](display-address-chain.md)。初始 host 模板、平台 tag 消费链及有界缺页查询的离线审计和最小方案见 [GZ host S2](gz-host-stage2.md)。**唯一当前目标是审计精确同包 `unmap2` 的后续 host 撤权/重映射范围及可观测证据来源**；最终 DMA 转换及 CPU 有效权限仍未证明，不能预设四端口均旁路或默认恒等映射。绘制准入继续为否；不自动追加设备操作或重启。
