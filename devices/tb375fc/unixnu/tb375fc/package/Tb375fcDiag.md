# TB375FC 内核记录模块交接

## 当前集成（2026-11-09）

已接入内核钩子、设备归档与主机提取器。`tb375fc-msgbuf-tap.patch` 在 `log_putc_locked(msgbufp)` 的写入端补采 printf/IOLog；只写 RAM，不在 BSD 日志锁内访问 UFS。参考 UniXNU-uke `package/UkeLastLog.c`，但不采样 `msg_bufx`，因此可准确处理回绕，也不改变原有控制台行为。

同一 TBKL v1 记录分为 `--- console ---` 与 `--- msgbuf ---` 两段，每路独立保留最新 16320 字节，段内按时间排序，并非合并时间线；同时发往两路的内容会各保留一份。仍仅写原有两个 mrdump 槽，CRC/双槽提交与主机提取格式不变。每秒、阶段切换和 panic 时落盘。实机进度见 `docs/status.md` 与 `work/logs/devloop.tsv`。

## 初始交接记录（保留）

对应 Claude 会话 `74108c54-8585-4e46-ae0d-2a90e157f50a` 的「接内核观测通道」。本次只提供记录模块，**尚未接入 XNU 钩子、stubs 归档、主机提取器，也未构建完整内核或上板**。不更改 16.5 线和 UEFI 诊断驱动。

## 文件与参考

- `Tb375fcDiag.c` / `Tb375fcDiag.h`：32 KiB 控制台尾部、阶段及 panic 文本；带 CRC 的双槽 UFS 落盘。
- 移植参考：`devices/tb375fc/uefi/Tb375fcDiagDxe/Tb375fcDiagDxe.c` 的 `UfsWrite`；`devices/tb375fc/drivers/storage/hakios.tb375fc_ufs_ro.c` 的 `read_block_or_fr/issue_fr_write`。前者读取时 SHA256 为 `e1b7b4b9af12f65a580442e87fb6d1c34f2776c348a5979088d51d3f3e8ce592`，本地与远端一致。
- 钩子参考：UniXNU `patches/xnu-12377/zzz-boot-progress.patch`。本模块不定义 `boot_progress_*`，避免与上游实现冲突；由设备补丁/适配层调用以下 API。
- 早期映射参考：xnu-12377 `osfmk/arm/io_map.c`，`STARTUP_SUB_KMEM` 之前使用早期虚拟地址空间；只在 `arm_vm_init` **返回后**调用 `vm_ready`。

## 接入顺序

1. 将 `.c` 加入 DEVELOPMENT 内核的设备归档；与 `Tb375fcStubs.c` 一起链接。`-mgeneral-regs-only -mno-outline-atomics`，不要把它加入 RELEASE 对照内核。头文件同时需要复制到实际 `kits/tb375fc/` 编译位置。
2. `PE_init_platform(FALSE, args)` 后、启动核上一次 `tb375fc_diag_early_init()`；此后 `putc/stage` 可先写内存。
3. 紧跟 `arm_vm_init(...)` 返回后调用一次 `tb375fc_diag_vm_ready()`，保存返回码。此时会映射 UFS、校验 DMA 地址并立即保存早期缓存。**早于这里的挂死仍无法落盘。**
4. `_cnputc` 和 `PE_kputc` 路径追加 `tb375fc_diag_putc(c)`，保留原控制台输出；避免同一路字符经过两处时重复记录。不要照搬上游 `boot_progress_active()` 为真即提前 `return` 的屏幕接管行为。
5. 启动阶段调用 `tb375fc_diag_stage(text)`；panic 文本完成后、最终停机之前调用 `tb375fc_diag_panic(text)`。文本参数必须是有效 C 字符串，每条最多取 512 字节。
6. 调度器可用后安排每秒调用 `tb375fc_diag_poll()`。模块不自行建线程/定时器；仅接字符钩子不会自动落盘。阶段和 panic 调用会立即尝试落盘。
7. 此实现只供早期启动诊断，必须是内核中**唯一 UFS 使用者**。将来启用其他存储驱动前，先 flush，再成功 `tb375fc_diag_stop()`；返回 BUSY 时不能开始接管。空闲 doorbell 不等于可与其他驱动并用。

可用上游 `boot_progress_*` 适配，但仍需额外的 `arm_vm_init` 返回后钩子。将声明/调用限定在 DEVELOPMENT，避免 RELEASE 引用缺失符号。它不依赖 sheng UFS/owner-root，也不要求打开会强制引入这些实现的 `XNU_BOOT_PROGRESS=1`。

## 存储格式与恢复

布局详见 `.h`：LUN2 mrdump 起点 `31170552`，相对块 `64000` / `64009`，每槽 9 个 4096 字节块（共 72 KiB）。只允许这两个槽的单块 WRITE(10)，不写 misc、super、截图区或 UEFI 日志区。

- 先使目标槽头失效，再写正文，最后提交有效头；只有成功提交才切换槽。任何失败都保留另一个槽。
- 主机依次校验 `TBKL`、版本、头部 CRC32、正文长度 ≤32768、正文 CRC32；正文已按时间先后展开，不需要再次解环。CRC32 与 Python `zlib.crc32` 一致。
- 同一 boot counter 下用序列号判新旧（32 位回绕按模比较）。每轮前由主机清零**这两个头块**，或者严格匹配本轮 boot counter，不能把前轮残留当成本轮证据。现有 `tb375fc-mrdump-shots.py --clear` 不清这两个新槽。
- `tb375fc_diag_flush/vm_ready/stop` 返回 0 或负的 `.h` 错误码；BUSY 不改全局错误状态。`last_error` 可供钩子向原有控制台报告失败；模块自身不调用 printf，避免递归。
- 控制器状态或恢复失败即禁用后续 UFS 操作。单次快照的 I/O 等待总预算 1 秒，失败后最多增加 100 ms 清理；不忙等其他 CPU 的锁、不喂狗、不关闭看门狗。
- 双槽与 CRC 用来识别不完整写入，不保证断电原子性。panic 若打断了持锁的落盘路径，会非阻塞退出；只能保证保留之前成功提交的记录，不能保证最后的 panic 文本写入。
- 不截图、不记录异常寄存器；这些可由调用方格式化后写 stage/panic，或后续单独接入。

## 已做的检查

在 wo4 使用实际 clang-19 编译本文件，生成 Mach-O arm64e 对象：

```sh
clang-19 -target arm64e-apple-ios27.0 -ffreestanding \
  -mgeneral-regs-only -mno-outline-atomics -fno-stack-protector -fno-builtin \
  -std=c11 -Wall -Wextra -Werror -Wmissing-prototypes -Wconversion \
  -O2 -c Tb375fcDiag.c -o Tb375fcDiag.o
llvm-nm-19 -u Tb375fcDiag.o
```

该对象的未定义依赖仅为 `_kvtophys` / `_ml_io_map`，无隐式原子、内存分配、线程、printf 或 watchdog 依赖。此为编译检查，**不代表完整内核链接或实机持久化通过**；仍需原会话完成钩子、编译和实机验证。
