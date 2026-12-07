# 项目目标与路线

压缩前全文：[archive/2026-11-21-roadmap-full.md](archive/2026-11-21-roadmap-full.md)。当前进度与下一步只看 [status](status.md)。

## 总目标

在 Lenovo TB375FC（MT8792/MT6897）上运行自编译 XNU 与 iPadOS 用户态，逐步做到可日用。路径：大量复用上游 XNU 移植（HakiOS MTK / HelioDarwin / ios-sweet / UniXNU）和 MT6897 厂商 Linux / 同机 Linux（buntOS）驱动，本机只做适配和缺失能力，按能力逐项在真机验收。

衡量进度只看一件事：**真机上多了什么能跑起来的东西。**

## 里程碑

| | 内容 | 状态 |
|---|---|---|
| M0 | 无人值守开发循环：`bin/devloop.py` 一键上板/恢复、看门狗自救、崩溃信息导出 | 2026-11-07 完成 |
| M1 | 修通 PID1 SIGBUS（`_start` 对齐 SP）与按键准入 | 2026-11-07 完成 |
| M2 | 屏幕出图：stage0 写 framebuffer、XNU 文本控制台 | 2026-11-07 完成 |
| M3 | UFS 只读根、8 核 SMP、NT36532 触控、iPhone 布局可交互主屏（`20261108T073545Z`） | 2026-11-08 完成，iPhone 版保留作回退 |
| **M4** | **独立 iPadOS 16.5 / 20F66（iPad7,3）**，当前主线 | 进行中，见下 |
| M5 | UniXNU + iPadOS 27 | 2026-11-10 封存，见下 |

## M4：iPadOS 16.5（当前主线）

已通（细节见各专题）：iPad profile（`bin/ipados-tb375fc-ipad-profile.py`）、底边手势、物理 10 指触控（[touch](touch.md)）、持久 Data（40 GiB HFSX）、电池/充电/按键/双背光/息屏唤醒、硬件 RTC（[daily-use](daily-use.md)）、原生 Wi-Fi 与系统选网、SSH、USB 实时日志（[wifi](wifi.md)、[debug-channels](debug-channels.md)）、CPU/GPU/DRAM 调频与温控（[performance](performance.md)）、Mali-G615 GPU 合成与 144 Hz 显示（[gpu](gpu.md)）、扬声器（[audio](audio.md)）、7.40 GiB 内存（[hardware](hardware.md)）。

后续能力按 status 当前目标排序推进：低功耗与温控 → 自动旋转 → 音频（麦克风/耳机/细调）→ 蓝牙；长期：相机 ISP、SoC 调度、触控定量延迟、应用覆盖与长时稳定。可日用验收 = 可靠持久数据、常用应用和联网、稳定输入/显示/音频、电源与热稳定、崩溃恢复。

不必严格串行：一条线 5 轮无新信息就切到另一条，回头再来。

## M5：UniXNU + iPadOS 27（2026-11-10 封存）

封存时已做到：MT6897 UEFI 进 UniXNU 菜单并可观测；27.0.1 内核在私有 macOS runner 构建（arm64e 需 Apple clang，构建缓存热构建约 3 分钟）；物理 UFS APFS 根挂载、owner 根认证正反向、原始信任缓存使 `launchd` 签名检查通过，停在 PID1 之后的 EL0 证据。解冻时先按上游 UniXNU 加 `amfi_get_out_of_my_way=1`，用静态 hello 替换 `/sbin/launchd` 拿首条 EL0 证据；ExitBootServices 回调只做短、无分配操作（长操作曾致半数交接失败）。封存指针见 status「关键位置」，过程全文见归档。
