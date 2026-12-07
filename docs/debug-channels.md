# 设备调试通道

## 当前可用

- **构建默认运行基线（2026-11-10）**：`ipados-tb375fc-m3-darwin-build.py` 默认带持久 Data、USB 日志/控制、CPU 提频与背光；`--network` 带本机 Wi-Fi 参数，`--resident --network` 默认启动 Data 联网服务和 SSH jobs。`--args` 按键覆盖默认项，不再丢失整组配置；每个候选的 `boot-args.txt` 和 payload 保存最终参数。首次背光轮 `20261110T153822Z` 漏传旧候选的 USB/Wi-Fi/Data 参数，导致通道未开启；用户确认 iPadOS 仍运行并强制重启，分区已恢复（`recovery.json`），不是 USB 驱动故障。

- **在线终端：SSH over Wi-Fi（2026-11-10，`20261110T134446Z`）**：在 wo4 上执行 `bin/tb375fc-ssh` 进入交互式 root shell（pty，zsh），也可以 `bin/tb375fc-ssh <命令>` 只跑一条；scp/sftp 都能用。设备 `192.168.20.70` 就在 wo4 的 eth1 网段（192.168.20.1 是 AS9808 网关）。
  - **组成**：沿用 HakiOS 的做法（`userland/rc.jobs.ssh`）。用变体的 `tools/mk-jb.sh` 下载 Procursus rootless bootstrap 和 OpenSSH 9.7p1 到 `work/variants/ipad-pro-105-16.5-20F66/jb/`，约 130 MB，`/jb` 随系统卷带入，init 开机时挂到 `/var/jb`。jobs 是 `devices/tb375fc/tests/ipad-ssh-resident.jobs`，依次执行 `prep.sh`、启动 `sshd -D`、等待 en0 拿到地址。
  - **密钥**：客户端私钥在 wo4 的 `work/secrets/tb375fc-ssh/`。变体的 `ssh/` 目录放 authorized_keys 和 host key，build.sh 把它们放到 `/var/root/.ssh`。镜像里带有 host 私钥，只在本机使用。
  - **构建**：系统卷变了，需要加 `SYSTEM=1`，然后用 `bin/tb375fc-mrdump-root.py --super` 写入 super 尾部：
    ```bash
    SYSTEM=1 RC_JOBS=$PWD/devices/tb375fc/tests/ipad-ssh-resident.jobs REST=1 python3 bin/ipados-tb375fc-m3-darwin-build.py --resident --network ...
    python3 bin/tb375fc-mrdump-root.py --super <out>/system.apfs
    python3 bin/devloop.py <out>/offline-stage0 --resident    # 不加 --run-for 即一直运行；结束用 bin/tb375fc-usb-control.py return
    ```
    只改内核时可以不加 `SYSTEM=1`，super 里的系统卷可以复用。
  - **实测**：开机约 195 s 可登录，ping 3–5 ms；scp 3 MB 用时 2.2 s，sha256 一致；SpringBoard、wifid、sshd 都在运行。
- **LOS 下 ADB**：上板、分区读写、恢复、MMIO/FDT/Android 日志采集。进入 XNU 后 Android 不运行，不能继续使用这条 ADB 连接。
- **无人值守离线循环**：`bin/devloop.py` 写候选、启动、收 `xnu.log`、恢复；发生挂死时有 TOPRGU 看门狗和持久化飞行记录。不是实时终端。
- **无人值守截图**：构建加 `--args "tbshot=20"`，跑完后 `python3 bin/tb375fc-mrdump-shots.py work/logs/devloop/<时间>/shots --all`（默认只取最新一张）。`--all` 时自动生成 `sheet.png` 总览。环形 12 槽，`tbshot=10` 只保留最后约 120 s。触控回归命令文件：`devices/tb375fc/tests/ipad-touch.jobs`；底边手势区分（多任务 vs 回主屏）：`devices/tb375fc/tests/ipad-edge-home.jobs`（旧 `ipad-edge.jobs` 仍保留）。槽头为大端 `HSBT`；每轮覆盖 mrdump 环形槽，mrdump 若改放根卷需先挪走。
- **按需截图（2026-11-10）**：内核 `kern.tbshot_now=TAG` 立即拍一张进同一环形槽（槽头偏移 48 = 标签）；jobs 里写 `/redwood/bin/app-launch shot TAG` 夹住手势，`app-launch fbreport now` 打印 IOMFB 画过的图层种类（`kern.hakios.tb_fb_kinds`）。构建用 `--args "tbshot=900"` 关掉周期截图，环形 12 槽全留给标签截图。例：`devices/tb375fc/tests/ipad-edge-gestures-shots.jobs`。`app-launch mark PATH` 打印 `/private/var` 文件系统、PATH 已有行数和内容，再追加一行 `boot N` 并 F_FULLFSYNC（持久化验证，`devices/tb375fc/tests/ipad-persist-var.jobs`）；Data 卷在 loader 有序返回时由内核强制卸载（限时或 USB 主动返回）（日志 `tb375fc-data: return: unmount error=0 after N ms`）；卷内容也可在 LOS 下直接读 `sdc83` MiB 57344 起 4 GiB 检查。宿主 devloop 进程若中途被杀，设备会自己回 LOS；用 `python3 work/logs/devloop-recover.py <轮次id>` 收日志并恢复 boot_a/misc。
- **XNU 内核记录（UniXNU 线，iPadOS 27）**：设备仓 `package/Tb375fcDiag.c`（记录模块，写 mrdump 相对块 64000/64009 两个 TBKL 槽，带 CRC）+ `Tb375fcDiagGlue.c`（钩子适配、每秒落盘、喂狗 120 s、panic 字符串）+ `patches/xnu-12377/tb375fc-diag-hooks.patch`（仅 DEVELOPMENT 内核）。上板前 `tb375fc-mrdump-shots.py --clear`，之后 `tb375fc-mrdump-shots.py OUT --kernel-log --uefi-log` 得 `kernel.log`。wo4 一条龙：`work/uefi/kernel-pipeline.sh <run-id> <note>`（runner 内核→载荷→上板→日志）、`payload-repeat.sh <kernel.macho> <N> <note>`（只改 board.toml 时）、`repeat-run.sh <candidate> <N> <note>`。`--clear` 同时清零日志正文块；只有正文没有有效头会另存 `kernel-uncommitted-*.log`。回 LOS 的时间是面包屑：内核从 `arm_vm_init` 起每阶段喂狗，147.5 s 表示内核没走到 `arm_vm_init`。UEFI 的 ExitBootServices 回调里不要做长操作（见 roadmap M5，曾致半数交接失败）。
- **UEFI（UniXNU 线）**：`bash bin/tb375fc-uefi-build.sh` → 上板前 `tb375fc-mrdump-shots.py --clear` → devloop `--wait 480` → `tb375fc-mrdump-shots.py OUT --all --uefi-log`（截图 + `uefi.log`）。
- **自动执行命令/应用操作**：HakiOS `userland/build.sh` 的 `RC_JOBS` 指定每次启动执行的命令；`rwtouch` 可重放点按、滑动和按键。应用可用性取证不必每次让用户操作。

`RC_JOBS` 是主机上的文本文件，通常包含 `/redwood/bin/...` 或系统程序的完整命令。例如：

```text
/redwood/bin/hello_dyn unattended check
/bin/ps -A
/redwood/bin/rwtouch wait 100 button home wait 3 swipe 0.5 0.9 0.5 0.3 400
```

构建时设置主机环境变量：

```bash
source work/env.sh
OUT=work/artifacts/ipad-appdiag-$(date -u +%Y%m%dT%H%M%SZ)
RC_JOBS="$PWD/devices/tb375fc/tests/ipad-apps.jobs" REST=1 \
  python3 bin/ipados-tb375fc-m3-darwin-build.py \
  --userland-tree work/variants/ipad-pro-105-16.5-20F66 --touch --return-after 300 --out "$OUT"
python3 bin/tb375fc-mrdump-root.py --super "$OUT/system.apfs"
python3 bin/devloop.py "$OUT/offline-stage0" --wait 450 --note "自动应用回归"
```

- 变更 `RC_JOBS` 后不能加 `--skip-userland`，否则旧的小根卷不会重新打包。
- 这个命令文件**不是 shell 脚本**：上游 `init.c` 按空白分词，只有有限的后台和输出重定向支持；默认用户态也没有完整 `/bin/sh`。
- 独立 iPad profile 已实机运行签名的 `app-launch` 和上游 `battery_test`。`app-launch app com.apple.mobiletimer`、`app-launch url prefs:root=BATTERY_USAGE` 发真实 SBS 请求；`app-launch status MobileTimer` 查询真实进程。**进程存活不代表界面/功能通过**。其他 profile 必须先编译、签名和打包，不能把源码存在当成可运行。
- 自动输入经过 HakiOS 的逻辑显示坐标，不经过物理面板旋转/黑边变换。

## 独立 iPad profile 的复现

在远端项目根目录执行；以下准备命令只对**全新目录**执行一次，`retarget` 禁止重复转换地址：

```bash
TREE=work/variants/ipad-pro-105-16.5-20F66-new
python3 bin/ipados-tb375fc-ipad-profile.py prepare \
  --ipsw work/firmware/ipad-pro-hfr-16.5-20F66/iPad_Pro_HFR_16.5_20F66_Restore.ipsw --out "$TREE"
python3 bin/ipados-tb375fc-ipad-profile.py unpack --tree "$TREE" --keep
python3 bin/ipados-tb375fc-ipad-profile.py retarget --tree "$TREE"
python3 bin/ipados-tb375fc-ipad-profile.py build-compat --tree "$TREE"
```

本轮已准备好的目录为 `work/variants/ipad-pro-105-16.5-20F66`，不必重复准备。IPSW 为 iPad7,3 / 16.5 / 20F66；SHA256 `bbf8153761939ae515810384ca0de45e430d7a32f7a96c8d880aec412000f3b5` 与固件元数据一致。系统、共享缓存、identity.h、用户态对象、prebuilt 库及 APFS 镜像都独立于 iPhone 基线；仅复用 SDK/构建依赖和内核源码。42 处私有地址按**相同 Mach-O UUID、对应段偏移**转换，记录在 profile 的 `cache-retarget.json`；不允许对不同二进制凭偏移猜地址。

自动应用回归在构建前增加：

```bash
export RC_JOBS="$PWD/devices/tb375fc/tests/ipad-apps.jobs"
export REST=1
export INJECT='/redwood/lib/libhakios.dylib backboardd containermanagerd containermanagerd_system
/redwood/lib/libhakios.sb.dylib SpringBoard
/redwood/lib/libhakios.media.dylib mediaserverd
/redwood/lib/libhakios.app.dylib Sileo Camera MobileTimer Preferences'
```

然后使用上文 Darwin 构建命令，指定 `--userland-tree work/variants/ipad-pro-105-16.5-20F66`。`REST=1` 只补注册按需服务，不强制全部启动。构建后的 `userland-build.log` 保存具体打包结果。`QUIET=1` 依赖 init 的编译配置，不能假定已编译的 prebuilt init 会因此变安静。

2026-11-08 两轮实机正常返回；第二轮 `20261108T084621Z` 回收到了三个应用的进程状态及真实 IOPowerSources 查询。stage0 已修正日志裁剪：正常日志同时保留串口 console 尾部与 8 KiB kernel msgbuf 尾部，避免附加的 dmesg 挤掉全部应用输出。原始证据不改写。

## 实时内核日志：USB bulk（2026-11-10 起）

**默认开启**：`build-cand.sh` 的默认 boot-args 带 `tbusb=6`，devloop 每轮自动采集到 `work/logs/devloop/<id>/usb-stream.log`（摘要见 `result.json` 的 `usb_log`；`--no-usb-log` 关闭）。手动采集：`python3 bin/tb375fc-usb-logcap.py FILE`；测试用 `work/usbnet/host-bulk.py`。纯用户态 usbfs，不绑定驱动，不改网络。实测 171 KB、1609 行、ovf=0，见 [usb-network](usb-network.md)。

## Wi-Fi 开发控制（2026-11-10 起）

`--resident --network` 由设备端服务从 Data 载入凭据、自动重连并 NTP 校时，首次可通过 USB 配置一次；0xF6 注入 PMK（不记 setup 内容），0xF7 查 Wi-Fi 状态，0xF8 可选主机校时，0xF9 有序返回 LOS，0xFA 查 uptime 心跳。`bin/tb375fc-usb-control.py status|return` 是主机控制入口；`devloop --resident` 持续监视和采集日志。设备内 `app-launch net HOST` 和上游 `net_test fetch URL` 经 `kern.tbwifi_note` 把结果实时写入 `usb-stream.log`。已验证 DHCP、网关 ping、DNS、HTTP/HTTPS 和 Safari，命令见 [wifi](wifi.md)。在线 shell/SSH 已通（见本页顶部），硬件 RTC 后续接入。

## panic 文本（2026-11-10 起）

panic 后回到 LOS 时，`xnu.log` 里有 `--- panic text ---` 段：只含可打印字符，console 段尾部一份 3 KiB，日志最末一份 7.5 KiB（含回溯）。之前这里是二进制 panic buffer，被 8 KiB 尾部裁剪后看不出内容。故意测试用 `return_panic=1`（在 `loader_return_after` 时 panic，可选 `return_cpu=N`），见 [usb-network](usb-network.md)。

## 其他终端通道

本机 Android 的 UDC 是 `11201000.usb0`，驱动 **MTU3**。wo4 本轮检查未发现 `ttyUSB`/`ttyACM` 串口，尚无已验证可用的 UART 通道。仅在用户态放 adbd 或 SSH 服务，不能凭空建立连接。

| 路径 | 还缺什么 | 用途 |
| --- | --- | --- |
| USB 网络 + SSH | 用户已取消 CDC ECM/NCM 路线；保留已通的 EP0、PIO bulk 和实时 msgbuf | USB 用于日志、主动返回和首次可选凭据配置（[wifi](wifi.md)） |
| USB CDC ACM 串口 | 同一 MTU3 gadget 底层、CDC ACM、TTY/控制台与 shell | 早期控制台、交互调试的另一条路径 |
| Wi-Fi + SSH | **已通**：`bin/tb375fc-ssh`；常驻 jobs 默认带 `prep.sh` / `sshd` | 当前常规远程运维入口 |
| 物理 UART | 已确认的引脚和电平、外接串口适配器、内核串口输入 | 硬件辅助调试，需要用户接线，当前未验证连接 |

## 先复用的参考

- 本 SoC 厂商驱动：远端 `work/references/mtk-kernel-modules-6.1/drivers/usb/mtu3/`，包含 core、EP0、QMU、gadget 和寄存器定义。
- HelioDarwin `0072`–`0077` 展示 USB 探针 → EP0 → ECM → 收包/日志的分层方法，但其这组代码是 **Qualcomm DWC3**，不是本机 MTU3，不能沿用其地址或寄存器代码。
- HakiOS `userland/build.sh`、`userland/rc.jobs.*`、`userland/src/inject_app.c`：命令重放与应用崩溃打印。
- HakiOS 的 Procursus/dropbear 路径已用于其联网机型；本机已按此接入 Procursus/OpenSSH（见本页顶部）。

**验收标准**：主机能在 XNU 运行期间发一条命令、收到结果、拉取日志，并且断开/重连不破坏看门狗与 LOS 恢复链。达到之前不称为“已有 ADB/在线终端”。
