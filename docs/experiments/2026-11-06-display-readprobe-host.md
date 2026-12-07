# 2026-11-06 最小新增显示只读取证：主机离线审计

## 范围和结果

续接 `display-admission-host-20261106-1` 的剩余地址转换、格式/混合与交接可见性缺口。本轮只使用主机已有的精确镜像、模块、FDT 和历史实机快照；没有连接 ADB、读取新设备状态、写分区、重启、刷写、下载或安装依赖。

**离线候选设计完成，21 项静态检查通过。** 不修改 loader/XNU/UFS/构建或设备脚本，不生成新 boot 候选，不宣称 MMIO、QEMU 或实机验证通过。完整方案见 [display-readprobe.md](../display-readprobe.md)。

## 新证据

目录：`work/evidence/display-readprobe-audit-host-20261106-1/`。

| 文件 | 说明 |
| --- | --- |
| `inputs.json` | 既有 FDT、两个缓存 ramdisk、精确 LK/DRM 和原实机快照的来源、大小与 SHA256 |
| `vendor_ramdisk0*-inventory.json` | 两个已有 ramdisk 的完整条目名；没有把模块安装到设备或宿主 |
| `extracted-modules.json` / `exact-modules/` | 精确提取 5 个 SMI/IOMMU 模块及逐项来源/哈希 |
| `fdt-display-route.json` | 八个 OVL 的 LARB/IOMMU provider 解析及 SMI 资源声明；静态声明不是动态路由 |
| `exact-ovl-init-config.asm` / `exact-drm-property-strings.json` | 精确端口地址公式与已解析的 ELF 重定位字符串 |
| `exact-smi.asm` / `exact-smi-port.asm` | LARB 端口普通读取、bit0 RMW 及模块完整反汇编 |
| `exact-smi-dbg.asm` / `exact-iommu*.asm` | 辅助诊断/安全调用审阅；未据此准入 SMMU MMIO 或 SMC |
| `exact-smi-clock-records.json` | 本机时钟模块两个 CG bit24 原始记录，不采用其他机型位定义 |
| `exact-ovl-diagnostic.asm` / `exact-ovl-layer-dump.asm` / `exact-ovl-readl.asm` | 格式扩展、路由、FLOW/位置/RDMA 的普通诊断读取与配置路径 |
| `lk-ovl-layer-and-port.asm` | 精确 LK layer 写入、初始化及模块选择选段；偏移均为 payload 相对地址 |
| `existing-layer-fields.json` | 从旧快照解码四层 CON/PITCH；不读像素、不宣称真实混合 |
| `candidate-spec.json` | 未实现的固定地址/阶段读取计划、守卫、预算、解释矩阵与明确排除范围 |
| `validation.json` | 21 项实际输入/二进制证据与读取计划静态检查；不冒充硬件测试 |
| `executable-inputs-before.json` / `source-status-before.json` | 开工记录；第三方 Git 仓库当时均无脏路径 |
| `delivery-checks.json` | 交付时可执行文件哈希、Git 状态、文档链接与证据完整性检查 |
| `docs-before/` / `docs-after/` / `SHA256SUMS` | 本轮当前文档快照及独立清单，不修改历史证据清单 |

临时分析脚本位于宿主 `/tmp/ipados-readprobe-audit-*.py`，不加入项目。使用现有 Python、ctypes/liblz4、capstone 5.0.9、llvm-objdump；ELF 符号/重定位和 FDT 用有界解析，无安装动作。现有 venv 没有 pyelftools，因此没有将其作为依赖，也没有安装它。

## 关键新结论

1. 两个已有活跃配置实例分别指向 LARB 0/1 与 20/21；按精确 DRM 公式，最小待读端口为 `0x1440c384 / 0x1440d380 / 0x1460c384 / 0x1460d380`。不能仅凭 LK 的左侧 16 字初始化判断右侧。
2. 两者静态 `iommus` provider 均是 `0x1e802000` 的 disp IOMMU，不是每侧一个不同 IOMMU；仍不能证明交接时有效路由、映射或所有转换级。
3. LARB 所需 SMI 时钟为对应 CG bit24，独立于已有 OVL bit4 守卫；精确模块记录已核对。每个延时轮次都须重新检查电源/CG，不能沿用几毫秒前快照。
4. 最小新增唯一地址 16 个：4 个格式/路由、4 个端口和8个时序状态。保留原191字快照，三个状态轮次及守卫共 **244 次最坏读取 / 207 个唯一地址**，比原路径新增53次读取。
5. 0/2/4ms 仅是有界取样目标，必须保留真实时间戳。状态变化只表示本地进展；不变无结论。无独立总线 watchdog，不承诺单次 MMIO 挂死可恢复。
6. 本轮不要求从新候选一步证明 CPU 地址所有权、面板可见与像素一致性。bit0=0 不是 DMA=CPU PA，精确诊断普通读取也不是未来所有状态都安全的证明。

## 验证边界与下一目标

静态检查基于实际缓存 FDT/二进制，覆盖端口公式、IOMMU provider、bit24、相关读取调用、白名单/排除地址、对齐、采样计数及设计日志预算。设计日志上界9464字节低于既有12288字节cap，但真实格式及容量拒绝路径须由后续实现验证。

本轮未运行 QEMU 或新实机实验，因为没有修改可执行路径。绘制准入和设备部署许可均为否。下一目标是实现默认关闭的独立只读选项，完成主机构建、负向守卫/预算和真实 QEMU 集成；任何设备分区写入/重启仍需新的单次说明与确认，上次授权不延续。
