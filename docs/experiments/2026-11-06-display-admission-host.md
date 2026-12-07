# 2026-11-06 显示输出离线准入分析

## 范围与结果

续接上次被动快照。仅使用主机已有的精确 LK、显示模块、FDT、LK 日志和 191 字实机快照；没有连接 ADB、读取新设备状态、写分区、重启或刷写。未修改 loader、内核、构建/设备脚本和第三方仓库。

**得到静态匹配的 11 像素/侧开销解释，并完成 16 KiB 页包络及 4 KiB 最小备份方案的算术验证；首次绘制仍不准入。** 详细方案见 [display-admission.md](../display-admission.md)。

## 新证据

目录：`work/evidence/display-admission-host-20261106-1/`。

| 文件 | 内容与边界 |
| --- | --- |
| `inputs.json` | 本轮输入路径、大小、SHA256；未重采样设备 |
| `lk-initial.asm` / `bl2_ext-initial.asm` | 精确固件的 layer 格式、地址计算与输入构造 |
| `lk-44000-4e000.asm` / `bl2_ext-2c000-32000.asm` | 配置、切分、下游裁剪和回调调用链 |
| `overhead-driver-table.json` / `overhead-callbacks.asm` | 本机模块名和驱动 `+0x98` 回调；选段到首个 ret，其他分支须看完整反汇编 |
| `path-table.json` | 静态 path 0–19 中有界、以 -1 终止的模块列表；不代表本次运行时选择 |
| `smi-init-branch-refs.json` | 对 primary `0x4a2d0` 的静态直接 B/BL 引用；不能排除间接调用 |
| `bl2_ext-1dd80-1dfb0.asm` | SMMU 页表保留区准备；不是显示地址恒等映射证据 |
| `lk-4d660-4d8fc.asm` / `crop-pixel-follow.asm` | framebuffer mblock/CPU VA 传递、SPR 和像素处理选段 |
| `exact-spr-overhead.asm` | 已有精确 mediatek-drm.ko 的符号反汇编；ET_REL 地址引用未完成链接，不把零重定位当实际地址 |
| `string-refs.json` | 字符串及候选 ADRP/ADD 引用，仅用于导航；非运行时控制流证据 |
| `admission-analysis.json` | 条件 DMA 算术、页包络、逐行图案范围及明确 blockers |
| `validation.json` | 10 项离线算术检查全部通过；`device_write_admitted=false` |
| `docs-before/` / `docs-after/` | 本轮前后当前文档快照 |
| `xnu-status-before.txt` / `xnu-status-after.txt` | 实际内核工作树的既有脏路径，未清理或修改 |
| `SHA256SUMS` | 本轮证据清单，不更改旧实机目录清单 |

## 方法与关键计算

使用现有 `work/analysis-venv/bin/python`、capstone 5.0.9 和 `/usr/bin/llvm-objdump`，没有安装或更新工具。固件先校验固定 SHA256，再按 512-byte MediaTek segment header 提取 primary LK 和 bl2_ext，反汇编地址采用 payload 相对偏移。临时分析脚本未加入项目。

- 直接引用检查按 AArch64 B/BL imm26 符号扩展计算目标；它不证明间接调用不存在。
- 从 `0xe7160 + id*32` 解析模块名与 driver 指针，从 driver `+0x98` 解析 overhead；驱动指针减 primary link base `0xffff000050700000`。
- 从 `0xe9420 + path_id*200` 解码最多 50 个 int32，要求 -1 终止且模块索引有效。
- TDSHP 的 3 与 AAL 的 8 合为 11；1483=1472+11，右源起点1461=1472−11，地址差1461×4=5844。此解释不等于真实下游裁剪已捕获。
- 每侧最后访问字节的半开末端 `DMA + (1840−1)*11776 + 1483*4`；右侧恰好落在完整2944像素行的末端。
- 16 KiB 包络：`floor(start/0x4000)*0x4000` 到 `ceil(end/0x4000)*0x4000`；单独核对保留区包含性。
- 两块32×16、4Bpp的逐行范围共4096字节；包络仅用于映射检查，绝不代表授权写入行间字节或整页。

检查发现 L0 全帧映射会向前多映射12KiB，整保留区映射会同时越过前后边界；条件 L1 小块页包络在区内。所有结果仍以未来证明 DMA→CPU 地址关系为前提。

## 未验证与下一目标

未运行 QEMU 或新实机实验，因为没有修改可执行路径；主机算术通过不冒充 MMIO、扫描、像素或恢复功能通过。

仍缺：交接时精确 SMI/端口及有效转换级、CPU 地址可写所有权、动态路径与下游裁剪/面板扫描、像素混合及一致性。下一步是针对这些缺口完成最小只读取证候选的离线审计，不直接画图。任何新增实机操作另行说明并取得所需授权，上次授权不延续。
