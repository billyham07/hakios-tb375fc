# TB375FC 被动显示配置快照：寄存器审计与实现

本文件限定于当前精确固件和 `stage0/display_snapshot.c`。**日志读到配置不等于扫描正常，更不等于已取得 CPU 可写 framebuffer。** 主机检查见 `work/evidence/display-audit-host-20261106-1/final-summary.json`；实机快照和恢复见 [实机记录](experiments/2026-11-06-display-snapshot-device.md)。独立默认关闭的 `--display-readprobe` 在此基础上新增 16 个唯一只读地址，见 [新选项及验证](display-readprobe.md)；它已通过主机/QEMU，并在一次获准实机中完成 244 次读取、207 个唯一地址及三轮状态采样，见 [新增取证实机记录](experiments/2026-11-06-display-readprobe-device.md)；原分区已恢复，下面的基础 191 地址白名单本身未扩大。

## 来源与适用范围

- 主证据：本机 `lk_a` SHA256 `c944247d201586107f447e3a2fbbca6f3ccbfee682019e335eff74a9aa8e33a8` 的 primary LK / bl2_ext 反汇编；本机 FDT。
- 精确辅助证据：当前 `vendor_boot_a` 与 post-root 备份哈希一致：`e1693860bb893176b8fa1701ae4519e2e03019a8d81cda2fcba672dc6f6a7098`。仅在主机解包其中的 `mediatek-drm.ko`、`clk-chk-mt6897.ko`、`clk-common.ko`、`clk-mt6897-mmsys.ko` 等；没有安装模块。模块单独哈希见本轮 `exact-modules/manifest.json`。
- 交叉参考：[Oppo MT6897 kernel modules](https://github.com/oppo-source/android_kernel_modules_and_devicetree_oppo_mt6897/tree/e92259a0119b33a6d7b1676614b6e812ad605989/kernel/kernel_device_modules-6.1)，固定 commit `e92259a0119b33a6d7b1676614b6e812ad605989`。本轮 `external/` 保存所读文件、下载来源与校验。它不是本机精确源码；偏移与关键电源/时钟表仍由上述本机二进制核对，未使用其他机型地址作为准入。

## LK 配置链

以下为对应 LK payload 内相对偏移，不是设备物理地址。

- `bl2_ext 0x32dfc / 0x32ee0 → 0x33fd4`：两次 input 配置，经结构转换进入 DDP 配置路径；不能预设保留区第一帧就是当前可见图层。
- primary LK `0x49dcc` 为 OVL config，`0x4a020 → 0x49338` 为 layer config。`0x49638..0x4969c` 将 layer 索引乘 `0x20`，写 CON、SRC_SIZE、OFFSET、ADDR、PITCH 等。
- GOT `0x1028d0 → 0xe89a0` 的基址值为 `0xffff000014402000`；模块选择再加实例偏移及 side 的 `0x200000`。模块名称表 `0xe7160`、选择函数 `0x49238` 及各跳转表支持以下八个 2-layer 实例：

| LK id | 名称 | 物理资源基址 |
| --- | --- | --- |
| 1 / 6 / 55 / 56 | ovl0_2l / ovl1_2l / ovl2_2l / ovl3_2l | `0x14402000 / 0x14403000 / 0x14404000 / 0x14405000` |
| 80 / 92 / 93 / 94 | disp1 对应四实例 | `0x14602000 / 0x14603000 / 0x14604000 / 0x14605000` |

`0x01002002` 的 LK 格式分支进入 `0x494b4`：每像素计算系数 4，CFMT 构造位为 `0x2000`，该分支不置 byte-swap 位。实机首实例 L0/L1 CON 已为 `0x21ff`，但该值仍不足以单独证明可见像素色序和 alpha 内容。

## 只读白名单

只通过 `volatile const uint32_t` 读取，地址只能由固定表生成；FDT 不提供可自由访问的地址。

| 范围 | 地址/偏移 | 用途 |
| --- | --- | --- |
| SPM，始终先读 | `0x1c001eac`、`0x1c001e9c`、`0x1c001ea0`、`0x1c001ea4`、`0x1c001ea8` | MM_INFRA、DIS0/1、OVL0/1 PWR_CON |
| OVLSYS CG 状态 | `0x14400100`、`0x14600100` | 只读状态，不访问 SET `+0x104` / CLR `+0x108` |
| 每实例公共配置 | `+0x00c / +0x020 / +0x024 / +0x02c / +0x324` | EN / ROI / DATAPATH / SRC_CON / EXT_CON |
| 每物理 layer，l=0..1 | `+0x030 / +0x038 / +0x03c / +0x040 / +0x044 / +0x04c / +0x0c0 / +0xf40 / +0xf4c`，各加 `l*0x20` | CON / SRC_SIZE / OFFSET / PITCH_MSB / PITCH / CLIP / RDMA_CTRL / ADDR / ADDR_MSB |

最大 **191 次 32-bit MMIO 读取**（5 个 SPM + 2 个 CG + 8×23 个 OVL 配置）；遇到电源/时钟不满足只会减少读取。排除中断状态/清除、reset、触发寄存器、整窗扫描、DSI/DSC、SMMU、framebuffer 读取及所有显示写入。

精确 `mediatek-drm.ko` 的 `mtk_ovl_analysis` / `ovl_dump_layer_info` 对这些 OVL 配置进行普通读取；ADDR_MSB 与 PITCH_MSB 是配置读取，不是 clear-on-read 中断状态。参考驱动的 34-bit 地址由 ADDR_MSB 低四位与 ADDR 低字组合；快照只保存原始值，**不把组合后的 DMA 地址认作 CPU PA**。

## 电源、时钟与入口守卫

1. 调用点在 M1b 请求校验并成功消费后、XNU 前；无 armed 请求不会采样显示。先保存 LK 的 FDT 指针，不在 UFS 初始化前碰显示 MMIO。
2. 仅 NS EL1、MMU/D-cache/I-cache 关闭、FDT 指针 `0x47c80000`。完整有界解析 FDT，要求本机 compatible、chosen 保留区、reserved framebuffer、SPM、两套 CG 和八个 OVL 资源匹配；重复必需属性或畸形树拒绝，拒绝时无显示 MMIO 读取。
3. 精确 `clk-chk-mt6897.ko` 的 `rb / pvd_pwr_data` 给出上表 SPM 地址；`clk-common.ko:pwr_hw_is_on` 对 PWR_CON 的 bit31:30 均为 1 才返回 on。候选更保守，要求 `(value & 0xc000001f) == 0xc000000d`，同时保留 reset/隔离/clock-disable 低位守卫。
4. 每侧必须先满足 MM_INFRA、对应 DIS 和 OVL 三个电源守卫，再读该侧 CG 状态。每实例还要求 CG bit0 和 bit(4+实例序号) 均为零，才读该 OVL。精确模块表已核对两个 CG 寄存器结构的字段顺序 `status / clear / set = 0x100 / 0x108 / 0x104` 和八个 engine 位 4..7，见 `exact-module-tables-v2.json` 及 `final-summary.json`。
5. 不修复电源/时钟，不清中断，不建立/更改 SMMU 映射，不新增 SPI/SGI/PPI 状态；XNU boot_video 继续为零。日志上限预留 12 KiB，实际最多数 KiB，存入既有 60 KiB 日志体；UFS 白名单、写命令数量、一次消费和恢复路径不变。
6. QEMU 没有这些物理资源，明确输出 `skipped platform-no-physical-mmio`；不伪造寄存器成功。主机检查直接使用真实 FDT 和纯地址/守卫策略，无 MMIO mock。

## 结果与风险边界

- `sampled-engines` 仅表示读过配置的实例数；`scanout-verified=0 physical-fb-verified=0` 始终明确输出。跳过全部实例也不是功能通过。
- 第 4 版一次实机已读回 8 实例/191 配置字，地址白名单和记录完整性检查通过；这证明本次入口状态下读取可行，不推广为任意电源/时钟状态均可读。
- 只读不能消除 MMIO 风险：Non-secure 可见性、总线响应、固件异步电源切换及后续不同交接状态仍需分别评估。若访问异常/总线停滞，不能保证返回 LOS；不凭旧状态继续猜测或自动重启。
- 8 秒返回机制仍依赖 XNU 普通调度器，不覆盖 XNU 前的 MMIO 停滞，也不是硬件 watchdog。
- 不填 framebuffer 地址，不画图案，不改变 Alpha 或开启面板。被动快照成功不能代替可见输出、地址转换和完整显示链的后续验证。
