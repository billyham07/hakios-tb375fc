# 设备实验边界

原则：**只防真正会变砖、或必须有人拿着设备才能救回来的操作。** 其余全部放开，让开发循环无人值守地跑。

这台设备是专用开发机（见 `PROJECT-RULES.md` §0），用户已给出常设授权。下面「自由区」内的操作不需要逐次说明或确认。

## 自由区：直接做，可无限循环

| 类别 | 允许的操作 |
| --- | --- |
| boot 分区 | 写 `boot_a` 候选、重启、写回原镜像；每轮都可以 |
| 请求/日志通道 | 主机侧写 misc 分区内 LBA112–127（448–512 KiB）；stage0 写 LUN2 绝对 LBA120–135 |
| 大根卷 | Android 侧 root 用 `bin/tb375fc-mrdump-root.py` 写 `mrdump`（sdc81，LUN2 LBA 31170552–31236087，256 MiB，原内容全零的崩溃转储区）；stage0/XNU 只读它（`--ufs-root-mrdump`）。用户 2026-11-08 批准；Android 崩溃转储可能覆盖它，重写即可 |
| 设备侧写 mrdump / super 尾部 | stage0/XNU 可对 **mrdump 全区**（LUN2 LBA 31170552–31236087）和 **super 未分配尾部**（LUN2 LBA 1492992–2803711）发 WRITE(10)：截图、完整日志、持久化实验。驱动必须用单一范围函数硬性夹紧，越界拒绝并打印。用户 2026-11-08 批准（「是否过度防御」讨论后）；两区写坏只需主机侧重写 |
| 系统卷 | Android 侧 root 用 `bin/tb375fc-mrdump-root.py --super` 写 super（sdc79）未分配的尾部：super 内偏移 4 GiB 起（LUN2 LBA 1492992），最多 5 GiB。脚本先用 lpdump 确认所有逻辑分区都在偏移之前结束、`/metadata/ota/state` 为空，写后回读 sha256；不动 LP 元数据和分区表；XNU 只读。用户 2026-11-08 批准；前提是设备不做 OTA（OTA 会用这片空间） |
| 启动方式 | `adb reboot`、`adb reboot bootloader`、`fastboot flash boot_a <img>`、`fastboot reboot`（本机 LK 不支持 `fastboot boot`） |
| Android 侧读取 | root 读任何分区、`/proc`、`/sys`、dmesg、devmem 读 MMIO、导出 FDT/LK 日志 |
| 裸机 / XNU 内 | 读任何已知外设 MMIO；按参考实现写外设寄存器（显示 OVL/RDMA/DSI 层、keypad、GIC SPI/PPI、timer、WDT、UART、SMP 的 PSCI 调用）；写显示保留区内的 framebuffer |
| PMIC / 充电 | 按本机 LOS 实测或本机厂商驱动已用的电压、电流、充电范围设置；保留温控、回读与返回前恢复。超出该范围仍需确认 |
| 试错 | 打开新 IRQ、新驱动、第二个核；可能导致 hang / panic / 总线错误的试验都可以做——最坏结果是重启，靠下面的恢复链救回来 |
| 内核/系统安全策略 | 关闭或绕过 AMFI、代码签名强制、根卷封印/认证、信任缓存检查、沙盒、entitlement 检查（启动参数、内核补丁、二进制补丁均可）；adhoc/自签；往信任缓存加自定义哈希。用户 2026-11-09 批准 |
| 测试根卷 / 系统卷内容 | 替换、注入、重签、删除卷内任意文件（如用已验证的静态 hello 临时替换 `/sbin/launchd`、放入自己的守护进程）；重新生成后按上面两行写入 mrdump / super 尾部 |
| iPadOS 分区 `tb_ipados` | **sdc83，LUN2 LBA 14393088–31170551，64 GiB**，2026-11-09 用户批准从 userdata 尾部切出（userdata 缩为 44.2 GiB，LBA 2803712–14393087，Android 已恢复出厂一次）。Android 侧 root 任意读写；stage0/XNU 任意读写（同样用单一范围函数夹紧到本分区）。放 iPadOS OS/SystemOS/Data。现用：MiB 0–14905 = 27 OS/SystemOS（封存）；MiB 16384–57343 = 16.5 HFSX Data 卷 40 GiB（`tbdata=2`，XNU `write_permitted()` 只放行 LBA 18587392–29073151）；MiB 57344–61439 = 旧 4 GiB Data 卷（`tbdata=1`，LBA 29073152–30121727，保留作回退） |

GPT 变更记录与回滚：原主/备 GPT（LBA 0–7、31240184–31240191）、新 GPT、计算脚本与 `/data/adb` 备份在远端 `work/evidence/gpt-split-20261109/`。回滚 = Android root 下把 `gpt-primary8.bin`/`gpt-backup8.bin` 写回原位后恢复出厂。

不再要求：每轮单独授权、「一次授权只覆盖一次重启」、失败后停止、恢复六项全部写成报告、证明 MMIO 权限后才允许写、证明 DMA 地址后才允许写 framebuffer、保持 AMFI/根认证开启、只用 Apple 原始签名或原始信任缓存、每个机制都做负向测试。

## 需确认区：可能变砖或需物理接触，先问用户

- 写 preloader、`lk_a/lk_b`、`tee`、`gz`、`vbmeta*`、`init_boot`、`vendor_boot`、`seccfg`、GPT/分区表、RPMB、efuse。
- 写 misc 前 448 KiB（含 bootctrl）、切槽、`fastboot set_active`、重新锁 bootloader。
- 裸机/XNU 内对 UFS 发出**写**命令到 LUN2 LBA120–135、mrdump、super 未分配尾部、`tb_ipados` 以外的任何位置（UFS 读不受限）。
- PMIC 输出电压/电流、电池充电参数超出本机 LOS 实测或本机厂商驱动已用范围；范围内设置属于自由区。
- `userdata` 格式化或 Android 系统分区修改（会破坏 adb root 恢复通道）。

## 恢复链（自动执行，不需确认）

上板脚本负责以下全部步骤，人只在最后一步出现：

1. 上板前备份当前 `boot_a`（已有基线 SHA256 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`）和 misc 尾区。
2. 写候选 → 写请求 → 重启。限时轮等待 ADB（默认 240 s）；`--resident` 轮持续监视 USB 心跳，显式 USB 返回或主机验收结束后才等 ADB。
3. ADB 回来：收日志 → 写回原 `boot_a` 与 misc 尾区 → 回读校验 → 进入下一轮。
4. ADB 没回来但 fastboot 可见：`fastboot flash boot_a <原镜像>` → `fastboot reboot` → 回到步骤 3。
5. 都不可见：等待硬件看门狗复位（候选用 `--wdt N` 构建；stage0 进入 XNU 前武装 TOPRGU）。复位后 stage0 发现请求已消费会直接链回 LOS，实测约 100 s。不带 `--wdt` 的候选一旦挂死就需要人。
6. 仍然失联：**这时才通知用户**需要长按电源键。记录最后状态，不再自动操作设备。

stage0 的请求一次性消费机制保证：任何意外重启都会走回 LOS，而不是反复进入实验内核。这是本机最重要的安全网，保持不变。

## 主机与参考工具

- 上游面向 G85 / 其他机型的整机刷写脚本（`make phone`、`make system-flash`、`xnu-cycle.sh`、`gpt-carve.py` 等）会写分区表或其他分区，不直接运行；需要其中某一步时拆出来按本文件分区判断。
- QEMU 用于快速排除编译/逻辑错误，不替代实机结论；但也不要求每次上板前都跑完全部 QEMU 回归，与改动相关的检查通过即可上板。
