# 2026-11-06 显示交接只读取证

## 范围

接续实机普通 rtclock → Darwin/hello → LOS 的已通过基线，完成显示输出适配的首轮只读核验及实施范围确定。没有新设备实验授权，未写入设备分区、显示内存或 MMIO，未重启、切槽、唤醒、挂载 debugfs 或改变设备设置。未修改运行时代码或构建新的显示候选。

## 证据

目录：`work/evidence/display-readonly-20261106-1/`（仅主机）。

- `collection.json`：采集时间、逐条只读命令、退出码、字节数及摘要。16:57 左右采集，17:02 完成离线交叉检查（台北时间）。
- `identity.txt`、`power-state.txt`、`drm.txt`、`interfaces.txt`：LOS 启动完成、A 槽，采集时 Asleep / DPMS Off；DRM 的 modes 为 2944×1840。
- `fdt.dtb` / `fdt.dts`：当前完整设备树，原始 DTB 614,387 字节。
- `pl_lk.log`、`iomem.txt`、`dmesg.txt`：原始日志和当前内存资源；dmesg 早期显示初始化已不在本次环形缓冲中。
- `firmware-sha256.txt`：当前 lk_a/tee_a 与已分析配对相符；boot_a 为原回退镜像 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`。
- `lk-display-xrefs.json` / `.asm`、`lk-display-selected.asm`：精确 LK 与 bl2_ext 的离线显示代码定位及选段，不是实机寄存器快照。
- `xnu-status.txt`、`xnu-diff-stat.txt`：开始前记录嵌套 XNU 仓库原有脏路径（83 个 tracked 文件及多项 untracked）。这些不是本轮修改；外层项目没有 Git，顶层参考仓库未显示 tracked 改动。
- `source-snapshot/`：本轮检查时的 stage0/XNU 相关源码、构建工具及旧当前文档原样快照。
- `summary.json`：16 项离线一致性检查通过；`device_display_ready=false`，未知活跃参数明确保留为 null。
- `SHA256SUMS`：上述证据与快照的完整校验清单。不将后续结论回填到旧日志或旧构建 result。

## 结论

1. LK 显示保留区是 `[0xfc16f000,0xfffff000)`，大小 `0x3e90000`。chosen 独立字段、legacy 小端 atag、reserved-memory、LK 日志和 iomem 一致；与当前 loader/XNU/DTB 指定范围不重叠。
2. 本机 LK/DRM 显示模式是 **2944×1840**，不同于历史 `wm size` 的 1840×2944。后续 framebuffer 参数不能直接取 Android 逻辑方向。
3. FDT 声明双 DSI：`0x1400d000` 与 `0x1420d000`，后者为 dual-dsi-slave。未验证对应寄存器、DSC、时钟、SMMU 交接状态。
4. LK `fps=6000` 前的 vsync 等待失败，不能据此宣称实际 60Hz；面板名称含 144Hz 也不是当前刷新率证据。
5. 精确 LK 中找到了两次 `primary_display_config_input` 参数构造及数值 `0x01002002`，但尚未闭环活跃层、实际 offset/pitch、色序/alpha 和 PA/IOVA，**不能按保留区基址直接绘制**。
6. 当前 stage0 boot_video 全零。XNU 已有可复用的映射/控制台路径，但接入即会引入显示写入和更大映射范围，本轮保持不变。

## 验证边界与下一目标

本轮通过的是现有资料之间的离线一致性检查，不是显示功能、点亮或 LK 交接时寄存器验证。没有新代码，无需重跑无关 UFS、GIC、故障注入或完整 XNU 构建。

实施范围已收敛为：**先审计本机精确 LK 的 OVL/SMMU 相关寄存器语义，再准备不写显示状态的 loader 交接快照候选**。方案、准入和未确认项见 [display.md](../display.md)。完成主机准备后，新的设备分区写入与重启仍需单独说明并等待确认。
