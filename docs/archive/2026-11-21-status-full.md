# 当前状态
更新：2026-11-21（Asia/Taipei）。规则见 `AGENTS.md` / `PROJECT-RULES.md`；每轮记录在远端 `work/logs/devloop.tsv`。压缩前全文：[archive/2026-11-14-status-full.md](archive/2026-11-14-status-full.md)，更早：[archive/2026-11-09-status-full.md](archive/2026-11-09-status-full.md)。

## 路线
- 主线 **iPadOS 16.5 / HakiOS（M4）**。iPadOS 27 / UniXNU（M5）2026-11-10 封存，产物和分区内容保留。

## 设备
- TB375FC `HA25JSNJ`，接在 wo4，A 槽 LOS + root；专用开发机，常设授权。
- 原 `boot_a` SHA256 `eaa05f16578fb9c70a7931b87577096509ee4423d11db43b41abfb044e97e2bf`；完整 misc `5506e8defce0d93b1a27fcff5a830d62da67ef4bbcf1e133bd583f1c2666f492`。
- super 授权尾部：16.5 音频/J207 开发系统卷 `tb375fc-m4-audio-j207-tunings-20261116T073344Z`（`b0f9641c…`，含 `/jb`、Metal 链接及J207调音）；前GPU卷 `fe0ee51c…` 保留。回退卷 `96128ed3…`（SSH）、`711cffec…`，用 `--super` 写回。
- `tb_ipados`（sdc83，64 GiB）：MiB 0–14905 是 27 OS/SystemOS（封存）；**16.5 Data 卷 = MiB 16384–57343，40 GiB HFSX**（`tbdata=2`，2026-11-16 由旧卷整块拷贝后在线扩卷，可用 37 GiB；记录 `work/evidence/datavol-20261116/`；重建=把 `work/datavol/data-4g-hfsx.img.gz` 写到 MiB 16384 后跑 `tb375fc-hfs-grow`）；旧 4 GiB 卷仍在 MiB 57344–61439（`tbdata=1` 的旧候选用它，内容停在迁移时）。

## 16.5 已在实机跑通
- **启动**：stage0 + UFS、8 核 SMP、看门狗、UFS HS-G4 只读根。`bin/devloop.py` 一键上板约 70 s，请求一次性消费，意外重启回 LOS。
- **内存**：实机 8 GiB；iPad 候选默认 **7.40 GiB**（额外 9 段，`tbextramem=0` 回退到 4 GiB）。5.5 GiB 按页读写零错，真机完整回归通过；见 [硬件](hardware.md#内存2026-11-20)。
- **系统**：真实 launchd/backboardd/SpringBoard，iPad7,3 16:10 铺满；设置/时钟/相机可用；底边手势（中停进切换器、快速上划回主屏）；开机 logo 比例已修。
- **输入**：NT36532 触控中断，物理 10 指和连续书写；电源/音量键物理验收（[touch](touch.md)、[daily-use](daily-use.md)）。
- **存储**：`/private/var` 持久 HFSX，返回前卸载 error=0；深色模式、主屏布局跨重启保留。
- **电源/显示**：电池读数与充电策略（1500/2000 mA、80/75% 保护、温控）；双背光、亮度条、真正息屏/唤醒。CPU 分级 DVFS，默认 2000/2800/2800 MHz，85/90 °C 降档、100 °C 紧急返回（[performance](performance.md)）。
- **时钟**：MT6685 硬件 RTC 启动校时已通，禁用 Wi-Fi 重启直接取得 UTC，在线主屏/设置与 Metal 冒烟、三轮恢复通过；`kern.tbrtc` 可读启动来源与校正记录（[daily-use](daily-use.md#硬件-rtc-启动校时2026-11-16)，证据 `work/evidence/rtc-20261116/`）。
- **联网/调试**：Wi-Fi 走系统流程（设置选网、钥匙串、wifid 自动加入），HTTPS/Safari、常驻、NTP 已通；wo4 上 `bin/tb375fc-ssh` 经 Wi-Fi SSH；USB 实时内核日志（[wifi](wifi.md)、[debug-channels](debug-channels.md)、[usb-network](usb-network.md)）。
- **GPU**（[gpu](gpu.md)）：MaliMetal → PanVK → Mali-G615 真实合成；持久 shader cache、冷启首帧37 s；双 OVL 零拷贝、DSI FRAME_DONE 翻页（INTID400/444）、Mali JOB 完成中断（618）与100 µs合并、DSI单节拍、CB硬件计时、事件文件同步。**CB fence 已覆盖尚在 CPU 排队的离屏/compute/blit 工作**；旧栈桥已跟随上游启用 Fat LTO/单 codegen，完整相关回归通过。
- **性能现状**：`fb_hz=144`（`CADisplay`/`UIScreen` 实读 144 Hz）、GPU 265–1400 MHz 按负载、CPU 2000/2800/2800 MHz（开机 15 s 起每 5 s 升档，55 s 满频）、**DRAM：DVFSRC 开机启动，下限随 GPU 负载在 4–9 档间切换**；24 手势 **131.40 fps**（有效帧间隔 **136.66 fps**，帧间隔 p50/p95 **6.950 / 6.959 ms**，24 次手势 p95 均 ≤7.10 ms；64 B 行距 + A8 零拷贝 + 重编 4 ms `rwtouch`）。行距改动前 DVFSRC 功耗：空闲 −1126 mA、手势 −1729 mA（LK −1233 / −1692），手势热点峰值 74 °C（[gpu](gpu.md#dram-dvfsrc2026-11-18已设默认)）。

## 当前目标（2026-11-21：144 Hz 已收官，转音频/蓝牙与低功耗）
1. **GPU/SoC 性能（144 Hz 已收官）**：此前 121.53 fps / p95 13.91 ms 卡点已查清非 GPU 或 OS 120 Hz 限制，而是预编译 `rwtouch` 停在 8 ms（125 Hz）致每 7–8 拍空一拍 + 原 DVFS 爬频至 137 s 才满频。重建 4 ms `rwtouch` 并加快 DVFS 爬频后，24 手势全员 p95 降至 **6.96 ms**（[gpu](gpu.md)）。剩余 SoC 项：DRAM 3 档挂死（HRT/低频切换）、深度空闲（参考 buntOS `0191`）、主屏 12 Hz 空闲功耗。
2. **音频/外设**：扬声器已出声（MT6897 AFE DL0→ETDM OUT4→4×AW88394，[audio](audio.md)）。待做：声道/音量细调、麦克风（buntOS `0162/0163`，AIN0）、耳机；**蓝牙** 用 buntOS BEIF `0085–0088/0190` + HakiOS `c36d664` bluetoothd 桥；然后旋转、相机。
3. **GPU 调频**：按负载调频已默认（265–1400 MHz，帧率不变）；省电量未测。

## 冻结 / 待办
- **GCE 首条取指** `irq=0x10`：冻结，DSI 中断翻页已替代（证据 `work/evidence/gce-followup-20261114/`）。
- **文件镜像版本化**：冻结；连续动画下输入最长延期 592 ms，出现可见症状再做。
- **RTC 写回**：现只在启动时读 MT6685；NTP 校时后写回 RTC、设置里改时间写回，按厂商 `rtc-mt6685.c` 的写时间流程补（需在 Wi-Fi/按键 worker 间共享 SWINF2）。
- 长期：SoC 深睡、调度、摄像头 ISP、触控定量延迟。

## 关键位置（wo4 `/root/tb375fc-adb/ipados-port`）
- **默认候选**：`work/artifacts/tb375fc-m4-144hz-default-20261120T170819Z`（boot `84044039…`，root `d2e6736b…`；7.40 GiB、DRAM DVFSRC 4↔9、DVFS 15 s/5 s 爬频、重编 4 ms `rwtouch`、`ipad-quiet.jobs`）。真机验收 `20261120T170843Z`：24 手势 **131.40 fps**（`active_interval_fps` **136.66**，p95 **6.959 ms**）、4 轮文件/GPU、跨重启 Data、峰值 66.2 °C 零降档通过；Metal 冒烟与设置/息屏唤醒由补测 `20261120T172143Z` 通过；证据 `work/evidence/cadence-144hz-default-20261120T170819Z/`。前默认回退：`tb375fc-m4-extramem-rebuild-20261120T040809Z`；4 GiB 回退：`tb375fc-m4-dvfsrc-auto-20261119T120853Z`。
- **GPU 性能候选**：`work/artifacts/tb375fc-m4-gpudvfs-20261116T020206Z`（CB fence、GPU 负载调频 265–1400MHz、2.8GHz CPU；全套回归 `work/evidence/gpu-dvfs-20261116/full/validate/`）。前版 `tb375fc-m4-cbfence-20261114T183908Z`（固定 1400MHz）；旧 Data 插件 `1c9bc16e…`（Fat LTO，备份名 `HakiosMetal.fatlto`）。4轮文件/GPU、票号回绕/离屏、24手势、跨重启Data、主屏/设置/息屏唤醒、卸载400ms/error=0与三条SPI恢复通过；证据 `work/evidence/cb-fence-20261115/lto/validate/`。前版 `tb375fc-m4-ringroom-default-20261114T182330Z` 保留。
- profile `work/variants/ipad-pro-105-16.5-20F66`，root `d2e6736b…`（前版 `d7b8a414…`）。Data 上 PanVK 仍为 `8d4c086d…`，**默认 64 B + A8 插件 `c032fa5f…`**（实机冷启确认；`HakiosMetal.cadence-prev` 回退到 `1b563c9a…`），均在 `/private/var/tb375fc-metal/`。用户态源码 `devices/tb375fc/userland/metal/`，重建用 `bash bin/tb375fc-malimetal-build.sh all`。
- **日用/回退**：背光默认版 `work/artifacts/tb375fc-m4-backlight-default-20261110T155956Z`；SSH 终端版 `tb375fc-m4-resident-ssh-20261110T134124Z`；触控验收版 `tb375fc-m4-touchirq-20261110T144207Z`；iPhone 回退 `tb375fc-m3-darwin-viewport-20261108T072449Z`。常驻构建需 `RC_JOBS=$PWD/devices/tb375fc/tests/ipad-wifi-resident.jobs`。
- **27 封存**：内核 `work/uefi/kernel-public-42656815161/kernel/kernel.macho`；候选 `work/artifacts/unixnu-data2-20261109T165931Z`；Data 种子 `work/ipados27-images/data-seed-42654323756/data.dbr`；公开仓 [billyham07/UniXNU-tb375fc](https://github.com/billyham07/UniXNU-tb375fc)。
