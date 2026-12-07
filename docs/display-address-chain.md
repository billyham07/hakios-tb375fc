# 显示路由与 DMA→CPU 地址链：精确固件离线审计

更新：2026-11-06。输入为本机精确 LK、当前哈希匹配的 GZ、精确 DRM 模块、已捕获 FDT 和新增只读取证日志。**本轮闭合了驱动定义的选择位及 LK 数字地址构造；没有闭合最终 DMA 转换或 CPU 有效权限，不准绘制。**

证据：`work/evidence/display-route-address-host-20261106-1/`。18 项静态一致性检查见 `validation.json`，派生路由与权限缺口见 `route-address-analysis.json`；过程见 [本轮记录](experiments/2026-11-06-display-route-address-host.md)。本轮仅对设备执行一次 `gz_a` 分区哈希读取，没有读取实时页表、像素或新增 MMIO，没有设备写入或重启。

## 1. `SMI_2ND_CFG`：先解析字段，不把整字猜成图层路由

本机 `mediatek-drm.ko` SHA256 为 `89e1edac0a6711b25467817141f6642503a161654a85fabded588e7aa3fb1041`。`mtk_disp_ovl_driver_dt_match` 的 `.rodata+0x24db8` 确含 `mediatek,mt6897-disp-ovl`；其数据指针位于 `+0x24e78`，经真实 `R_AARCH64_ABS64` 重定位解析到 `.rodata+0x25ad0` 的 `mt6897_ovl_driver_data`。不是只拿相邻平台源码作解释。

精确 `mtk_ovl_layer_config` 的 `.text` 偏移：

- 物理层路径 `0x3ae1c` 取实际物理层编号 n；`0x3aeec..0x3aef8` 构造 `value=(n&1)<<n`、`mask=1<<n`、目标 `regs_pa+0x8f0`；`0x3af00` 的重定位目标确为 `cmdq_pkt_write`。这是该驱动设置字段的默认奇偶分配，不是已捕获 LK 状态必然按奇偶分配。
- 扩展层路径 `0x3ad30` 计算 id=ext_idx−1，`0x3adf8..0x3ae14` 使用 bit(ext_idx+3)，即 bit(id+4)。因此 bit4 是扩展层 0 的选择位，**不是物理 L1 的选择位**。
- 物理层格式扩展的 `0x3ae30..0x3ae44` 以 n×4 移位、两位 mask 写 `+0x2d0`；本次 L0/L1 的扩展字段均为零。这里只辨认格式字段，不能据此断言像素 alpha 或最终混合。

已捕获两侧原始字均为 `0x00300010`，SRC_CON=3、EXT_CON=0：

| 字段 | 本次值 | 支持的解读 |
| --- | --- | --- |
| 物理 L0 / bit0 | 0 | 驱动定义的 primary selector |
| 物理 L1 / bit1 | 0 | 同上；不能套用运行 Linux 驱动时常见的奇偶默认值 |
| 扩展层 0 / bit4 | 1 | 该选择位为 1，但 EXT_CON=0，扩展层没有启用 |
| 其他置位 bit20/bit21 | 1/1 | 本轮未闭合其完整硬件语义，不丢弃原值，不声明整字/全部路由已解码 |

结合此前已解析的精确 Linux FDT 引用，primary 候选为：

| OVL | primary 候选 | 已采本地控制 |
| --- | --- | --- |
| `0x14402000` | LARB0 / port1，参数 `0x1` | `0x1440c384=0` |
| `0x14602000` | LARB20 / port1，参数 `0x281` | `0x1460c384=1` |

这比“四个端口任意猜选”更具体，但**仍是精确驱动字段定义＋Linux FDT 的软件解释**，不是总线 transaction trace，不证明 LK 动态路由的全部覆盖/高位条件，更不证明最后一级 DMA→PA。两个静态 IOMMU provider 仍都解析到 `/soc/iommu@1e802000`，不能按右侧物理地址机械推导另一 provider。

## 2. LK 数字地址来源已追到 OVL 写入

以下均为精确 primary LK payload 内相对偏移，不是可执行的设备地址：

1. `0x4d6d8..0x4d6f4` 按 framebuffer mblock 名取记录并装载其地址；`0x4d710` 保存到 framebuffer 状态字段。`0x4d730` 建立的是 LK 自己的 CPU VA 映射，不能把这个 VA 或映射权限借给后来的 stage0。
2. `0x4d738..0x4d75c` 将原数字分别保存到日志中的 `fb_pa` / `fb_pa_k` 来源，数值没有在此发生重新映射。历史 LK 日志为 `fb_va=0xffff000000200000`、`fb_pa=fb_pa_k=0xfc16f000`。
3. `0x4a064` 从 layer 配置记录取 base 参数，`0x4a020` 调用 layer config。后者 `0x49668/0x49670` 为两个 `madd`：`base + src_y*pitch + src_x*Bpp`，`0x49690` 写最终 ADDR。已审计格式分支的 Bpp=4。
4. 已采左右 L0/L1 的地址差均为 `0x16d4 = 1461×4`，与上述源坐标切分一致。这里证明的是静态构造和本次数值一致，**不是 CPU 物理地址可写性的结论**。

已有 `0x4a2d0..0x4a3f0` 端口初始化仅对左侧两个 LARB 各 16 个字清 bit0，循环上界 `0x40`。这与左侧采样为零相容，但不能据此解释右侧为什么为 1，或把其他固件阶段/右侧状态也认作已追踪。

## 3. GZ：CPU 与 DMA 不能混成同一权限证明

现有本机 GZ 备份为 `/root/tb375fc-adb/.local/backups/TB375FC-before-LOS-20261105-012410/partitions/gz_a.img`，SHA256 `7db937518fb373247dcd6d2d9c13aeb966c286a1b175144909e42ee0f69601f5`；本轮只读核验与当前 `gz_a` 一致。没有把其他机型或未经核验的 GZ 当作当前固件。

- 精确 GZ raw payload 中，`0x407a4` 包装函数检查地址/长度的 4 KiB 对齐、取得主机上下文后，在 `0x408cc` 调用内部映射路径 `0x3f834`；错误诊断 `0x40910` 指向 `host_vm_stage2_el1`。`0x40ccc` 一带还存在另一 host 映射包装路径。**这些是固件内相对偏移，不是可从 EL1 直接调用的 ABI/HVC 编号。**
- 后续 [GZ host S2 审计](gz-host-stage2.md) 已定位 ID 0 的初始恒等/RW 模板、平台 tag `0x88610025` 的消费链和有界缺页查询；未捕获实际输入、后续撤权或交接权限。`0x40ccc` 仅是另一包装函数 `0x40b6c` 内的诊断指令，不是可调用入口。
- 已保存 `0xf9c0/0xfa2c/0xfbc0/0x10024/0x36b90` 的直接调用上下文；部分调用传同数值 IPA/PA，但运行时范围、分支许可与结果没有捕获，不能用静态调用能力证明 framebuffer 当前已映射。
- 另一组 `0x15098/0x150f0/0x15220/0x15354/0x1564c/0x15748` 引用的是 SMMU 策略 `identity-map-mode`、`identity-map/unmap` 和具名 mblock 的 map/unmap/exclusive 属性。它与 host CPU 阶段二是不同链，不能互相替代。
- 在扫描的 GZ 包及 LK 内嵌主 DTB/DTBO 中，没有解析出该 SMMU 策略实例。这只是这些输入内没有取得实例，**不等于运行时没有策略或全部恒等映射**。运行时配置来源/生效分支仍待追踪。
- 历史 LK 日志中的 `platform_mtksmmu_protpgd` 为 `[0xf9e00000,0xfc000000)`，与显示保留区 `[0xfc16f000,0xfffff000)` 不相交，中间相隔 `0x16f000`。只证明这条已知分配不重叠，不证明所有保护规则都不覆盖显示。

本轮未调用 HVC/AT/SMC，未改变权限或读取受保护页表。不能从“MMU 关闭”“端口 bit0=0”“LK 称其为 PA”或“该页不在已知 pgd 分配中”推出 stage0 能读写它。

## 4. 当前准入与唯一下一目标

`device_write_admitted=false`。首次图案的页包络/4096 字节备份算术仍只是条件方案，见 [display-admission.md](display-admission.md)。显示可见性、像素/混合和一致性门槛也没有因本轮静态审计自动通过。

**初始模板/缺页/输入消费链的离线审计与最小证据方案已形成，见 [GZ host S2](gz-host-stage2.md)；下一目标是审计精确同包 `unmap2` 的 host 后续撤权/重映射范围及可观测证据来源。** 在有效地址/权限链闭合前不实现 framebuffer 写入；如果必须新增设备实验，另行说明固定范围、风险和回退并取得单次确认。当前没有新设备实验或重启授权。
