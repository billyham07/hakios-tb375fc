# 项目目标与路线

## 总目标

在 Lenovo TB375FC（MT8792/MT6897）上运行自编译 XNU 与 Darwin 用户态。「屏幕上有可交互的 Darwin 用户态」已完成首轮验收；长期目标仍是 **iPadOS 布局与逐步可日用**。

**当前主线（2026-11-10 起）**：完善 **iPadOS 16.5 / HakiOS（M4）** 硬件适配与体验。**iPadOS 27 / UniXNU（M5）已封存**——产物与 `tb_ipados` 内容保留，不并行推进体验；需要全面屏原生手势或更新系统时再解冻。

路径：**大量复用上游 XNU 移植（HakiOS MTK / HelioDarwin / ios-sweet / UniXNU）和 MT6897 厂商 Linux 驱动**，本机负责适配与缺失能力。按能力逐项移植并在真机验收，持续补齐日用体验。

衡量进度只看一件事：**真机上多了什么能跑起来的东西。** 文档页数、审计数量、checkpoint 数量都不算。

## 已有基础（实机验证过）

- stage0 链式 loader、boot v4 打包、UFS misc 尾区请求/日志通道、一次性请求消费、返回 LOS。
- XNU 普通 rtclock、GIC 限定路径、Darwin 横幅、RAM disk PID1 hello、8 秒定时返回。
- MT6897 最小 defconfig；M2a 只读 UFS BSD 块设备（固定 4 KiB）。
- M2c：APFS 内存根 + PID1 实机通过（SIGBUS 根因是 PID1 `_start` 未对齐 SP，已修）。
- M2b：物理音量减 down/up 实机进入 PID1（2026-11-07）。
- 显示：stage0 写 framebuffer 可见；XNU 文本控制台整屏显示（2026-11-07）。

## M0：无人值守开发循环（2026-11-07 已完成）

没有它，每一轮都要人参与，后面所有里程碑都会慢。交付物：

1. **参考仓落地**：按 `references.md` 的固定提交把 6 个上游仓克隆到远端 `work/references/`，写 `work/references/lock.json`。
2. **一键上板脚本 `bin/devloop.sh <候选>`**：备份 → 写 boot_a → 写请求 → 重启 → 等待 → 收 xnu.log → 恢复 → 回读 → 追加 `work/logs/devloop.tsv`。无交互提示；失败按 `experiment-policy.md` 恢复链自动处理。复用已有 `ipados-stage0-device.sh` / `ipados-misc-request.py` 和以往 operator 脚本里已验证的 dd/引号写法。
3. **hang 自救**：
   - 在 wo4 装 `fastboot`（Android platform-tools），实测本机 LK 是否支持 `fastboot boot`；支持则后续候选优先 RAM 启动，免去写/恢复 boot_a。
   - stage0 进入 XNU 前武装 MTK TOPRGU 看门狗（地址从本机 FDT `mediatek,mt6897-wdt` 取；参考 MT6897 厂商 Linux `mtk_wdt` 与 HakiOS mtkloader），XNU 正常返回前解除。
4. **崩溃信息完整导出**：用户态 fault 打印 ESR/FAR/ELR/PC，内核 panic 全文进 misc 日志；stage0 每个准入拒绝打印具体谓词与寄存器值。

验收：连续 3 轮无人干预上板（含一轮故意 hang 的候选）都能自动回到 LOS 并留下日志。**已通过**（devloop `20261107T125543Z`/`125659Z`/`125913Z`）。实测：本机 LK 不支持 `fastboot boot`；fastboot 下载约 320 KB/s（64 MiB 约 3.5 分钟），仅作兜底。

## M1：把已有两个失败修通（2026-11-07 已完成）

- **M2c PID1 SIGBUS（已完成）**：fault 报告给出 `EXC_ARM_SP_ALIGN`，按 HakiOS `libmini/start.S` 在 `_start` 对齐 SP，实机 PID1 hello + 文件读 + 拒写通过。
- **M2b 按键**：打印拒绝谓词，对照新 HakiOS MTK `redwood_mtkkeys.c`、HelioDarwin keypad 补丁、厂商 `mtk-kpd.c`，先修到准入通过、驱动能读到空闲态并正常返回（无人可完成）；物理 down/up 需要有人按一次键，攒到和 M2 显示可见性一起请用户配合。

## M2：屏幕出图（2026-11-07 已完成）

- 直接按参考实现做：HakiOS MTK `mtkloader/mtkloader.c display_find()` 取 OVL 当前层地址，HelioDarwin `x676c/shim/display.*` 的层选择思路，写白块/测试图到当前扫描的 framebuffer。不再要求先证明 GZ Stage-2 权限——写不进去会 fault/hang，靠 M0 恢复链兜底，日志会告诉我们。
- 第一步：stage0 写测试图并停留 N 秒再返回；第二步：XNU framebuffer console（参考 UniXNU `GopFramebuffer`、ios-sweet 软件 framebuffer）。
- 可见性需要人看一眼或摄像头：攒几个候选，请用户看一次；或在 wo4 接 USB 摄像头对准屏幕，自动拍照存证。

## M3：之后按收益排序

1. ~~物理 UFS 只读根~~（2026-11-08 完成：APFS 根放在 boot_a 零填充区，`rd=tbufs0`；更大的根放 mrdump，最大 256 MiB，用户已批准）。
2. ~~SMP~~（2026-11-08 完成：8 核（4×A510 + 4×A715）经 PSCI smc 上线，返回前自行下线，stage0 `--smp 8`）。后续可做大小核区分调度。
3. ~~触控（Novatek SPI2）、HID 事件服务~~（内核探针已通过；2026-11-08 经 HakiOS backboardd 输入桥完成真实单指点击/滑动与固定横屏坐标验收）。2026-11-10 常驻 EINT/GIC 唤醒、Safari 10 指链路和物理 10 指/连续书写验收通过（`20261110T145333Z`，5190 次真实中断、零错误，见 [touch](touch.md)）；后续定量延迟、原生 HID user client 与自动旋转。
4. Wi-Fi（hakios-mt6768 gen4m `redwood_mtkwifi.c`；mt6897 源码与分阶段计划见 [wifi](wifi.md)）。
5. **可交互 Darwin 主屏已实机验收（2026-11-08）**：HakiOS iOS 16.5 的 launchd/backboardd/SpringBoard，系统卷在 super 未分配尾部；独立晚期 framebuffer 映射解决首帧挂死，保持比例居中显示与输入视口反变换解决拉伸、点位偏差。300 s 实机正常返回，用户照片及确认覆盖主屏显示、单指点击和滑动（devloop `20261108T073545Z`）。该已验收基线是 iPhone 竖屏布局、USB 右侧横放，保留作回退；独立 iPadOS 候选和后续目标见 M4。

## M4：独立 iPadOS 16.5（当前主线，2026-11-10 起）

用户于 2026-11-10 决定封存 27、继续完善本线。目标：在已验收的 iPad7,3 / 20F66 可交互主屏之上，尽快补齐手势与阻塞「可用」的能力。

0. ~~手势澄清~~（2026-11-10 完成，注入输入）：拖到中部停住 → App Switcher，快速上划/拖到顶 → 回主屏（`20261109T181832Z`/`184204Z`/`185008Z`，带标签前后截图）。同日修好开机 logo 被压扁（ProgressUI 竖屏布局配横屏 framebuffer，`libhakios.dylib` 内交换显示尺寸）。用户于 `20261110T145333Z` 完成底边快速上划/中停物理操作步骤。
1. **iPadOS 16.5 / 20F66 独立 profile**：A10X iPad Pro 10.5（iPad7,3），不覆盖已验收 iPhone 源码/根卷/候选。用真实 BuildManifest 选镜像和 j207ap 身份；iPad 缓存重排后，只有库 UUID 一致才按段位置重定位兼容层地址，再重编译，不盲用 iPhone 私有地址。入口：`bin/ipados-tb375fc-ipad-profile.py`。**已有可跑候选**（appdiag / touch / edge）。
2. **应用可用性与稳定性**：自动启动时钟、相机、电池设置，收信号/异常栈与进程状态；修实际失败，不把进程存在等同界面正常。扩大应用覆盖，做长时、反复启动和内存压力测试。
3. **减少人工调试**：当前先用 RC_JOBS、签名 `app-launch`、触控重放和持久化日志。实时终端后续基于已通的 Wi-Fi 补 shell/SSH；USB 保留实时日志和开发控制端点。**2026-11-10：XNU 内 EP0 设备已在主机以 480 Mbps 枚举**（`20261109T203147Z`，见 [usb-network](usb-network.md)）；同日 PIO bulk 回环和实时内核日志流也已通（`210929Z`）；**2026-11-10 用户定为 Wi-Fi 联网，CDC-ECM/NCM 不做**，USB 只作日志通道。现状/验收见 [调试通道](debug-channels.md)。
4. **电源与基本硬件**：~~MM8013 真实电池数据~~、~~按键~~、~~双背光/系统亮度条/息屏唤醒~~（2026-11-10 已通，10 轮锁屏/唤醒、持续息屏 SSH/HTTPS；见 [daily-use](daily-use.md)）、音频、蓝牙；**原生 Wi-Fi 上网已实机通过**（mt6897 CONNSYS / CONNAC2x，WPA2、DHCP、DNS、HTTP/HTTPS、Safari，见 [wifi](wifi.md)），重连/常驻、Data 凭据与 NTP 已接入（见 [wifi](wifi.md)）；硬件 RTC 启动校时已通（2026-11-16，MT6685 SID 9，禁用 Wi-Fi 启动 UTC，见 [daily-use](daily-use.md#硬件-rtc-启动校时2026-11-16)）；后续扩大长时稳定覆盖；真实摄像头需要本机传感器/ISP 驱动，不能靠换 iPad 镜像解决。PMIC/充电在本机 LOS 或厂商驱动已用范围内直接迭代，超范围按实验边界确认。
5. **平板体验与性能**：布局/缩放、真实触控、多指、旋转；**GPU G5 已在 16.5 实机画出主屏和设置（2026-11-11）**：MaliMetal → PanVK → Mali-G615，Metal/AIR/IOSurface 自测通过，见 [gpu](gpu.md)。**G6 第一阶段已接入（2026-11-12）**：持久缓存将冷启动首帧 261 → 37 s，真实 Mali 显示 fence、作业末尾缓存清理、760 MHz / 温控选档和帧率测量已上板（见 [gpu](gpu.md)）。**2026-11-13 双 OVL 零拷贝已通**：提前预留连续 IOSurface、Mali/OVL 共用物理页，主屏/设置及锁屏唤醒通过（GPU 开发候选，见 [gpu](gpu.md)）。150 次手势长负载通过，53.72 fps、kernel 51.65%→18.52%。**review 接续已修复 Data 返回卸载阻塞**（Mali 文件页识别 weak 空桩造成长期 pin；接入上游真实实现后 700 ms/error=0），四块连续预留已拆为不可逐出池，多应用/表面扰动长测通过。**第二次 review 接续** 又复现并修复普通/预留 IOSurface 的原分配引用缺口（只持有新建 VA 描述符不能阻止缓存复用）；4 个导入对象/192 个替代表面、8 次应用启动、60 次手势和冷启动 UI/干净卸载通过。文件快照已加 VM 属性和累计统计，本轮均无可写/共享标志；显示回退已拆原因，physical/boundary 均 0。**第三次 review 接续** 实机确认只读文件导入有全局写入者，并用子进程 pwrite 的 CSF 命令复现旧快照。实验 `tbmali_host_refresh=1` 已通过 32 次 GPU 更新与原 VA 复用，但每提交全量刷新约 33 fps，逐页比较更慢，未默认启用。默认快路径复验 **53.80 fps**、IOSurface 引用/应用/UI/干净 Data 卸载通过；新用例 `tests/host-file-refresh.c`。**第四次 review 接续**：事件同步已默认启用，VFS 写入代数 + ABI2 PanVK 批次边界 + 旧 GPU 读者隔离，避免旧输入和批次内等待死锁；112 次 GPU pwrite/mmap/VA 复用/不等 fence 用例通过，48 次手势 53.22/53.13 fps、冷启动 52.86 fps，Metal/UI/跨重启/干净卸载通过。**第五/六次接续**：真实跨批次先等后发信号已复现并改为非阻塞；UBC 生命周期成对计数、VFS/UBC 净补丁、独立定时与显示 fence 完成补刷均已接入。新增无提交镜像回读和忙读者隔离用例，10 轮文件/GPU 回归、120 次手势 **53.71/53.32/53.69 fps**、跨重启 Data、主屏/设置/息屏/唤醒通过；最终 Data **380 ms/error=0**。无新提交追更新最慢 **11.414 ms**，持续动画仍有 **572 ms** 历史延期；严格时限要版本化资源，继续保留年龄观测。**硬件显示同步已接续**：451/579 实测持续产生约 144 Hz 帧事件；GCE 首条取指仍报 0x10，转用厂商 DSI **FRAME_DONE bit4 / INTID400、444**，在各侧 ISR 提交 OVL，替掉 100 µs 软件轮询。修复 GIC 解绑丢失恢复快照；长测/冷验 10 轮文件/GPU、72 次手势 **53.39/53.65 fps**、UI/跨重启/干净 Data 通过，冷验 3984 次直扫、IRQ/回读错误 0，退出 SPI 恢复 mismatch=0。当前候选 `tb375fc-m4-dsi-irq-20261113T130120Z`（仅追加退出日志镜像后复验），**Mali通知合并、DSI单节拍与硬件CB计时（2026-11-14）**已通。原厂1013MHz性能档三次冷验GPU约11ms、SwapEnd→翻页均值约14ms/p95约20ms（760MHz基线20.47/43.80ms），窗口54–55fps；760MHz默认持续档保留。正式16轮文件/GPU、96次手势和UI/干净卸载通过，进度探针已按Group.serial隔离生命周期；当前性能候选 `tb375fc-m4-gpu-cb-validated-20261113T185840Z`，Data400ms/error=0、三条SPI恢复正常。下一步约5.2ms编码重放、6/10-pass重CB与性能档长时功耗；GCE查固件取指，输入延期历史最大592ms。**2026-11-21 144 Hz 收官**：此前 121 fps 天花板来自预编译 `rwtouch` 的 8 ms 触摸节拍与 DVFS 爬频过慢，修正后 24 手势 131.4 fps、帧间隔 p95 6.96 ms（[gpu](gpu.md)）；性能线转低功耗/深度空闲。
6. **可日用验收**：可靠持久化数据、常用应用和联网、稳定输入/显示/音频、电源与热稳定、崩溃恢复；XNU 写 mrdump / super 尾部 / `tb_ipados` 在自由区，只有写这些区域之外或格式化 userdata 才按实验边界确认。`/private/var` 已持久（2026-11-10，`tb_ipados` 内 HFSX 卷，见 status）；电池/充电、Wi-Fi 上网已通；继续补在线终端、联网长时稳定、音频/摄像头等。

不必严格串行：一条线卡住 5 轮无新信息就切到另一条，回头再来。

## M5：UniXNU + iPadOS 27（已封存，2026-11-10）

用户曾于 2026-11-09 主攻本线（全面屏手势）。**2026-11-10 起封存**：不再排体验迭代；内核、候选、Data 种子、`tb_ipados` 镜像与公开仓保留。解冻条件：明确要继续 27，或 16.5 路线证明手势/日用不够再评估。封存指针见 `docs/status.md`「关键位置」。

以下为封存时的已完成记录（原文保留，便于解冻）：

1. ~~MT6897 UEFI 到 UniXNU 菜单~~（2026-11-08 完成，用户目视确认，devloop `20261108T103957Z`）：`bin/tb375fc-uefi-port.py` 从 TB365FC（MT6835）派生 `MT6897Pkg`/`tb375fcPkg`；`bin/tb375fc-uefi-build.sh` 构建 FD 并打包 stage0（`STAGE0_UEFI`：清屏关 alpha → FD 到 `0x130000000` → 按 LK 模式位武装看门狗 → 跳转）。UEFI 不关看门狗，到时复位回 LOS，安全网不变。
2. ~~UEFI 可观测~~（2026-11-08 完成，devloop `20261108T104829Z`）：`devices/tb375fc/uefi/Tb375fcDiagDxe` 复用 XNU 驱动已验证的 UFS 接管写法（只许写 mrdump），喂狗 180 s 后停喂；每 15 s 写 1/4 缩放截图（PWM-G1 下每张约 2.2 s）、每 5 s 写 Advanced Logger 全文。193 次写 0 错误；`tb375fc-mrdump-shots.py OUT --all --uefi-log` 拉回。日志显示菜单 app 约 50 s 退出、BDS 无可启动项（尚无 XNU 载荷）、SMBIOS 32 位表因无 4 GiB 以下内存分配失败（暂不影响）。
3. 按键（本机 keypad `0x1c00e000`，参照 `mtk-kpd.c`）与 PMIC wrapper 核实。
4. UniXNU 设备仓 `UniXNU-tb375fc`：board.toml、DTS、ADT；xnu-12377 arm64e 内核在本机进到早期打印（先验证 A510/A715 PAC 与 GZ 下 EL1 的兼容性）。
   - 2026-11-08 进展：本地 `UniXNU-mt6897-common`/`UniXNU-tb375fc`（源在 `devices/tb375fc/unixnu/`，bootstrap defconfig，27.0.1 profile）可 `status`/`fetch`/`ipsw fetch`；加了 SoC 补丁 `platform-power-hook.patch`（27 的 OS 补丁依赖 sheng 的 bsd_init 钩子，本机编译期关闭）；`prepare-xnu-source.py` 的 GitHub 原始文件下载在 wo4 不稳，改为本地 git（`bin/tb375fc-unixnu-local-fetch.py`、`UNIXNU_XNU_GIT`）。
   - **2026-11-08 内核交接实机通过**：iPadOS 27.0.1 内核在私有仓库 `billyham07/tb375fc-unixnu`（UniXNU + 设备分支 `device`）的 GitHub macOS runner 上构建（run 42481112297：bootstrap defconfig；source corecrypto、ArmDT/ArmCpu、libpthread、fileset 参照、`build-tb375fc-stubs.py`；sheng 12377 核心 + uke GOP 控制台补丁；chained fixups；bootstrap 阶段关闭 sheng 显示/HID 回归策略）。内核只以私有 artifact 回传（含 Apple kext，不公开）。`unixnu build payload` 在 wo4 生成 192 MiB FAT，`tb375fc-uefi-build.sh` 用 LZMA+`TBLZ` 压到 18.7 MiB，stage0 复制到 `0x200000000`，`BootRamdiskDxe` 解压发布；UniXNU 菜单默认 `xnu`，DarwinBoot 交接（kernel pa `0x131604000`，video `0xFD647000` 2944×1840，EL1）。`Tb375fcDiagDxe` 曾在 ExitBootServices 时存最后截图与全文日志（devloop `20261108T133551Z`；后证实会致半数交接失败，已关闭，见下）。内核之后约 30 s 看门狗复位。
   - **2026-11-08 内核观测与 bsd_init 走通**：用户提供 mrdump 记录模块 `package/Tb375fcDiag.c/.h/.md`；接入为 `Tb375fcDiagGlue.c` + `tb375fc-diag-hooks.patch`（`boot_progress_*` 钩子在 DEVELOPMENT 内核里改接记录模块，`_cnputc` 旁路、两个 panic 点），stubs 归档一起编。按记录依次修：`arm_vm_init.c:1107` 连续映射提示断言 → `use_contiguous_hint=0`；`IOKitInitializeTime` 等 IORTC 30 s 期间被看门狗复位 → 适配层喂 TOPRGU 120 s（只写重启键）；`AMFI: No PMGR?` → ADT `/defaults` `vmm-present=1`；`_unsafe_kernel_text_initialized` → ADT `/chosen` `kernel-ctrr-to-be-enabled=0`（后三项照 sheng/uke 24A446）。现停在 `setconf` 后 `Failed to mount root device`（93.6 s，devloop `20261108T171633Z`）。
   - **2026-11-08 “整轮无日志”根因：UEFI ExitBootServices 里的长操作。** 自 `20261108T161322Z` 起 16 次里 7 次无任何内核日志、147.5 s 回 LOS。适配层改为从 `arm_vm_init` 起每阶段喂狗作面包屑，失败轮仍是 147.5 s（内核未到 `arm_vm_init`）；用户四张照片中失败轮在绿条之后出现 UEFI 自己的 `Synchronous Exception at 0x1F2891A60` / `Recursive exception occurred while dumping the CPU state`，该地址位于 SetupBrowser 与 DarwinBoot 映像之间的非代码区。Mu `CoreExitBootServices` 在内存表已终止、CPU 中断仍开着时调用退出回调，而 `Tb375fcDiagDxe` 在其中截图写盘约 2.2 s。关掉该记录（`EBS_FINAL_RECORD 0`）后 6/6 次都进内核并走到根挂载 panic（`20261108T175749Z`–`181848Z`，偶然概率约 1.5%）。具体出错路径未定位；规则：ExitBootServices 回调只做短、无分配的操作。
   - **2026-11-09 printf/IOLog 记录已实机补齐**：`tb375fc-msgbuf-tap.patch` 在 msgbuf 写入端补采，console/msgbuf 独立尾部共用原 TBKL 双槽（参考 UniXNU-uke `UkeLastLog.c`）。私有构建 `42572217779`、devloop `20261109T062720Z` 通过：两槽 CRC 有效、写错误/锁竞争丢弃均为 0，收到 `Waiting on … IOMedia/UUID` 与 `Still waiting for root device`，panic 后看门狗恢复 LOS、分区恢复通过。当前根卷选择 UUID `2F8E6EED-68D5-4261-B8A3-12571BAA2DD4`。
   - **2026-11-09 物理 UFS/APFS 恢复根挂载实机通过**：公开 CI `42579919055` 内核，旧 M2c 卷首轮触发 spaceman 检查；换 24A446 IPSW 的真实 232 MiB RestoreRamDisk 原始 APFS 后，devloop `20261109T080634Z` 按真实 UUID 发布并选中 `disk1s1`，出现 `mount-complete` 与 `vfs_mountroot mounted`，随后停在 `rootvp not authenticated after mounting`。日志双槽有效、写错误/锁竞争丢弃为 0，设备与 boot_a/misc 恢复通过。这是物理 UFS 上的恢复卷，不是完整 27 系统卷或 launchd 验收。
   - **2026-11-09 根认证正反向实机通过**：公开源码 `59f47a8` / 加密 CI `42588243189`，VerifiedRoot 验完整签名/哈希表与每次 4 KiB 读，策略先复制只读；实际 mounted dev_t 必须等于 rootdev，唯一只读 IOMedia 的 UUID/祖先必须匹配已验 UFS。`090705Z` 保留 Apple autherr 80 而 owner=1；`091331Z` 正确签名但错 UUID 拒绝，`091729Z` 物理坏块拒绝且原卷已恢复，`094112Z` 坏 RSA 签名拒绝。所有轮次恢复 boot_a/misc、双槽有效、记录 errors/dropped=0；私钥不入仓或 CI。
   - **2026-11-09 原始信任缓存使 launchd 进程签名检查通过**：RestoreTrustCache v1 不能直接供现有 v2-only DarwinBoot，未转换或放宽校验；复用同版未修改 v2 Static/System 模块并核对 BuildManifest 摘要。`092948Z` 到 `launchd[1] exec process signature accepted`，无已记录 panic、276.7 s 回 LOS；没有 EL0/系统调用证据，不能宣称 PID1 已运行。当前正向候选 `work/artifacts/unixnu-rootauth-static-tc-20261109T092904Z/uefi/offline-stage0`。
   - 下一步：用定向 PID1/dyld EL0、系统调用和等待点观测确认 exec 后状态（CoreAnalytics 定时消息会淹没 msgbuf 尾部），诊断启动按上游 UniXNU 加 `amfi_get_out_of_my_way=1`；可先用已验证的静态 hello 临时替换 `/sbin/launchd` 拿首条 EL0 证据，再换回真实 launchd 看停在哪。owner 根认证可继续用，挡路就关（`PROJECT-RULES.md` §6）。随后准备完整 27 OS/SystemOS/Data；super 授权尾部仅 5 GiB，先量展开镜像尺寸再决定承载方式。后续仍需内核画屏、IORTC 与其他驱动。
   - **2026-11-09 构建缓存已验收**：私有 macOS runner 缓存编译记录、生成头文件、RELEASE 对照内核和固定 IPSW 的 kernelcache；同输入热构建 3 m 07 s，package 文档回退 2 m 57 s，均未重跑 bootstrap，产物 SHA256 与冷构建一致。详见下文 M5 待办完成项。
   - 修过的坑：UEFI 栈移出早期映射范围不启动；原始载荷窗口把残留 DRAM 当 FAT 发布致 DXE 挂死（改为只认 TBLZ/XNUZ，诊断驱动进 APRIORI）；LZMA 库需 DXE 版 ExtractGuidedSectionLib；`PublishEmbeddedPayload` 自带 XNUZ 预检查。
   - **runner 构建缓存已完成（2026-11-09）**：私有仓 `main` 的 `.github/workflows/macos.yml` 在构建前后恢复/保存补丁后 XNU、`xnu-inputs.json`、编译记录、生成的 `Kernel.framework` 头文件与 RELEASE 对照内核；prelink 的 kernelcache 单独按 IPSW build/pin 缓存并复核 SHA256。精确键覆盖源码、profile/defconfig、构建脚本、Xcode 及 pre_build；兼容前缀允许 package/普通脚本改动复用底层编译输入，补丁改动仍全量重建。只在校验通过且 prelink 成功后保存，不在公开仓启用。
   - 验收：冷构建 `42567209014`（8 m 28 s）；同输入精确命中 `42568074789`（3 m 07 s）；非内核 package 文档改动 `42568478432`（2 m 57 s，从兼容前缀恢复，未跑 bootstrap 或重编 RELEASE 对照内核）。两轮热构建最终 `kernel.macho` SHA256 均与冷构建一致（`bcc9b34b…85d8f9`）。实际 kernel 步骤仍约 2 分钟，主要耗时为必要归档编译、prelink 和源码/子模块准备；改 XNU 补丁仍需全量编译。
   - 已解决的卡点（改走 macOS runner）：arm64e 内核的 XNU 头文件需要 Apple clang 的四参数 `__ptrauth`；UniXNU Linux 工具链（上游 LLVM）只支持 1–3 参数，`kernel.py` 也注明 Linux 路径只面向 arm64/iOS 17。26/27 需 macOS + Xcode（本地 Mac 或 GitHub macOS runner），或自建带 arm64e 指针认证扩展的 clang（swiftlang/llvm-project）。
5. 把 16.5 线已验证的驱动（UFS HS-G4、NT36532 触控、显示视口、看门狗、8 核）改写成 UniXNU 组件，到 iPadOS 27 主屏。

