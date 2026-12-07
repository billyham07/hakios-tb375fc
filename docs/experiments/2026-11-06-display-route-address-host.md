# 2026-11-06 精确路由字段与 LK/GZ 地址链：离线记录

## 本轮范围和结论

用户要求“继续推进”后，在不放宽设备实验边界的前提下，继续分析最近一次 `--display-readprobe` 捕获结果。本轮没有修改可执行源码、重建候选、写设备分区、重启或绘制；仅通过明确 USB 目标只读核验当前 `gz_a` 哈希，其余均为现有本机文件的离线解析。

**完成的是精确驱动选择位与 LK 数字地址构造审计，不是 framebuffer DMA→CPU 权限或显示功能验证。** 18 项静态一致性检查通过，`device_write_admitted=false`。详细当前结论在 [display-address-chain.md](../display-address-chain.md)，本轮证据目录为 `work/evidence/display-route-address-host-20261106-1/`。

## 输入绑定

- 精确 LK：`/root/tb375fc-adb/.local/postinstall/root-gapps/post-root-backup/lk_a.img`，SHA256 `c944247d201586107f447e3a2fbbca6f3ccbfee682019e335eff74a9aa8e33a8`。
- 精确 DRM：已有 vendor_boot 解包的 `mediatek-drm.ko`，SHA256 `89e1edac0a6711b25467817141f6642503a161654a85fabded588e7aa3fb1041`。
- GZ：`/root/tb375fc-adb/.local/backups/TB375FC-before-LOS-20261105-012410/partitions/gz_a.img`，SHA256 `7db937518fb373247dcd6d2d9c13aeb966c286a1b175144909e42ee0f69601f5`。本轮当前分区只读哈希一致，见 `gz-current-sha256.txt`。
- FDT、历史 LK 日志及最近实机 `display-readprobe.json/xnu.log` 均来自既有证据；完整路径、大小和哈希见 `inputs.json`。不反向改写这些原件或上轮校验结论。

使用已安装的 `work/analysis-venv/bin/python`、Capstone 5.0.7、llvm-objdump 和 dtc；没有安装新包、下载源码或把其他机型数据引入准入。

## 选择位审计结果

1. 解析真实 ELF64 section/symbol/RELA 表，确认本机 compatible `mediatek,mt6897-disp-ovl` 的数据指针真实重定位至 `mt6897_ovl_driver_data`。原始定位在 `exact-drm-mt6897-match.json`。
2. 精确 `mtk_ovl_layer_config` 的物理层写入使用 mask=`1<<n`，扩展层使用 mask=`1<<(ext_id+4)`；实际调用点 `.text+0x3af00` 的重定位确为 `cmdq_pkt_write`。指令与校验保存在 `exact-ovl-layer-config.asm` / `route-address-analysis.json`。
3. 已捕获 `SMI_2ND_CFG=0x00300010` 的物理 L0/L1 字段均为 0。bit4 对应扩展层 0，EXT_CON=0，所以不能据 bit4 把物理 L1 判为第二 LARB。Linux 驱动按奇偶设置的默认值不等于 LK 捕获状态。
4. 两侧 primary 软件候选分别缩小为 LARB0/port1 和 LARB20/port1，本地控制仍分别为 0/1；Linux FDT 的 IOMMU provider 都是 `/soc/iommu@1e802000`。
5. 仍保留高位 bit20/21，完整语义没有证明。此处是驱动定义字段＋本机 FDT 的解释，不是总线 transaction trace 或全部路由条件证明。`exact_lk_handoff_route_transaction_trace_proven=false`，最终 DMA 转换仍未闭合。

因此不是“从四个候选变成已证实物理流”，而是排除一个具体错误解码，并将后续需证实的 primary 候选精确化。

## LK 数字地址链

精确 LK 的 mblock→保存 PA/PA_K 数字→layer 参数→`base+src_y*pitch+src_x*Bpp`→OVL ADDR 写入已静态追踪。`lk-framebuffer-map.asm`、`lk-layer-address.asm` 和 `lk-ovl-config-and-smi-init.asm` 保留原始字节/指令，关键偏移见专题文档。

左右 L0/L1 捕获地址差均为 `1461×4=0x16d4`，与既有切分算术吻合。LK 自己建立的 CPU VA 映射不能转借为 stage0 的 CPU 地址或权限证明。

左侧两组各 16 字的清 bit0 初始化已核对循环边界，仅与已采左侧控制为零相容；没有据此声称追踪了右侧后续固件配置或所有入口状态。

## GZ 新取得的事实与缺口

- 已对哈希匹配的本机 GZ 包逐段识别，主 raw payload 为 1,800,128 字节；包内另有服务 ELF，主 raw 内的嵌入 ELF 也作严格头/节边界解析，但不把服务符号误认作主 hypervisor 符号。
- 主 payload `0x407a4` 包装函数检查地址/长度 4 KiB 对齐，`0x408cc` 调用内部映射函数，错误字符串为 `host_vm_stage2_el1`。保存了五处直接调用的有界上下文。静态同数值 IPA/PA 调用仍没有证明 framebuffer 页在交接时通过许可并映射成功。
- 已辨认另一条 SMMU `identity-map-mode`、`identity-map/unmap` 和具名 mblock map/unmap/exclusive 解析链。没有把设备 IOMMU 策略当作 CPU host 阶段二权限。
- GZ 包及 LK 内嵌主 DTB/DTBO 的本轮扫描未取得该策略实例；不推出运行时没有策略。提取的 FDT、dtc 输出和扫描范围均保留，不进行受保护运行时页表读取来填补缺口。
- 已记录 `platform_mtksmmu_protpgd=[0xf9e00000,0xfc000000)` 与显示保留区不相交，间距 `0x16f000`。只覆盖该已知分配，不代表全局读写权限放行。

这些函数偏移是固件内部相对地址，不是可从 stage0 直接调用的 API，也不是 HVC 编号。本轮没有执行 HVC/AT/SMC、权限修改、额外 MMIO 或 framebuffer 像素读取。

## 验证与交付

- `validation.json`：18 项固定输入/重定位/指令/捕获值/区间一致性检查通过。这些是静态证据检查，不是 18 项硬件测试。
- `route-address-analysis.json`：字段解析、候选节点/端口、原始控制值、关键指令、地址链和未证明项分开记录。
- `executable-inputs.json`：stage0/bin 文件指纹；第三方源码仓库状态保存在 `source-status-before-docs.json`，均无未提交改动。
- 临时分析脚本只保留在主机 `/tmp`，不加入项目可执行接口；原始固件、最近实机证据和历史日志不修改。
- 当前文档更新并移除过期目标；最终链接、内容边界、输入不变与文档差异检查见 `delivery-checks.json`，证据清单见 `SHA256SUMS`。

## 唯一下一目标

审计精确 GZ 的 host CPU 阶段二初始化/缺页许可分支和运行时 boot-argument 输入，形成不调用未知 HVC、不读保护页表的最小权限证据方案；没有有效地址/权限证明前不写 framebuffer。当前没有新设备实验或重启授权，既有 loader/UFS/rtclock/LOS 返回模型保持不变。
