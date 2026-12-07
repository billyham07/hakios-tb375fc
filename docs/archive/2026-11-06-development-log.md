# TB375FC：XNU / iPadOS 实验性适配

本项目已迁入 `/root/tb375fc-adb/ipados-port/`。以下命令默认从该目录执行；`work/` 为项目本地实验目录，`../.local/` 指上一级工作区已有备份。迁移未操作设备，历史证据内容未改写。入口见 [README](../README.md)。

## 范围与设备操作边界

用户授权开展适配准备；不使用 A/B 双系统方案。需要重启设备时必须提前说明，等待确认再执行。

本阶段只做主机编译、QEMU 验证、ADB Root 只读建档。没有重启、切槽、刷写、重划分区、修改设备设置或复制 Apple 用户态到设备。没有 iPadOS 或本机 XNU 启动成功的结论。

**不要执行上游 `make phone`、`make boot-image`、`make system-flash`、`xnu-cycle.sh`、`gpt-carve.py` 或把 G85 产物刷到本机。**其设备假设不适用。上游通用 QEMU 验证与本机移植是两项不同工作。

## 已完成与真实验证（2026-11-05）

1. 获取公共源码和 MTK 参考分支，固定版本（下表）。
2. 安装主机依赖；交叉工具链及 SDK 隔离在 `work/toolchains/`，没有全局安装 Theos。
3. 从 Apple XNU `xnu-8796.121.2` 基底应用 HakiOS 补丁，实际完成内核、UEFI 加载器和静态测试程序编译。
4. 在 QEMU `virt` / Cortex-A76 / GICv3 上执行自编译产物，运行到自编译用户态测试程序：

   ```text
   Darwin Kernel Version 22.5.0
   hakios-kernel: 4 drivers built in (.config): virtio_sound virtio_input virtio_net virtio_blk
   Hello from user space on Darwin!
   I am process 1, uid 0, console fd 0.
   ```

5. 首次默认 `hello` 打印后主动退出 PID 1，引发内核 panic，符合该程序源码注释。最终使用其现成的 `hello_wait=120` 参数，限定 QEMU 运行 40 秒：已进入用户态，无 panic、无 PID 1 退出，QEMU 被主机 timeout 终止（返回 124）。这是一次有限时窗的开放内核烟测，不是完整系统稳定性测试。
6. 取回运行中设备的 FDT，解析到 2007 个节点；保存原始与反编译设备树、资源摘要、输入设备、内存、模块、存储和分区链接。
7. 只读计算当前 `boot_a/init_boot_a/vendor_boot_a/lk_a` SHA256，与现有 post-root 备份逐一匹配。没有再次传输这些大镜像。`dtbo_a` 也记录了当前哈希，但本次未将其列入已完成的回退镜像比对。

## 固定源码

| 来源 | 版本 |
| --- | --- |
| `oosexgang/hakios-xnu-kernel` main | `87bf4851bcc9cbb24fd79997820aa3661abe4ea5` |
| 同仓库 mtk 分支，独立 worktree | `db08f63ca513b711d562e4bd20d41fd9ab559f4e` |
| `oosexgang/hakios-mt6768` | `b60346c8ae50b539c51a1156899cc86f161bba5c` |
| Apple XNU 基底 | `c54f35ca767986246321eb901baf8f5ff7923f6a` |
| `theos/sdks`（仅 checkout iPhoneOS16.5.sdk） | `0222fd5413cf4b9af096f37b4621afa2688572f7` |
| AOSP `platform/system/tools/mkbootimg` | `d2bb0af5ba6d3198a3e99529c97eda1be0b5a093` |
| AOSP `platform/external/avb`（仅用 `avbtool.py`，1.4.0） | `c5066a96caa7bf4150c0a8cc8cc14ab81733fdc7` |

源码位置：`work/sources/`；版本清单：`work/sources.lock.json`。

Theos 官方安装脚本指定的工具链来自 `L1ghtmann/llvm-project` release `test-210562a`，文件 `iOSToolchain-x86_64.tar.xz`，SHA256：`a72a7a577e2fbe2838b6b5e9c72034fa7d114af96f0e1d4b016f18730ce4056e`。来源元数据在 `logs/toolchain-release.json`。内核构建还使用上游 setup 脚本固定的开源依赖及 SDK 头文件；没有下载 iOS/IPSW 用户态。

上游 `prebuilt/SHA256SUMS` 中公共仓库内的 20 个文件校验通过；另列的 5 个 redwood 设备文件缺失，且清单有一行格式警告，不能宣称全清单通过。最终 QEMU 测试没有使用预编译内核、加载器或 hello。

## 本机资源：证据而非可直接使用的驱动配置

| 项目 | 实际证据 | 当前边界 |
| --- | --- | --- |
| SoC | `MT8792` / `mt6897` | 不套用 MT6768 寄存器 |
| GPU | Mali-G615 MC5；`mali_kbase_mt6897_r44` | CSF 架构，G52 Job Manager 驱动不能直接套用 |
| GIC | GICv3；GICD `0x0c400000`，GICR `0x0c440000` | G85 loader 固定为 `0x0c000000` / `0x0c040000`，不同 |
| Timer | DT 标明 ARMv8 timer，13 MHz | 首次裸机启动需读取 CNTFRQ 验证，不能把 DT 值当运行态证明 |
| 存储 | UFS，`/soc/ufshci@112b0000`，型号 `MT128GBCAV2U31` | G85 参考为 eMMC，不能复用其存储读写路径 |
| 触控 | `NVTCapacitiveTouchScreen`，SPI2 `0x11012000`，`novatek,NVT-ts-spi` | 不同于 G85 的 TD4160；DT/模块存在 NT36532 线索，未实测裸机协议 |
| 屏幕 | Android 报告 `1840×2944`；第二阶段读取实际 LK 日志，选中的驱动为 `nt36532_dsi_vdo_144hz_boe_lcm_drv` | BOE 面板驱动选择已获实际引导日志支持，不再仅依据 DT 候选列表；未验证裸机显示初始化 |
| framebuffer | DT 保留区 `0xfc16f000`，长度 `0x03e90000` | 仅保留区，非已验证可用的扫描缓冲；stride、像素格式、当前地址未确认 |
| boot | Android boot header v4，64 MiB 分区，gzip Linux Image | G85 `chainboot.py` 明确只接受 v2，且假定 32 MiB 分区 |
| init_boot | v4，8 MiB，Magisk ramdisk | 与 boot 分离；保持不动 |
| vendor_boot | v4，64 MiB，DTB 大小 411880 字节 | 不能按旧 v2 将所有内容装进 boot |
| Linux Image | `text_offset=0`，`image_size=0x22b0000`，flags `0xa`；实际本次 LK 日志报告 Linux 入口 `0x40000000`、DTB `0x47c80000`、ramdisk `0x66f00000` | 入口来自真实引导日志，不是由 text_offset 推断；修改 payload 后仍需重新确认内存布局 |
| BL / 当前系统 | 已解锁，A 槽 LOS 已启动；主 LK 识别出 36 个 Fastboot 注册命令，其中没有 `boot` | 只覆盖该固件的已识别注册路径，尚无运行态 `fastboot boot` 验证；其他段或间接动态注册未排除 |

设备树 `compatible="mediatek,mt8183-ufshci"` 是驱动匹配字符串，不代表本机 SoC 是 MT8183。

取证时设备为 Asleep，5 分钟灭屏设置为 300000；没有主动唤醒或改设置。USB 实际 480 Mbps；本轮设备传输仅小型证据文件，启动镜像复用主机已有备份，不涉及大文件设备传输或开启 Wi-Fi 调试服务。

## 主机构建问题与处理

### mawk 生成无效系统调用表

实际首次编译中 `init_sysent.c` 出现 `\(sy_call_t *\)`，触发 557 条错误。根因在 XNU 的 `bsd/kern/makesyscalls.sh` 两处 printf 字符串包含非可移植的括号转义，Debian mawk 保留反斜杠。

只修改这两处生成器字符串，去掉多余转义；没有修改生成的 C 文件或跳过编译错误。补丁保存为：

`work/patches/0001-makesyscalls-portable-awk.patch`

重新构建成功产生 Mach-O ARM64 内核。上游仍有其文档说明的 kext symbol-set/export 检查失败；上游判定脚本接受这些指定失败，其他编译／链接错误不接受。本次产物也通过了真实 QEMU 执行，不是只检查文件存在。

### Debian /bin/sh 与 Bash

上游 `make hello` recipe source 的 `xnu-env.sh` 使用 `BASH_SOURCE`，Debian dash 报 `Bad substitution`。调用时显式 `make SHELL=/bin/bash`，不修改系统 `/bin/sh`。

### QEMU 默认网卡 ROM

最小主机依赖安装没有 `efi-virtio.rom`，默认虚拟网卡启动失败。开放内核烟测不需要网络，使用 `-nic none`，不安装无关 ROM、不改变设备网络。

## 可重放入口

只读硬件建档：

```bash
bash bin/ipados-inspect.sh
```

只在开发主机构建并运行 QEMU：

```bash
bash bin/ipados-qemu-check.sh
```

第二个脚本使用本地已准备的源码、SDK、依赖，检查或应用本地 mawk 补丁，明确选择 qemu 配置；不调用 ADB/Fastboot，也不生成或刷写手机启动镜像。输出按时间分目录，`result.json` 根据实际串口内容判定，不能以 QEMU 退出码 0 代替启动成功。

## 产物与证据

- 硬件建档：`work/evidence/20261105T073419Z/`
  - `manifest.json`：原始文件长度、SHA256、返回码；各项 stderr 单独保存。
  - `fdt.dtb` / `fdt.dts`：原始与反编译设备树（仅本机保存）。
  - `hardware-resources.json`：筛选后的硬件资源。
  - `current-backup-check.json`：当前启动镜像与既有备份匹配结果。
  - `boot-image-headers.json` / `linux-image-header.json`：已有镜像的离线解析。
- 首次失败／修复后构建日志：`work/logs/kernel-build*.log`
- 成功烟测：`work/logs/qemu-check-20261105T074110Z/`
  - `serial.log`、`result.json`、`SHA256SUMS`、`build.log`。
- 自编译产物在 `work/sources/hakios-xnu-kernel/`：
  - `hakios-kernel`
  - `xnuloader/loader.efi`
  - `userland/hello`
  - `qemu/payload.bin`

设备树可能包含设备标识、内存种子或启动参数，原始文件只保存在权限受限的本地 evidence 目录，禁止整包上传。这里的 QEMU 加载器使用上游 placeholder 身份，仅用于开放内核，不是为 Apple 服务提供设备身份。

## 下一阶段：还不能直接试启动

下一目标是 MT8792 最小引导，不是 GPU 或 iPadOS 桌面：

1. 继续离线分析当前配套 LK 和 boot v4 加载行为，确定 RAM 临时启动的可行性、DTB 传递、入口异常级与日志通道。
2. 最小 loader 必须使用本机内存保留区和 GIC 资源；只启一个核心，不启用 GPU、触控、存储、无线、充电或调频。不能复制 G85 的硬编码地址、预写 ramoops 或看门狗行为。
3. framebuffer 保留区不等于可用 framebuffer；在确认像素格式、stride、扫描地址前不能直接写。
4. 如果后续需要到 Fastboot 验证能力，先解释具体目的、停机时间、回退路径，等待用户确认再重启。当前没有必要为了“看能不能启动”就先重启。
5. 若当前 LK 不支持合适的 RAM 启动，不擅自改为刷 boot、改 A/B 或重划 userdata；重新给出方案和风险。

尚未完成：TB375FC loader、MT8792 XNU 实机启动、iPadOS 用户态、GPU/触控/Wi-Fi 驱动。G85 上游 GPU 状态声明还注明旧用户态未完整并入公共树；不能据文档状态承诺已可从当前公共树重现其完整桌面。

## 第二阶段：引导路径分析与 boot v4 离线工具（2026-11-05）

仍未重启、切槽、刷写或修改设备配置。新增设备读取仅为 `/proc/config.gz` 与 `/proc/pl_lk`，原始内容保存在既有权限受限 evidence 目录。

### Fastboot 静态证据

分析对象为已与当前 `lk_a` 哈希匹配的精确配套镜像，不修改二进制。

- MTK 分段头解析得到 `lk`、证书、`bl2_ext`、`aee`、`lk_main_dtb`、`lk_dtbo` 等段。
- 主 LK 物理链接基址字段为 `0x50700000`，虚拟链接基址为 `0xffff000050700000`。本节反汇编地址均为主 LK payload 相对偏移，不含文件头 512 字节。
- `0x6ffc` 函数分配链表项并保存命令字符串、长度、标志及处理器指针，可识别为命令注册函数。
- 扫描主 LK 全 payload 对该地址的对齐直接 B/BL，得到 15 处；其中 14 处是具体注册，1 处遍历静态表。
- 静态表区间 `0x102298..0x1024a8`，24 字节一项，共 22 个命令。两部分合计 36 个：包括 `getvar:`、各 reboot 命令、`continue`、`set_active:`、`download:`、`flash:` 及 OEM 命令，**没有识别出 `boot` 注册**。
- `continue` 的处理器 `0x8cb4` 走关闭 Fastboot 和通知 `wait_for_boot_linux` 事件的路径，不能把它当成“启动已下载镜像”的等价命令。

**结论边界：**这显著削弱了直接采用 `fastboot boot` 的依据，但未排除其他子镜像、间接或动态注册，不声称已证明所有运行路径绝不支持 RAM 启动。没有为了验证这个猜测而重启平板。

可重放分析器有精确 SHA256 守卫，换固件时拒绝继续套偏移：

```bash
work/analysis-venv/bin/python bin/ipados-lk-inspect.py \
  ../.local/postinstall/root-gapps/post-root-backup/lk_a.img \
  work/artifacts/lk-inspect-$(date -u +%Y%m%dT%H%M%SZ)
```

该主机 venv 只安装了 Capstone；工具拒绝错误 LK 哈希的实际检查已通过。输出目录必须是新目录，已存在即拒绝，避免覆盖 `stage2-manifest.json` 已登记哈希的证据；重跑到 `work/artifacts/lk-inspect-guard-check/` 的两份输出与清单哈希一致。

### 当前内核替代路径

从运行中 `/proc/config.gz` 确认：

```text
# CONFIG_KEXEC is not set
# CONFIG_KEXEC_FILE is not set
# CONFIG_DEVMEM is not set
# CONFIG_PROC_KCORE is not set
CONFIG_PSTORE_RAM=y
CONFIG_PSTORE_CONSOLE=y
CONFIG_PSTORE_PMSG=y
```

因此现有内核没有直接使用 kexec/kexec_file 的配置基础。不能仅凭有 Root 就承诺可以跳转 XNU；也没有尝试绕过内核或写物理内存。没有将 EFI 配置开启误认为本机已有可用 UEFI 启动环境。

### 本次引导日志补全的硬件事实

`/proc/pl_lk` 实际日志报告：

```text
load_bootinfo_from_hdr:72: boot image header loaded
load_bootinfo_from_hdr:77: vendor_boot image header loaded
load_bootinfo_from_hdr:69: init_boot image header loaded
boot_linux_fdt:985: decompress kernel image...
boot_linux_fdt:1112: booting linux @ 0x40000000, ramdisk @ 0x66f00000 (34536381) dtb @ 0x47c80000 (613766)
boot_linux_fdt:1115: lk finished --> jump to linux kernel 64Bit
```

主 LK 偏移 `0x1111c` 起设置 SMC ID `0xc2000115`，内核入口和 DTB 经过 shutdown/SMC 路径交接；`0x12220` 的跳板执行 SMC。**尚未完整追踪安全固件，因此不能确定入口 CurrentEL、缓存和其他寄存器状态。**不是简单看见 `br kernel` 就宣布裸机 ABI 已确认。

实际日志与 `/chosen` 的显示 ATAG 一致，选择 BOE `nt36532_dsi_vdo_144hz_boe_lcm_drv`；LK 分配 framebuffer `0xfc16f000`、长度 65601536。仍未确认切换实验内核时的像素格式、stride 及实际扫描状态，没有向该内存写测试图。

### 官方 boot v4 重打包实测

新增 `bin/ipados-boot-v4-check.py`：仅调用固定的 AOSP 官方 `unpack_bootimg.py` / `mkbootimg.py`，在主机生成离线产物，默认不换内核。它不是 loader，也不调用 ADB/Fastboot。

```bash
python3 bin/ipados-boot-v4-check.py \
  --source ../.local/postinstall/root-gapps/post-root-backup/boot_a.img \
  --out work/artifacts/另一个全新目录
```

使用真实、与设备一致的 LOS boot 备份跑通官方解包 → 重打包 → 官方再次解包，验证了：

- 输出仍为 v4、1584 字节头；内核内容与输入相同。
- 独立 init_boot 的布局不变，boot 内 ramdisk 仍为空。
- OS 16.0.0、补丁月份 2026-05、空 cmdline 和保留字段不变。
- 原始备份没有被改写；生成文件为 14307328 字节，小于 64 MiB 容量。
- 真正的自编译 XNU Mach-O 被工具拒绝，不能直接冒充 Linux Image 塞进 boot。
- 官方 NUL 参数列表中最后的空 cmdline 曾被错误 trim；已修为仅移除一个列表终止符，重新跑真实镜像通过。

**输出未签名，不复制原 AVB footer，不能作为已验证可启动或获准刷写的镜像。**格式回环成功不等于 LK/AVB 接受，也不证明入口寄存器、内存布局或 XNU 适配成功。未调用 `--kernel` 的默认检查只是原内核重打包，不是实验加载器产物。

#### AVB footer 处理（审阅后修正）

原备份 `boot_a` 末尾有 AVB footer：未签名（algorithm NONE），一个覆盖 14307328 字节的 `boot` hash 描述符和两条 prop，vbmeta 紧接在原镜像之后。旧版工具只输出 14307328 字节的裸镜像；如果只写这部分，分区末尾的旧 footer 仍会留下。新内核更大时，旧 vbmeta 区域会被覆盖，footer 却仍指向那里。

`vbmeta_a` 的 flags 为 3（verification 与 hashtree 均已关闭），`boot` 由其中的 hash 描述符直接列出而非链式分区，所以当前配置下这个残留不一定导致拒绝启动。但这只是对 vbmeta 内容的离线读取，LK 是否另读 boot footer 未验证。工具现改为不依赖这一点：

- 用固定版本官方 `avbtool add_hash_footer` 生成新 footer：同为 algorithm NONE，沿用原 salt、hash 算法和全部 prop，rollback index 0；原 footer 为签名或带 rollback index 时拒绝。
- 主产物 `boot-v4-UNSIGNED-OFFLINE.img` 为完整 64 MiB，整份写入才会同时替换旧 footer；`boot-v4-payload-no-footer.img` 仅作中间文件。
- 新增检查：完整分区大小、footer 不改动 payload、footer 覆盖范围等于 payload、按 salt 独立重算的摘要一致、未签名类型与 prop 不变。

实测（均为主机离线）：

- 原内核：全部检查通过，新摘要与原 footer 相同；64 MiB 产物与原备份仅差 1 字节，即 vbmeta 的 release 字符串 `avbtool 1.3.0` → `1.4.0`。证据：`artifacts/boot-v4-fresh-footer-check/`。
- 更大的内核（原内核解压后的 raw Image，35651584 字节 payload）：footer 随之移到 35651584 并覆盖完整 payload，全部检查通过。证据：`artifacts/boot-v4-fresh-footer-larger-kernel-check/`。
- 对已存在的输出目录重跑被拒绝。

仍未验证：MTK LK 对新 footer 的实际处理、以及实际写入方式（Fastboot `flash:` 是否整份写入）。上板前需要单独确认。

证据：

- `evidence/20261105T073419Z/lk-fastboot-static.json` / `.asm`
- 同目录 `lk-linux-handoff.asm`、`kernel-boot-capabilities.json`
- 同目录 `pl_lk.log`（原始、仅本地）、`lk-handoff-selected.log`（白名单硬件行）
- 同目录 `handoff-findings.json`、`stage2-manifest.json`
- `artifacts/boot-v4-original-kernel-check-fixed/result.json`（旧版工具，无新 footer）
- `artifacts/boot-v4-fresh-footer-check/result.json`、`artifacts/boot-v4-fresh-footer-larger-kernel-check/result.json`（当前工具）

以上相对路径均在 `work/` 下。

### 进入实机阶段前的决定

当前没有建立“不刷写直接启动”的路径：已识别的 Fastboot 注册中无 boot，运行内核禁用 kexec。不能默默替换为刷 `boot_a`、换 LK、启用 kexec 或借 B 槽。

（2026-11-05 更新：用户已委托接手本项目，约定需要重启时先确认。stage0 见下一节。）

下一步如接受临时修改当前槽的 boot，需要用户单独确认风险，再开发只记录必要诊断并回到原 Linux 的最小 stage0；完成离线检查和回退设计后，重启／刷写前再明确通知。恢复能力来自精确匹配的备份和已验证的既有 Fastboot 通道，但不能保证新加载器必然自动回到 LOS。不接受启动分区写入时，保留当前成果，等待可验证的 RAM 启动方案，不继续盲目试启动。


## 第三阶段：stage0 诊断中转加载器（2026-11-05）

目的：在不触碰 LK、分区表、B 槽、init_boot、vbmeta 和用户数据的前提下，取得本机 LK 交给内核时的真实入口状态，作为后续 XNU loader 的依据。stage0 只做记录和中转，不加载 XNU。

### 工作方式

- 源码：`stage0/start.S`、`stage0/stage0.c`、`stage0/link.ld`；无 libc、无重定位，只用通用寄存器、严格对齐和逐字节访问（MMU 关闭时内存为 Device 类型）。
- LK 把它当 arm64 Linux Image 加载（头部与 LOS Image 相同：LE、4K、可任意 2 MiB 对齐放置）。原 LOS Image 原样内嵌在 `+0x200000`；合并后占用 `0x24b0000`，小于到 DTB `0x47c80000` 的距离。
- 入口时记录 x0..x3、CurrentEL、当前 EL 的 SCTLR、HCR_EL2、CNTFRQ/CNTPCT、MIDR、MPIDR、DAIF、CTR、ID_AA64MMFR0/PFR0、自身基址和 Linux 入口，写成 `/chosen/tb375fc,stage0`（`S0D1` 头 + 17 个大端 u64）；对写过的 DTB 范围执行 `dc civac`，再按 Linux 启动协议（x0=FDT、x1..x3=0、不改 EL/MMU/缓存）跳转到原内核。
- 失败即放行：FDT 头部或布局异常、找不到 `/chosen`、属性已存在、空间不足时，一个字节都不改，直接启动 LOS。
- 扩容规则：只允许用 DTB 内已有的空闲空间，或原 blob 结束处所在 4 KiB 页的剩余部分。本机紧凑 DTB 结束于 `0x47d15d86`，页内余 634 字节，属性加名字共 179 字节；该页之外不写。设备树中 `0x40000000–0x48000000` 内无固定 reserved-memory，最近的是 `0x48080000` 起的 aee/pstore。
- 内核命令行内置 `kvm-arm.mode=protected`，预期 EL2 入口；stage0 不降级。

### 主机验证

```bash
source work/env.sh
python3 bin/ipados-stage0-build.py --out work/artifacts/<新目录>
bash bin/ipados-stage0-qemu-check.sh work/artifacts/<该目录>
```

- 构建：链接产物无重定位、无未定义符号、无 SIMD；stage0 2336 字节。内嵌 Image SHA256 与原 LOS 内核 `94654941…` 相同。候选 boot 经第二节工具生成（完整 64 MiB、新的未签名 footer）并通过全部检查。
- 主机 FDT 单测（ASan/UBSan）使用本机真实 `fdt.dtb`：反编译差异只多出 `/chosen` 中这一个属性；重复执行、页内空间不足、坏 magic 均拒绝且不改字节；带空闲空间的 DTB 原地写入不扩容；未写出原页之外。
- QEMU（virt、`-cpu max`、EL2 入口）加载同一 gzip payload：stage0 写入属性后交给真实 LOS 内核；内核 `All CPU(s) started at EL2`、pKVM 初始化成功，initramfs 读回完整属性（CurrentEL=EL2、x1..x3=0、MMU 关、Linux 入口 = 基址+2 MiB），正常关机。QEMU 自己的引导桩占用 RAM 起始，故 stage0 在 QEMU 中位于 `0x40200000`；本机 LK 日志为 `0x40000000`。
- 证据：`artifacts/stage0-build-2/result.json`、`logs/stage0-qemu-check-20261105T084813Z/result.json`。

覆盖缺口：QEMU DTB 自带空闲空间，走的是不扩容分支；本机所需的页内扩容分支只在主机单测中用真实 DTB 验证过。QEMU 不模拟缓存，`dc civac` 路径的必要性无法在 QEMU 中验证。LK 对新 Image 头、解压后体积（约 37 MB，原为 35.6 MB）和新 footer 的接受情况均未验证。

### 上板步骤（每次写入加重启都需要用户确认）

```bash
bash bin/ipados-stage0-device.sh precheck          # 只读
bash bin/ipados-stage0-device.sh write work/artifacts/stage0-build-2   # 写 boot_a + 回读
# 用户确认后才重启：adb -s "$SERIAL" reboot
bash bin/ipados-stage0-device.sh collect           # 只读，保存 stage0-diag.json
bash bin/ipados-stage0-device.sh restore           # 写回原 boot_a + 回读，不重启
```

- 回退依据：`post-root-backup/boot_a.img`（`eaa05f16…`），2026-11-05 16:49 与设备当前 `boot_a` 再次逐字节哈希一致；`init_boot_a`、`vbmeta_a` 同样一致。
- A/B 状态（misc `BCAB`）：A 优先级 7、successful=1；B 优先级 6、successful=1。按 AOSP 语义，successful=1 时不递减重试，因此单次失败不应切到 B；MTK LK 自身实现未验证。B 槽能否正常启动未知，失败后不要让设备在无人值守时反复重启。
- 失败时：长按按键组合进入 Fastboot，在主机执行文件头注释中的 `fastboot flash boot_a` 原备份并重启。Fastboot 的 `flash:` 已在此前刷 `lk_b` 时实测可用。

### 第一次实机尝试（2026-11-05 18:49–19:04 本地时间）：失败，已恢复

- 用户确认后，写入 `stage0-build-2` 候选（`3bf16d55…`），回读一致，随后 `adb reboot`。
- 结果：反复重启，主机 USB 上未出现 ADB、Fastboot 或 MTK 端口。用户按键进入 Fastboot 后，自动执行 `fastboot flash boot_a` 原备份（206 s）并重启。LOS 在 A 槽正常开机，`boot_a` 回到 `eaa05f16…`，`init_boot_a` 不变，root 正常。日志：`logs/stage0-device-write-*.log`、`logs/stage0-recovery-wait2-*.log`。
- A/B：Fastboot 读到 A `successful=yes / unbootable=no / retry-count=1`，B 同样。与实验前 misc 一致，**反复重启没有扣减 A 的次数，也没有切到 B**，与 AOSP successful=1 语义相符。
- 原因未确定：恢复后的 LK 日志只覆盖本次正常启动（`BOOT_REASON: 4`，`last_boot step 0x124`，正常基线为 `0x4244444`，编码含义未查证）；`/sys/fs/pstore` 为空。中间经历过按键复位，内存内容可能丢失，所以 pstore 为空不能证明内核没跑。证据：`evidence/stage0-failure-20261105T110435Z/`。
- 失误：重启后第一轮轮询脚本 source 了带 `set -e` 的 `common.sh`，`get-state` 失败即退出，前约 3 分钟的状态未记录。

### 失败后的修正与二分方案

候选原因分两类：
1. LK 不接受新的 Image 布局（Image 头、+2 MiB 入口、解压后约 37 MB、新 footer）。
2. stage0 写 DTB 时的缓存顺序问题。原代码在 MMU 关闭状态下先直写内存、后执行 `dc civac`；如果上一阶段留有覆盖 DTB 的脏缓存行，回写会覆盖 stage0 的修改并写坏 DTB。QEMU 不模拟缓存，暴露不出这个问题。

已修正第 2 点：读取头部前先对头部所在行做 clean+invalidate；校验通过后，对整个 blob 及其最后一页做 clean+invalidate；写完后 start.S 再清理一次。另外新增 `--variant nop`：不读系统寄存器、不写内存、不碰 DTB 和缓存，只跳转到 +2 MiB 处的 LOS Image，用来单独检验第 1 类原因。

- `artifacts/stage0-build-3-nop/`（候选 `7cd03ed3…`）与 `artifacts/stage0-build-3-record/`（候选 `a0da4ec7…`）均通过主机构建检查和 QEMU 端到端测试。nop 版的属性按预期不存在，内核在 EL2 启动。
- 建议顺序：先上 nop；能开机说明 LK 接受这种布局，再上修正后的 record；nop 也失败，就说明是 LK/布局问题，不再继续上 record。每次上板都需要用户确认，并请用户守在旁边以便按键进 Fastboot。

### 第二次实机尝试：nop 变体（2026-11-05 19:08–19:16 本地时间）：失败，已恢复

- 写入 `stage0-build-3-nop`（`7cd03ed3…`），回读一致，重启。这次全程记录到了 USB 枚举：MTK preloader（`0e8d:2000`）在 19:08:21、19:08:59、19:09:08、19:09:48、19:10:51 反复出现，大约每 40 秒一轮（中间有一次 9 秒）。用户按键进入 Fastboot（`0e8d:201c`）后自动刷回原 `boot_a` 并重启；A 槽 `successful=yes / retry-count=1` 不变。恢复后 `boot_a`、`init_boot_a` 与备份一致。日志：`logs/stage0-nop-boot-*.log`，证据：`evidence/stage0-nop-failure-20261105T111657Z/`。
- nop 变体不读寄存器、不写内存、不碰 DTB，所以 DTB 写入和缓存顺序这两条都可以排除；问题出在"内核从 +2 MiB 处运行"或者新的 Image 头上。
- 关键事实（只读核对）：LK 日志显示加载了 GenieZone（`gz will boot`）和 `mkp_service`，并做了 Domain Remap；开机耗时统计依次为 preloader、bl2_ext、tfa、sec_os、gz、lk；内核命令行带 `kvm-arm.mode=protected`，但设备上没有 `/dev/kvm`，说明 Linux 是 GenieZone 之下的 EL1 客户机，不是 QEMU 里的 EL2。`/proc/iomem` 显示原内核 `Kernel code` 起于 `0x40010000`；设备树里有 MKP 的 `mkp-kernel-code-protection-memory` 区域，指向 `0x40000000`；`mkp`、`gz_*` 内核模块都已加载。推断平台依赖内核物理地址就是 LK 的加载基址；这一点未直接证明。
- QEMU 测试的盲区：它不模拟 GenieZone、MKP，也不模拟缓存，所以 nop 和第一次的 record 都能在 QEMU 里通过。

### 修正：复制回基址（reloc / record，第四版构建）

- 布局：基址 + 0 为 arm64 Image 头，code0 跳转到 stage0；+0x200000 为原 LOS Image（35645952 字节）；stage0 位于 +0x23ff000，在复制范围之后。stage0 先对 [基址, 源末尾) 做 clean+invalidate，再把 Image 按 16 字节升序复制回基址（目标低于源，重叠安全），对目标范围再做一次 clean+invalidate，执行 `ic iallu`，然后在基址进入 Linux（x0=FDT，x1..x3=0，不改 EL/MMU）。之后 GenieZone、MKP、Linux 看到的内核物理位置与原厂一致。
- `reloc`：只做复制和跳转。`record`：在此基础上记录入口状态，并写入 `/chosen/tb375fc,stage0`（含上一节的缓存顺序修正）。
- 验证：`artifacts/stage0-build-4-reloc/`（候选 `f8d09fcf…`）与 `artifacts/stage0-build-4-record/`（候选 `00b885c4…`）均通过构建检查和 QEMU。QEMU 中 `Kernel code` 起于加载基址 + 64 KiB（`0x40210000`），证明内核确实在基址运行；record 版读回的 Linux 入口等于加载基址。
- 剩余差异：Image 头中的 image_size 为 `0x2400000`（原为 `0x22b0000`），gzip 内容和解压后体积（约 36 MB）也不同。如果 reloc 仍失败，就说明 LK、GenieZone 对这些差异敏感，要回到离线分析。
- 建议下一步仍是先上 reloc，成功后再上 record。

### 第三次实机尝试：reloc 变体（2026-11-05 19:24 本地时间）：成功

- 写入 `stage0-build-4-reloc`（`f8d09fcf…`），回读一致，重启。19:24:16 preloader 出现一次，19:24:45 枚举为 `17ef:201c Lenovo TB375FC`，19:24:57 `sys.boot_completed=1`，从重启到开机完成约 53 秒，没有循环。日志：`logs/stage0-reloc-boot-*.log`。
- 经 stage0 启动的证据：此时 `boot_a` 为候选哈希；本次 LK 日志 `kernel_sz=0x00da5343`，即新的 gzip payload（原厂为 `0x00da3c36`），解压耗时 835 ms；LK 依旧报告 `booting linux @ 0x40000000`。
- 复制回基址生效：`Kernel code 40010000-41bdffff`、`Kernel data 42000000-422affff`，与原厂相同。A 槽、内核 `6.1.173-android14-11-g2cb2e678e9eb`、root、`init_boot_a` 均正常；misc A/B 控制块与实验前逐字节一致。证据：`evidence/stage0-reloc-success-20261105T112506Z/`。
- 结论：这台机上 LK 接受新的 Image 头（image_size `0x2400000`）、约 36 MB 的解压体积和新的未签名 footer，并且 stage0 能在真实硬件上执行和交接。前两次失败归因于内核未在加载基址运行；这与 GenieZone/MKP 的推断一致，但具体是哪个组件依赖这一点，没有单独验证。
- 随后执行 `restore`：`boot_a` 写回 `eaa05f16…` 并回读一致，未重启；下次开机即为原厂 boot。
- 下一步：上 `stage0-build-4-record`（`00b885c4…`），读回实机入口状态。

### 第四次实机尝试：record 变体（2026-11-05 19:26 本地时间）：成功，取得实机入口状态

- 写入 `stage0-build-4-record`（`00b885c4…`），回读一致，重启。19:26:37 preloader，19:27:17 `sys.boot_completed=1`，没有循环。A 槽、内核、Magisk root（`context=u:r:magisk:s0`）、`init_boot_a` 均正常，`Kernel code` 仍为 `0x40010000`。运行中的 `/sys/firmware/fdt` 的 totalsize 为 `0x95e39`（613945），与主机单测对真实 DTB 的结果一致，说明页内扩容分支在实机上走通。
- 随后执行 `restore`：`boot_a` 写回 `eaa05f16…`，回读一致，未重启。
- 证据：`evidence/stage0-collect-20261105T112724Z/`（`stage0-property.bin` 为原始属性，`stage0-diag.json` 为数值，`stage0-diag-decoded.json` 为字段解码）。

LK → GenieZone 交给"内核"时的实测状态（stage0 即为第一条被执行的内核指令）：

| 项目 | 实测值 | 含义 |
| --- | --- | --- |
| x0 / x1..x3 | `0x47c80000` / 0 | FDT 地址与 LK 日志一致，符合 Linux 启动协议 |
| CurrentEL | EL1 | 证实 Linux 是 GenieZone 之下的客户机；无 EL2 可用 |
| SCTLR_EL1 | `0x30d00800` | MMU、D-cache、I-cache 均关，小端，未开对齐检查 |
| DAIF | `0x3c0` | D/A/I/F 全部屏蔽 |
| CNTFRQ_EL0 | 13 000 000 | 运行态确认 13 MHz，与 DT 一致 |
| CNTPCT_EL0 | 约 16.48 s | 计数器从上电起算到进入内核的时间 |
| MIDR_EL1 | `0x411fd461` | Arm Cortex-A510 r1p1；引导核是小核 |
| MPIDR_EL1 | `0x81000000` | MT=1，Aff0..3 全 0；核号在 Aff1 |
| CTR_EL0 | `0x49444c004` | D/I 行 64 B，L1I 为 PIPT，IDC=1，DIC=0（改代码后仍需 IC 失效） |
| ID_AA64MMFR0_EL1 | `0x22200101122` | PA 40 位，ASID 16 位，支持 4K/16K/64K 粒度 |
| ID_AA64PFR0_EL1 | `0x1201111123111112` | EL0 支持 AArch32；GIC 字段为 3（GICv4.1 系统寄存器接口）；SVE、RAS、MPAM、AMU 等存在。客户机看到的是 GenieZone 处理后的视图，不一定等于物理硬件 |

对后续 XNU loader 的约束（根据以上证据推出，尚未逐项实机验证）：

1. 入口在 EL1，没有 EL2。XNU 本身就在 EL1 运行，但 loader 不能依赖 HVC 或 EL2 初始化。上游 QEMU 烟测是在 EL2 入口下跑的，需要改为 EL1 入口再验证。
2. 入口时 MMU/缓存全关。任何把数据搬到别处再执行的步骤，都要按本次 stage0 的方式做 clean/invalidate 和 `ic iallu`。
3. 平台要求"内核"物理上位于 LK 加载基址：在 +2 MiB 处运行会导致约 40 秒一次的看门狗循环，复制回基址就能开机。XNU 是否同样受此约束（取决于 GenieZone stage-2 映射或 MKP 的行为）未知，最稳妥的做法是让 XNU 的物理基址也落在 `0x40000000`。
4. 16K 页粒度可用，满足 arm64 XNU 的常用配置；PA 40 位。
5. 计时器 13 MHz，引导核是 A510 小核，MPIDR 为 MT 布局。
6. 中断控制器为 GICv3/4.1 的系统寄存器接口，但它是 GenieZone 下的客户机视图，GICD/GICR 的访问是否被虚拟化或限制，尚未验证。

## 第四阶段：M1 设计——XNU 首次在 TB375FC 上执行（规划，尚未实现）

### 参考设计

`hakios-mt6768` 的 mtkloader（G85）与本项目已验证的 stage0 是同一架构：loader 放在 `boot_a` 中、位于 Android 内核之前，平时照常把 Android Image 复制回 LK 加载地址后启动；只有 Android 往 `/dev/pmsg0` 写入请求并重启时，才启动一次 XNU。XNU 运行限定秒数后，经返回桩回到 loader，日志写入 ramoops 的 console 区，PSCI 复位后回到 Android，再从 `/sys/fs/pstore` 读出日志。G85 同样运行在 MediaTek GenieZone 之下，XNU 位于普通 DRAM（`0xC0000000`），可正常运行；因此"必须位于加载基址"的约束针对的是 Linux，而不是 XNU（这一点是根据上游注释和代码推断，本机未验证）。上游 QEMU 烟测本来就是 EL1 入口（UEFI 下），与本机实测的入口异常级一致。

### M1 目标与拆分

- **M1a（无 XNU）**：只验证 loader 基础设施：pmsg 请求检测、往 console 区写 ramoops 格式的日志、PSCI SYSTEM_RESET（`smc`）回到 Android、平时照常启动 Android。成功标准：Android 下 `/sys/fs/pstore/console-ramoops-0` 中出现 loader 写入的文本，并且之后的普通开机不受影响。
- **M1b**：加载自编译 XNU 和上游 `userland/hello`（不含任何 Apple 用户态），`loader_return_after=N` 秒后返回，日志进入 pstore。成功标准：读回的日志里出现 `Darwin Kernel Version` 和 hello 的输出。

### 本机常量（只读取证，2026-11-05）

| 项目 | G85 参考 | TB375FC |
| --- | --- | --- |
| Android Image 运行地址 | `0x40080000` | `0x40000000`（实测必需） |
| ramoops | — | mem `0x48090000`/`0xe0000`，record 4096，console 256 KiB，ftrace 4096，pmsg 512 KiB，ecc 0 |
| console 区 | `0x4d09f000` | `0x480af000`（按 6.1 ramoops 的布局顺序计算：dump 31×4 KiB，然后 console、ftrace、pmsg） |
| pmsg 区 | `0x4d0e0000` | `0x480f0000` |
| GICD / GICR | `0x0c000000` / `0x0c040000` | `0x0c400000` / `0x0c440000`（GICR 区间到 `0x0c63ffff`） |
| UART0 | `0x11002000` | `0x11001000`（内核参数 `mtk_printk_ctrl.disable_uart=1`，无串口线，不依赖） |
| 看门狗 TOPRGU | `0x10007000` | `0x1c00a000` |
| framebuffer | `0x787b0000` | `0xfc16f000`，长度 `0x3e90000`；像素格式和 stride 未确认 |
| PSCI | smc | smc（DT `/psci method`） |
| 计时器 | — | 13 MHz（实测）；G85 记录过 GenieZone 下虚拟计数器有偏移，需要同样检查 |
| XNU 物理内存 | `0xC0000000`+`0xfe000000` | 计划 `0x100000000–0x23bc00000`（约 5 GB）：LK 最终保留区列表中该区间为空；最近的保留区下方是 `0xfc16f000–0xfffff000` framebuffer，上方是 `0x23bc00000` security_tee_ree |

ramoops 区位置是按内核源码布局顺序算出来的，M1a 上板时会以 Android 实际读出的 pstore 内容作为验证。

### 移植范围

保留 mtkloader 的通用部分：载荷解析（`XNUP`）、Mach-O 加载、XNU 设备树和 boot_args 构建、EL1 跳转、返回桩、日志保存、PSCI 复位、pmsg 请求。G85 专用的触摸固件、Mali、eMMC、connsys、PMIC、CPU 调频代码在 M1 中全部不编译。Android 链式启动沿用本项目已在实机验证的 reloc 布局（Image 位于 +2 MiB，复制回 `0x40000000`）。

### 每次上板的边界

与 stage0 相同：只改写 `boot_a`；写入并重启前必须征得用户确认；失败时按键进 Fastboot，刷回原备份；每次实验结束后写回原 `boot_a`。

### M1a 前置检查：ramoops 不能跨重启保留内容（2026-11-05 19:34）

- ramoops 后端已注册（`/sys/module/pstore/parameters/backend=ramoops`，deflate），参数与内核命令行一致；Android init 只挂载 `/sys/fs/pstore` 并修改权限，不删除内容。
- 实测：往 `/dev/pmsg0` 写入标记（`logs/pstore-test-marker.txt`），然后执行普通 `adb reboot`；开机后 `/sys/fs/pstore` 为空，没有 `pmsg-ramoops-0` 也没有 `console-ramoops-0`。此前从 reloc 版 Linux 普通重启后，同样为空。`boot_a` 全程为原厂。
- 结论：本机上 ramoops 不能作为 loader 与 Android 之间的跨重启通道。是 preloader/LK 重新初始化了该区域，还是复位时 DRAM 未保留，尚未区分。G85 参考设计依赖的 pmsg 请求和 console 日志回传在本机不能照搬，M1a 需要换通道，方案待定。

### M1a 通道改为分区传递：选址（只读，2026-11-05）

用户选定用分区在 loader 与 Android 之间传递请求和日志。分步推进，前面的步骤都是只读：

1. 只读选址（已完成，候选）。
2. loader 只读 UFS：读取选定区域，通过已在实机验证的 DTB `/chosen` 属性把结果带回 Android 核对；不写任何存储。
3. loader 写入：只允许写选定区域，地址硬性边界检查，写后回读校验；上板前需用户单独确认。

选址实测：`misc` 为 `/dev/block/sdc1`，即 UFS LUN 2，512 KiB，起点为 512 字节扇区 64（UFS 4 KiB 逻辑块 8）。全分区只有 4 KiB 块 0（bootloader 消息与 A/B 控制块）和块 8（偏移 32 KiB，Virtual A/B 元数据）非零。候选传递区为分区末尾 64 KiB：分区内偏移 448–512 KiB，即 LUN 2 的 LBA **120–135**（16 块）。原记录的 120–127 只有 32 KiB，是计算错误；2026-11-05 接手时按设备 sysfs 参数重新核对修正。

待确认：AOSP 和 MTK 对 misc 后半段的约定（"当前为零"不等于"未使用"）；LK 交接时 UFS 控制器的状态，以及 loader 能否复用它（下一步离线分析）。

### loader 只读 UFS：离线分析与设计（实现记录见下一节）

LK 日志（reloc 成功那次启动）：UFS 3.1，控制器 `0x112b0000`；LK 曾初始化并把链路切为 HS-G1 FASTAUTO；LUN 0/1 各 1024×4 KiB（启动 LU），LUN 2 为 31240192×4 KiB（主 LU，misc 在此）；`ufs init OK`。这些日志不能证明交接时控制器仍在运行，原分析对此推断过强；下文首次实机快照显示入口 HCE=0、没有活跃列表。

参考实现：上游 `drivers/storage/hakios.ufshc.c`（标准 UFSHCI，原用于高通 UEFI 之后）。可借用的做法：
- 不复位、不做链路启动、不发 UIC 命令、不改时钟和功耗，也不碰任务管理列表；只在 `UTRLDBR==0`（空闲）时把 `UTRLRSR` 置 0，把 `UTRLBA/UTRLBAU` 换成自己的列表，再置 1；用完后换回原地址。
- 白名单从构造上保证只读：只允许 READ(10)、TEST UNIT READY 等；数据方向只能是设备到主机；命令 UPIU 不带 W 标志；拒绝 RPMB、BOOT、设备、REPORT LUNS 等特殊 LU；CDB 中的读长度必须与 UPIU 期望长度一致；命令写入槽位后回读复核，通过才按门铃。
- 换列表后先在槽 0 跑一次 TEST UNIT READY，证明控制器读的是新列表。

本机方案（第 2 步）：
1. 入口仍为已验证的 reloc 链：复制 Android Image 回 `0x40000000` 之前，先做 UFS 只读访问。
2. 前置检查：`HCE=1`、`UTRLRSR=1`、`UTRLDBR=0`，任何一项不满足就放弃，直接启动 Android（与 stage0 一样失败即放行）。
3. 只读取 LUN 2 的 LBA 120–135（misc 末尾 64 KiB），以及 LBA 8（misc 起点，内容已知，用作对照）。
4. 结果写入 DTB `/chosen` 的新属性：状态码、各寄存器快照、读到数据的 SHA-256 或校验和，以及 LBA 8 的前 64 字节。开机后与 Android 下 `dd` 读到的内容比对。
5. 恢复 LK 的 `UTRLBA`；Linux 的 ufshcd 随后会完整复位控制器。

未知项：MTK UFSHCI 在 `UTRLRSR` 清零后的行为、本机厂商扩展寄存器和加密字段的要求、LK 交接时的中断与聚合状态。这些需要在第 2 步上板时由寄存器快照确认。QEMU 10 提供 PCI 形式的 `ufs` 设备，可以用来在主机上验证同一套 UFSHCI 代码路径（PCI 枚举仅用于测试）。

### M1a 第 2 步：只读 UFS 实现与主机验证（2026-11-05 19:52，台北时间）

**本次完成范围**：实现 loader 读取两处固定区域，经 DTB 带回 Android 的子步骤，并完成主机验证。完整 M1a 的请求检测、日志写回分区、PSCI 重启及 M1b XNU 启动均未实现。没有写入平板分区，没有重启。

#### 接手基线与地址修正

项目外层不是 Git 仓库。接手前的 `README.md`、`bin/`、`stage0/`、`docs/` 原样归档在 `work/evidence/codex-m1a-baseline-20261105/sources.tar.gz`，另有 `SHA256SUMS`；未修改第三方源码仓库。

重新只读查询设备：`misc -> /dev/block/sdc1`，`start=64`、`size=1024`（均为 512 B 扇区），逻辑块 4096 B；SCSI 设备路径末尾 `0:0:0:2`。因此 misc 是 LUN 2、LBA 8–135。末尾 64 KiB 是 LBA 120–135，不是原方案的 120–127。当前只是读取候选区域，**尚未证明该区域没有其他使用者，不能据此批准存储写入**。

#### 实现

- `stage0/ufs_ro.c`、`ufs_ro.h`：独立、轮询式 UFSHCI 访问。只支持 LUN 2 的 TEST UNIT READY、LBA 8 的一个 4 KiB 块、LBA 120 的十六个 4 KiB 块。发门铃前重新检查完整 UTRD、命令 UPIU、CDB、PRDT 地址和长度；任何写指令、写方向、加密位、其他 LUN、其他区间都会被拒绝。存储写入 API 不存在。
- 入口要求 EL1/EL2、MMU/I-cache/D-cache 关闭；检查 HCE、HCS、空闲门铃、运行中的旧列表、AHIT=0、无预存致命错误。条件不满足就只记录拒绝状态并链入 LOS，不尝试初始化链路、复位控制器、查询设备或修改时钟。
- 临时屏蔽 HCI 中断，暂停旧列表，换用 stage0 的 DMA 内存。先用 TUR 确认新列表确实被执行，再读两处。冷启动 TUR 的 Unit Attention 可被识别，但 READ 的 CHECK CONDITION 一律按失败处理。
- 每个寄存器等待最多 500 ms；完成后停止自己的列表，恢复旧列表、运行位和中断使能，仅清除本次产生的槽 0 完成位。若超时，尝试只清除自己的槽；如果仍不能停下 DMA/恢复原列表，停止链入 Linux，等待平台看门狗恢复，避免未完成 DMA 覆盖后续 Linux 内存。这条异常恢复分支尚未在硬件或 QEMU 故障注入中验证。
- `stage0/start.S`：只在 `ufs-ro*` 变体初始化其 BSS/栈，执行读取，然后沿用实机已经验证的内核复制回基址流程。
- `stage0/stage0.c`：把原有的 FDT 插入逻辑参数化，复用相同的页内增长边界；原 `tb375fc,stage0` 格式不变。UFS 变体写入 `/chosen/tb375fc,ufs-ro`，不同时写原寄存器属性。
- 新属性固定 248 B、BE 编码，含 magic `UFS1`、版本 1、状态、列表恢复结果、提交/完成计数、两个范围的有效长度和 CRC32、15 个 HCI 寄存器的前后快照，以及首块前 64 B。首块未成功时最后 64 B 是最后响应的诊断副本，不能当作磁盘数据。CRC32 用于读取一致性检查，不是密码学校验。
- `bin/ipados-ufs-result.py`：严格解码并可与完整 512 KiB misc 快照比较。`bin/ipados-ufs-collect.sh` 只读取属性和 misc，不刷写、不重启。misc 首块含可变化的 A/B 控制信息；若仅首块比对失败，需要比对启动前后快照，不能直接认定是 UFS 读错。
- `stage0/ufs_qemu.c` 仅为 QEMU virt 设置 PCI BAR 和初始链路状态，不编入实机 `ufs-ro` 变体。`ipados-stage0-device.sh write` 明确拒绝带 QEMU 标记的候选。

UFS 布局依据上游 Linux UFSHCI 定义：
[Linux UFSHCI header](https://android.googlesource.com/kernel/common/+/c747c018510514875d9d790dde177c52bba7b679/include/ufs/ufshci.h)。
QEMU 测试设备及初始化参考官方资料：
[UFS device](https://www.qemu.org/docs/master/system/devices/ufs.html)、
[QEMU 10.0 UFS qtest](https://github.com/qemu/qemu/blob/v10.0.0/tests/qtest/ufs-test.c)。

#### 实际验证结果

最终 UFS 集成记录：`work/logs/m1a-ufs-qemu-4/result.json`。QEMU 10.0.13、virt、`virtualization=off`、EL1，加载真实备份中的未修改 LOS 内核。三组均通过：

1. LUN 2 有有效测试磁盘：TUR 和两次 READ 均完成；首块 4096 B、尾部 65536 B 的 CRC32 和首块前 64 B 与主机生成的磁盘一致，解码器比较通过。
2. 只有 LUN 1、LUN 2 缺失：TUR 返回错误，在读取前停止，恢复旧列表，然后正常启动 LOS。
3. HCE 未启用：前置检查拒绝，零条存储命令，正常启动 LOS。

三组都通过用户态设备树读回，确认 Linux 在加载基址运行、EL1 启动、无 panic、正常关机；测试磁盘整个文件 SHA256 前后不变，15 个快照寄存器值恢复一致。磁盘为可写的主机测试文件，因此并非依靠 QEMU 的只读磁盘选项阻止写入。

主机检查：ASan/UBSan 下执行实际命令白名单和真实设备 DTB 插入检查；拒绝伪装写入、RPMB、越界、长度不一致、DMA 地址篡改和加密位；真实 DTB 只增加 UFS 属性，重复写入拒绝且内容不变，未越过原 FDT 最后一页。原 record 的 FDT 检查和完整 QEMU EL2/pKVM 回归也通过：`work/logs/stage0-qemu-check-20261105T115234Z/result.json`。相关 Python 语法与 shell 语法通过。

实机候选：`work/artifacts/m1a-ufs-ro-20261105/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img`，完整 64 MiB，含新未签名 AVB footer，构建/格式检查通过；SHA256：

```text
f25f9c53ccfee2b60b00619cf3efe144e5a595b0f6503acb48284ab173887af5
```

该候选尚未写入或上板验证。QEMU 不覆盖 MTK 控制器、GenieZone 的 MMIO/DMA 限制、缓存一致性、LK 残留状态、真实 UFS 超时/取消行为及看门狗。MMIO 访问若被平台拒绝可能直接异常，普通返回状态机制无法处理这类异常；仍可能需要按键进入 Fastboot 恢复。

实机只读预检记录：`work/evidence/stage0-precheck-20261105T115228Z/`。设备 A 槽、boot_completed=1、电量 96%；boot_a SHA256 为原回退值 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`。

#### 下一步上板前仍需用户确认

沿用用户在原会话的约定：确认后才能写入 boot_a 并重启。成功后读取 UFS 属性和 misc 快照，核对结果，再恢复原 boot_a 并回读校验；恢复写回本身不重启。失败时由用户按键进入 Fastboot，主机刷回原备份；恢复重启属于同一次明确批准的实验恢复流程。不切槽，不修改 misc、init_boot、vbmeta 或用户数据。

主机入口（从项目根目录运行，并先 `source work/env.sh`）：

```bash
python3 bin/ipados-ufs-qemu-check.py --out work/logs/ufs-check-<新目录>
python3 bin/ipados-stage0-build.py --variant ufs-ro --out work/artifacts/ufs-ro-<新目录>
# 以下只采集已经批准并完成启动的实验，不会自行刷入或重启
bash bin/ipados-ufs-collect.sh work/evidence/ufs-ro-<新目录>
```

### M1a 只读 UFS 首次实机实验（2026-11-05 20:17–20:18，台北时间）

用户明确批准本次候选写入和重启。完整证据目录：
`work/evidence/ufs-ro-device-20261105T121714Z/`；监控日志：
`work/logs/m1a-approved-device-run.log`。

执行与恢复：

- 写入前：A 槽，boot_a 与原回退备份一致，电量 96%；主机备份和候选完整 SHA256 均再次匹配。
- 20:17:16：候选写入 boot_a 后回读 SHA256 为 `f25f9c53ccfee2b60b00619cf3efe144e5a595b0f6503acb48284ab173887af5`，校验通过，然后执行本次批准的重启。
- 20:18:08：检测到 Android boot_completed=1、boot ID 已变化，约 52 秒。A 槽，root 正常；`Kernel code` 在 `0x40010000`，与原厂位置相同。采集时 boot_a 仍是候选哈希，且存在 248 B UFS 属性，证明本次运行了 UFS 变体。
- 20:18:10：原 boot_a 已恢复，回读 SHA256 为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`。恢复后没有再重启，当前系统继续正常运行，下次启动使用原 boot。init_boot_a、vbmeta_a 的哈希与实验前相同。
- misc 前后完整 524288 B 逐字节相同，SHA256 均为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`；A/B 控制块和末尾 64 KiB 同样未变。本次没有切槽或进入 Fastboot。

实际 UFS 结果为 **precheck-refused（状态 2）**，提交/完成计数均为 0；没有执行 TUR 或 READ：

| 入口寄存器 | 实测值 |
| --- | --- |
| CAP / VER | `0x55c7051f` / `0x400` |
| HCE / HCS | `0` / `0` |
| UTRLBA / UTRLBAU | `0` / `0` |
| UTRLRSR / UTRLDBR / UTMRLDBR | 全 0 |
| IE / IS / UTRLCNR / AHIT / UTRIACR | 全 0 |

前后 15 个寄存器快照相同。`restored=false` 在这里表示未接管过列表，不是恢复失败。CRC32 比较项为 false 是因为有效读回长度均为 0，不能解释成读取内容错误。

**本次结论范围**：已验证实机 MMIO 快照、前置检查拒绝及正常链式启动；未验证实际 UFS 读取、DMA、列表切换/恢复和异常取消。入口可见的控制器关闭、列表基址为空，原“直接接用 LK 已运行列表”的前提在本次启动不成立。LK 日志仍有 `ufs init OK`，但未找到明确的停用记录；是谁、何时关闭，或 GenieZone 是否改变可见状态，尚未确认。不能把本次正常开机表述为只读 UFS 已在实机读通。

后续需要先离线核查 LK 交接前的关闭流程、MTK 平台的初始化路径和 GenieZone 限制，再决定如何继续分区通道；新的候选上板和重启仍需用户确认。本次实验已结束，原 boot_a 已恢复，监控进程已退出。

### LK 停用路径与下一步 HCE 探针（2026-11-05 20:36，台北时间）

本轮做了离线分析、代码实现和主机验证；设备上仅只读查看 UFS 的 sysfs、模块和 runtime 状态，没有写入或重启。修改前源码归档：`work/evidence/pre-ufs-hce-20261105/`。

#### 根因证据：LK 在 Linux 交接前主动关闭 UFS

分析对象仍为精确配套 `lk_a.img`，SHA256 `c944247d201586107f447e3a2fbbca6f3ccbfee682019e335eff74a9aa8e33a8`。以下地址均是主 LK 段内部偏移，不是镜像文件偏移或可直接调用的运行地址：

```text
Linux handoff 0x11138 -> 0x1af90
  0x1afc0 -> 0x3870
    0x3878 -> 0x84404（停用函数）
      0x8441c -> 0x84a88（平台通知，部分路径使用安全调用）
      0x84428: HCI[0x18] = 0（关闭 AHIT）
      0x8442c -> 0x82c68（ufs_poweroff_notify 路径）
      0x84434 -> 0x828a8（平台操作）
      0x8443c -> 0x7fe04（ufs_hba_stop）
        0x7fe24: HCI[0x34] = 0（HCE）
        0x7fe28..0x7fe50: 轮询 HCE bit 0，等待关闭
```

`ufs_poweroff_notify` 路径调用 `0x7f714` 构造命令，其 CDB opcode 为 `0x1b`（START STOP UNIT）、power condition 为 3；这是设备状态变更命令，不是用户数据写入。`0x828a8` 分支会对第二 MMIO 基址的 `+0x90` 清 bit 0，或发 `0xc200040d`、参数 1=2、参数 2=0 的安全调用。第二基址的实际物理地址与这些平台操作的完整含义未在本轮确认，不把它们直接翻译成某个时钟或供电动作。

证据：`work/evidence/lk-ufs-offline-20261105/ufs-selected.asm`、`ufs-follow.asm`、`ufs-entry-and-probe.asm`，另有字符串和交叉引用 JSON。直接调用链和 HCE 清零与首次实机 HCE/HCS/列表全 0 的快照吻合，说明原“借用 LK 留下的活跃列表”设计缺了实际交接前提；不是靠删掉前置检查就能修复。GenieZone 对后续 UFS 操作是否有限制仍未验证。

对照参考代码为 ROM 作者的 MTK 设备模块树，固定 commit `1bcac4979590ed94bd13589483cf900fe3aef89b`，文件及 Git blob 校验值保存于 `linux-reference/sources.json`。这不是对当前模块二进制的源码一致性认证：

- [ufs-mediatek.c](https://github.com/LosSantosPro/android_kernel_device_modules_6.1/blob/1bcac4979590ed94bd13589483cf900fe3aef89b/drivers/ufs/ufs-mediatek.c)：启用 HCE 前有控制器复位、MTK XOUFS clock-bypass 配置；PHY、参考时钟及链路启动另有配套步骤。
- [ufs-mediatek.h](https://github.com/LosSantosPro/android_kernel_device_modules_6.1/blob/1bcac4979590ed94bd13589483cf900fe3aef89b/drivers/ufs/ufs-mediatek.h)：MT6897 IP 的软件比较常量 `0x10440000`、XOUFS `0x140`、REFCLK `0x144`（request/ack 为 bit 0/1）、IP_VER `0x2240`。原始 IP 寄存器实际是 `0x01440000`，驱动 `ufs_mtk_get_hw_ip_version()` 会改写编码；此区别在下面实机实验后修正。
- [ufs-mediatek-sip.h](https://github.com/LosSantosPro/android_kernel_device_modules_6.1/blob/1bcac4979590ed94bd13589483cf900fe3aef89b/drivers/ufs/ufs-mediatek-sip.h)：内核侧 UFS 控制接口为另一 SiP 编号，不能直接把 LK 调用号照搬到 EL1 loader。

#### 已实现独立的 `ufs-hce` 变体

目标是验证初始化第一步，不尝试在一个未确认的平台上直接做全套存储初始化：

1. 采集 19 个寄存器，包括原有 15 个 HCI 寄存器、MTK XOUFS/REFCLK/IP_VER 和标准 MEM_CFG。
2. 实机必须匹配首次实测 CAP `0x55c7051f`、VER `0x400`，原始 IP_VER 为 `0x01440000`、XOUFS bit 7 已打开、REFCLK request/ack 均为 1。任何一项不满足，都不修改控制器，直接回传快照并启动 LOS。20:39 上板的旧候选错误地使用了软件常量 `0x10440000`；下文实测后已修正源码，旧候选不重复刷入。
3. 还要求 HCE/HCS、列表、门铃、中断、AHIT、聚合、任务列表运行位和 MEM_CFG 全 0，不接管已有工作或 MCQ 配置。
4. 仅写 HCE=1，等待 enable 和 HCS.UCRDY；记录启用中的快照，再写 HCE=0，等待关闭，比较全部 19 项是否恢复。每个等待最多 500 ms。
5. 结果以 260 B BE 属性 `/chosen/tb375fc,ufs-hce` 回传。头部为 magic `UHCE`、版本 1、状态、HCE 写次数、恢复标志、CurrentEL、有效阶段数、寄存器数，后接启用前/启用中/恢复后三份快照。若没有切换，`restored=true` 只表示前后快照相同，不能当作启用成功。

`stage0/ufs_hce.c` 不调用 UFS 只读驱动，不配置传输列表，不分配 DMA 缓冲，不发门铃、UIC、SCSI 或安全调用，也不修改时钟、PHY、复位和电源寄存器。其唯一 MMIO 写操作是 HCE；链接对象仅依赖 FDT 写入函数和状态变量。恢复失败时不交接 Linux，等平台看门狗复位。

入口 `ipados-stage0-build.py --variant ufs-hce` 使用原 reloc 布局与 LOS 内核复制方式；`ufs-hce-qemu*` 是只在主机运行的 PCI 适配变体，设备写入脚本沿用现有 QEMU 镜像拒绝检查。

#### 已跑过的检查与候选

- `work/logs/ufs-hce-qemu-20261105-4/result.json`：QEMU 10.0.13、EL1、真实 LOS，冷控制器启用/UCRDY/关闭恢复成功；已有活跃控制器拒绝，0 次 HCE 写；MTK profile 不匹配拒绝，0 次 HCE 写。三组均正常启动 LOS、内核位于加载基址、无 panic、正常关机。
- `work/logs/ufs-ro-regression-after-hce-20261105/result.json`：原只读读取、缺失 LUN、未启用控制器三组回归均通过，测试磁盘未变。
- 真实设备 DTB：ASan/UBSan 下插入 260 B HCE 属性，重复写入拒绝且不改变内容，未越过原 FDT 最后一页；dtc 比较只新增这一项。记录为 `work/artifacts/ufs-hce-20261105-2/hce-host-fdt-check.json`。
- 实机候选的内嵌 LOS 未变、重定位布局、DTB 距离和完整 64 MiB boot v4/新未签名 footer 检查通过；Python 和相关 shell 语法通过。

候选（尚未上板）：

```text
work/artifacts/ufs-hce-20261105-2/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 df7879e987af34399014c33f7c2f8b745225160f42c07398e6d3b320dcf34a7c
```

QEMU 验证的是标准 HCE 转换、前置检查控制流和 Linux 交接。QEMU 不包含 MTK 扩展寄存器，所以其适配变体跳过实机型号/时钟值匹配；没有验证真实 MTK 时钟、PHY、GenieZone、MMIO 异常或恢复失败路径。读取扩展寄存器也可能遇到平台访问限制，出现异常仍可能需要 Fastboot 回退。

采集入口：`bash bin/ipados-ufs-hce-collect.sh <新证据目录>`，仅读取新属性并解码；不自行刷写或重启。下一次实验仍需用户明确确认：只写候选到 boot_a，重启采集，随后恢复原 boot_a 并回读；本轮未执行这些设备操作。完整分区读取与持久日志通道仍未完成。

### HCE 探针首次实机实验（2026-11-05 20:39–20:40，台北时间）

用户批准了 `ufs-hce-20261105-2` 候选写入和重启。本次完整证据：
`work/evidence/ufs-hce-device-20261105T123931Z/`；监控日志：
`work/logs/hce-approved-device-run.log`。

- 20:39:33 候选写入并回读校验为 `df7879e987af34399014c33f7c2f8b745225160f42c07398e6d3b320dcf34a7c`，然后执行批准的重启。
- 20:40:26 发现 boot ID 已变化、boot_completed=1，约 53 秒正常开机。仍在 A 槽，root 正常；内核代码在 `0x40010000`，新属性 260 B 可读。
- 20:40:28 原 boot_a 恢复并回读校验为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`。恢复后没有再次重启。init_boot_a、vbmeta_a 哈希未变。
- misc 完整 524288 B 逐字节未变，实验前后 SHA256 都为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，A/B 控制块相同。没有切槽或进入 Fastboot。

结果为 **platform-prerequisites-not-matched（状态 2）**、`hce_writes=0`、`phases=1`。启用前与返回前的 19 项快照完全相同：

| 项目 | 实测 |
| --- | --- |
| HCE / HCS | `0` / `0` |
| UTRLBA / UTRLBAU / 传输及任务门铃 / MEM_CFG | 全 0 |
| CAP / VER | `0x55c7051f` / `0x400` |
| MTK_XOUFS_CTRL | `0x102`，bit 7 为 0 |
| MTK_REFCLK_CTRL | `0x3`，request/ack 均为 1 |
| MTK_IP_VER 原始值 | `0x01440000` |

`enabled` 快照全 0 是未执行该阶段时的占位值，不能当成启用中寄存器读数。`restored=true` 仅表示未发生修改，前后快照一致。本次没有执行 HCE=1，也没有 UIC、DMA 或存储命令，仍未验证控制器能否启用。

**本次发现并修正了版本判断错误**：旧探针直接拿 `IP_VER_MT6897=0x10440000` 与原始寄存器比较，遗漏了参考驱动 `ufs_mtk_get_hw_ip_version()` 的编码转换。固定参考源码明确说明 MT6897 原始 `0x01440000` 会由软件转换为 `0x10440000`。现已把探针改为匹配实测原始值，并加注释；在真实目标工具链下重新编译、链接通过。修正对象和结果保存为 `ufs-hce-raw-ip-fix.o/.elf`、`raw-ip-fix-check.json`，未写入设备，原实验镜像保持原哈希，标记为不再使用。

即使修正 IP 比较，实测 XOUFS bit 7 仍为 0，因此保留当前前置检查会继续拒绝启用。**不能仅改版本常量后再刷同类候选期待启用成功。** 下一步需要实现并验证参考驱动对应的 XOUFS bit 7 临时置位及原值恢复，再测试 HCE；这是新的寄存器操作，当时尚未实现或获得上板确认，后续实现见下一节。当前实际已知参考时钟就绪，不需要据此盲目改时钟、PHY 或复位配置。后续启动链路和分区读取仍是独立待验证步骤。

### 显式临时 XOUFS bypass 变体实现（2026-11-05 20:52，台北时间）

本轮完成 `ufs-hce-bypass` 的实现、构建与主机验证；仅做了设备只读预检，没有刷写或重启。修改前快照在 `work/evidence/pre-ufs-hce-bypass-20261105/`。普通 `ufs-hce` 保留原来的“bypass 必须已打开”要求，新增行为只在显式选择 `ufs-hce-bypass` 时编入。

#### 实际变化与恢复顺序

依据固定参考驱动 `ufs_mtk_hce_enable_notify()` 中 HCE 前设置 XOUFS bit 7 的操作，实现以下最小步骤；没有加入完整的参考驱动初始化：

1. 匹配实测 CAP/VER、原始 IP `0x01440000` 和 REFCLK request/ack=3；要求除 bit 7 外的 XOUFS 位精确等于实测 `0x102`，并要求原有 HCI 空闲状态、MEM_CFG=0。检查不满足则零次 MMIO 写，记录后启动 LOS。
2. 临时写入前再次回读完整 XOUFS，确认没有变化。若 bit 7 原来为 0，只置该位：本机预计 `0x102 -> 0x182`，随后完整回读核对；若 bit 7 已经为 1，则不写 XOUFS。
3. 写 HCE=1，等待 enable 和 HCS.UCRDY，记录中间快照。没有 UIC、列表配置、DMA、门铃或存储命令。
4. 写 HCE=0，并确认关闭后，才把 XOUFS bit 7 恢复成原值；恢复时保留当前其他位，不擅自修复意外变化。最终比较所有 19 项前后快照，确认完全一致才交接 LOS。
5. 若 bypass 置位回读失败，不尝试开启 HCE，仍走 bit 7 恢复路径。若 HCE 无法确认关闭，不清除 bypass，以免撤掉仍在使用的配置；任何无法恢复的状态均停止交接，等待平台看门狗恢复。上述硬件失败分支尚未实机验证。

`stage0/ufs_hce.c` 中实际 MMIO 写仅限 HCE `0x112b0034` 和 XOUFS `0x112b0140`。没有改参考时钟、PHY、复位、电源或安全调用接口。目标对象反汇编已人工核对：HCE 地址保存在 x21，XOUFS 存取使用 `[x21,#0x10c]`；置位/恢复分别在对象偏移 `0x960` / `0xac0`，HCE 启用/关闭在 `0x9a0` / `0xa4c`。完整反汇编：`work/artifacts/ufs-hce-bypass-20261105-1/ufs-hce-bypass.asm`。对象外部依赖只有 FDT 写入函数与状态变量，没有存储驱动入口。

#### 回传与回归

属性仍为 `/chosen/tb375fc,ufs-hce`、260 B，寄存器快照布局不变。新变体版本为 2，头部第 4 个 u32 的低 16 位记录 HCE 写次数、高 16 位记录 XOUFS 写次数；正常本机路径预期均为 2。新增状态 8 表示 bypass 置位回读失败。解码器继续支持原版本 1，并且在实机原始 IP 匹配时核对中间 XOUFS 为原值 OR `0x80`、写次数正确、最终快照一致。

把实际型号/时钟条件抽成同一份 `ufs_hce_platform_matches()`，供目标代码和主机回归共用。回归读取上次实机的原始 260 B 属性（SHA256 `fbbca5edf7b6bc3d434fab0d2d941539ebf93552ec6f8a47ef570e57add0f20b`），验证新模式允许该入口进入后续检查、旧模式仍拒绝，同时拒绝软件转换后的 IP 值和额外 XOUFS 位变化。这是实际入口条件的回归，不模拟硬件寄存器的副作用。ASan/UBSan 下通过，构建脚本每次构建新变体都执行该检查。

已完成检查：

- 新 v2 变体：`work/logs/ufs-hce-bypass-qemu-20261105-2/result.json`，冷控制器启用/UCRDY/关闭、活跃控制器拒绝、profile 不匹配拒绝三组通过；EL1、真实 LOS、内核运行在加载基址、无 panic、正常关机。
- 原 v1 变体：`work/logs/ufs-hce-v1-regression-bypass-20261105/result.json`，同三组回归通过。新版解码器也重新解析了真实 v1 属性，仍正确显示状态 2、HCE/XOUFS 写次数均为 0。
- 实际目标构建：无未解析符号、无重定位、内嵌 LOS 未变、布局与 DTB 距离、真实 DTB 的现有检查、完整 64 MiB boot v4 和新 footer 检查通过；相关 Python 语法通过。

**验证边界**：QEMU 没有 MTK XOUFS 寄存器，新 QEMU 适配明确不执行 bypass 写入，不用伪寄存器替代。其 XOUFS 写次数为 0，结果明确标记 `bypass_verified=false` 和平台操作未覆盖。QEMU 的 passed 只表示标准 HCE 流程和结果协议通过，不能证明本机 `0x102 -> 0x182 -> 0x102`、读回失败恢复或看门狗分支可用；这些仍待实机确认。

#### 新候选与上板边界

```text
work/artifacts/ufs-hce-bypass-20261105-1/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 c9edd6c4394f3d65f853db746f9e7a5482fbe3fbba2222cb7d9eb5ce43cb88de
```

只读预检显示平板仍在 A 槽、boot_completed=1、电量 96%，boot_a 与原回退备份哈希 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf` 一致。该时点候选尚未写入，后续实测见下一节。

这次待确认实验比上一版多了 XOUFS bit 7 的可恢复写入，不能套用上一版“只读快照/HCE”描述。确认后仅写新候选到 boot_a 并重启，读取 v2 属性后恢复原 boot_a 并回读；恢复后不再次重启。若启动失败，仍由用户按键进入 Fastboot，再刷回原备份并按原恢复流程启动 A 槽。不修改 misc、init_boot、vbmeta 或用户数据；存储读取仍不是本次探针的目标。

### 临时 bypass + HCE 首次实机成功（2026-11-05 20:55–20:56，台北时间）

用户批准本次 `ufs-hce-bypass-20261105-1` 候选写入与重启。完整证据：
`work/evidence/ufs-hce-bypass-device-20261105T125536Z/`；监控日志：
`work/logs/hce-bypass-approved-device-run.log`。

- 20:55:39，boot_a 候选写入后回读 SHA256 为 `c9edd6c4394f3d65f853db746f9e7a5482fbe3fbba2222cb7d9eb5ce43cb88de`，校验通过后重启。
- 20:56:31，boot ID 已变化且 boot_completed=1，约 52 秒正常开机，A 槽、root 正常，内核代码位于原地址 `0x40010000`。采集时 boot_a 仍为候选，新 v2 属性完整可读。
- 20:56:33，原 boot_a 恢复，回读 SHA256 为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`；没有再次重启。init_boot_a、vbmeta_a 哈希与实验前相同。
- misc 全部 524288 B 逐字节未变，前后 SHA256 均为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`；A/B 控制块相同。没有切槽或进入 Fastboot，监控进程已退出。

实际结果为 **ok（状态 0）**，`wire_version=2`、`hce_writes=2`、`xoufs_writes=2`、`restored=true`、`bypass_verified=true`：

| 寄存器 | 启用前 | 启用中 | 恢复后 |
| --- | --- | --- | --- |
| MTK_XOUFS_CTRL | `0x102` | `0x182` | `0x102` |
| HCE | `0` | `1` | `0` |
| HCS | `0` | `0x8` | `0` |
| MTK_REFCLK_CTRL | `0x3` | `0x3` | `0x3` |
| MTK_IP_VER 原始值 | `0x01440000` | `0x01440000` | `0x01440000` |
| 列表地址、门铃、中断、AHIT、聚合、MEM_CFG | 全 0 | 全 0 | 全 0 |

全部 19 项启用前/恢复后快照相同。由此确认：**本次 EL1 实机执行可以临时设置 XOUFS bit 7、启用 HCE 并获得 UIC 接口就绪，再关闭并恢复被记录的寄存器状态，正常链入 LOS。** 这是此前 QEMU 无法覆盖的实际 MTK 操作证据；不扩大为所有启动条件下均可用或异常恢复已经验证。

边界：HCS=`0x8` 只有 UCRDY（bit 3）置位，设备存在 bit 0 和传输列表 ready bit 1 仍为 0。本次没有发任何 UIC、DMA、TUR、READ 或存储写入命令，**不能表述为 UFS 链路或分区读取已经打通**。下一步先核对 MTK 链路启动所需的前置设置，再实现和验证链路启动；后续实际分区只读访问仍单独验证。新的实机重启继续按用户约定事先确认。

### UFS 链路探针实现与主机验证（2026-11-05 21:20，台北时间）

本轮新增 `ufs-link`，尚未刷写或重启。修改前快照为 `work/evidence/pre-ufs-link-20261105/sources.tar.gz`，源码哈希、精确 LK 选段反汇编和参考来源清单同在该目录。外层项目不是 Git 仓库，没有改动第三方源码仓库。

#### 前置流程依据

固定的 MTK 参考驱动 `ufs_mtk_pre_link()` 在链路启动前依次处理：

- `VS_UNIPROPOWERDOWNCONTROL`（本地 DME 属性 `0xd0a8`）设为 0，退出 UniPro 低功耗。
- `PA_LOCAL_TX_LCC_ENABLE`（`0x155e`）设为 0。
- 读取 `VS_SAVEPOWERCONTROL`（`0xd0a6`），清除 bit 6，关闭 deep stall。

该序列来自已固定 commit 的 [MTK 驱动](https://github.com/LosSantosPro/android_kernel_device_modules_6.1/blob/1bcac4979590ed94bd13589483cf900fe3aef89b/drivers/ufs/ufs-mediatek.c#L2235)，属性编号另与 [UniPro 定义](https://github.com/LosSantosPro/android_kernel_6.1/blob/lineage-23.2/include/ufs/unipro.h) 核对。通用 [ufshcd_link_startup](https://github.com/LosSantosPro/android_kernel_6.1/blob/lineage-23.2/drivers/ufs/core/ufshcd.c#L4967) 对非 active 设备执行两次启动，并检查设备存在；本机 LK 的关闭路径曾发送 power condition 3，因此新探针采用两次、无复位重试的固定启动序列。参考文件 Git blob 校验值见 `reference-sources.json`；这些参考没有被宣称与当前全部模块二进制逐字节对应。

LK 反汇编补充保存于 `lk-link.asm`，覆盖精确哈希镜像中的 UFS 初始化入口和 UIC 命令轮询。选段还可见 HCI、第二 MMIO 区、PHY 的映射关系；本次没有照搬 LK 的分配、时钟、安全调用或完整初始化代码。

#### 新探针行为

仍使用实机通过的 reloc、原始 IP 判断、XOUFS bit 7 和 HCE 启用流程。在 UCRDY 后执行 `stage0/ufs_link.c`：

1. GET 并保存上述三个本地属性。只有值确实需要改变才 SET；低功耗与 LCC 原值仅接受 0/1。SET 后 GET 核对目标值。任何不支持的属性访问或失败均中止启动，不盲目继续。
2. 发两次 `DME_LINK_STARTUP`（`0x16`），每次要求 UIC 成功及 Device Present；最后要求 HCS 的 DP、UTRLRDY、UCRDY 均为 1（mask `0xb`）。不配置列表、不置 run-stop、不发门铃。
3. 保存链路就绪时的快照与 HCS；按通用驱动处理 LINERESET 的方式读取 UECPA。
4. 若链路已起来，发 `DME_HIBER_ENTER`（`0x17`），等待其异步 UHES 事件并核对 UPMCRS=LOCAL。此操作不依赖普通 UCCS 一定出现，同时可捕获提前返回的命令错误；与通用驱动的电源转换完成方式一致。
5. 按反序恢复被修改的本地属性。SAVEPOWERCONTROL 和 LCC 恢复后 GET 核对；POWERDOWNCONTROL 最后恢复，只核对 SET 完成，避免它进入低功耗后再要求 GET。元数据区分“收到恢复 SET 完成”和“GET 回读验证”，不把二者混称为全部读回。
6. 最后关闭 HCE，清除本次产生的 UIC completion、Hibern8-enter、UIC error 事件，再恢复 XOUFS bit 7，并比较 19 项宿主控制器前后快照。致命错误位不强行清除。若属性恢复或 Hibern8 收尾失败，仍尝试关闭/恢复控制器，但停止链入 LOS，等待看门狗；HCE 或宿主状态恢复失败沿用同一停止规则。

每次等待最多 500 ms，最多记录 20 条 UIC；正常最复杂序列不超过 17 条。UIC opcode 仅允许 GET/SET（仅上述三个本地属性）、LINK_STARTUP、HIBER_ENTER。没有 peer 属性写入、设备 reset、供电/PHY/安全调用，没有 DMA、UPIU、SCSI、TUR 或分区读写。链路启动会改变易失的本地/对端链路状态，因此本版上板范围比此前 HCE 探针更大，不能以“只读寄存器”描述。

#### 回传与诊断

新属性 `/chosen/tb375fc,ufs-link` 为 v3、524 B，沿用原来的 260 B 头部和 19 项三阶段快照，再追加：UIC 条数、启动后的 HCS、修改/恢复确认/GET 验证属性掩码、UECPA，及最多 20 条命令日志。每条日志含 opcode/属性号、结果码及 IS 低 24 位、读回/传入值；`0xff` 结果为软件记录的超时标记。GET 在前置 ready 检查失败时不会虚构一次发出的命令。

DTB 基线大小 613766 B，其最后一页有 634 B 余量。524 B 属性加结构和名称仍留在同一页；已用真实 DTB 在 ASan/UBSan 下验证只新增该属性，重复写入拒绝且内容不变，没有写到原最后一页之外。没有扩大 FDT 可写边界。

解码入口仍为 `ipados-ufs-hce-result.py`，兼容实际采集的 v1、v2；采集脚本新增 `ipados-ufs-link-collect.sh`。不会把已有 HCE=1/UCRDY=1 当成链路成功：v3 成功还要求两次启动完成、DP/UTRLRDY/UCRDY 就绪、Hibern8 完成、必要属性恢复确认及宿主快照恢复。

#### 实际跑过的检查

- `work/logs/ufs-link-qemu-20261105-2/result.json`：真实 QEMU UFS + 原 LOS、EL1，三组通过。正常路径两次 LINK_STARTUP 后 HCS=`0xf`，HIBER_ENTER 完成，HCE 关闭且宿主快照恢复，LOS 正常启动并关机；活跃控制器在发命令前拒绝；QEMU 对不支持的 DME_GET 真实返回错误，探针记录错误后恢复并启动 LOS。
- `work/logs/ufs-hce-bypass-regression-link-20261105/result.json`：原 v2 bypass/HCE 的三组回归通过。
- 新解码器重读真实 v1 拒绝、真实 v2 成功和 QEMU v3 成功，行为保持正确；记录在 `work/artifacts/ufs-link-20261105-2/decoder-compatibility.json`。
- 实机目标交叉编译、链接、无未解析符号/重定位检查通过；内嵌 LOS 未变，重定位和 DTB 距离、64 MiB boot v4/新 footer 检查通过；相关 Python/shell 语法通过。

覆盖缺口：[QEMU UFS 实现](https://github.com/qemu/qemu/blob/v10.0.0/hw/ufs/ufs.c#L362) 不支持这里的本地 MTK DME 属性，新适配不构造伪属性；正常 QEMU 路径跳过 MTK 属性准备/恢复与 XOUFS 写入，另用其实际不支持的 GET 验证错误路径。故本轮没有验证真实 MTK 属性可读写、链路训练、对端设备状态、属性恢复失败或真实 Hibern8 时序。实机若拒绝 GET，会在启动前返回错误；若无法恢复，可能需要 Fastboot 回退。

#### 待确认的候选

```text
work/artifacts/ufs-link-20261105-2/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 339bc390bc1aa24480bac2a9f8608dcb2b49610fde2c2569ddfc1d4cf21d065e
```

本轮只读预检：A 槽、boot_completed=1、电量 96%，原 boot_a SHA256 仍为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`。新候选尚未写入。

确认后才写入 boot_a 并重启，采集 v3 属性和设备状态，随后写回原 boot_a 并回读；恢复后不再次重启。失败按既有 Fastboot 流程恢复 A 槽。不改写 misc、init_boot、vbmeta 或用户数据。成功也只意味着链路及收尾通过，不代表 UFS 分区已经读通。

### UFS 链路首次实机：GET 成功，LINK_STARTUP 返回错误（2026-11-05 21:28–21:29，台北时间）

用户在上一轮明确询问是否写入、重启 `ufs-link-20261105-2` 后回复“继续”，本次按该范围执行了一次实验。候选 SHA256 为 `339bc390bc1aa24480bac2a9f8608dcb2b49610fde2c2569ddfc1d4cf21d065e`。证据目录：`work/evidence/ufs-link-device-20261105T132818Z/`，持续监控日志：`work/logs/link-approved-device-run.log`。构建结果中的 `candidate_deployment_approved=false` 是构建当时的离线元数据，未改写；本次授权单独记在证据 `approval.json`。

#### 实际结果

- 21:28:20，完整 64 MiB 候选写入 boot_a，回读 SHA256 与指定候选一致，随后重启。
- 21:29:13，boot ID 已变化、boot_completed=1，约 53 秒正常启动 LOS，A 槽及 root 正常。
- 21:29:15，原 boot_a 已恢复并回读为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`。没有再次重启，没有切槽或进入 Fastboot；监控已退出，临时操作脚本已移除。当前运行的是经探针链入的 LOS，下次启动使用已恢复的原镜像。

实机 v3 属性完整 524 B，结果为 `uic-command-error`（状态 9），`passed=false`。确实发出的四条 UIC 如下：

| 顺序 | 命令 | 本地属性 | 结果码 | 回读值 / IS |
| --- | --- | --- | --- | --- |
| 1 | DME_GET `0x1` | POWERDOWNCONTROL `0xd0a8` | 0 | 值 `0`，IS=`0x400` |
| 2 | DME_GET `0x1` | LOCAL_TX_LCC_ENABLE `0x155e` | 0 | 值 `0`，IS=`0x400` |
| 3 | DME_GET `0x1` | SAVEPOWERCONTROL `0xd0a6` | 0 | 值 `0x90`，IS=`0x400` |
| 4 | DME_LINK_STARTUP `0x16` | 无 | 1 | ARG3=`0`，IS=`0x404` |

三个原值已经满足本探针的目标：前两个为 0，第三个的 bit 6 为 0。因此没有发送任何 DME_SET，changed/restored/verified 掩码均为 0。首条 LINK_STARTUP 返回非零完成码后中止，没有第二次启动，也没有发 HIBER_ENTER。不能把掩码为 0 的“无需恢复”视为属性写入、恢复或 Hibern8 已验证。

启用中快照 HCE=`1`、HCS=`0x8`、IS=`0x4`，仅 UIC 接口就绪，Device Present/UTRLRDY 未出现。XOUFS `0x102→0x182→0x102`，HCE `0→1→0`，各写两次；清理完成后 19 项记录寄存器与进入前一致，`restored=true`、`bypass_verified=true`。这是“收到 UIC 命令错误后恢复所记录的宿主寄存器并正常启动 LOS”的实机证据，不能扩展为任意错误或所有硬件状态均已恢复。

#### 保全与检查

- misc 前后均为 524288 B，逐字节一致，SHA256 均为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`；A/B 控制块相同。
- init_boot_a 仍为 `aa325874b5c368388d0fd1a87fa39eecf48642c8d135c8a5de2d739e7d94463b`，vbmeta_a 仍为 `842da241ba26ddbf65c10c2d248df8e1ac8ab998c7f958ca58c3ec2c1f513cc9`。
- 内核代码仍在 `0x40010000`。原始属性、解码结果、写入/回滚日志、前中后状态、misc 比对、当前启动的 LK 日志及证据哈希清单均已保存。
- 本次探针没有 DMA、UPIU、SCSI 或分区读写命令；操作脚本只按授权写入并恢复 boot_a，没有改写 misc、init_boot、vbmeta 或用户数据。

#### 结论边界与下一步

本次证实：EL1 下可访问这三个本地 UniPro 属性；所用候选的第一次链路启动失败。**根因尚未定位，实际分区读取仍未验证。** 非零 UIC 结果和 IS 的 UIC error 位不足以单独确定是 PHY、时钟、电源、对端状态还是缺少平台初始化步骤，不能直接据此增加复位或安全调用。

现有 v3 的 `hcs_after_startup`、`uecpa_after_link` 只在成功/部分等待分支采样；本次在命令返回错误处提前退出，这两个字段的 0 是未采样初值，不能解释为“错误寄存器为零”。失败时五组 UIC 错误寄存器及完整 UIC 参数未保留，这是进一步定位的证据缺口。后续优先补充失败现场采样，并与已固定的 LK/MTK 初始化流程离线核对；真实属性 SET/恢复、链路成功及 Hibern8 均待验证。没有开始第二次实验，新的上板写入和重启仍需先确认。
### 链路失败现场采样 v4：实现与主机验证（2026-11-05 21:37，台北时间）

上一轮失败证据缺少五层 UIC 错误寄存器，不能定位 LINK_STARTUP 结果 1 的根因。本轮只补采样、协议和对应验证，没有再次刷写或重启。修改前全量项目源文件快照为 `work/evidence/pre-ufs-link-diag-20261105/sources.tar.gz`，SHA256 为 `7027e7be8eb4e13d2c11c59b8d9b2897e1b459271530efb7cbb2371bd6dfa44b`。外层项目仍不是 Git 仓库。

#### 采样行为与边界

`stage0/ufs_link.c` 在首次检测到链路/UIC 层失败时保存一次现场，后续清理不覆盖它：

- UIC 命令错误或超时：在清除 UCCS、执行清理命令及关闭 HCE 之前读取。正常返回的属性 GET 若随后发现值不符合策略/回读目标，则在发现该软件检查失败时采样，此时该 GET 的 UCCS 已经确认。
- 保存 HCE、HCS、IS、UICCMD、ARG1/2/3，以及 UECPA、UECDL、UECN、UECT、UECDME，均为原始 32 位值。另记请求 opcode、软件失败原因/状态，以及该命令是否已经发出，避免把前置拒绝时的旧参数误当作新命令结果。
- 五层错误寄存器是依次读取，不能视为同一时钟点的原子快照；错误锁存可能因读取而清除。原始值先保存，解码仅分离 error 标志和对应层 code，不直接推定 PHY/供电/对端等根因。若后续恢复也失败，顶层最终状态与首次失败状态可能不同，二者均保留。
- 原链路准备、最多两次成功启动序列、500 ms 超时及清理规则保持原有决策。没有增加重试、复位、DME 属性写入范围、PHY/时钟/供电或安全调用，没有接入 DMA、UPIU 或 SCSI。

寄存器偏移、分层掩码以及结果码均按固定 Git blob `f5d661049676a102f34b7fd18302205002ed26ad` 的 [ufshci.h](https://github.com/LosSantosPro/android_kernel_6.1/blob/lineage-23.2/include/ufs/ufshci.h#L24) 核对。其中 `0x01` 对 LINK_STARTUP 表示通用 FAILURE，不能套用同值的 GET INVALID_ATTR 名称。通用驱动在成功启动后读 UECPA 以处理 LINERESET 的流程也说明读该寄存器可能消耗锁存；见固定 blob `0c8aa9043868a0b0752b83b2c4fafebbd5ccd17d` 的 [链路启动实现](https://github.com/LosSantosPro/android_kernel_6.1/blob/lineage-23.2/drivers/ufs/core/ufshcd.c#L5039)。来源 URL、blob 和所用段落已保存在快照目录的三个 `*-excerpts.txt`。

#### v4 协议与 FDT 边界

属性仍为 `/chosen/tb375fc,ufs-link`，wire version 为 4，总长 580 B。前 524 B 保持 v3 布局，末尾追加 14 个大端 u32：

1. flags：0=未采样，1=有效且该请求未发出，3=有效且该请求已发出。
2. context：高 16 位请求 opcode、中间 8 位软件原因、低 8 位当时的软件状态。
3. 依次为 HCE、HCS、IS、UICCMD、ARG1、ARG2、ARG3、UECPA、UECDL、UECN、UECT、UECDME。

解码器保持 v1/v2/v3 兼容；旧 v3 显示 `failure_snapshot_supported=false`，不会为历史失败虚构现场。v4 无采样时 `failure_snapshot=null`，有效快照中显式区分请求和实际发出状态。旧 `hcs_after_startup`/`uecpa_after_link` 字段仍仅在原有分支采样，早退时的初值 0 仍不能作为错误现场使用。

真实 FDT 从 613766 B 增长到 614375 B，仍在原末页终点 614400 B 以内，余 25 B。ASan/UBSan 检查了真实 580 B 属性插入、重复插入拒绝、页外字节不变；另把同一真实 FDT 放到末尾恰好对齐页边界的位置，确认空间不足时拒绝且整个分配内容逐字节不变。dtc 比对只增加该属性。没有放宽 FDT 可写边界。

#### 实际验证

- `work/logs/ufs-link-diag-qemu-20261105-1/result.json`：真实 QEMU UFS + 原 LOS，三组均通过。正常路径两次启动及 Hibern8 完成，未采失败现场；活跃控制器在命令前拒绝；真实不支持的 GET 返回 1，首次错误现场包含 HCE=1、HCS=8、IS=0x400、ARG1=0xd0a80000、ARG2=1，证明在确认中断和关闭 HCE 前采样，随后宿主状态恢复、LOS 正常关机。
- QEMU 的五层错误寄存器均实际读为 0，UICCMD 实际读为 0；请求 opcode 则单独记为 1。没有伪造非零错误值，没有模拟 MTK 属性或 XOUFS。此验证不能覆盖实际 MTK 的 LINK_STARTUP 错误时序、非零错误锁存或读取对锁存的影响。
- 解码器重读真实 v1 拒绝、真实 v2 成功、真实 v3 本轮链路错误和历史 QEMU v3 成功，预期行为均通过。见候选目录 `decoder-compatibility.json`，其中保存输入属性 SHA256。
- 实机目标交叉编译、链接、未解析符号/重定位及 SIMD 检查通过；内嵌原 LOS 哈希未变，重定位布局、64 MiB boot v4 和新 footer 检查通过。相关 Python 语法及采集脚本 bash 语法通过。

本轮只读预检仍为 A 槽、boot_completed=1、电量 96%，原 boot_a、init_boot_a、vbmeta_a 均与基线哈希一致。没有启动设备操作监控，也没有留下临时分析脚本。

#### 新候选，待确认上板

```text
work/artifacts/ufs-link-diag-20261105-1/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 07a80bb350a7424433d06e30eaa50ce59c1ee3d9abf29facede434b5768cfb04
stage0 9688 B；载荷占用边界 0x2406000
```

候选尚未写入。确认后按同一流程：核对原镜像和候选哈希，完整写入 boot_a、回读后重启一次，采集 v4 属性和 misc/分区状态，立即恢复原 boot_a 并回读，不再次重启；必要时走既有 Fastboot 回退。新增错误采样未修复链路失败根因，仍不代表分区读取已打通。实际 MTK 采样效果与根因继续待确认。
### v4 失败采样实机完成：UECPA 通用/LINERESET 锁存（2026-11-05 21:41–21:42，台北时间）

用户在明确询问 `ufs-link-diag-20261105-1` 是否可写入并重启后回复“可以 继续”，按该候选执行一次实验，候选 SHA256 为 `07a80bb350a7424433d06e30eaa50ce59c1ee3d9abf29facede434b5768cfb04`。证据：`work/evidence/ufs-link-diag-device-20261105T134114Z/`，监控日志：`work/logs/link-diag-approved-device-run.log`。授权记入单独的 `approval.json`，未更改候选构建时的离线元数据。

- 21:41:16，完整候选写入 boot_a、回读哈希通过后重启。
- 21:42:09，新 boot ID、boot_completed=1，约 53 秒正常进入 LOS。
- 21:42:11，原 boot_a 已恢复并回读为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`，没有再次重启、切槽或进入 Fastboot。当前仍运行经探针链入的 LOS，下次启动使用已恢复镜像。监控已退出，临时操作脚本已删除。

#### 实际采样

v4 属性完整 580 B，状态仍为 `uic-command-error`（9）、`passed=false`。三个 GET 依次得到 `0xd0a8=0`、`0x155e=0`、`0xd0a6=0x90`，均满足探针目标，未发 SET。第一条 LINK_STARTUP 返回 1 后中止，没有第二次启动或 Hibern8。

首次失败采样有效，`command_issued=true`、请求 opcode=`0x16`、原因为 `command-error`：

| 现场寄存器 | 原始值 |
| --- | --- |
| HCE / HCS | `0x1` / `0x8` |
| IS / UICCMD | `0x404` / `0x16` |
| ARG1 / ARG2 / ARG3 | `0` / `1` / `0` |
| UECPA | `0x80000010` |
| UECDL / UECN / UECT / UECDME | 全 0 |

HCE 尚未关闭，IS 同时保留 UCCS 和 UIC error 位，表明新采样确实发生在原先缺失的命令失败现场。HCS 的 Device Present、UTRLRDY 仍未出现。按前述固定 `ufshci.h`，UECPA 的 error 标志置位、code=`0x10`；对应 MTK 驱动把该位描述为通用 PHY Adapter / LINERESET 指示，见已固定 commit 的 [错误说明](https://github.com/LosSantosPro/android_kernel_device_modules_6.1/blob/1bcac4979590ed94bd13589483cf900fe3aef89b/drivers/ufs/ufs-mediatek.c#L131) 和 [事件处理](https://github.com/LosSantosPro/android_kernel_device_modules_6.1/blob/1bcac4979590ed94bd13589483cf900fe3aef89b/drivers/ufs/ufs-mediatek.c#L3055)。它不是某条 lane 的错误位，不能仅由此认定 PHY 硬件损坏或某项供电缺失。

与上一轮 v3 实机相比，四条 UIC trace、顶层状态和三阶段宿主快照完全相同，见 `previous-run-comparison.json`。本次新证据证实的是“真实失败分支可采到 UIC 参数及五层错误寄存器”；未验证链路成功、属性 SET/恢复或 Hibern8。

#### 回退与证据边界

- 19 项记录的宿主寄存器恢复为进入前值；XOUFS `0x102→0x182→0x102`、HCE `0→1→0`，各两次写入，`restored=true`、`bypass_verified=true`。
- misc 全部 524288 B 前后逐字节相同，SHA256 均为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，A/B 控制块相同。
- init_boot_a、vbmeta_a 分别仍为 `aa325874b5c368388d0fd1a87fa39eecf48642c8d135c8a5de2d739e7d94463b`、`842da241ba26ddbf65c10c2d248df8e1ac8ab998c7f958ca58c3ec2c1f513cc9`。A 槽、root 正常，内核代码仍在 `0x40010000`。
- 原始属性、解码结果、设备前中后状态、misc 比对、写入/恢复日志、LK 日志和证据 SHA256 清单已保存，清单校验通过。本轮没有改动探针源码；没有额外构建或重复 QEMU 检查。
- 操作脚本按授权只写入并恢复 boot_a；探针没有 DMA、UPIU、SCSI 或分区读写命令，没有改写 misc、init_boot、vbmeta 或用户数据。

**链路启动失败的根因仍未定位。** UECPA 的通用/LINERESET 指示在正常链路初始化中也可能出现；本版未采五层错误寄存器的启动前基线，不能证明该锁存由这条 LINK_STARTUP 新产生。其余四层的 0 只表示依次采样时的读值，不能推出此前没有错误。下一步先沿精确 LK 的停用与平台恢复调用链离线核对时钟、PHY 和设备状态的前置条件，区分已执行步骤、可观察条件与仍缺的证据；不据此盲加复位、SMC 或连续重试。本轮没有开始新的上板实验，分区通道仍未打通，后续重启仍需先确认。
### 找到遗漏的设备复位前置步骤并实现（2026-11-05）

本轮沿精确固件追踪到了此前未处理的具体操作，完成了新 `ufs-link-reset` 候选及主机验证。没有继续重复只采样的实验，也没有刷写或重启设备。修改前源文件归档：`work/evidence/pre-ufs-link-reset-20261105/sources.tar.gz`，SHA256 `82f17223686adcbc38608cf743d0422ee1f1459f3b5dcc7ab3d59cf74e65465e`。外层项目无 Git 仓库；第三方源码未改动。

#### 精确 LK 与当前可信固件的证据

已知 LK SHA256 为 `c944247d201586107f447e3a2fbbca6f3ccbfee682019e335eff74a9aa8e33a8`，本轮重新读取设备分区哈希匹配。以下偏移均相对于去除 512 B 镜像头后的主载荷：

- 交接调用 `0x84434 -> 0x828a8` 发生在 `0x8443c -> 0x7fe04` 关闭 HCE 之前。
- `0x18de4` 是固定 `mov w0,#2; ret`，使这份板级 LK 在复位处理时选择安全服务分支，并非可以任意选用的直接 MMIO 分支。
- `0x828ec..0x82920` 请求 `SMC 0xc200040d`，x1=2、x2=0，随后等待。这是关闭路径中的设备复位拉低请求。
- LK 初始化 `0x82698` 中先拉低，随后 `0x827c8..0x827fc` 用同一服务、x1=2、x2=1 请求释放复位；`0x82800` 等待 10000 us，`0x82814` 才启用 HCE。
- `0x1af7c` 明确为 `smc #0`。相邻 `0x1af68` 是另一个 HVC 包装，本次不使用。

此前探针只打开 XOUFS/HCE，然后直接发本地 GET 与 LINK_STARTUP，**缺少恢复设备复位的请求**。这解释了一个具体的前置条件缺口；是否为本机本次失败的决定性原因，仍需新候选实测，不能由静态代码直接宣称链路已经修复。

为核实安全服务参数与返回值，本轮仅只读获取设备 `tee_a` 全部 5242880 B，主机镜像 SHA256 为 `8b3a340bba0827d3a4a4b9e6e6648d4c62e37dbf9207bdec173091fac4dc2c60`，再次计算设备分区哈希一致。镜像保存在本地项目的 `work/evidence/lk-reset-path-20261105/tee_a.img`，没有上传、改写或刷入该分区。

从该镜像的主 `atf` 载荷（958072 B，运行地址基址 `0x48800000`）静态确认：

| 服务 | ATF 注册表偏移 | 处理函数 | 子命令 2 |
| --- | --- | --- | --- |
| `MTK_SIP_BL_UFS_CONTROL`，`0xc200040d` | `0x676c0` | `0x46658` | `0x46678 -> 0x46778` |
| `MTK_SIP_KERNEL_UFS_CONTROL`，`0xc2000276` | `0x676a0` | `0x467fc` | 跳转表第 2 项到 `0x468ec`，再调用 `0x46778` |

同一复位 helper 将传入的高/低值转换为 `0x112b8090` 的 bit 0 更新，保留其他位，并读取 HCI IP 版本。两个处理函数的相应路径都返回 x0=0。新候选使用**内核运行期入口 `0xc2000276`**，借用已核实的 LK 生命周期和延时；没有直接调用已退出的 LK 代码，没有从 EL1 直接访问受保护的复位 MMIO。

重要限制：ATF helper 内部有资源状态和安全条件判断，某些条件不满足时也可能返回 0，因此 **SMC 返回 0 仅作为请求确认，不是物理复位引脚回读证明**。当前 EL1/GeniZone 环境是否接受该请求、复位是否实际释放，以及释放后链路能否启动，仍待实机验证。

精确选段在 `work/evidence/lk-reset-path-20261105/platform.asm`、`atf-reset-handler.asm`。新增 `bin/ipados-ufs-reset-evidence.py` 是构建守卫：固定 LK/TEE 完整哈希，核对关键指令、注册表、内核子命令跳转及返回路径，不访问设备，不模拟执行。最终构建的 `reset-firmware-evidence.json` 记录实际核对结果。

#### 实现行为

新增 `stage0/ufs_reset.c`，仅新 `ufs-link-reset` 变体编入 `UFS_DEVICE_RESET`：

1. 仍要求 EL1、MMU/缓存关闭、计时器可用、精确 MT6897 配置和冷空闲控制器；仍先处理已验证的 XOUFS bit 7。
2. 发 `SMC #0`，x0=`0xc2000276`、x1=2、x2=1、x3..x7=0，保存完整 64 位 x0 返回值。非零则拒绝继续链路初始化；返回 0 后等待至少 10 ms，再启用 HCE、准备本地 UniPro 属性并尝试原链路流程。
3. 正常链路仍先 Hibern8、恢复所改本地属性；随后无论此前成功或失败，只要尝试过释放，就用同一服务 x2=0 请求重新拉低复位，再关闭 HCE、清理自身 UIC 事件、恢复 XOUFS。拉低后等待至少 13 ms，覆盖 LK 的普通 10 us 与厂商特定 13000 us 分支。
4. 保存两次尝试/返回标志及返回值。新增状态 15=释放失败、16=重新拉低失败。收尾请求失败时停止链入 LOS，沿用看门狗/既有 Fastboot 回退；不自动尝试其他安全服务或连续重试。SMC 若不返回或被拒绝为异常，仍可能需要 Fastboot 恢复，这部分不能用主机验证代替。

不会增加 host/PHY reset、时钟或供电调用，不增加 DME 属性白名单，不发送 DMA、UPIU、SCSI、TUR 或分区读写命令。这里新增的确是设备复位控制，不能再称为只有只读采样的实验。

`bin/ipados-stage0-device.sh` 增加只读 `reset-precheck`，已实际运行通过。写 `ufs-link-reset` 时也会自动核对当前 LK/TEE 哈希，任一变化立即拒绝，尚未推送或写入候选。原 boot_a 和回退镜像检查仍保留。

#### v5 协议与验证

属性名称不变，v5 总长 564 B：基础 260 B、原链路元数据 24 B、17 条 UIC trace（204 B）、首次失败现场 56 B、复位元数据 20 B。正常最复杂流程最多 17 条 UIC；v3/v4 仍保持原来的 20 槽布局，解码器按版本选择。

复位元数据为大端 flags u32、释放返回值 u64、重新拉低返回值 u64。flags 的 bit 0/1 为释放尝试/返回，bit 2/3 为重新拉低尝试/返回；无操作时为 0。实机 v5 成功除原链路条件外还要求 flags=15、两个返回值为 0；始终标记 `physical_pin_readback=false`。QEMU 不发安全调用、不伪造返回值，flags=0，明确标注 MTK SMC 未覆盖。

实际通过的检查：

- 最终实机目标 `work/artifacts/ufs-link-reset-20261105-2/` 编译、链接、无未解析符号/重定位、SIMD 检查、原 LOS 内容、载荷布局、完整 64 MiB boot v4 和新 footer 检查通过。反汇编确认两处 `SMC #0` 前的寄存器参数，QEMU 变体不包含 SMC 指令。
- 精确 LK/ATF 哈希、指令、两组服务注册和内核子命令跳转检查通过，证据随构建保存。
- `work/logs/ufs-link-reset-qemu-20261105-2/result.json`：真实 QEMU UFS + 原 LOS 的正常链路/Hibern8、活跃控制器拒绝、实际不支持的 GET 三组通过，v5 编解码与错误采样/回退正常；没有模拟 MTK SMC。
- `work/logs/ufs-link-v4-regression-reset-20261105/result.json`：原 v4 三组回归通过；解码真实 v1/v2/v3/v4 属性也保持预期，v4 的 UECPA=0x80000010 现场保持正确。
- 真实 FDT 插入 564 B 后为 614359 B，仍小于原页终点 614400 B，余 41 B；ASan/UBSan、重复拒绝、空间不足原样拒绝、页外哨兵和 dtc 仅新增属性检查通过。相关 Python/shell 语法通过。
- 设备只读预检仍为 A 槽、boot_completed=1、电量 96%，boot_a/init_boot_a/vbmeta_a 基线哈希一致，LK/TEE 实时哈希匹配。没有启动刷机监控，临时反汇编脚本已清除。

上述验证没有实际执行 MTK SMC，不覆盖真实复位释放、重新拉低的物理结果、GeniZone 转发或异常恢复。此前的 LINERESET 仍不能单独定根因；新候选用于验证已找到的明确遗漏步骤，若失败则保留首次 UIC 错误与安全调用返回值。

#### 最终候选与待确认操作

```text
work/artifacts/ufs-link-reset-20261105-2/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 aaa112e5bd62097a81c75f52c24e79483bb104e34d863033b974b4590b431d59
stage0 10248 B；载荷占用边界 0x2406000
```

最终候选为 `-2`；`-1` 是本轮早期离线原型，不用于上板。候选尚未写入。

确认后仅进行该候选的一次 boot_a 写入与重启，采集 v5 属性、设备状态与 misc，立即恢复原 boot_a 并回读，不再次重启；若启动失败按既有 Fastboot 恢复原 A 槽镜像。不改写 LK、TEE、misc、init_boot、vbmeta 或用户数据。下一步是否可以接入 UFS 请求，取决于本次实机链路与收尾结果。
### 复位候选实机：第一次建链成功，第二次重复启动报错（2026-11-05 22:06–22:07，台北时间）

用户确认 `ufs-link-reset-20261105-2` 后执行了一次写入与重启，镜像 SHA256 为 `aaa112e5bd62097a81c75f52c24e79483bb104e34d863033b974b4590b431d59`。证据目录 `work/evidence/ufs-link-reset-device-20261105T140630Z/`，持续监控日志 `work/logs/link-reset-approved-device-run.log`。写入前原 boot_a、回退镜像以及当前 LK/TEE 哈希均匹配；授权另记于 `approval.json`。

- 22:06:33，完整候选写入、回读匹配后重启。
- 22:07:26，新 boot ID 且 boot_completed=1，约 53 秒正常启动 LOS。
- 22:07:28，原 boot_a 已恢复并回读为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`。没有再次重启、切槽或进入 Fastboot，操作监控已退出，临时脚本已删除。当前运行经本次探针链入的 LOS，下次启动使用原镜像。

#### 实质进展与实际错误位置

本次 v5 属性完整 564 B，顶层状态 9、`passed=false`，但**第一条 LINK_STARTUP 已成功**，错误发生在之后的第二条重复启动：

| 顺序 | UIC | 结果码 | 值 / IS |
| --- | --- | --- | --- |
| 1 | GET `0xd0a8` | 0 | 值 0，IS=`0x400` |
| 2 | GET `0x155e` | 0 | 值 0，IS=`0x400` |
| 3 | GET `0xd0a6` | 0 | 值 `0x90`，IS=`0x400` |
| 4 | LINK_STARTUP `0x16` | **0** | IS=`0x404` |
| 5 | LINK_STARTUP `0x16` | **1** | IS=`0x404` |
| 6 | HIBER_ENTER `0x17`，清理阶段 | **0** | IS=`0x444` |

源码只有在第一次启动完成并确认 HCS 的 DP/UCRDY 后才会发第二条。第二条报错现场与启用中快照的 HCS 均为 `0xf`，即 Device Present、UTRLRDY、UTMRLRDY、UCRDY 均置位。因此这次已经获得了真实链路启动成功和设备/传输就绪的证据，不再是此前仅 HCS=8 的宿主接口就绪。

Hibern8 清理完成说明异步 UHES 与 UPMCRS=LOCAL 检查实际通过。两个复位请求返回值均为 0，flags=`0xf`，对应 `SMC 0xc2000276`、子命令 2。没有直接读回物理复位引脚；结论是请求在当前 EL1 环境返回确认，并且本次加入复位步骤后首次建链成功，不能扩大为所有状态或所有固件下都适用。

失败现场仍为 UECPA=`0x80000010`、其余四层读值为 0；该通用/LINERESET 锁存不能独立解释第二次命令失败。v5 的 `hcs_after_startup=0`、`uecpa_after_link=0` 仍是未走到末尾采样分支的初值，真实就绪值应看已保存的启用中/首次错误快照。三个本地属性原值已符合目标，没有 DME_SET。

#### 回退与保全

19 项记录的宿主寄存器全部恢复，XOUFS `0x102→0x182→0x102`、HCE `0→1→0`，各两次写入。misc 的全部 524288 B 前后逐字节一致，SHA256 均为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，A/B 控制块相同。

init_boot_a 与 vbmeta_a 仍分别为 `aa325874b5c368388d0fd1a87fa39eecf48642c8d135c8a5de2d739e7d94463b`、`842da241ba26ddbf65c10c2d248df8e1ac8ab998c7f958ca58c3ec2c1f513cc9`。A 槽、root 正常，内核代码仍在 `0x40010000`。证据 SHA256 清单校验通过。

**本次尚未完成整个探针的无错误路径，也没有发送 DMA、UPIU、SCSI 或分区读写命令，不能表述为分区通道已打通。** 操作脚本只按授权写入并恢复 boot_a，没有改写 LK、TEE、misc、init_boot、vbmeta 或用户数据。

### 基于实机证据修正刚复位设备的重复启动（同轮，未再次上板）

定位到的具体问题是：旧探针把通用驱动用于“设备不 active”场景的两次启动序列，一并套到了已完成设备复位的分支。本次第一次命令已使链路就绪，第二次命令反而返回 1。因此修正 `UFS_DEVICE_RESET` 分支为 **一次 LINK_STARTUP**；仍逐项要求成功完成、DP/UCRDY，再要求 HCS mask `0xb`（DP/UTRLRDY/UCRDY）。未执行设备复位的旧 v4 分支仍保留两次序列，没有把旧错误静默忽略。

修改前归档：`work/evidence/pre-ufs-reset-once-20261105/sources.tar.gz`，SHA256 `82ca58181fd3131fe38413318304d45706b90d3b1251909fcb6ea3cfe89d7562`。

新 wire version 为 6，布局仍为 v5 的 564 B。解码器对 v6 严格要求启动尝试总数=1、成功数=1；对 v3/v4/v5 仍要求原来的两次，历史 v5 实机记录保持失败，不会追溯改判。Hibern8、属性恢复、首次失败现场、复位双返回和 19 项宿主恢复条件全部保留。没有增加新安全调用或数据传输。

已实际通过：

- `work/logs/ufs-link-reset-once-qemu-20261105-1/result.json` 三组真实 QEMU UFS + 原 LOS：一次启动及 Hibern8/恢复、活跃控制器拒绝、实际不支持的 GET 错误与恢复。正常组明确检查只有一次启动；仍不模拟或执行 MTK SMC。
- 新实机目标编译、链接、重定位/SIMD 检查、固件 ABI 守卫、内嵌 LOS、载荷布局、64 MiB boot v4 与 footer 检查通过。
- 实际 v1–v5 属性解码回归通过；v5 仍如实记录两次尝试、一次成功、Hibern8 成功、顶层失败，见候选 `decoder-compatibility.json`。
- 真实 DTB 564 B 属性插入与 ASan/UBSan 边界检查通过，最终 DTB 614359 B，原末页终点 614400 B，余 41 B。相关 Python 语法检查通过。

最终待确认候选：

```text
work/artifacts/ufs-link-reset-once-20261105-1/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 53154cbf863e612dae3839bb2c1af75fa0ef0653e1fa3486c126d0ee4b26a6f4
stage0 10148 B；载荷占用边界 0x2406000
```

该单次启动候选尚未写入、未重启。当前 boot_a 仍是已回读确认的原镜像。确认后仅写此候选、重启一次，验证完整无错误的建链及收尾，采集后立即恢复原 boot_a 并回读；不自动追加设备实验。实际存储读取仍是之后的独立步骤。
### UFS 链路与收尾完整实机通过（2026-11-05 22:13–22:14，台北时间）

用户确认后上板 `ufs-link-reset-once-20261105-1`，SHA256 `53154cbf863e612dae3839bb2c1af75fa0ef0653e1fa3486c126d0ee4b26a6f4`。证据目录为 `work/evidence/ufs-link-once-device-20261105T141329Z/`，监控日志为 `work/logs/link-once-approved-device-run.log`。原 boot_a、回退镜像及当前 LK/TEE 哈希核对通过；本次授权单独保存于 `approval.json`。

- 22:13:31，完整候选写入 boot_a、回读匹配后重启。
- 22:14:24，新 boot ID、boot_completed=1，约 53 秒正常进入 LOS。
- 22:14:26，原 boot_a 已恢复并回读为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`；没有再次重启、切槽或进入 Fastboot。监控已退出，临时操作脚本已清除。当前运行经探针链入的 LOS，下次启动使用已恢复的原镜像。

**v6 链路探针完整通过：`status=ok`、`status_code=0`、`passed=true`。**

| 检查 | 实机结果 |
| --- | --- |
| 设备复位释放 / 重新拉低请求 | `SMC 0xc2000276`、子命令 2，两次 x0 均为 0，flags=`0xf` |
| 本地 UniPro 属性 | 三次 GET 成功：`0xd0a8=0`、`0x155e=0`、`0xd0a6=0x90`，无需 SET |
| LINK_STARTUP | 仅尝试一次，结果 0，HCS=`0xf`，DP/UTRLRDY/UTMRLRDY/UCRDY 均置位 |
| HIBER_ENTER | 结果 0，UHES 及 UPMCRS=LOCAL 的收尾检查通过 |
| 首次失败现场 | `null`，本轮没有触发命令失败采样 |
| XOUFS / HCE | `0x102→0x182→0x102` / `0→1→0`，各两次写入 |
| 宿主恢复 | 记录的全部 19 项寄存器进入前/恢复后相同 |

实际只发五条 UIC：三个 GET、一个 LINK_STARTUP、一个 HIBER_ENTER，结果码全部为 0。启动后 UECPA 仍读到 `0x80000010`，启用中 IS=`0x4`；这次链路成功也出现该通用/LINERESET 指示，再次说明不能只凭该值认定启动失败。自身事件清理后 IS 恢复为进入前的 0。

对比上一轮，启动结果序列从 `[0,1]` 变为 `[0]`，顶层状态从 9 变为 0，Hibern8、复位收尾及宿主恢复均通过，详见 `progress-comparison.json`。本轮证据支持：**在这台设备、当前匹配固件与本次冷启动条件下，释放设备复位、单次建链、Hibern8、重新拉低请求及宿主恢复可正常完成，并链入 LOS。** 复位引脚未直接回读，属性 SET/恢复未因原值已合适而触发；异常恢复和长期稳定性不在本轮证据覆盖内。

#### 分区保全

misc 的 524288 B 前后逐字节相同，SHA256 均为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，A/B 控制块相同。init_boot_a 与 vbmeta_a 仍分别为 `aa325874b5c368388d0fd1a87fa39eecf48642c8d135c8a5de2d739e7d94463b`、`842da241ba26ddbf65c10c2d248df8e1ac8ab998c7f958ca58c3ec2c1f513cc9`。A 槽、root 正常，内核代码位于 `0x40010000`。原始 v6 属性、解码结果、前中后状态、写入/恢复日志、misc、LK 日志及 SHA256 清单已保存，清单校验通过。

本轮只执行了已确认的一次设备实验，没有改动探针源码或追加重启。操作脚本只写入并恢复 boot_a；未改写 LK、TEE、misc、init_boot、vbmeta 或用户数据。

#### 后续边界

链路与收尾这一子步骤已获得完整实机通过证据。**实际分区读取仍未验证**：本探针没有配置 DMA、传输列表或门铃，没有发送 UPIU、SCSI 或分区读取命令。下一阶段接入独立的设备初始化与只读请求，验证真正读取目标 LUN；新的实现与上板仍分别验证，重启前继续按约定确认。

### 冷启动 UFS 设备初始化与只读读取实现及主机验证（2026-11-05，未上板）

在 `ufs-link-reset` 单次建链与收尾实机通过的基础上，本轮接入独立的冷启动传输列表、设备初始化（`NOP OUT` 与 `fDeviceInit`）以及固定范围 LUN 2 只读读取，新增变体 `ufs-link-reset-read`。没有写入或重启设备。

#### 实现行为

- **自有列表与前置检查（`stage0/ufs_ro.c`、`stage0/ufs_ro.h`、`stage0/ufs_hce.c`）**：
  - 在释放复位、启用 HCE、完成本地 UniPro GET 及单次 `LINK_STARTUP`（要求 `HCS & 0xb == 0xb`）后，先清理建链阶段自身产生的非致命 UIC 事件，保留致命错误位。
  - 检查 `HCE=1`、`HCS & 0xb == 0xb`、`UTRLBA/UTRLBAU/UTRLRSR/UTRLDBR/UTMRLDBR/IE/UTRLCNR/AHIT/UTRIACR` 全 0 且无致命中断位；若控制器不支持 64 位寻址則检查自有 `list`、`command`、`data` 缓冲区均在 32 位地址范围内。
  - 将 `UTRLBA/UTRLBAU` 指向 stage0 自有的 1 KiB 对齐列表并置 `UTRLRSR=1`。
- **受白名单约束的设备初始化（`ufs_init_permitted` / `dev_issue`）**：
  - 仅允许三类无数据（PRDT 长度为 0）命令：`NOP OUT`（opcode `0x00`）、`QUERY REQUEST` 的 `SET_FLAG`（func `0x01`、opcode `0x06`、IDN `0x01` 即 `fDeviceInit`）与 `READ_FLAG`（func `0x81`、opcode `0x05`、IDN `0x01`）。任何描述符/属性写入、其他 flag、非零保留字节或附加数据段均在按门铃前被拒绝。
  - 按顺序执行：`NOP OUT` -> `SET_FLAG(fDeviceInit)` -> 轮询 `READ_FLAG(fDeviceInit)`（每次间隔约 1 ms，总限时 1 s、最多 1024 次），直到返回 `fDeviceInit == 0`；若仍为 1 则返回 `UFS_RO_INIT_BUSY`。
- **固定范围只读 SCSI 读取（`ufs_ro_probe` / `ufs_ro_permitted`）**：
  - 复用 `ufs_ro_permitted` 严格白名单，仅允许 LUN 2 的 `TEST UNIT READY`、LBA 8 的 1×4 KiB `READ(10)`（misc 头部）和 LBA 120 的 16×4 KiB `READ(10)`（misc 末尾 64 KiB）。
  - 针对刚完成设备复位后首次 `TUR` 可能返回一次 `CHECK CONDITION`（Unit Attention）的情况，在 `UFS_COLD_READ` 下允许消费一次 Unit Attention 并紧接重发第二次 `TUR`，要求第二次 `TUR` 必须无条件成功才继续执行 `READ(10)`。
- **收尾与 DMA 安全边界**：
  - 读取或报错退出时，若槽 0 门铃仍未清空，先写 `UTRLCLR` 并等待门铃清零；随后置 `UTRLRSR=0` 停止列表、清除完成通告与中断状态、将 `UTRLBA/UTRLBAU` 清零并核对 `restored=1`。
  - 若自有列表未能停止或清空，顶层返回 `read-dma-not-restored`（状态 28）并在退出前停在 `wfe`，绝不把仍可能有活动 DMA 的内存交给 Linux。
  - 列表停妥后再执行已验证的 `HIBER_ENTER`、本地属性恢复、设备复位重新拉低（`SMC 0xc2000276` x2=0）、关闭 HCE、恢复 XOUFS 并核对全部 19 项宿主寄存器快照。

#### 紧凑回传协议与验证

为保证新增属性仍严格落在原厂 DTB 最后一页内，`/chosen/tb375fc,ufs-read` 采用 592 B 紧凑格式（magic `USRD` `0x55535244`、version 1）：包含三阶段 19 项宿主寄存器快照、建链计数与掩码、首次 UIC 失败现场、复位双请求返回值、24 项初始化/SCSI 读取状态与 DMA 地址/CRC32 统计、misc 头部前 64 B 以及前 6 条 UIC trace。`bin/ipados-ufs-read-result.py` 负责解码并与完整 512 KiB misc 快照比对，区分 `protocol_passed` 与 `content_verified`。

已实际通过的主机检查：

- **真实 QEMU UFS + 原 LOS 三组端到端检查**（`work/logs/ufs-link-reset-read-qemu-20261105-1/result.json`）：
  1. `read`（LUN 2 挂载 1 MiB 测试盘）：单次建链、`NOP OUT` + `SET_FLAG` + `READ_FLAG`（3 条初始化命令完成）、2 次 `TUR`（首次消费复位后 Unit Attention，第二次干净通过）+ 2 次 `READ(10)`（共 4 条 SCSI 命令完成），LBA 8（4 KiB）与 LBA 120–135（64 KiB）的 CRC32 及首块前 64 B 与主机测试盘完全一致；随后 Hibern8、控制器恢复并正常启动 LOS、干净关机，底层磁盘文件 SHA256 前后未变。
  2. `missing-lun`（仅挂载 LUN 1，LUN 2 缺失）：设备初始化完成（stage 4），首次 `TUR` 报错后立即停止，不发任何 `READ(10)`，自有列表停用并清空，控制器恢复，正常启动 LOS。
  3. `live`（入口 HCE 已启用）：前置检查直接拒绝（状态 3），零条 UIC/初始化/SCSI 命令，正常启动 LOS。
- **构建、FDT 页内边界与回归检查**：
  - 实机候选 `work/artifacts/ufs-link-reset-read-20261105-1/` 编译、链接、无未解析符号/重定位、无 SIMD 寄存器、固件复位 ABI 守卫、ASan/UBSan 白名单测试、64 MiB boot v4 与未签名 AVB footer 检查全部通过。
  - 真实设备 DTB（613766 B）插入 592 B 的 `tb375fc,ufs-read` 后为 614387 B，仍小于原末页终点 614400 B（余 13 B），见 `fdt-layout.json`。
  - 历史 v1–v6 实机属性解码回归全部保持原结论（见 `decoder-compatibility.json`）。
  - 设备只读 `precheck` 与 `reset-precheck` 通过：当前仍为 A 槽、`boot_completed=1`、电量 96%，`boot_a` 与回退备份一致，配对 LK/TEE 哈希一致。

QEMU 不覆盖 MTK 物理 DMA/IOMMU 路径、真实 UFS 器件的 `fDeviceInit` 耗时、SMC 复位物理引脚及 GenieZone 限制。

#### 待确认实机候选

```text
work/artifacts/ufs-link-reset-read-20261105-1/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 1b60fb746b81f5e02ba3d5f73ae701879c532a71a62f25d9622a62ba3f7adf60
stage0 18016 B；载荷占用边界 0x241a000
```

该候选尚未写入、未重启。按重启前确认的约定，确认后仅写入 `boot_a` 并重启一次，开机后只读采集 `/proc/device-tree/chosen/tb375fc,ufs-read` 与 `misc` 比对，并立即恢复原 `boot_a` 回读校验，不修改其他分区。

### 冷启动 UFS 设备初始化与只读分区读取完整实机通过（2026-11-05 23:19–23:20，台北时间）

用户确认后上板 `ufs-link-reset-read-20261105-1`，SHA256 `1b60fb746b81f5e02ba3d5f73ae701879c532a71a62f25d9622a62ba3f7adf60`。证据目录为 `work/evidence/ufs-read-device-20261105T151901Z/`，监控日志为 `work/logs/read-approved-device-run.log`。写入前原 `boot_a`、回退镜像及当前配对 LK/TEE 哈希核对通过；授权记录保存于 `approval.json`。

- 23:19:03，完整候选写入 `boot_a`、回读匹配后执行重启。
- 23:19:56，新 boot ID 且 `boot_completed=1`，约 53 秒正常进入 LOS。
- 23:19:58，原 `boot_a` 已恢复并回读为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`；未再次重启、切槽或进入 Fastboot。监控已退出，临时操作脚本已清除。当前运行经本次探针链入的 LOS，下次启动使用已恢复的原镜像。

**冷启动 UFS 读取探针完整通过：`status=ok`、`status_code=0`、`protocol_passed=true`、`content_verified=true`、`passed=true`。**

| 阶段 / 检查项 | 实机结果 |
| --- | --- |
| 设备复位释放 / 重新拉低请求 | `SMC 0xc2000276`、子命令 2，两次返回均为 0，flags=`0xf` |
| 本地 UniPro 属性与建链 | 三次 GET（`0xd0a8=0`、`0x155e=0`、`0xd0a6=0x90`）+ 单次 `LINK_STARTUP` 返回 0，HCS=`0xf` |
| 设备初始化（`NOP OUT` + `fDeviceInit`） | `initialization_stage=4`，发送/完成均为 3 条，`flag_reads=1`、`flag_value=0`、`ocs=0` |
| 只读 SCSI 请求（LUN 2） | `scsi_stage=3`，发送/完成均为 4 条（首次 `TUR` 消费复位后 Unit Attention，第二次 `TUR` 干净通过，随后 2 次 `READ(10)` 完成），`ocs=0`、`response=0` |
| LBA 8（misc 首块 4 KiB） | 读回 4096 B，CRC32 `1436322401`（`0x559c7221`），前 64 B 为 `626f6f746f6e63652d626f6f746c6f6164657200...`（`"bootonce-bootloader\0..."`），与 Android 下 `misc` 完全一致 |
| LBA 120–135（misc 末尾 64 KiB） | 读回 65536 B，CRC32 `3617033963`（`0xd79772eb`），与 Android 下 `misc` 完全一致 |
| 传输列表与控制器收尾 | 自有列表停用清空（`read.restored=1`、`transport_is=0`、`transport_doorbell=0`），`HIBER_ENTER` 返回 0，XOUFS `0x102→0x182→0x102`、HCE `0→1→0`，19 项宿主寄存器进入前/恢复后一致 |

DMA 物理地址实测：`list=0x42407000`、`command=0x42407400`、`data=0x42408000`（均位于 `0x40000000` 起始的内核+stage0 载荷区末端、32 位地址范围内），在 EL1（GenieZone 客户机）下无需额外配置 IOMMU/SMMU 即可由 UFSHCI 直接完成 DMA 读取。

#### 分区保全与后续边界

`misc` 的 524288 B 前后逐字节相同，SHA256 均为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，A/B 控制块未变。`init_boot_a` 与 `vbmeta_a` 哈希保持不变。A 槽、root 正常，`Kernel code` 位于 `0x40010000`。证据目录 `SHA256SUMS` 校验全部通过。

至此，**M1a 第 2 步（stage0 实机冷启动 UFS 并只读读取 `misc` 头部与末尾 64 KiB 候选传递区，带回 Android 比对一致，且完整恢复控制器状态链入 LOS）已在实机闭环验证通过。** 存储写入、请求块解析与 PSCI 重启回退等后续步骤尚未实现。

### M1a 第 3 步：`misc` 末尾 64 KiB 离线审计、受限写入与日志闭环主机验证（2026-11-05，未上板）

在冷启动只读路径实机通过后，本轮完成了 `misc` 分区末尾 64 KiB（偏移 448–512 KiB，即 LUN 2 LBA 120–135）的离线使用审计，并实现了受严格白名单约束的 M1a 请求检测、一次性请求消费、诊断日志写回与回读校验闭环（新增变体 `ufs-link-reset-read-m1a`）。没有刷写或重启设备。

#### 1. `misc` 末尾 64 KiB 离线与运行期审计证据

1. **精确 `lk_a` 静态反汇编核查**：
   - 扫描主 LK 全部对分区打开函数 `0x63888` 的 25 处调用点：其中引用 `"misc"`（`0xb6488`）的仅有两处：
     - `0x8b2c..0x8b9c`：在偏移 `0` 处写入 `0x800`（2048 B）的 `bootloader_message`（如 `"boot-recovery"`）。
     - `0x1b408..0x1b490`：在偏移 `0x800`（2048 B）处读写 `0x20`（32 B）的 `boot_ctrl`（校验魔数 `0x42414342` `BCAB`）。
   - 引用 `"para"`（`0xb421c`）的调用访问的是独立的 `/dev/block/by-name/para -> /dev/block/sdc3` 分区（偏移 `0x20000` / `0x24000`），并非 `misc`（`sdc1`）。
2. **Android 运行期与标准 AOSP 布局核查**：
   - AOSP `bootloader_message.h` 定义：0–2 KiB 为 `bootloader_message`，2–16 KiB 为 `bootloader_message_ab`（含 `slot_suffix`），16–32 KiB 为 `wipe_package`，32–64 KiB（块 8）为 `misc_virtual_ab_message`（与本机实测仅块 0 与块 8 非零完全吻合）。
   - 运行中 `lsof` 与 `/system/etc/init`、`/vendor/etc/init` 核查：无守护进程保持打开 `/dev/block/sdc1`；`vendor.lenovo.hardware.misc-service` 经符号与字符串核查不引用 `/dev/block/by-name/misc` 或 `sdc1`。
3. **结论边界**：上述静态与运行期证据表明主 LK 与当前 Android 常驻服务不使用 `misc` 偏移 448–512 KiB（LBA 120–135）；実机实验结束后仍会将该 64 KiB 区域恢复为实验前的全零快照，不留持久改动。

#### 2. M1a 受限写入白名单与状态机实现

- **门铃前硬性写白名单 `ufs_m1a_write_permitted`（`stage0/ufs_ro.c`、`stage0/ufs_ro.h`）**：
  - 仅允许 `WRITE(10)`（CDB `0x2a`、UTRD `CT | DOUT`、UPIU flags `0x20`）、目标 `LUN == 2`、无加密/保留位，且 LBA 与块数必须严格为以下二者之一：
    1. `LBA == 120` 且 `blocks == 1`（4096 B，用于将请求块改写为已消费状态）；
    2. `LBA == 121` 且 `blocks == 15`（61440 B，用于写入 loader 诊断日志）。
  - 任何写向 `LBA 8`（`misc` 首块 A/B 控制块）、`LBA 119`、越界长度（如从 LBA 120 写 2 块或从 LBA 121 写 16 块）、其他 LUN 或非 `tx_data` DMA 地址的请求均在按门铃前返回 0 拒绝（已在 `stage0/ufs_ro_host_test.c` 的 ASan/UBSan 主机单测中逐项覆盖验证）。
- **一次性请求消费与日志写回流程 `m1a_process`**：
  - 先按已验证的只读路径读取 LBA 8（1 块）与 LBA 120–135（16 块）。
  - 检查 LBA 120 首部是否为已武装请求（magic `0x4d314152` `"M1AR"`、version `1`、state `1`）：
    - 若未武装，记录 `m1a_state = 1`（`idle`），**零条写入命令**，直接收尾并链入 LOS。
    - 若 magic/state 匹配但载荷区（偏移 `64..4096`）CRC32 不匹配，记录 `m1a_state = 2`（`invalid-request-crc`），**零条写入命令**，直接收尾并链入 LOS。
    - 若请求有效：
      1. **先消费请求（stage 4）**：构造 LBA 120 的已消费块（magic `0x4d314144` `"M1AD"`、version `1`、state `2`、保留原 `seq`/`token`/`tag` 并重算 CRC32），写入 LBA 120（1 块），确保即使后续任何步骤异常也不会重复触发。
      2. **写入诊断日志（stage 5）**：在 LBA 121–135（15 块，60 KiB）构造 `M1AL` 日志头（magic `0x4d31414c`、version `1`、`seq`、`token`、文本长度、文本 CRC32、当前 `EL`、`CNTFRQ`、`CNTPCT`）与格式化诊断文本（含 `seq`、`token`、`el`、`midr`、`mpidr`、`cntfrq`、`cntpct`、`tag`），写入 LBA 121（15 块）。
      3. **回读完整 64 KiB 校验（stage 6）**：再次发送 `READ(10)` 读回 LBA 120–135 全部 16 块，同时更新 `tail_crc32` 并逐块核对 LBA 120 的已消费块 CRC32 与 LBA 121–135 的 60 KiB 日志区 CRC32；任一不匹配即报错 `UFS_RO_WRITE_VERIFY`（状态 32），全部匹配才置 `m1a_state = 3`（`consumed-logged-verified`）。
  - `/chosen/tb375fc,ufs-read` 保持 592 B 紧凑长度不变，`protocol_version` 升为 `2`，在末尾字段编码 `m1a_state`、`write_sent/write_completed` 与 `log_crc32`。

#### 3. 主机与五组真实 QEMU UFS 端到端验证

运行 `bin/ipados-ufs-m1a-qemu-check.py`（日志与结果：`work/logs/ufs-link-reset-read-m1a-qemu-20261105-1/result.json`），五组真实 QEMU UFS + 原 LOS 内核测试全部通过：

1. `idle`（LBA 120 无请求）：`m1a_state=1`（`idle`），`write_sent=0`，磁盘 SHA256 完全不变，正常启动 LOS。
2. `bad-crc`（LBA 120 有 `"M1AR"` 头但 CRC 损坏）：`m1a_state=2`（`invalid-request-crc`），`write_sent=0`，磁盘 SHA256 完全不变，正常启动 LOS。
3. `armed`（LBA 120 写入有效请求 `seq=42`、`token=0xcafef00d`、`tag="qemu-m1a-test"`）：
   - `m1a_state=3`（`consumed-logged-verified`），`write_sent=2`、`write_completed=2`、`scsi_sent=7`、`scsi_completed=7`。
   - 主机检查镜像文件：LBA 120 已变为 `"M1AD"`（`state=2`），LBA 121–135 包含完整 `"M1AL"` 日志头与文本 `"TB375FC stage0 M1a partition channel OK\nseq=0x000000000000002a token=0x00000000cafef00d ... tag=qemu-m1a-test\n"`，CRC32 全部匹配；**LBA 120–135 之外的所有字节（含 LBA 8 bootctrl）逐字节未变**。
4. `reboot-after-consume`（直接用第 3 步消费后的磁盘再次启动）：自动识别为已消费（`m1a_state=1` `idle`），`write_sent=0`，磁盘不再发生任何写入，证实一次性请求不会重复触发。
5. `live`（入口 `HCE=1`）：前置检查拒绝（状态 3），0 条命令，磁盘不变，正常启动 LOS。

此外，实机候选 `work/artifacts/ufs-link-reset-read-m1a-20261105-1/` 构建、ASan/UBSan 白名单单测、DTB 页内边界（614387 B <= 614400 B，余 13 B）、历史 v1–v6 与 read-v1 解码兼容性回归、设备只读预检全部通过。

#### 4. 待确认实机候选

```text
work/artifacts/ufs-link-reset-read-m1a-20261105-1/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 ebcde02ef2c5f8c7552c426c2322c3d57fc89b50db7d7b7b8c024498d4383756
stage0 23313 B；载荷占用边界 0x242a000
```

该候选尚未写入、未重启。按约定，实机验证需要您确认：
- 若批准上板，将在 `misc` 的 LBA 120（分区偏移 448 KiB）写入一次 `M1AR` 测试请求，并将该候选写入 `boot_a` 重启一次；
- 开机进入 Android 后，采集 `/proc/device-tree/chosen/tb375fc,ufs-read` 与 `misc`（验证 LBA 120 已自动消费为 `M1AD`、LBA 121–135 已写回实机 EL1 诊断日志且 LBA 0..119 未变）；
- 采集完成后**立即恢复原 `boot_a` 并将 `misc` 末尾 64 KiB 恢复为实验前的全零状态**，回读校验两处分区 SHA256 与实验前 100% 一致，不再追加重启。

### M1a 分区请求消费与诊断日志回传完整实机通过（2026-11-05 23:36–23:37，台北时间）

用户确认后上板 `ufs-link-reset-read-m1a-20261105-1`，SHA256 `ebcde02ef2c5f8c7552c426c2322c3d57fc89b50db7d7b7b8c024498d4383756`。证据目录为 `work/evidence/ufs-m1a-device-20261105T153647Z/`，监控日志为 `work/logs/m1a-channel-approved-device-run.log`。写入前原 `boot_a`、回退备份、`misc` 原值以及配对 LK/TEE 哈希核对通过；授权记录保存于 `approval.json`。

- 23:36:48，在 `misc` 偏移 448 KiB（LBA 120）写入一次性 `M1AR` 请求块（`seq=1`、`token=0x54423337`、`tag="tb375fc-m1a-device-1"`），回读确认前 448 KiB 与后 60 KiB 未变（保存于 `misc-armed.bin`）。
- 23:36:49，完整 64 MiB 候选写入 `boot_a`、回读匹配后执行重启。
- 23:37:42，新 boot ID 且 `boot_completed=1`，约 53 秒正常进入 LOS。
- 23:37:44，采集完 `/proc/device-tree/chosen/tb375fc,ufs-read` 与 `misc-after.bin` 后，立即将 `boot_a` 恢复为原厂备份（`eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`），并将 `misc` 末尾 64 KiB 清零恢复（回读 SHA256 为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，与实验前 524,288 B 逐字节相同）。无二次重启，监控进程退出，临时脚本已清除。

**M1a 实机闭环完整通过：`status=ok`、`protocol_version=2`、`m1a.state=consumed-logged-verified`（3）、`protocol_passed=true`、`content_verified=true`、`passed=true`。**

| 阶段 / 检查项 | 实机结果 |
| --- | --- |
| 复位、建链与设备初始化 | 复位双请求返回 0（flags=`0xf`），单次 `LINK_STARTUP` 返回 0（HCS=`0xf`），`NOP OUT` + `SET_FLAG` + `READ_FLAG`（3 条完成，`flag_value=0`） |
| SCSI 读写序列（LUN 2） | `scsi_stage=6`，共发送并完成 **7 条** SCSI 命令：2×`TUR` + 初读 LBA 8（1 块）+ 初读 LBA 120–135（16 块）+ **写 LBA 120（1 块，消费请求）** + **写 LBA 121–135（15 块，写诊断日志）** + **回读 LBA 120–135（16 块，写后校验）**，`write_sent=2`、`write_completed=2`、`scsi_ocs=0` |
| LBA 120 一次性请求消费 | Android 读回 `misc-after.bin` 确认 LBA 120 头部已改写为 `0x4d314144`（`"M1AD"`）、`header_state=2`（已消费）、`sequence=1`、`token=0x54423337`、`tag="tb375fc-m1a-device-1"`，`header_crc32_ok=true` |
| LBA 121–135 诊断日志写回与回读 | Android 读回 `misc-after.bin` 确认 LBA 121 头部为 `0x4d31414c`（`"M1AL"`）、`log_bytes=236`、`log_body_crc32_ok=true`、60 KiB 块 CRC32 `2279915092` 与 stage0 回读记录的 `log_crc32` 完全相等 |
| 实机写入的日志文本内容 | `TB375FC stage0 M1a partition channel OK\nseq=0x0000000000000001 token=0x0000000054423337 el=0x0000000000000001 midr=0x00000000411fd461 mpidr=0x0000000081000000 cntfrq=0x0000000000c65d40 cntpct=0x000000000d041dd8 tag=tb375fc-m1a-device-1\n` |
| 分区边界与控制器恢复 | 实验期间 `misc` 前 448 KiB（含 LBA 8 A/B 控制块）逐字节未变（`prefix_448k_identical_during_run=true`）；自有列表停用清空，Hibern8、复位拉低、HCE 关闭及 19 项宿主寄存器全部恢复一致 |

至此，**M1a（无 XNU 的 loader 分区请求检测、一次性消费、裸机日志写回存储、回读校验与回到 Android 读出日志的完整基础设施）已在 TB375FC 实机全部验证通过。** 下一阶段为 **M1b（加载自编译 XNU 与 `userland/hello`，限时返回并将 XNU 控制台日志经该分区通道带回 Android）**。

### M1b checkpoint 1 返回链路实机通过（2026-11-06 01:23–01:25，台北时间）

用户授权“嗯，继续，可以重启”后，重建 `ufs-link-reset-read-m1b-20261106-1` 并执行一次写入与重启。候选 SHA256 为 `270a03345ae38b273d497bda858b061116c8501543e9942002753e6782b9c1f8`；构建与离线检查全过，XNU loader 对象与通过 QEMU 的构建逐字节相同。Mach-O 装载范围为 `0x4c000000..0x4d1b2520`，落在本机 System RAM 内。

证据目录：`work/evidence/ufs-m1b-device-20261105T172355Z/`；综合结果见 `summary.json`，原始探针解码见 `read-result.json`，分区比较见 `misc-comparison.json`。

- 在 misc 偏移 448 KiB 写入一次性请求：`seq=2`、`token=0x4d314201`、`tag=tb375fc-m1b-device-1`；完整 64 MiB 候选写入 boot_a 并回读一致后重启。
- 实机 EL1 日志确认 `xnu-return reason=0x0000000000000002 code=0x0000000000000001 elr=0x0000000000000000`。请求已消费为 M1AD，320 B 日志的请求 CRC 和日志 CRC 均通过，`m1a.state=consumed-logged-verified`，`passed=true`。
- UFS 自有 DMA 列表收尾、Hibern8、复位双请求及 19 项宿主寄存器恢复检查通过。LOS 正常回到 A 槽，新 boot ID、`sys.boot_completed=1`。
- 采集后立即恢复原 boot_a（`eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`）与 misc 末尾 64 KiB；misc 全分区恢复 SHA256 为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`，与实验前逐字节一致。实验期间 misc 前 448 KiB、bootctrl 未变；init_boot_a、vbmeta_a 哈希不变，无切槽或追加重启。
- 首个监控进程因未加载 work/env.sh、PATH 中缺少 fastboot 而提前退出；加载既有工具路径后恢复监控并完成采集与回退。没有进入 Fastboot 或执行恢复重启。恢复监控时已观察到 Android 完成启动，因此不把该观察时间当成精确启动耗时。两段操作日志均保留在证据目录。

本次仅证明“嵌入载荷 → 进入 XNU → checkpoint 1 返回 → CRC 日志回传 → LOS”实机链路。当前为 QEMU/BCM2837 内核，启动参数与设备树的后续消费、MT6897 平台初始化、Darwin 横幅和 hello 用户态仍待验证；不能据 checkpoint 1 结果声称完整 M1b 用户态目标已完成。
### 断点定位：hello 检查失败的根因与修复（2026-11-06，仅 QEMU）

接手 codex 会话最后一轮失败的 `m1b-hello-20261106-1`（checkpoint 0 定时返回检查，`darwin_banner=false`、`userspace_hello=false`、日志停在 0.252 s）。本轮全部在主机完成，未刷写或重启设备。

#### 排查过程

1. **日志与解码**：直接从 QEMU 测试盘 `lun.raw` 重算 M1AL 日志 CRC 与文本——存储内容完好，`log_body_crc32_ok=false` 只是解码器 4032 B 单块上限造成的守卫误判。已把解码器上限放宽到日志区实际 60 KiB（`bin/ipados-ufs-read-result.py`，备份 `.pre-hello-cap.bak`）。
2. **stage0 日志容量核正**：`log_bytes` 与 `TX_CAP` 均为 `4096 * 15 = 61440`；将 `log_bytes-64-len` 替换为 `TX_CAP-64-len` 没有改变容量，不能归因为 stage0 将日志截到约 4 KiB。已复现的问题是解码器误用 4032 B 上限；后续替换的 60864 B 也小于实际正文容量 61376 B，现改为按日志块实际长度扣除 64 B 头部校验。
3. **现场采样**：新增可选 `STAGE0_NEXT_HOOK` 探针与 `--next-hook` 构建开关（弱实现，默认空操作）；用 QEMU `-d int` 跟踪确认内核在 0.25 s 后仍在运行并到达 EL0 用户态，不是挂死。
4. **对照实验**：hello_wait=999、去掉 loader_return_after 都不改变行为；上游 `qemu/run.sh`（UEFI loader）同内核完整跑到 `Hello from user space on Darwin!`——差异锁定在两个 loader 交给内核的设备树。

#### 根因

stage0 构造的 Apple 设备树缺少三项上游 loader 必有的内容：

- `/chosen` 的 `embedded-panic-log-size` 与 `/pram` reg（`gPanicBase` 为 0，`debug_log_init` 报错，panic 文本不可见）；
- `/chosen` 的 `nvram-bank-size` / `nvram-bank-count` / `nvram-current-bank` / `nvram-proxy-data`（空 CHRP 镜像）。

因此内核在 `PE_init_platform(TRUE)` → `IODTNVRAM::start` → `initImageFormat` 中 `panic("IONVRAMCHRPHandler creation failed")`（开机 0.25 s 处），panic 文本进了不存在的 panic 缓冲、printf 又因 serial=0 不出控制台，表现为“静默跑飞后有序返回”。

#### 修复与验证

`stage0/xnu_boot.c` 的 `make_tree()` 已补齐 panic 日志区（清零、`/pram`、`embedded-panic-log-size`）与完整 NVRAM 属性组（CHRP 空镜像按 loader.c 同构生成）。QEMU 结果：

- `work/logs/m1b-hello-final-20261106-1/result.json`：**passed=true** —— Darwin 横幅、`Hello from user space on Darwin!`、`I am process 1, uid 0, console fd 0.`、日志 CRC 回读校验全部通过，`--- loader_return_after expired ---` 定时返回正常；
- 回归：cp21 重跑通过（`m1b-cp21-regression-20261106-2`）、基础 UFS 三组通过（`ufs-qemu-regression-20261106-2`）、M1a 五组通过（`m1a-regression-20261106-2`）。

#### 边界与新候选

以上仍全部是主机 QEMU 验证（QEMU/BCM2837 开放内核），不构成 MT6897 实机 Darwin 证据。实机候选已重建（含 panic 日志区与内存中的 NVRAM 镜像属性；日志容量未变，checkpoint 仍为 1）：

```text
work/artifacts/ufs-link-reset-read-m1b-20261106-2/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 6973aa800013f7766e9cabd2459365fc5981af9e90ebf2b60c1273ce181d8f27
```

只读预检：A 槽、boot_a 与回退备份一致、LK/TEE 配对哈希匹配、电量 96%。上板写入与重启仍待用户确认；本轮未做任何设备写入。

### 接手核正与 checkpoint 20 实机候选（2026-11-06，主机验证通过，待确认重启）

本轮同步了本地遗漏的解码器、M1b QEMU 检查脚本、构建脚本和进度文档；同步前版本保存在本地 `evidence/handoff-review-20261106-1/`。远端解码器与文档修改前版本保存在 `work/evidence/handoff-review-20261106-1/`。

- 修正日志长度校验：日志区为 15 × 4096 B，扣除 64 B 头部后正文容量为 61376 B。原 4032 B 与后续 60864 B 上限都不正确，现按实际日志块长度扣除头部校验。重放既有 checkpoint 1 实机证据与真实 QEMU 测试盘均通过；将真实日志截短一个字节时拒绝解码，见 `work/evidence/handoff-review-20261106-1/decoder-replay.json`。
- 核正上一节容量归因：`log_bytes` 与 `TX_CAP` 等值，替换变量没有扩大 stage0 日志容量。NVRAM 改动是在 RAM 中生成 CHRP 镜像并交给 Apple 设备树，不是新增硬件 NVRAM 分区写入。
- 完整启动检查新增定时返回横幅断言，防止仅凭 `reason=0 code=0` 将其他退出路径判成定时返回。
- 旧候选 `ufs-link-reset-read-m1b-20261106-2` 仍为 checkpoint 1，不用于推进新的返回点。

**本次实机目标选 checkpoint 20。** 源码 `osfmk/arm/arm_init.c` 中，该检查点位于 `PE_create_console()` 后、`PE_init_platform(TRUE, ...)` 前；后者会进入中断初始化，checkpoint 21 还会执行 `PE_init_cpu()`。因此先验证开启 MMU、解析 Apple 设备树、CPU 拓扑和早期内存初始化后返回，暂不推进到 GIC 配置与用户态。QEMU 使用的 GIC 路径不构成 MT6897 GIC 适配证据。

本轮实际运行：

- `work/logs/m1b-cp20-handoff-20261106-1/result.json`：5 项全过，返回 `reason=2 code=20`、CRC/协议通过、测试区外字节未变、正常链入 LOS 并关机。
- `work/logs/m1b-hello-handoff-20261106-1/result.json`：10 项全过，Darwin 横幅、PID 1 / UID 0 的 hello、定时返回横幅、CRC/协议和测试区外字节检查通过。
- 实机候选构建：`--variant ufs-link-reset-read-m1b --xnu-checkpoint 20`，14 项离线检查全部通过，64 MiB 镜像、原 LOS Image 保持一致、载荷边界 `0x3257000` 低于 DTB。

```text
work/artifacts/ufs-link-reset-read-m1b-cp20-20261106-1/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 390699b95c92ac305b6e686992c4f65748fbc0feb42bb0a5f15cf7942afd9aa1
```

本轮只读预检通过：A 槽、`sys.boot_completed=1`、电量 96%，boot_a 为回退哈希 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`，LK/TEE 配对匹配；init_boot_a / vbmeta_a 与前次实机记录一致。

待用户确认后的一次实验：保存当前 misc 快照，在末尾请求块写入新的唯一请求，写入上述完整候选并回读核对，重启一次；采集返回原因、异常现场、CRC、UFS 恢复状态与分区比较，再立即恢复原 boot_a 和 misc 末尾 64 KiB 并回读核对，不追加重启。只有出现 `reason=2 code=20` 才算达到目标；提前异常返回作为诊断证据，不判通过。若设备未恢复 Android，停止后续实验，按既有 Fastboot 回退入口恢复，不自动追加重启。

本轮未改写设备分区、未重启；实机 checkpoint 20、Darwin 横幅和 hello 尚未验证。

### M1b checkpoint 20 实机通过并恢复原分区（2026-11-06 09:25–09:26，台北时间）

用户确认“可以”后执行了上述候选的一次写入与重启。候选 SHA256 为 `390699b95c92ac305b6e686992c4f65748fbc0feb42bb0a5f15cf7942afd9aa1`；证据目录：`work/evidence/ufs-m1b-cp20-device-20261106-1/`，综合结果见 `summary.json`、原始解码见 `read-result.json`。

- 写入前重新核对 A 槽、Android 完成启动、原 boot_a 与回退备份一致、LK/TEE 配对匹配、请求区为空。保存完整 misc 快照后，在其偏移 448 KiB 写入请求（`seq=3`、`token=0x4d314214`、`tag=tb375fc-m1b-cp20-device-1`），逐字节验证仅请求块变化。
- 09:25:40，候选完整写入 boot_a 并回读匹配，发出一次已授权的重启。09:26:38，检测到新的 boot ID 且 `sys.boot_completed=1`；从命令前记录到检测完成约 59 秒，监控中的 52.3 秒不包含 adb 重启命令返回前的耗时。
- 实机返回 `xnu-return reason=0x0000000000000002 code=0x0000000000000014 elr=0x0000000000000000`，即 checkpoint 20。325 B 日志身份、请求 CRC、日志 CRC 及回读验证全部通过，`protocol_passed=true`、`content_verified=true`、`passed=true`。
- UFS 7 条 SCSI 命令均完成，两条受限写入完成，自有传输列表停用清空（IS/doorbell 为 0），双复位请求返回 0、flags=`0xf`，19 项宿主寄存器恢复一致。misc 前 448 KiB 和 bootctrl 在实验中未变。
- 09:26:41，采集后恢复原 boot_a 与 misc 末尾 64 KiB。boot_a 回读为 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`；完整 misc 与实验前逐字节一致，init_boot_a、vbmeta_a 哈希保持不变。LOS 正常运行于 A 槽，电量 96%；未切槽、未进入 Fastboot、无追加重启。

本次实机结果证明 XNU 能完成通向 checkpoint 20 的 MMU、Apple 设备树、CPU 拓扑与早期内存初始化，并经 stage0 日志通道返回 LOS。checkpoint 20 位于 `PE_init_platform(TRUE)` 前；MT6897 GIC 初始化、后续平台初始化、实机 Darwin 横幅与 hello 用户态仍待验证。

### checkpoint 50：GIC 只读预检实现与主机验证（2026-11-06，实机待确认）

接手基线不是 Git 仓库；已先保存三个待改源码、README/进度文档、内核已有脏路径与旧内核/载荷，位于 `work/evidence/gic-preflight-prechange-20261106-1/`。此前未提交的 XNU 移植改动保留，不清理、不提交。用户本轮只要求继续任务，未授权新的设备刷写或重启。

#### 根因与本轮实现

- 实机 Apple DT 原先没有 `/arm-io/gic`，现有 `gic_v3_irq_cpu_init()` 在 checkpoint 21 前会查找它；直接推进将无法取得可用 GIC 配置。更重要的是，后续初始化会修改 GICD/GICR/ICC，而 stage0 目前只恢复 EL1/MMU/虚拟定时器等上下文，没有完整恢复这些 GIC 状态。不能把 QEMU checkpoint 21 成功当成实机安全交接证据。
- `stage0/xnu_boot.c` 按已有真实 FDT 补齐 GICD `0x0c400000/0x40000`、GICR `0x0c440000/0x200000`，相对 arm-io 基址 `0x0c000000` 编码；实机模板强制 `tb375fc,preflight-only=1`。QEMU checkpoint 50 也使用相同守卫，但寄存器仍是 QEMU 自身地址。
- `work/sources/hakios-xnu-kernel/xnu-src/xnu-8796.121.2/osfmk/arm64/gic_v3_irq.c` 在**第一次 ICC/GIC 写入之前**加入 checkpoint 50：只映射并读取 GICD PIDR2/CTLR/TYPER，按完整 MPIDR affinity 查找 redistributor，读取 GICR TYPER/WAKER 及 ICC SRE/PMR/IGRPEN1、CNTV_CTL 后返回。不唤醒 redistributor、不清 pending/active、不设置优先级、不启用中断。
- 有只读属性而请求的不是 checkpoint 50 时，直接记录拒绝原因并走 panic 返回，不落入初始化写路径。负向测试发现此时早期 panic 文本不一定进入回传日志，因此拒绝提示直接写 loader 日志，不依赖 panic 缓冲。
- `bin/ipados-ufs-m1b-qemu-check.py` 对 checkpoint 50 新增版本、redistributor affinity 与预检日志断言，保留正常链入 LOS、CRC/协议、测试区外字节不变等原检查。

#### 实际验证

- 内核实际重新编译并链接成功：`work/logs/gic-preflight-kernel-20261106-2.log`。沿用原工具的判断，只接受已知 kext symbol-set/check_all_exports 失败；没有新增编译或链接错误。
- 最终载荷 `work/artifacts/xnu-gic-preflight-20261106-2/payload.bin`，SHA256 `e848d5cec922b8019dc04904a7aab58c8a6cbf87b1853a61ab4eb60a5a49f96b`。原 `qemu/payload.bin` 未改；复跑必须显式设置 `IPADOS_XNU_PAYLOAD`，见 README。
- `work/logs/m1b-cp50-gic-preflight-20261106-2/result.json`：8 项全过，返回 `reason=2 code=50`，识别 QEMU GICv3、引导核 affinity 匹配，正常链入 LOS 并关机。
- `work/logs/m1b-hello-gic-regression-20261106-2/result.json`：10 项全过，Darwin 横幅、hello、PID 1/UID 0、定时返回、CRC/协议均通过。checkpoint 20 回归也通过（`m1b-cp20-gic-regression-20261106-1`，使用补充拒绝日志前的内核）。
- `work/logs/m1b-gic-trace-20261106-3/result.json`：正常预检与错误检查点两组真实 QEMU 检查全部通过。通过 GDB 在真实 GIC 初始化入口暂停，从 live `loader_stub_slot` 读取实际返回地址；负向组仅把 live 请求检查点从 50 改为 21，Apple DT 只读属性保持不变。两组在返回 stub 暂停时通过 QMP 关闭追踪，再继续 LOS；因此完整刷出的 GICD/GICR/可追踪 ICC 写入事件文件均为 0 B，不混入后续 LOS 自身的 GIC 初始化。负向组明确回传 `initialization blocked (checkpoint 50 required)`，未达到 checkpoint 21；两组 CRC/协议、测试区外字节、正常链入 LOS 均通过。
- 首次追踪脚本误用 LK 的 `0x40000000` 作为 QEMU 加载基址，未命中返回断点，已改为读取 live stub 地址；第二轮暴露早期拒绝日志缺失。两次失败证据保留在 `m1b-gic-trace-20261106-1/2`，不计作通过，最终以第 3 轮为准。临时调试脚本不纳入项目。

#### 最终候选与设备边界

```text
work/artifacts/ufs-link-reset-read-m1b-cp50-20261106-2/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 d31350723ea2db4ef47d316404a395312c82108fcc37d973350b18c19e32e6cb
```

14 项离线检查全部通过，完整 64 MiB 镜像，原 LOS Image 保持一致，载荷 footprint `0x3258000` 低于 DTB。第 1 版候选仅保留历史，不作为本次待上板镜像。实现差异和汇总见 `work/evidence/gic-preflight-host-20261106-1/`。

只读设备预检通过（`work/logs/gic-cp50-device-precheck-20261106-1.log`）：当前 A 槽、`sys.boot_completed=1`、电量 96%，boot_a 为原回退哈希 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`，init_boot_a/vbmeta_a 与上次记录一致，LK/TEE 精确配对匹配。本轮没有设备分区写入、重启或切槽。

下一次实验仍须用户确认：保存 misc，向其末尾受限请求区写入新的唯一请求，完整写入上述 boot_a 候选并回读校验，重启一次；只以 `reason=2 code=50`、实际硬件预检字段、CRC/协议与收尾核验作为成功条件，采集后恢复原 boot_a/misc 并回读校验。若不能返回 Android，停止实验并按既有回退边界处理，不自动追加重启。实机 GIC 只读映射/读取尚未验证；即使 checkpoint 50 通过，也不代表 GIC 初始化、定时中断、checkpoint 21、实机 Darwin 或 hello 已通过，下一步仍需实现并验证 GIC 状态恢复。

### GIC 只读预检 checkpoint 50 实机通过并恢复原分区（2026-11-06 10:08–10:09，台北时间）

用户确认“可以”后，执行上述第 2 版候选的一次写入与重启，候选 SHA256 为 `d31350723ea2db4ef47d316404a395312c82108fcc37d973350b18c19e32e6cb`。本次未修改移植源码或重建候选。证据目录：`work/evidence/ufs-m1b-cp50-device-20261106-1/`；综合结果、精确恢复和原始解码分别见 `summary.json`、`restoration.json`、`read-result.json`。

- 写入前重新核对 A 槽、Android 完成启动、原 boot_a 和回退镜像哈希、LK/TEE 配对，确认 misc 末尾请求/日志区全零。保存完整 misc 后，在偏移 448 KiB 的单个请求块写入唯一请求（`seq=4`、`token=0x4d314232`、`tag=tb375fc-m1b-cp50-device-1`），回读验证仅这一块变化。64 MiB 候选完整写入 boot_a 后回读哈希匹配。USB 实际协商 480 Mbps，本次单文件使用 USB，未开启临时 Wi-Fi 服务或并发分区写入。
- 10:08:51.776 发出唯一一次获准重启；10:09:50.563 观察到新的 boot ID、`sys.boot_completed=1` 和 A 槽，耗时约 **58.8 秒**（包含 adb 重启命令返回前的时间）。未进入 Fastboot，无追加重启。
- 实机返回 `xnu-return reason=0x0000000000000002 code=0x0000000000000032 elr=0x0000000000000000`，即 **checkpoint 50**。EL1 日志共 546 B，请求身份、请求 CRC、日志 CRC、UFS 回读内容核验全部通过，`protocol_passed=true`、`content_verified=true`、`passed=true`。

实机 GIC 采样原文：

```text
gic-preflight: pidr2=0x3b arch=3 ctlr=0x12 typer=0x79051e readonly=1
gic-preflight: mpidr=0x81000000 rd-offset=0x0 rd-typer=0x20 waker=0x0
gic-preflight: sre=0x7 pmr=0xf0 igrpen1=0x1 cntv-ctl=0x0 writes=0
```

这证明精确地址映射可读、GICv3 版本可识别、首个 redistributor 的 affinity 与实机引导核匹配，其入口已处于唤醒状态；CPU 接口入口 SRE/PMR/IGRPEN1 如上。`writes=0` 是已验证只读代码路径的日志标记，实机没有硬件总线写追踪；零写入事件动态追踪的证据仍限定在此前 QEMU 实验。不能据入口 IGRPEN1=`1` 声称本轮已配置 GIC 或验证中断。

- UFS 7 条 SCSI 命令均完成，2 条受限写入完成；DMA 列表恢复、IS/doorbell 清零，复位双请求返回 0、flags=`0xf`，19 项宿主寄存器前后快照一致。misc 前 448 KiB 和 bootctrl 在实验中未变。
- 10:09:50.971 开始恢复，10:09:52.648 完成回读核验：boot_a 为原哈希 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`；**完整 misc 与实验前逐字节一致**，SHA256 同为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`。init_boot_a/vbmeta_a 未变，LOS 正常运行于 A 槽。证据清单校验全部通过。

本次实机完成的是 **GIC 只读预检 → checkpoint 50 返回 → 日志 CRC 回传 → LOS**。尚未验证 GIC 初始化、定时中断、checkpoint 21、实机 Darwin 横幅或 hello 用户态。下一步先在主机实现并验证 GIC 修改状态的保存/恢复与异常收尾，再另行提出新的实机候选；本次授权不延伸为下一次刷写或重启授权。

### checkpoint 51：受限 GIC 初始化/恢复及异常收尾主机验证通过（2026-11-06，实机待确认）

本轮只做主机实现、编译、真实 QEMU 检查和设备只读预检，**没有设备分区写入、重启或切槽**。改动前源码、文档、内核及已有脏路径保存在 `work/evidence/gic-return-prechange-20261106-1/`；保留其他会话既有改动，不提交或清理工作树。

#### 实现与硬性边界

不能仅保存几个 ICC 寄存器就宣称支持整个 GIC 上下文切换。因此新增 **checkpoint 51**：仅单核、IRQ 全程屏蔽地初始化 PPI27/ICC，立即返回，不安装中断处理器、不进入后续平台初始化。这不是 checkpoint 21，也不是中断验证。

- 新增 `stage0/gic_return.c`，仅 checkpoint 51 链接；快照在 stage0 BSS，位于 XNU RAM 窗口外。进入 XNU 前核验 GICv3、完整 MPIDR affinity、SRE 已开、DAIF 全屏蔽、GICD Group1/ARE_NS 已开且无 RWP、redistributor 已醒、无 active/AP1R0/RPR 优先级、PPI27 不 pending、虚拟定时器关闭。若不满足，记录 `entry refused; XNU not entered`，不执行 XNU。
- 保存入口 GICD_CTLR、GICR_WAKER（只读比较）、Group/modifier、使能、PPI27 优先级和 ICC SRE/PMR/BPR1/IGRPEN1/AP1R0。**不是完整 GIC 快照**，不覆盖 SPI 路由、其他优先级、多核或 ITS。
- Apple DT 仅 checkpoint 51 发布 `tb375fc,return-probe=1`；内核第一次写入前独立验证同类前置条件，且请求必须为 51、CPU 数必须为 1。其他实机候选继续发布原 `preflight-only` 守卫，不能换检查点绕开。
- 内核先停用 PPI27，DSB 并有界等待 GICR RWP（约 100 ms），再配置其 Group1、modifier、优先级 `0xa0`、使能及 CPU 接口，回读实际值后记录 `initialized ppi27=1 irq-masked=1 dist-writes=0`，随即 checkpoint 51 返回。显式禁止 Distributor 修改，不改 SGI、WAKER、pending/active，不使能虚拟定时器。
- 公共物理 return stub 在恢复有效 stage0 栈后、**恢复入口 CNTV_CTL 与 DAIF 前**调用恢复函数，正常检查点及异常/提前返回共用，不依赖 XNU 正常清理。
- 恢复先关 Group1 转发并停用 PPI27、有界等待 RWP，恢复 Group/modifier/优先级/入口使能和 ICC，逐项回读并检查没有新 PPI27 pending 或 active。成功才记录 `gic-return: verified=1 scope=ppi27-icc irq-masked=1`，继续原有日志/UFS/LOS 路径。**失配或更新未完成时 WFE 停驻，绝不把不确定状态交给 LOS**；实机失败可能需要既有 Fastboot 回退，不能保证自动返回 Android。
- QEMU 专用入口夹具在快照前通过真实虚拟控制器设置 GICD `0x12`、非默认 PMR/BPR/PPI 优先级，避免“恢复全零就通过”。由 `STAGE0_UFS_QEMU` 限定，不进入实机候选。

#### 真实验证结果

最终构建：`work/logs/gic-return-kernel-20261106-2.log`，封装工具退出 0；只出现原有 kext symbol-set/check_all_exports 失败，无新增编译/链接错误。新载荷 `work/artifacts/xnu-gic-return-20261106-2/payload.bin`，SHA256 `7b64be1639bb091882f713bd4022250bb9a6ef7d2e4c6624a3e9ddc40c2e6507`。旧 `qemu/payload.bin` 原样保留，通过 `IPADOS_XNU_PAYLOAD` 显式选择，保留原 hello/cmdline 等条目。

1. **正常 checkpoint 51**：`work/logs/m1b-cp51-gic-return-20261106-2/result.json`，7 项全过。`reason=2 code=51`、初始化回读、入口恢复、CRC/协议、测试区外字节不变、LOS 启动与关机均通过。
2. **四组故障/拒绝路径**：`work/logs/m1b-gic-return-faults-20261106-2/result.json` 全过：
   - live 请求改为 21，DT return-probe 保持不变：第一次内核 GIC 写入前拒绝，恢复核验、日志与 LOS 返回正常。
   - 实际 PPI27 优先级已写成 `0xa0` 后，将下一条 live XNU 指令改为未定义指令：真实同步异常退出，恢复、CRC 与 LOS 返回通过。
   - ICC 初始化后同样注入真实未定义指令：恢复、CRC 与 LOS 返回通过。
   - 在物理恢复入口改变未获准修改的 GICD 状态：恢复失配，GDB 确认 PC 停在恢复函数 WFE/分支循环，未启动 LOS。
   - 两组异常的 `-d int` 日志均确认 `[Undefined Instruction]` 和注入地址；它们经 panic 公共返回，`reason=0 code=0`，不冒充 checkpoint 成功。早期 panic 文本仍可能不进入回传日志，不能只凭没有 panic 或 reason=0 判断正常启动。第 1 轮临时检查因依赖 panic 文本而有断言失败，保留原结果；第 2 轮补齐真实异常追踪后通过，不改写失败证据。
3. **GIC 写入范围动态追踪**：`work/logs/m1b-gic-return-trace-20261106-1/result.json` 两组全过。在真实 `gic_v3_irq_cpu_init` 入口开启追踪，在 live slot 给出的物理 return stub 入口暂停并关闭，排除入口夹具、stage0 恢复及 LOS 自身操作：
   - 正常组仅 5 条 redistributor 写：`0x10180`（停用 PPI27）、`0x10080`（Group）、`0x10d00`（modifier）、`0x1041b`（优先级）、`0x10100`（使能）；另有 4 条可追踪 ICC 写（AP1R0/PMR/BPR1/IGRPEN1）。无 Distributor、SGI、WAKER、EOI/deactivate 或非法写事件。SRE 同值写不在这些 QEMU trace event 覆盖内，不声称追踪了所有系统寄存器访问。
   - 错误检查点组可追踪 GIC 写事件文件为 0 B，明确拒绝并正常返回 LOS。
4. **回归**：`work/logs/m1b-cp50-gic-return-regression-20261106-1/result.json`（8 项）及 `work/logs/m1b-hello-gic-return-regression-20261106-1/result.json`（10 项）全过；包括只读预检、Darwin、hello、PID1/UID0 和定时返回。hello 仍仅是 QEMU 常规路径，不证明实机用户态或受限 cp51 路径可以继续运行。

临时故障/追踪脚本不纳入项目源码，只保留原始日志、注入位置、结果及校验清单。

#### 候选与待确认实机实验

实机候选离线构建 14 项全部通过，原 LOS Image 不变，完整 64 MiB boot v4、未签名 AVB footer、真实 FDT 页内边界与 footprint `0x3258000` 检查通过：

```text
work/artifacts/ufs-link-reset-read-m1b-cp51-20261106-1/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 88d6178005911ff8c889d2a9bd7b8767df98fd40748a718f4d549306411f969c
```

本轮只读设备预检：A 槽，`sys.boot_completed=1`，电量 95%；boot_a 为原回退哈希 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`，init_boot_a/vbmeta_a 与前次一致，配对 LK/TEE 匹配。本轮未对设备做新写入。

下一次实机验证仍须用户确认：保存完整 misc，只在末尾受限请求块武装新的唯一请求，完整写入上述 boot_a 候选并回读匹配，重启一次；仅以 `reason=2 code=51`、初始化回读、stage0 恢复标记、CRC/协议/UFS 收尾和分区核验作为通过条件。成功返回 Android 后立即恢复原 boot_a/misc 并回读，不追加重启。入口拒绝、提前异常或恢复失配不计通过；无法返回 Android 时停止实验，不自动追加重启或切槽，按既有回退边界处理。

**待验证**：实机 checkpoint 51 初始化/恢复、真实 IRQ/定时中断、checkpoint 21、实机 Darwin/hello。当前不是完整 GIC 保存/恢复，不能解除后续路径保护。

### checkpoint 51 首次实机：初始化回读拒绝，状态恢复与 LOS 返回通过（2026-11-06 10:32–10:33，台北时间）

用户确认“可以，继续”后，仅对第 1 版候选执行一次获准实验，SHA256 `88d6178005911ff8c889d2a9bd7b8767df98fd40748a718f4d549306411f969c`。授权、原始日志和分区证据保存在 `work/evidence/ufs-m1b-cp51-device-20261106-1/`，目标结果见 `summary.json`，分区恢复见 `restoration.json`。**目标判定为 passed=false，不把 UFS 协议通过或正常回到 LOS 当成 checkpoint 51 通过。**

- 写入前核对完整 64 MiB 候选及回退镜像哈希、原 boot_a、A 槽、Android 完成启动、LK/TEE 精确配对，电量 95%，misc 末尾 64 KiB 为空。USB 实际 480 Mbps；记录了 WLAN 地址、局域网可达性和 ADB TCP 端口，未开启临时 Wi-Fi 服务、未并发写分区。
- 10:32:52.833，在 misc 偏移 448 KiB 的一个 4 KiB 块武装唯一请求：`seq=5`、`token=0x4d314233`、`tag=tb375fc-m1b-cp51-device-1`，回读确认其余字节不变。
- 10:32:54.733，候选完整写入并回读匹配后，发出唯一一次重启。10:33:55.529，观察到新的 boot ID、`sys.boot_completed=1` 和 A 槽，约 **60.8 秒**（包含 adb reboot 命令返回前的时间）。
- 实机日志 1166 B，身份、请求 CRC、日志 CRC、UFS 回读和收尾均通过。关键日志为：

```text
gic-return: verified=1 scope=ppi27-icc irq-masked=1
xnu-return reason=0x0000000000000000 code=0x0000000000000000 elr=0x0000000000000000
--- XNU log ---
gic-return-probe: initialization readback failed
```

该代码位置在受限 PPI/ICC 初始化后的回读阶段，说明进入了初始化尝试，但至少一个回读条件不符合预期，触发 panic 公共返回；**不是 reason=2/code=51**。公共物理 return stub 的保存项恢复及回读检查通过，LOS 正常返回。旧失败日志没有记录逐字段值，不能判断到底是 Group、modifier、enable、priority、PMR 还是 IGRPEN1 不符，更不能断言是优先级位数、权限或虚拟化导致。此次不能称为实机 GIC 初始化成功，也没有验证 IRQ。

- 10:33:56.006 开始恢复，10:33:57.753 完成回读：boot_a 为原 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`；完整 misc 与实验前逐字节一致，SHA256 同为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`。实验期间 misc 前 448 KiB、bootctrl 未变，init_boot_a/vbmeta_a 未变。没有切槽、进入 Fastboot 或追加重启，监控正常结束，回退无待办。

#### 仅主机补充逐字段诊断（未进行第二次实机实验）

修改前源码、文档和已有脏路径另存于 `work/evidence/cp51-readback-prechange-20261106-1/`。只修改 `osfmk/arm64/gic_v3_irq.c` 的受限回读块：在 panic 前直接经 loader 日志记录 Group/modifier/enable/priority/PMR/BPR1/IGRPEN1 及 mismatch 位图，**六项原有检查的条件不变**，不绕过失败、不更改初始化写值，不开放中断或后续检查点。

mismatch 位含义：`0x01` Group、`0x02` modifier、`0x04` enable、`0x08` priority、`0x10` PMR、`0x20` IGRPEN1；可组合。BPR1 仅作采样，不新增期望值。该日志只读取原有相关寄存器，不新增设备分区写路径。

实际主机验证：

- `work/logs/cp51-readback-kernel-20261106-1.log`：重新编译链接，封装工具退出 0，无新增编译/链接错误，仅既有 kext symbol-set/export 检查失败。
- `work/logs/m1b-cp51-readback-20261106-1/result.json`：7 项全过，正常 checkpoint 51、GIC 入口恢复、CRC/协议、LOS 返回及测试区外字节均正常；新增日志 mismatch=0。
- `work/logs/m1b-cp51-readback-negative-20261106-1/result.json`：9 项全过。真实 QEMU 控制器完成 XNU 初始化后、回读前，由 GDB 把实际 PPI27 优先级 `0xa0` 改成 `0x80`；新日志精确记录 `mismatch=0x8 ... priority=0x80`，原检查仍拒绝，不到 checkpoint 51；stage0 恢复、CRC 与 LOS 返回通过。这是负向诊断测试，**不是在 QEMU 重现本次实机失败字段或根因**。
- 新实机格式候选离线构建 14 项全过；stage0 二进制与第 1 版相同，仅内嵌 XNU 增加诊断日志，原 LOS Image 未变，footprint 仍为 `0x3258000`。

```text
新载荷 work/artifacts/xnu-gic-readback-20261106-1/payload.bin
SHA256 1f8ad91de6d12be13992f02659ad036e20e7740691bb8444f719c43ad943de5b

新诊断候选 work/artifacts/ufs-link-reset-read-m1b-cp51-20261106-2/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 1d73c8a2a3423f94cb3c850570106cb465cc169346e1004921bec493dd2838ee
```

第 1 版候选及失败证据原样保留，不重复上板。第 2 版尚未写入或实机启动；本次确认仅用于已经结束的那一次实验，不延伸为下一次刷写或重启授权。若用户确认新的一次实验，目标先读取真实 mismatch 位图和各字段，再按相同范围恢复原 boot_a/misc，不放宽检查强行推进。**仍待确认：具体失败字段与根因、实机 checkpoint 51 通过、IRQ/定时中断、checkpoint 21 和实机用户态。**

### 第二次实机诊断：仅 Group 断言失败，Non-secure 视图修复已完成主机验证（2026-11-06，修复版待确认上板）

#### 实机诊断结果与分区恢复

用户确认“继续”后，只对第 2 版诊断候选执行一次实验，SHA256 `1d73c8a2a3423f94cb3c850570106cb465cc169346e1004921bec493dd2838ee`。证据：`work/evidence/ufs-m1b-cp51-device-20261106-2/`；操作日志：`work/logs/cp51-approved-device-run-20261106-2.log`。本轮没有在此之后追加重启。

- 写入前核对原 boot_a、回退镜像、完整候选、A 槽、系统已完成启动、LK/TEE 配对及 misc 尾部为空；按约定记录 USB/WLAN 传输条件，不开启临时服务。
- 10:47:26.913（台北时间），仅在 misc 尾部请求块武装 `seq=6`、`token=0x4d314234`、`tag=tb375fc-m1b-cp51-device-2`，回读核对范围。
- 10:47:28.761，候选写入并回读匹配后发出唯一一次重启；10:48:29.487，新 boot ID、A 槽且 Android 完成启动，约 **60.7 秒**。
- 原始日志及请求身份、CRC/UFS 协议核验通过；实际回读为：

```text
gic-return: verified=1 scope=ppi27-icc irq-masked=1
xnu-return reason=0x0000000000000000 code=0x0000000000000000 elr=0x0000000000000000
gic-return-probe: readback mismatch=0x1 group=0x0 mod=0x0 enable=0x4c00dfff priority=0xa0 pmr=0xf0 bpr=0x3 igrpen=0x1
gic-return-probe: initialization readback failed
```

**只有 Group 检查失败**。enable 中 PPI27 位为 1，priority 为预期 `0xa0`，PMR/IGRPEN1 符合检查；modifier 为 0。不能把 group=0 直接解释为 PPI27 属于 Group0。此轮目标诊断已经采到字段，但 checkpoint 51 仍未通过，原 `summary.json` 的 `passed=false` 保留不改。

10:48:29.973 开始恢复，10:48:31.654 回读完成：boot_a 恢复原哈希 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`；完整 misc 与实验前逐字节相同，SHA256 同为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`。misc 前 448 KiB、bootctrl、init_boot_a/vbmeta_a 未变；无切槽、Fastboot 或追加重启，恢复没有待办。

#### 根因：把安全只读视图当成普通 RW Group 位

核对 Arm 官方 **IHI0069H.b** 的 §12.11.12（GICR_IGROUPR0）、§12.11.14（GICR_IGRPMODR0）与 §4.8.2：GICD_CTLR.DS=0 时，Non-secure 对前两者的访问是 RAZ/WI（读为零、写入忽略）；Secure PPI 的 priority/enable 等 Non-secure 字段同样受 RAZ/WI 限制。本机是 Non-secure EL1 的 Linux/GenieZone 引导环境，已采样 GICD_CTLR=`0x12`，DS=0；旧代码却写 Group 位后要求读到置位，因此形成错误断言。这是软件对寄存器访问视图的错误假设，不是证据显示 priority/enable 写入失败。

官方来源：https://documentation-service.arm.com/static/67eaa4d098aa3c3b6eea7351 。PDF 保存在 `work/evidence/gic-ns-view-host-20261106-1/arm-ihi0069hb.pdf`，SHA256 `1fb7c2ab781241532ede15632aec61d4bc31612757fdccff728ad12450f81ea2`，配套文本仅作检索。网页镜像不作为唯一依据，未为抓取修改浏览器、凭据或搜索配置。

#### 修复范围与保护条件

修改前源码、文档和既有脏路径保存于 `work/evidence/gic-ns-view-prechange-20261106-1/`，不提交或清理其他会话改动。

- `stage0/xnu_boot.c` 为 checkpoint 51 显式发布 `tb375fc,nonsecure-access=1`，表达已知 Linux Image 的 Non-secure EL1 引导契约。内核缺少或收到无效契约时拒绝，不靠读零猜安全状态。
- `gic_v3_irq.c` 在显式 NS 契约下，按 GICD_CTLR.DS 区分两个视图：DS=1 保留原单安全状态 RW Group 配置/检查；DS=0 不写 Group/modifier，保留安全固件分配，要求可见视图仍为 RAZ 的零值。
- NS 的 PPI27 所有权/可用性通过实际 priority/enable 非零写入后的严格回读验证；这些字段若属于 Secure PPI，会对 NS RAZ/WI，从而不能通过既有检查。PMR、IGRPEN1、DAIF、CPU 数、定时器关闭等其他条件不放宽。仍立即返回 checkpoint 51，不开放中断、不继续平台初始化。
- `stage0/gic_return.c` 同样区分 DS=0 的 NS 视图，初始化前检查 Group/modifier 读零，恢复时不再尝试写不可访问的安全分组；DS=1 恢复原 RW Group 快照。NS 的隐藏安全分配从未由这条路径修改，不能把读零比较声称为读出了隐藏的 Secure 分组；恢复核验仍覆盖可见的 PPI/ICC 状态及原控制器约束。

#### 真实双安全状态 QEMU：旧版复现、新版通过与负向保护

没有将 Group 读取替换为假值。使用 `virt,secure=on,virtualization=off,gic-version=3` 的真实 QEMU GIC：GDB 先暂时进入 Secure EL3，为固件夹具配置 GICD `0x32`、GICR Group=`0xffffffff` 及初始优先级，然后恢复原 Non-secure EL1。Secure 读 Group 为 `0xffffffff`，NS 读同一实际寄存器为 `0`、CTLR 为 `0x12`；`fixture-probe.json` 记录该差异。这模拟固件分配，不修改 QEMU 模型或伪造 XNU 的寄存器返回值。

1. **旧版真实复现**：`work/logs/m1b-gic-ns-view-before-20261106-1/result.json`。原第 2 版在上述 NS 环境同样只报 `mismatch=0x1`，priority/enable 正常，却因 Group 断言提前返回；恢复和 LOS 返回正常。此处 `passed=true` 表示“预期失败已复现”，不是旧版达到 checkpoint 51。
2. **新版 NS 正常**：`work/logs/m1b-gic-ns-view-check-20261106-1/nonsecure-normal/result.json`，11 项全过，日志明确 `group-view=nonsecure-raz ds=0 allocation=firmware`，group/mod 为 0、mismatch=0，并达到 `reason=2 code=51`，恢复/CRC/LOS 返回正常。
3. **新版 NS enable 负向检查**：同目录 `nonsecure-enable-mismatch/result.json`，12 项全过。XNU 实际初始化后，通过真实控制器清除 PPI27 enable，原检查精确报 `mismatch=0x4` 并拒绝，不冒充 checkpoint 成功；恢复、CRC 和 LOS 返回通过。这不是放过所有 NS 读回失败。
4. **写范围追踪覆盖内核及 stage0 恢复**：从真实 GIC 初始化入口到物理返回后 `gic_return_verified`，两组均只见 redistributor 停用/priority/enable 偏移 `0x10180/0x1041b/0x10100`，没有 Group/modifier、WAKER、Distributor 或非法写事件；夹具及 LOS 自身操作不在窗口内。SRE 同值写仍不在这些 QEMU trace event 的覆盖内。
5. **单安全状态与回归**：`work/logs/m1b-cp51-ns-view-20261106-1/result.json`（7 项）、`m1b-cp50-ns-view-regression-20261106-1/result.json`（8 项）及 `m1b-hello-ns-view-regression-20261106-1/result.json`（10 项）全部通过。新内核实际重新编译链接成功，仅存在原有 kext symbol-set/export 检查失败，封装工具退出 0。

所有验证到此为主机操作；真实 NS QEMU 覆盖了此前只用单安全状态 QEMU 漏掉的访问语义，但不代替 TB375FC 实机修复验证。临时验证脚本清除，只保留原始日志、夹具参数、结果和校验值。

#### 新的修复候选（第 3 版，未写入）

```text
work/artifacts/xnu-gic-ns-view-20261106-1/payload.bin
SHA256 83640dd0f1ce889629905dc6ed553512ef3b6d86cbe2c21487986311f5abf790

work/artifacts/ufs-link-reset-read-m1b-cp51-20261106-3/boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 420ed693acfed839ea4b09a9ed9bfd5adee2ccea21ed0a13617de547da3488d8
```

离线 14 项检查全过；stage0 为 44312 B，footprint 仍 `0x3258000`，完整 64 MiB boot v4/AVB footer、真实 FDT 页内边界及原 LOS Image 不变检查通过。第 1/2 版证据和镜像保留，不再重复上板。第 3 版尚未写入、未实机启动；当前授权已用于结束的第 2 次实验，**新的单次写入/重启仍需用户确认**。下一次仅验证 checkpoint 51 修复与返回恢复，不继续 IRQ、checkpoint 21 或用户态；成功返回后立即恢复原 boot_a/misc，失配或无法返回时停止，不自动追加重启或切槽。

### checkpoint 51 Non-secure 视图修复版实机通过并恢复原分区（2026-11-06 11:04–11:05，台北时间）

用户确认“可以，继续”后，对第 3 版候选执行唯一一次获准写入/重启。候选 SHA256 `420ed693acfed839ea4b09a9ed9bfd5adee2ccea21ed0a13617de547da3488d8`。没有修改移植源码、重建内核或执行第二次设备启动。

证据目录 `work/evidence/ufs-m1b-cp51-device-20261106-3/`；目标核验 `summary.json`、原始协议解码 `read-result.json`、精确回退 `restoration.json`、执行状态 `status.json`；独立监控日志 `work/logs/cp51-approved-device-run-20261106-3.log`。

- 写入前重新核对完整 64 MiB 候选、回退镜像和当前 boot_a 哈希、A 槽、Android 完成启动、LK/TEE 配对及空的 misc 请求/日志区；保存完整 misc、尾部 64 KiB、boot ID 和相关分区状态，并记录 USB/WLAN 传输条件。没有新启 Wi-Fi 服务或并发写同一分区。
- 11:04:41.985，在 misc 偏移 448 KiB 的单个 4 KiB 请求块武装 `seq=7`、`token=0x4d314235`、`tag=tb375fc-m1b-cp51-device-3`。回读确认其余字节未变。
- 11:04:43.906，完整候选写入 boot_a、回读匹配后发出唯一一次重启。11:05:44.686，观察到新 boot ID、A 槽及 `sys.boot_completed=1`，约 **60.78 秒**（包含 adb reboot 命令返回前的时间）。
- 读取到 644 B EL1 日志，请求身份、请求 CRC、日志 CRC、UFS 内容回读、测试区边界及所有目标条件共 13 项均通过；`summary.passed=true`。关键实机日志：

```text
gic-return: verified=1 scope=ppi27-icc irq-masked=1
xnu-return reason=0x0000000000000002 code=0x0000000000000033 elr=0x0000000000000000
--- XNU log ---
gic-return-probe: group-view=nonsecure-raz ds=0 allocation=firmware
gic-return-probe: readback mismatch=0x0 group=0x0 mod=0x0 enable=0x4c00dfff priority=0xa0 pmr=0xf0 bpr=0x3 igrpen=0x1
gic-return-probe: initialized ppi27=1 irq-masked=1 dist-writes=0
```

这证明第 3 版在本机实际走 DS=0 的 Non-secure Group 视图分支，PPI27/ICC 可验证初始化条件全部通过，明确达到 **checkpoint 51（十六进制 0x33）**，并经公共物理 return stub 完成可见入口状态恢复核验。原第 2 版的 `mismatch=0x1` 已消除，而 priority/enable/PMR/IGRPEN1 等有效检查仍保留；不将 group/mod 读零解释为实际 Secure 分组值。

UFS 初始化 3 条、SCSI 7 条完成，2 条受限日志写入完成，`m1a=consumed-logged-verified`；自有 DMA 列表停用清空，transport IS/doorbell 为 0，复位双请求返回 0、flags=`0xf`，协议与 CRC 回传闭环通过。实验中 misc 前 448 KiB 和 bootctrl 未变。

#### 恢复与当前状态

11:05:45.239 开始回退；11:05:46.885 已完成回读核对：

- boot_a 恢复原哈希 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`。
- 完整 524288 B misc 与实验前逐字节一致，前后 SHA256 同为 `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`。
- init_boot_a 和 vbmeta_a 哈希保持原值，LOS 正常运行于 A 槽；`restoration.passed=true`。
- 独立监控退出 0，`status.json` 无错误、无待恢复项；临时操作脚本已清除，无切槽、Fastboot 或追加重启。当前运行的是实验中链入的 LOS，下次启动使用已经恢复的原 boot_a，不持久安装该实验内核。

#### 证据边界与下一阶段

已完成的是 **单核、DAIF 全屏蔽、虚拟定时器关闭时的受限 PPI27/ICC 初始化 → checkpoint 51 → 可见状态恢复 → 日志 CRC 回传 → LOS**。`dist-writes=0` 是受限代码路径标记；动态写追踪仍仅来自主机 QEMU，不宣称实机具有总线追踪。隐藏的 Secure Group 分配不由该 NS 路径修改，也没有被 NS 读回验证。

**尚未验证实际 IRQ/定时中断、checkpoint 21、完整平台初始化、实机 Darwin 横幅或 hello 用户态**。不能把 enable 位已置位或 IGRPEN1=1 当成中断已经交付，也不解除其他实机检查点的保护。下一阶段先分析实际中断及后续平台路径所需的状态保存/恢复范围；新的设备写入或重启继续单独确认。本轮只执行已经获准的这一次 checkpoint 51 实验，没有自动推进后续检查点。




