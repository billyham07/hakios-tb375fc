# TB375FC 最小设备层

已交付原生 HakiOS 设备层/MT6897 defconfig，以及仅主机的构建验收入口。主机验收覆盖精确本机配置映射、真实内核构建、离线 stage0 打包和 QEMU 启动/返回；同一最小配置另已通过单次实机普通 rtclock/hello、定时返回及完整恢复回归，不代表通用新硬件驱动。

## M2c 最小只读根镜像（当前：主机通过；实机 PID1 SIGBUS，已恢复停止）

```bash
python3 bin/ipados-tb375fc-m2c-build.py --out work/artifacts/tb375fc-m2c-<新目录>
```

- `configs/tb375fc_m2c_defconfig` 继承最小配置，0 个可选驱动、单核；不启用 M2a/M2b 硬件驱动。入口保存 previous.config，完成后保持 M2c 为活动配置。
- 复用当前 APFS 生成器与只读驱动，生成 4 MiB 确定性根镜像；`tests/m2c-hello.c` 作为 APFS `/sbin/launchd` 上的自编译 PID1，无 libc/dyld/Apple 用户态。
- 独立读取器验证全部文件/目录/权限/属主/链接，真实 XNU/QEMU 验证根类型、md0 设备号、文件跨块/尾部/EOF、链接与拒写后的再读取，8 秒普通 rtclock/恢复通过。旧 M2a 载荷兼容性与旧 mockfs 不可冒充 APFS 的负向检查通过。
- 只用现有 RAMDisk/`rd=md0`；不新建 GPT/IOMedia/HFS，不扩展 UFS 范围，不放入 misc 尾区。stage0、内核和 platform.json 本轮未改；这不是物理 UFS 根卷。
- 后续经用户独立确认执行 1 次实机：内核 APFS 根已挂载，但 PID1 在验收输出前因 SIGBUS 退出/panic，未正常定时到期，完整物理目标未通过。已回到 A 槽 LOS，原 boot_a/完整 misc 恢复核验匹配；授权已消费，不原样重跑或生成新候选。见 [M2c 实机失败与恢复](../../docs/experiments/2026-11-07-tb375fc-m2c-device-pid1-sigbus.md)。
- [M2c 主机记录](../../docs/experiments/2026-11-07-tb375fc-m2c-host.md) 的原通过结果不改写，也不提升实机基线。确切故障原因尚未定位；唯一后续边界见 [当前状态](../../docs/status.md)。

## M2b 单键事件（主机通过；实机入口拒绝，已恢复停止）

```bash
python3 bin/ipados-tb375fc-m2b-build.py --out work/artifacts/tb375fc-m2b-<新目录>
```

- M2b 配置只启用 `TB375FC_KEY`，不同时启用 M2a 驱动或其他新外设；本轮已改用上节 M2c 活动配置，未重跑 M2b。
- `drivers/input/` 发布只读 `/dev/tbkey0`，单个音量减键、20 ms 去抖、带 HID usage 的事件 ABI；没有完整 IOHID 服务。`tests/m2b-hello.c` 通过真实 BSD read 验收 down/up。
- `stage0/key_ro.c` 在 XNU 之外保存快照并参与正常/早期异常返回恢复。keypad/clock/PMIC 写入为零；新 GIC 写范围只限 SPI170 新 pending 的 W1C 单 bit。入口不符拒绝，恢复不符停驻。
- 真实 XNU 编译、共享策略 sanitizer、QEMU 隔离/无交接及旧 M2a 载荷回归通过；QEMU 不映射物理 keypad，不模拟事件。本次候选只进行一次实机实验，日志为 `gic-return: entry refused; XNU not entered`；具体拒绝条件未记录，不能宣称物理输入或新按键恢复通过。原 boot_a/完整 misc 已恢复匹配。
- `platform.json` 保留已实机基线哈希；因共享源码增加受宏保护的新分支，旧最小/M2a 构建入口的源哈希守卫仍拒绝当前修改，不机械刷新。原镜像和 payload 保留不变。
- 实现/候选见 [M2b 主机记录](../../docs/experiments/2026-11-07-tb375fc-m2b-host.md)，本次失败和恢复见 [实机记录](../../docs/experiments/2026-11-07-tb375fc-m2b-device-entry-refused.md)。授权已消费、无待恢复项；停止上板，不绕过保护或自动重跑，后续任务另定有界范围。

## M2a 只读块设备（主机及单次实机验收已完成）

```bash
# 在远端执行；仅构建、离线打包和 QEMU，不写设备、不重启
python3 bin/ipados-tb375fc-m2a-build.py --out work/artifacts/tb375fc-m2a-<新目录>
```

- `configs/tb375fc_m2a_defconfig` 只启用 `TB375FC_UFS_RO`；原最小 defconfig 仍默认关闭该驱动。
- `drivers/storage/` 注册 `/dev/tbufs0`（BSD block）与 `/dev/rtbufs0`（raw），512 字节逻辑块、总容量 4 KiB，只映射 LUN2 绝对 LBA8，即 misc 首块。**没有发布 IOMedia 类、没有 GPT/根卷扫描，也没有写接口。**
- 构建入口将受宏保护的 `patches/m2a-bsd-init.patch` 接入现有 BSD 初始化；共享读取引擎通过内核树内的两个符号链接使用真实 `stage0/ufs_ro.c/.h`，不复制另一套控制器驱动。入口保存原 `.config`，完成后保持 M2a 为活动配置。
- stage0 仅在显式 `--xnu-ufs-ro` 且普通 rtclock 合约下发布版本化的地址/参考 CRC 属性；驱动同时核对平台类型与固定 MMIO。没有属性时不映射控制器、不发布设备。
- DMA 只进入驱动自有缓冲区；CPU VA 与 DMA PA 分离，每次读取后恢复 stage0 的 UFS 列表。未知入口状态或恢复失配时停驻。raw 路径通过 `uiomove` 返回数据，不把 `physio` 的用户地址直接交给 `bcopy`。
- `tests/m2a-hello.c` 以 PID1 实际打开两个节点、读取校验、验证写打开/越界/用户地址错误以及错误后的再读取，然后等待正常定时返回。主机记录和失败过程保持原样；[M2a 实机验收](../../docs/experiments/2026-11-07-tb375fc-m2a-device-pass.md) 确认 CRC32 `0x559c8a61`、错误恢复、普通 rtclock 28/28、返回 LOS 和原 boot_a/完整 misc 恢复全部通过。
- M2a 当时的 `platform.json` 两个共享源码哈希依据真实实机证据更新，原最小入口 `--check-only` 的 20 项守卫通过；这是 M2a 历史结果。当前 M2b 的新共享源码尚未刷新物理基线，见上节。
- 本次只发起 1 次重启，无追加重启、切槽或 Fastboot；原分区已恢复，无待恢复项，授权已消费。本阶段到此停止，新能力和新设备动作须另定范围并重新确认。

## 原最小配置构建

在远端权威项目 `/root/tb375fc-adb/ipados-port`：

```bash
python3 bin/ipados-tb375fc-build.py --out work/artifacts/tb375fc-minimal-<新目录>
# 仅核验配置与精确 FDT，不构建、不改活动 .config：
python3 bin/ipados-tb375fc-build.py --check-only --out work/logs/tb375fc-config-<新目录>
```

入口将本目录以符号链接接入固定内核仓的 `devices/tb375fc`，拒绝替换已有其他目录；使用上游现有配置生成器，不更新源码提交。完整执行会把原 `.config` 备份到产物目录的 `previous.config`，选择 TB375FC 配置并保持其为活动配置；构建使用现有 XNU 补丁和工具链，不清理其他会话改动。仅同入口之间使用主机锁，不能排斥其他不遵守该锁的构建进程。

配置全部关闭可选 `HAKIOS_*` 驱动，参数只有 `cpus=1`；hello 载荷另加 `hello_wait=120`，沿用 stage0 的 8 秒返回。`BCM2837` 只是当前移植复用的内部 XNU 构建目标名，不是本机 SoC，也不引入 G85 地址。

## 文件与本机事实

- `device.conf`：设备身份和能力边界；`soc/soc.conf`、`soc/configs/mt6897.config`：MT6897 身份与单核。
- `configs/tb375fc_defconfig`：公共内核 + open profile + MT6897；关闭手机及 virtio 可选驱动，RAM disk 根设备。
- `platform.json`：精确 FDT、GICD `0x0c400000/0x40000`、GICR `0x0c440000/0x200000`、UFS `0x112b0000/0x3000`。misc 起点是 LUN2 绝对 LBA8；绝对白名单 LBA120–135 对应分区内 LBA112–127 / 448–512 KiB。HEAD LBA8 是既有只读预检，不在可写尾区。
- `bin/ipados-misc-request.py`：主机端统一转换 LUN/分区坐标，准备并校验请求位置；QEMU 与配置预检复用同一函数。对 `/dev/block/by-name/misc`，请求和尾区恢复都必须从分区内 LBA112 开始，不能把原始 LUN 的 LBA120 直接用于分区 `seek`。该工具不执行或授权设备操作。
- 文本设备写入必须使用可传递退出状态的 `adb shell -T`，并用工具的 `verify_dd_result` 检查错误与实际字节数，再回读校验；不能只信 `adb exec-out` 的进程返回码。2026-11-07 原实机失败、主机修复及独立重新授权后的实机通过见当前状态页，原始失败证据不改写。
- 平台映射由 FDT 读取核验；已验证 stage0 文件哈希将配置绑定到既有 GIC/UFS/返回实现。它是已验证基线守卫，不是新的硬件地址来源。若源码变动则先失败，不能未经审阅机械更新哈希。
- 13 MHz timer 来自实机事实，运行时仍读 CNTFRQ；不硬编码 QEMU 频率，不移植 PSCI/SMP 行为。

## 验收与停止

完整入口顺序执行：设备/配置检查 → 内核及 hello 构建 → XNUP → 普通 rtclock 的物理 **离线** stage0 镜像 → 新载荷的 QEMU cp0/rtclock、cp21、cp51。每步失败即停，保留 `result.json`、原始日志和哈希；不会刷写镜像。符号集检查的既有例外仍由上游 `tools/make-kernel.sh` 判定，不忽略编译/链接失败。

原最小入口不自动扩大为 M2a。涉及未经本轮范围验证的新硬件行为、返回模型扩大、显示/输入/新存储范围/SMP，或需要设备写入/重启时停止。本入口不含设备操作，也不消费设备授权。QEMU 中 UFS/GIC 为虚拟资源，不能把其结果写成 TB375FC 实机新配置通过。最近验收与当前路线以 [`docs/status.md`](../../docs/status.md) 为准。
