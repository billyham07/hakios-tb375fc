# 2026-11-07：TB375FC / MT6897 最小配置主机交付

## 范围和终止决策

交付既定下一主线：可复用设备配置/defconfig、明确构建入口及远端真实构建和受影响 QEMU 启动/返回验收。**已完成，停止本轮，不自动上板。** 不新增显示、输入、XNU 块设备、SMP、GIC 状态或返回模型。

本轮没有设备分区写入、ADB/Fastboot 操作或重启，不消费用户泛化设备授权；也没有重新读取设备当前槽、boot_id 或恢复分区。此前原 boot_a / misc 恢复事实仍仅引用此前实机记录。

## 开工基线

- 权威项目：`root@10.200.31.1:/root/tb375fc-adb/ipados-port`。
- 开工 `bash scripts/sync.sh check`：原受管文件全部一致；外层不是 Git 仓库。
- 三个固定上游仓顶层 `git status --short` 为空；嵌套 `xnu-src/xnu-8796.121.2` 已有大量移植补丁/未跟踪源码，记录在产物目录 `xnu-git-status-before.log`，未清理、提交或覆盖。
- `hakios-xnu-kernel` HEAD 仍是 `87bf4851bcc9cbb24fd79997820aa3661abe4ea5`，`work/sources.lock.json` 未改。
- 有界上游检查的问题是“现有设备层配置机制能否复用，是否需切换新版 MTK”；2026-11-07 查询上游 `mtk` 仍为已索引的 `3f31f3428528ca4435cdc4826ea97dc9415225b5`。本轮复用当前固定仓已有 `tools/hakios-config.py` / `tools/hakios-device.py` / 设备 SoC fragment 机制，不升级或覆盖基线，不启动其他专题搜索。

## 实现

- `devices/tb375fc/device.conf`、`soc/soc.conf`、`soc/configs/mt6897.config` 和 `configs/tb375fc_defconfig`：原生设备层，MT6897 身份、单核、无设备固件。公共内核加 open profile，显式关闭现有 25 个可选驱动，包括手机及 virtio 驱动。
- `devices/tb375fc/platform.json`：精确 FDT 的 SHA256、GIC/UFS 资源，既有 UFS 白名单常量及四个已验证 stage0 文件哈希。构建入口真实读取 FDT 和源码核验；无新 MMIO 行为，不把 manifest 当作新的权限证明。
- `bin/ipados-tb375fc-build.py`：拒绝覆盖新输出目录；使用主机锁；将设备层符号链接接入固定仓；保留原活动 `.config`，再生成并选择本机配置；真实构建、打包、顺序执行离线和 QEMU 检查，失败即停并保留日志。
- 本地 `scripts/sync.sh` 增加这些文件的精确镜像白名单；不整目录推送。
- 未修改 stage0、XNU GIC/loader_return 或启动返回逻辑。`BCM2837` 是固定移植内核的内部构建目标，不是 SoC 身份，也不是新增 BCM/G85 硬件假设。

运行后活动 `.config` 是 TB375FC，原 QEMU 配置在 `work/artifacts/tb375fc-minimal-20261107-1/previous.config`。新增设备符号链接是唯一有意的源码层接入；顶层和嵌套源码的 `git status` 路径集合运行前后相同。生成的 `MASTER.hakios` / `hakios.drivers.h` 和构建输出按原生构建机制更新；已有未提交内容未清理。

## 真实验收

```bash
python3 bin/ipados-tb375fc-build.py --check-only \
  --out work/logs/tb375fc-config-20261107-1
python3 bin/ipados-tb375fc-build.py \
  --out work/artifacts/tb375fc-minimal-20261107-1
```

| 项目 | 结果 |
| --- | --- |
| 精确 FDT | SHA256 `583fb7dbb6119eb1c3c92615a2be85fc58726c7d030fb264db928c958e15f482`，GICD/R、UFS `reg` 对应通过 |
| 平台边界 | stage0 GIC/UFS/返回文件哈希未变；LUN2、4096 字节块、LBA120–135 / 64 KiB 对应通过，LBA8 保持既有只读预检 |
| 原生设备/配置检查 | 通过；`CONFIG_DEVICE="tb375fc"`、`CONFIG_SOC="mt6897"`、`CONFIG_CPUS=1`、`CONFIG_FIRMWARE="none"`；参数只有 `cpus=1` |
| 内核真实编译/链接 | 通过，生成 0/25 可选驱动的新内核；原生生成器使 2 个选项相关对象重建。仅既有 kext symbol-set 例外由上游判定器接受，未忽略编译/链接错误 |
| 物理 stage0 离线构建 | 普通 rtclock cp0 完整 64 MiB boot 候选通过；未刷写 |
| QEMU cp0 普通 rtclock | Darwin 22.5.0、PID1/UID0 hello、8 秒返回通过；entered=59 / completed=59 / unhandled=0；0 个可选驱动日志与配置一致 |
| QEMU cp21 | 两次 timer IRQ、combined EOI、timer quiesce 与 GIC 恢复检查通过 |
| QEMU cp51 | PPI27 有界初始化、IRQ mask 与 GIC 恢复检查通过 |
| 三条 QEMU 公共检查 | 正常 Linux poweroff，无 panic；请求/日志协议、目标返回码和尾区外未变均通过 |

`cpus=1 hello_wait=120` 与已验证载荷原参数字节相同，RAM disk hello 也未变。XNUP 中 `kernel.ver` 已为 `2.1.13-hakios-darwin22.5-mt6897-g87bf4851`；现有 stage0 不把该元数据转成内核参数，因此内核日志的 `kernel.ver=unknown` 仍是既有边界，不将它声称为运行期 SoC 自动探测，本轮不扩展版本传递逻辑。

## 证据和哈希

- 摘要/输入清单：`work/evidence/tb375fc-minimal-host-20261107-1/summary.json`、`SHA256SUMS`。
- 全部构建、配置、QEMU 原始日志及产物：`work/artifacts/tb375fc-minimal-20261107-1/`；总体结果 `result.json`。
- 主机调用日志：`work/logs/tb375fc-minimal-20261107-1.log`；配置预检：`work/logs/tb375fc-config-20261107-1/`。

| 产物 | SHA256 |
| --- | --- |
| 新内核 | `4a64a82dcaccca59fc7f1ca68a4885972b5658f1a086a8ae8b30b328a498a928` |
| hello | `d784f42aa68c8dbc8686795287e07067314251b8e9b22e0fb0358b176ff5ea18` |
| XNUP | `d4bf72e2b2951b11d3b97d52aec116cc81ec93c7b0eb4c59bff90bea00a86eb2` |
| 离线完整 boot 候选 | `1ee811ab67ec25340b74ed7e4453413f07012aa93b246fba188e1f69ae6ede64` |

## 证据边界和后续

本轮增加的是可复用实现，不是物理显示或新的外设能力。QEMU 验收只覆盖虚拟 GIC/UFS 下的新内核配置及既有返回路径；不替代新配置实机验收。设备层状态中的 CPU/存储部分能力来自此前 M1b/受限 UFS 实机证据，不来自本轮模拟。

后续唯一候选是最小配置载荷的单次实机普通 rtclock/hello 回归，本轮不实施或安排；如要执行，须先按精确候选、写入范围和恢复路径取得单次确认。显示保持暂停，不以新增配置为理由重开 GZ/SMMU/日志/像素取证，也不自动扩展硬件行为。
