# 2026-11-06 默认关闭的显示只读取证选项：实现与主机验证

## 范围和结论

按用户“可以，继续”推进前轮已审计的只读选项实现、主机构建、负向守卫/日志预算和真实 QEMU 集成。**没有连接 ADB、读取新设备状态、写分区、重启或刷写；未安装/下载依赖，未修改第三方仓库。**

`--display-readprobe` 已实现，默认关闭。最终第4版离线物理候选的17项检查、真实QEMU的16项检查、9种非法参数拒绝、默认及旧快照的字节兼容比较均通过。新增物理寄存器读取尚未实机验证，绘制与部署许可均为否。实现及硬件边界见 [display-readprobe.md](../display-readprobe.md)。

## 修改文件

- 新增 `stage0/display_readprobe.c` / `.h`：精确资源引用解析、固定掩码配置指纹、207地址组合白名单、最多244次读取、SMI独立时钟守卫、三轮有界时间戳取样和容量拒绝。不访问framebuffer、SMMU或EL2，不发SMC/HVC，不新增IRQ。
- `stage0/display_snapshot.c`：只在新宏启用时传递FDT、旁观已有配置读取以校验指纹；旧191地址策略不改。
- `stage0/ufs_ro.c`：仍在成功消费请求后、XNU前调用新选项；不改存储CDB/LUN/LBA、DMA白名单或返回模型。
- `bin/ipados-stage0-build.py`：默认关闭的独立参数、受限组合校验、无绝对数据指针检查、精确fixture哈希、ASan/UBSan主机检查和结果元数据。新选项仍设 `display_snapshot_readonly=true`，保留设备脚本既有vendor_boot匹配守卫。
- `bin/ipados-ufs-m1b-qemu-check.py`：透传选项并断言显式跳过物理MMIO，同时保留真实rtclock/hello/UFS返回检查。
- 新增 `stage0/display_readprobe_host_test.c`：真实FDT及历史实机配置的纯策略检查，不模拟MMIO成功。

未修改 `xnu_boot.c`、`gic_return.c`、`ufs_hce.c`、设备操作脚本或XNU源码。当前文档已更新，历史审计/失败证据未改写。

## 固定候选

```text
work/artifacts/ufs-m1b-display-readprobe-20261106-4/
  boot-candidate/boot-v4-UNSIGNED-OFFLINE.img
SHA256 2523701ed567c272f0ea9b9116b2e2897cfcc51c543aca1dffdf4368ffdab0f7
stage0 SHA256 9387df6aeac9f45c66b013392882ef73dd5b3fadbc8336b40b9f352c38ea7f02
```

保持既有 `work/artifacts/xnu-rtclock-20261106-3/payload.bin`，未重新编译内核。最终stage0为68784字节，载荷声明占用`0x325e000`，仍低于原DTB地址。Linux嵌入内容、64MiB boot格式/AVB footer及内存布局检查通过；`candidate_deployment_approved=false`。

## 验证及证据

实现证据目录：`work/evidence/display-readprobe-impl-host-20261106-1/`。

| 证据 | 结果与边界 |
| --- | --- |
| `before/` / `inputs-before.json` / `git-before.json` | 开工源码/文档及哈希；第三方工作树当时无脏路径 |
| `physical-build-v4.log`；候选目录`result.json` | 17项构建/原FDT编辑/新策略/镜像检查通过；不是实机启动证据 |
| 候选目录`display-readprobe-host-test.log` | FDT资源、provider引用、重复属性/phandle、截断拒绝；184配置字缺失/重复/地址/非活跃路由变更拒绝，FIFO动态位允许；207地址及bit24守卫、容量拒绝通过 |
| `policy-test-v1.log` | 以最近只读取证FDT运行的新策略检查通过；未执行该FDT的设备实验 |
| `compatibility-and-cli.json` | 默认rtclock、仅旧快照stage0字节及占用分别与修改前相同；构建5种和QEMU4种非法参数在创建输出前拒绝 |
| `log-budget-validation.json` | 按实际字符串/循环/拒绝分支并集计算：5368字节MMIO字文本 + 3116字节保守元数据 = 8484，低于9464声明上界和12288cap；非伪造硬件数据测试 |
| `qemu-integration-v1.log`；`work/logs/m1b-display-readprobe-20261106-1/result.json` | 真实QEMU退出0，16项检查通过，物理MMIO明确跳过；原通道CRC、日志、限定尾部范围、Darwin/hello及GIC恢复通过 |
| `summary.json` / `delivery-checks.json` / `SHA256SUMS` | 最终汇总、实际修改范围及证据完整性核验 |

QEMU关键日志：

```text
display-snapshot: skipped platform-no-physical-mmio
display-readprobe-v2: phase=consumed-request-pre-xnu writes=0 dma-addresses=opaque
display-readprobe: skipped platform-no-physical-mmio reads=0
Hello from user space on Darwin!
I am process 1, uid 0, console fd 0.
--- loader_return_after expired ---
gic-rtclock: entered=59 completed=59 unhandled=0 single-cpu=1 dist-writes=0
gic-return: verified=1 scope=ppi27-icc-eoi timer-quiesced=1
xnu-return reason=0x0000000000000000 code=0x0000000000000000
```

摘录不代表原始顺序。QEMU没有本机显示硬件，不能验证新增MMIO可读性、电源异步变化、真实2ms取样间隔、地址转换或面板扫描。此轮未改GIC返回路径，其默认构建字节兼容已核验，不重复全部历史DS=0/故障注入实验。

## 初次失败与处理

原日志和产物均保留，不覆盖失败：

1. `physical-build-v1.log`：未source既定工具链环境，找不到`ld.lld`；随后使用`source work/env.sh`，未安装工具。
2. `physical-build-v2.log` / `link-diagnostic-v2.log`：AArch64把大型零初始化降为`memset`，裸机无libc导致链接失败。改为明确的局部volatile字节清零，不引入通用libc依赖；后续链接无未定义符号。
3. `physical-build-v3.log` / `fdt-diagnostic-v3.log`：最近设备FDT已含历史`tb375fc,ufs-read`属性，既有“只添加一次新属性”的主机测试拒绝它。新FDT图/指纹策略测试此前已通过；不改该既有安全测试，最终完整构建使用原默认干净FDT。

主机临时验证脚本位于`/tmp/ipados-readprobe-impl-*.py`，不加入项目。运行产生的构建/测试/失败日志保留在各新目录。

## 下一目标与授权边界

先说明固定第4版候选的一次boot_a/misc实验范围、原分区备份/回读恢复和新增MMIO停滞风险，并取得单次新授权，才执行一次实机只读取证。原hello返回不是新增硬件读取成功的替代证明，端口bit0/状态差分也不能证明DMA=CPU PA或像素可写。失败不自动追加重启、切槽、Fastboot、面板唤醒或绘制；长期规则见 [experiment-policy.md](../experiment-policy.md)。
