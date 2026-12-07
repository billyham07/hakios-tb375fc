# 2026-11-07：M2a 只读 UFS BSD 块设备实机验收通过

## 交付与停止

**M2a 已完成：XNU 发布的只读 BSD block/raw 设备在 TB375FC 实机读取固定 misc 首块，与 Android/host 对照一致；错误路径、定时返回 LOS 及完整恢复全部通过。**

本次依据用户对 [M2a 主机记录](2026-11-07-tb375fc-m2a-host.md) 所列候选、风险、范围与回退的“确认”，独立发出 **1 次重启**，无追加重启、切槽或 Fastboot。授权已消费，设备为 A 槽 LOS，原 boot_a/完整 misc 已恢复，无待恢复项。到此停止，不自动开始 M2b/M2c、SMP、根卷挂载或更多设备实验。

这不是 IOMedia 类发布、通用 UFS 驱动、整个 misc/GPT/根文件系统支持，也不是可写存储或完整 iPadOS 验证。

## 候选与真实前置条件

- 候选：`work/artifacts/tb375fc-m2a-20261107-6/offline-stage0/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img`。
- 完整 64 MiB，SHA256：`7c2187a3a91e6d0b38d950cc77af4c37bcdd6ef0312e33def95da678be935471`。没有重编译或替换候选。
- 单 CPU、RAM disk、普通 rtclock、仅一个可选驱动 `tb375fc_ufs_ro`；无显示、输入、SMP 或根卷扫描。
- 写入前重新核验 M2a 主机/QEMU 总结果、源码哈希、候选身份及物理构建选项；检查原 boot_a/misc 主机回退镜像、A 槽 LOS/root、所有受保护分区哈希和精确尺寸。
- 完整 misc 重新采集为 `misc-before.bin`；首个 4 KiB SHA256 `d1b6c0a260c5cfbcd276b295d2e29c7a6af7b8ae2739f538e51b23fec4c02e5d`，CRC32 `0x559c8a61` / `1436322401`。不是只复用上轮预检。
- 新 sequence/token/tag，先验证 shell-v2 传播远端 `false` 为退出码 1，再开始设备分区写入。

## 实机目标证据

证据目录：`work/evidence/tb375fc-m2a-device-20261107-1/`。`summary.json` 为 `passed=true`，全部 33 项检查通过。

| 项目 | 实机结果 |
| --- | --- |
| 物理平台 | Non-secure EL1、物理 reset profile、13 MHz timer、TB375FC 平台、一个专有驱动；非 QEMU |
| 真实块设备 | `/dev/tbufs0`（block）、`/dev/rtbufs0`（raw），readonly=1，LUN2/LBA8/1 block；512 B 逻辑块、总容量 4 KiB |
| PID1 raw read | 4096 B，CRC `1436322401` |
| PID1 block read | 4096 B，CRC `1436322401` |
| Android/host 对照 | stage0、两条用户态读取及重新采集的 Android 首块 CRC 均为 `0x559c8a61` |
| 实际 XNU UFS 读取 | 三次合法 4096 B 读取，加一次坏用户地址测试的 512 B 读取；四次均完成 UFS 列表恢复 |
| 错误路径 | 只读 ioctl；raw/block 写打开 EROFS；只读 fd 写 EBADF；越界 raw 读取 EINVAL；坏用户地址 EFAULT，随后合法读取和 CRC 再次通过 |
| 用户拷贝根因修复 | 真实日志 `restored=1 copy-error=14`，之后 `restored=1 copy-error=0`；无 panic |
| 描述符拒绝 | 7 类非法 LBA/CDB/方向/DMA/长度/LUN 构造由实际 pre-doorbell 谓词拒绝，不提交给硬件 |
| 普通启动与用户态 | Darwin 22.5.0、`Hello from user space on Darwin!`、PID1/UID0；无 PID1 退出 |
| 普通 rtclock | entered=28 / completed=28 / unhandled=0，probe=0，单 CPU，既定 8 秒返回合约 |
| GIC/Timer | 正确 NS RAZ 视图、combined EOI；PPI27/ICC/EOI 恢复及 timer quiesce 通过，Distributor writes=0 |
| 存储通道 | 请求身份/消费、两次既定 stage0 consume/log 写入、日志 CRC/回读、UFS/宿主恢复全部通过 |
| 返回 LOS | 新 boot_id、A 槽启动完成；发出重启到 LOS 完成约 69.84 秒，不把 XNU 的 8 秒当成完整设备启动耗时 |

### 分区写入边界与恢复

全部文本写入经 `adb shell -T`，核对退出状态、dd 字节数及完整分区回读；二进制提取才使用 exec-out。

| 主机动作 | 实际字节数 | 范围 |
| --- | --- | --- |
| 候选 boot_a | 67108864 | 16 × 4 MiB，整分区 |
| 请求 | 4096 | misc 分区内 LBA112 / 448 KiB，仅 1 块 |
| 原 boot_a 恢复 | 67108864 | 16 × 4 MiB，整分区 |
| 原 misc 尾区恢复 | 65536 | 分区内 LBA112–127，完整尾区 |

四次 shell-v2 均返回 0，无短写或 ENOSPC。stage0 仅按已有白名单消费请求并写既定日志；XNU 自身未发存储写命令，未放宽写白名单。

`restoration.json` 的六项均通过：

- 原 boot_a SHA256：`eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`。
- 完整 misc SHA256：`5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，与本次初值逐字节相同。
- misc 前 448 KiB/bootctrl 未变；LK/TEE/init_boot/vbmeta/vendor_boot 与实验前相同。
- 恢复后 A 槽 LOS 启动完成，恢复前后 boot_id 相同，没有再次重启。

## 原始证据与可复用基线

- 目标与恢复：`summary.json`、`read-result.json`、`read-property.bin`、`xnu.log`、`restoration.json`、`state-before/after/final.json`、`misc-before/after/final.bin`。
- 本次新对照：`android-head-reference.json`；授权与身份：`approval.json`、`plan.json`、`geometry.json`。
- 操作：`operator-script.py` 为本次临时单次操作的原样归档，不纳入 bin、不重跑；原始每步 stdout/stderr/exit.json、`events.log`、`transport.json` 均保留。
- `SHA256SUMS` 已逐文件复算全部通过。主机执行日志：`work/logs/tb375fc-m2a-device-20261107-1.log`。
- 之前主机失败及成功记录 `tb375fc-m2a-20261107-1` 至 `-6` 和主机实验文档原样保留，没有改写其当时“实机待授权”的历史状态。
- 依据本次真实通过，`devices/tb375fc/platform.json` 中两个共享源码哈希更新为本候选实际使用的 `stage0/ufs_ro.c` 与 `stage0/xnu_boot.c`，并增加本次实机证据入口；GIC/其他资源、最小配置合约及写白名单未变。
- 原最小入口仅运行 `--check-only` 核验新的源文件守卫、FDT 和配置映射，20 项通过：`work/logs/tb375fc-m2a-baseline-check-20261107-1/result.json`。没有重建内核、切换活动 `.config` 或增加设备动作。

本轮交付为可复用、经过真实实机验证的固定范围只读 BSD 块设备及恢复路径。当前到此停止，新能力必须另定有界目标并重新取得需要的设备授权。
