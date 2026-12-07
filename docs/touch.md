# NT36532：中断输入与多指（2026-11-10）

## 实现

- 物理链路：stage0 下载固件 → SPI2 FIFO 读取 64 B 事件 → 固件 ID 1–10 → `/dev/hakios-touch` 的 finger 0–9 → backboardd 虚拟 digitizer → UIKit / Safari。
- 原有解码器和 HakiOS `inject.c:send_touch()` **已经支持 10 指**，本次补实机验收，不另造多指协议。旋转和显示视口映射继续共用原路径。
- 常驻模式默认 `tbtouch_irq=1`；限时模式保持轮询。`tbtouch_irq=0` 可在常驻模式退回轮询。中断处理器只屏蔽、清源、唤醒，不做 SPI 或 HID 操作。
- 本机 FDT `apirq@11ce0000`：GPIO9 的 `mediatek,pins` 为 **(9,3,5,1)**，即 EINT-N `0x11fe0000` bit5；父中断 GIC SPI309 / **INTID341**，level-high。GPIO9 本身按 LOS `NVT-ts` 配成 rising-edge。
- 参考：`work/references/mtk-kernel-modules-6.1/drivers/pinctrl/mediatek/mtk-eint.c` 的 mask/ack/pol/sens/debounce；HakiOS 变体 `userland/src/inject.c` / `rwtouch.c` 的事件桥和重放 ABI；原 SPI 实现参考 `spi-mt65xx.c` / HelioDarwin 0192。
- EINT 父中断被五个实例共享：接管时保存六个 mask word，屏蔽未认领源，仅开启 GPIO9。返回时停触控线程，恢复 mask、polarity、sensitivity、domain、debounce 并回读；GIC 配置/路由由常驻 quiesce 恢复。触控停机超过 2 s 则停喂看门狗。
- **STAT 要在 MASK_SET 前读**：这是 masked status，先屏蔽会读成 0。首轮暴露的问题已修。固件空闲时 GPIO9 也可能保持低，不能据此继续 2 ms 忙轮询；当前空闲后备检查 100 ms、有触点时 16 ms，中断到来立即唤醒；睡前复查计数避免丢唤醒。

源码：`devices/tb375fc/drivers/touch/hakios.tb375fc_touch.c`；停机接入 `drivers/watchdog/hakios.tb375fc_wdt.c`。

## 实机结果

- `20261110T143351Z`：通过 Wi-Fi SSH 重放，**Safari 收到 10 个独立 touch identifier**，双指扩张的距离比到 **3.757**，所有触点均收到 touchend、最终 count=0。原始网页事件在候选 `tb375fc-m4-touchirq-20261110T143241Z/multitouch-events.jsonl`；本轮发现并修正上述 STAT 顺序错误，轮询回退正常。返回时 EINT 恢复 mismatches=0，boot/misc 恢复通过。
- `20261110T143921Z`：真实 EINT_SOFT_SET → GIC → handler → worker **20/20** 次，tests=20、irq_reads=20、fault=0；空闲读取约 10 次/s，原来约 400–500 次/s。返回时 EINT 恢复 mismatches=0，boot/misc 恢复通过。计数记录在该轮 `touch-validation.log`。
- 最终候选：`work/artifacts/tb375fc-m4-touchirq-20261110T144207Z`，证据 `20261110T144257Z`。防丢唤醒修正 + 默认 SSH 的 Wi-Fi jobs：EINT **20/20**；10 秒内 polls **1676→1776**（10 次/s）；Safari 再验双指/10 指/全部释放；HTTPS **200**。锁屏期间 SSH/HTTPS 正常；346 s 主动返回，EINT 恢复 mismatches=0，Data 卸载 error=0（740 ms），boot/misc 恢复通过。系统卷仍为 `/jb` 版 `96128ed3…`，未重写 super。摘要 `work/logs/devloop/20261110T144257Z/touch-summary.json`，截图 tag61/63。
- **物理验收 `20261110T145333Z`**：用户操作，未注入触点/软件中断（tests=0）；**5190 次 GPIO9 中断**、irq_reads=5190、fault=0、SPI timeouts=0，物理解码最多 **10 指**、桥接 6315 条事件。用户在连续书写画布上写字/画线，反馈「没啥问题」；画布双指 562 次 move，cancel=0、缺失起笔=0，最后 count=0。用户随后完成底边快速上划/中停和物理按键步骤，回复「测完」；底边操作阶段（15:02:32 UTC）另有一次 touchcancel，触点全部释放。音量加/减、电源均收到完整 down/up，寄存器位已确认（见 [daily-use](daily-use.md)）。约 588 s 主动返回，EINT 恢复 mismatches=0，Data 卸载 error=0（940 ms），boot/misc 恢复通过。截图 tag81（原测试页）、82（书写）、83（最终界面）；原始网页事件/反馈在 `work/logs/manual-touch-20261110T145333Z/`。
- 测试页已改为**连续书写画布**：多指异色、可清空、可显示原始采样点；直线连接，不平滑或预测。
- **定量触控→显示延迟（`20261203T212407Z`，`touch_lat=1`，Settings 列表 6 轮 `rwtouch zigzag` @ ~143 Hz 输入、144 Hz DSI、`input_thread` `QOS_CLASS_USER_INTERACTIVE`）**：
  - 输入步进：`n=686`，中位 **7.00 ms**（p95 8.46 ms）。
  - 呈像阶段（`n=820` 活跃帧）：`swap_interval` 中位 **8.18 ms**；Mali-G615 渲染完成（`swap_to_gpu_ready`）中位 **4.69 ms**（p95 11.29 ms）；144 Hz DSI 节拍等待（`gpu_ready_to_shown`）中位 **5.42 ms**（p95 6.87 ms）；双 OVL 零拷贝翻页（`shown_to_dsi_done`）中位 **0.01 ms**（10 µs）；`swap_to_dsi_done` 中位 **9.41 ms**（p95 17.36 ms）。
  - 端到端下界（内核投递触控样本 → 下一帧 OVL 扫出完成，`n=672`）：`touch_to_next_swap` 中位 **5.29 ms**，**`touch_to_dsi_done` 中位 13.82 ms（p95 22.45 ms，约 2.0 帧 @ 144 Hz）**。

## 在线验收复现（wo4）

使用带 SSH 的常驻候选，系统卷复用当前 `/jb` 版本；常驻 `ipad-wifi-resident.jobs` 也已默认启动 SSH。平时设备停在 LOS，一轮调试结束后主动返回。

```bash
cd /root/tb375fc-adb/ipados-port
source work/env.sh
TREE=work/variants/ipad-pro-105-16.5-20F66
source "$TREE/xnu-env.sh"
# OUT 是本轮已存在的候选或新的日志目录
xnu-clang -arch arm64 -isysroot "$THEOS/sdks/iPhoneOS16.5.sdk" -O1 \
  -I"$TREE/userland/src" devices/tb375fc/tests/multitouch-replay.c -o "$OUT/multitouch-replay"
work/toolchains/theos/toolchain/linux/iphone/bin/ldid -S "$OUT/multitouch-replay"
# 仅监听 wo4 已有的设备网段，900 s 后退出，不改网络配置
python3 devices/tb375fc/tests/multitouch-server.py \
  devices/tb375fc/tests/multitouch.html "$OUT/multitouch-events.jsonl" > "$OUT/multitouch-server.log" 2>&1 &
scp -O -i work/secrets/tb375fc-ssh/id_ed25519 -o IdentitiesOnly=yes \
  -o UserKnownHostsFile=work/secrets/tb375fc-ssh/known_hosts \
  "$OUT/multitouch-replay" root@192.168.20.70:/var/tmp/multitouch-replay
bin/tb375fc-ssh 'chmod 755 /var/tmp/multitouch-replay; /var/tmp/multitouch-replay status'
bin/tb375fc-ssh '/var/tmp/multitouch-replay irq 20'
bin/tb375fc-ssh '/redwood/bin/app-launch url http://192.168.20.1:8765/'
# 等网页 ready 后重放；网页日志须有 max=10、不同 ids、双指 scale 变化和最终 count=0
bin/tb375fc-ssh '/var/tmp/multitouch-replay pinch 0.08 0.30 800; /var/tmp/multitouch-replay contacts 10'
bin/tb375fc-ssh '/redwood/bin/app-launch shot 61'
python3 bin/tb375fc-usb-control.py return
# LOS 恢复后按 shot tag 筛选本轮截图；环内还可能留着旧轮次其他槽的截图
python3 bin/tb375fc-mrdump-shots.py "$OUT/shots" --all
```

`kern.tbtouch_status` 提供 irqs/tests/fault/polls/waits/irq_reads/frames/events/max_contacts 等计数；`kern.tbtouch_irq_test=1` 走真实 EINT 软件触发。重放绕过物理解码器，因此物理 `max_contacts` 不会随注入增加。测试程序用 C API 访问这些 sysctl，不依赖系统卷里另有 `sysctl` 命令。`/var/tmp` 中的工具每次启动后重新部署。
