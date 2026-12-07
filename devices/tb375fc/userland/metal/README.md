# TB375FC MaliMetal（iPadOS 16.5）

内核：`drivers/gpu/tb375fc_mali.cpp` / `mali_uapi.h`；用户态：Ken-u/MaliMetal 的 Metal 前端、metal2vulkan、Mesa 26.3 PanVK。当前实机结果见 `docs/gpu.md`。

## 来源

- Ken-u/MaliMetal `ed4d549`：前端、Rust 桥、Darwin DRM 垫片、Mesa 补丁；依赖从固定参考仓读取，不复制到当前源码树。
- Scion-Project/hackios-xnu-kernel `13c4fce`，MIT：`tools/m2v/adrenometal-ios16.patch` 和 `userland/src/HakiosMetalCA.m` 的 iOS 16 函数缓存、QuartzCore 变体选择与空管线缓存镜像。`TB375FCMetalCA.mm` 保留这些实现。
- metal2vulkan `720ef1ce9ae2a2068999a8675717418b9416283e`，加 AdrenoMetal `d6ca655` 的桥接补丁及 Ken-u 的两项 YCbCr 补丁；保留依赖自己的许可证。
- QuartzCore 输入来自官方 iPadOS **17.7.11 / 21H461**；按需提取文件 SHA256 `606f913adf520420f9b4bb666efb782a68c830f082f1e559e17b20d0d13adbc9`。27 的库缺少 16.5 初始化用的过驱动函数，不能替换这个输入。重建时换入本机 16.5 的四类 uber shader，运行时再按管线标签选其 451 个变体。

## 构建（wo4 项目根目录）

前提：G4 的 `work/mesa-ios/` 已准备；LLVM/Clang 19；固定参考仓。Rust 1.98.0 安装在 `work/metal-ios/rust/`。官方固件按范围读取另需该 venv 的 `lzfse`。

```bash
bash bin/tb375fc-malimetal-build.sh all
# 已准备后可单独重编
bash bin/tb375fc-malimetal-build.sh plugin
```

Rust 桥的 release 配置跟随 Ken 固定参考：Fat LTO + `codegen-units=1`，让编码热路径跨 crate 内联；显式 `PROFILE_EXTRA=''` 可退回无 LTO 的快编配置（只作用于重建桥）。

输出：`work/metal-ios/out/HakiosMetal.bundle/`、`out/metal-smoke`、`qc16/QuartzCore-default.metallib`。`TB375FC_METAL_WORK` 可换独立工作目录；Mesa host 工具沿用 G4。

## 部署和验收

常驻轮使用已验证的 Wi-Fi SSH。将 bundle、测试程序和重建的 QuartzCore 库放进 `/private/var/tb375fc-metal/`。**更新二进制先上传新目录再 rename**；不要原地覆写已加载的 Mach-O，否则旧 vnode 的签名缓存会让 dyld 拒绝新文件。

```text
/private/var/tb375fc-metal/metal-smoke /private/var/tb375fc-metal/HakiosMetal.bundle/HakiosMetal --bridge
```

检查真实 Metal 设备、普通纹理和 IOSurface 各 4096 像素的 GPU 清屏，以及 AIR 翻译、计算、三角形、host-import 的桥接自测；正常打印 `METAL-SMOKE failures=0`。

系统合成候选使用独立 profile；构建设置 `TB375FC_METAL_DATA=1 SYSTEM=1`，使 `/System/Library/Extensions/HakiosMetal.bundle` 经 `/redwood` 链到上述 Data 目录。boot-args：

```text
tbmali=6 tbmali_ken=8 tbmali_at=15 metal=1 ca_metallib=/private/var/tb375fc-metal/QuartzCore-default.metallib
```

`--resident --network --touch` 保留 SSH、USB 返回和恢复链；系统卷变化后按项目入口写入 super 授权尾部。IOKit 的 `m4-mali-sandbox-grant.patch` 由构建脚本自动应用。

插件只向 backboardd 展示系统 Metal 设备；`metal-smoke` 可直接打开。诊断走 `MALI_LOG` 进 USB 内核日志，十秒打印一次提交/完成、编译耗时和两层缓存计数。其他应用维持原有渲染路径。

2026-11-14：`mali-timeline=1` 每2秒输出真实CB硬件时间戳（100µs单位），每条完整记录控制在160B内；`bin/tb375fc-gpu-frames.py` 按手势窗口分开创建/commit、编码重放、运行时提交、GPU执行和回调耗时。`mali-ycbcr-filter=device` / `exact` 映射上游`M2V_YCBCR_FILTER`，当前负载无加速，默认exact。`tbmali_freq=1013000` 选择GPUEB原厂OPP24（实机0.825V），作为性能档；默认持续档仍760MHz。三个性能档冷验及正式16轮文件/GPU、96手势通过，数据与当前候选见[性能](../../../../docs/performance.md)。最终插件SHA `e31be358…`，PanVK保持`8d4c086d…`。

## G6：双 OVL 零拷贝（2026-11-13）

使用 P1 已验收的 `20F66` 用户态树（root `d7b8a414…`）及设备现有 G5 系统卷（`fe0ee51c…`）。不需要重建系统卷或重新部署插件：

```bash
source work/env.sh
OUT=work/artifacts/tb375fc-m4-ovl-$(date -u +%Y%m%dT%H%M%SZ)
python3 bin/ipados-tb375fc-m3-darwin-build.py --out "$OUT" \
  --userland-tree work/variants/ipad-pro-105-16.5-20F66 \
  --resident --network --touch --skip-userland \
  --args 'tbmali=6 tbmali_ken=8 tbmali_at=15 metal=1 ca_metallib=/private/var/tb375fc-metal/QuartzCore-default.metallib tbfb_scanout=3 tbfb_timeline=1 tbshot=999'
python3 bin/devloop.py "$OUT/offline-stage0" --resident
```

`tbfb_scanout=0` 为原拷贝路径，`1` 只读表面/OVL 探针，`2` 预留连续表面但仍拷贝，`3` 单层全屏 BGRA 直接扫描。物理页不连续、缩放或多层自动回退；返回恢复左右 OVL 地址与 LARB 寻址配置。保留真实 Mali fence/末尾缓存清理。原始证据和当前验收见 `docs/gpu.md`。

## G6：持久缓存、调频和显示 fence

shader cache 优先放在当前用户的 `Library/Caches/com.apple.<进程>/tb375fc-metal`。不要改回 mobile/tmp 或本机 `confstr` 返回的临时目录，launchd 会在冷启动清掉它们。metal2vulkan 自己保存翻译产物和 Vulkan 管线记录；无需另开 Mesa 的磁盘缓存。USB 的 `cache hit/miss/write` 和 `drivercache load/save/unchanged` 分别确认这两层复用。

在上述 GPU boot-args 后增加 `tbmali_freq=760000`：GPUEB 在 Mali 固件/复位初始化完成后选 760 MHz / 0.75 V 的原厂 OPP；温控降到 265 MHz，并按 8 °C / 30 s 滞回恢复。返回前停止 GPU、恢复初始化 OPP、释放 ACTIVE 引用并断电。2026-11-14 起驱动默认 `tbmali_freq=1400000`（原厂 OPP 0，温控梯子从它往下降）；设为 `0` 则保留 LK 频率。

`tbfb_fence=1` 默认启用：SwapEnd 捕获 backboardd 的 Mali group/queue 序号，显示线程等它们完成后再读表面；250 ms 超时丢弃该帧。`tbfb_fence=0` 可做对照。每个作业末尾默认 `mali-postflush=1`，先清 L2/LSC、等完成，再写 syncobj；清理复用 wrapper 自己的 valReg，不使用 Mesa 持久状态所在的 r91。`m4-mali-wc-diagnostics.patch` 只限制已知 kernel WC 物理别名的重复回溯，不改变映射。

实机手势测量时增加 `tbfb_timeline=1`（每个显示帧进 USB 日志），然后在 wo4 执行：

```bash
python3 bin/tb375fc-gpu-frames.py --log work/logs/devloop/<本轮>/usb-stream.log \
  --out work/evidence/<新目录> --gestures 8
```

脚本通过设备 sysctl 标记与真实 rwtouch 左右手势，报告每次手势窗口的帧数、fps、帧间隔 p50/p95 和超过 25 ms 的次数；若同时检测到物理触控，会标记 `physical_input_overlap=true`，该窗口按混合操作解读。`--analyze-only` 只分析已有日志。双 OVL 零拷贝已实机通过；硬件显示时序和完成中断是后续 G6 工作。

## 命令缓冲显示 fence（2026-11-15）

旧 `720ef1ce`/Ken 前端由 `build-plugin.sh` 应用 `m4-command-buffer-fence.patch`，包含本机 `TB375FCCommandFence.h`。backboardd 每次 `commit` 在编码线程排队之前向内核 `MALI_CB_TRACK` 登记票号，真实 GPU 完成并刷新表面后退休；所有 CB（含离屏、compute、blit）均登记。乱序完成只推进连续完成前缀，连接代数隔离票号重用；显示 SwapEnd 同时快照该前缀目标与原 group/queue fence。旧内核协商失败时继续原等待路径。

`/private/var/tb375fc-metal/cb-early-wait` 存在时，CA 线程的 `waitUntilScheduled` 可在已登记后立即返回；scheduled/completed 回调、状态和 `waitUntilCompleted` 仍走真实运行时。该开关在进程启动时读取，删除后下次启动恢复正常等待；`mali-sched-wait` 非零时不提前。票号登记失败也走正常等待，不提前。

冒烟增加可选 `--cb-fence`：真实离屏 GPU 清屏、260 个票号的乱序完成/回绕检查；可与 `--bridge` 同用。实机 A/B 与当前默认见 [GPU](../../../../docs/gpu.md)。

## 文件输入事件同步（2026-11-13）

默认 `tbmali_host_refresh=2`：VFS 写入代数驱动文件镜像刷新，保留原 VM 对象、短暂 prepare/read/complete；GPU 旧读者结束后才覆盖。PanVK 的一个 DRM 提交会拆成多个队列调用，**必须配套重建/部署 PanVK**，由 `m4-drm-submit-batch.patch` 在 ABI2 下标记 continuation，只在批次起点刷新；不要把每个队列都当成独立批次。协议按 `abi_version` 协商；`0` 为显式旧快照比较模式，`1` 为全量刷新实验。

`bash bin/tb375fc-malimetal-build.sh mesa` 生成 `work/metal-ios/build/mesa-ios/src/panfrost/vulkan/libvulkan_panfrost.dylib`；完整 `all` / `plugin` 会把它复制进输出 bundle。将新库先上传 Data 新文件，再 rename 到 `/var/tb375fc-metal/HakiosMetal.bundle/libvulkan_panfrost.dylib`，下次启动加载。当前已部署 SHA256 `8d4c086d…`，原库保存在 `/var/tb375fc-metal/libvulkan-before-events.dylib`。新库首次启动重建 pipeline cache，下一次冷启动已复验约 36.56 s 首帧。

候选、112 次 GPU 更新/隔离用例、53.22/53.13/52.86 fps 与 Data 干净卸载记录见 [GPU 文档](../../../../docs/gpu.md)。
