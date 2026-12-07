# GPU（Mali-G615 CSF）与显示合成

压缩前全文（G1–G6 逐轮过程、各次 review 接续、全部 A/B 明细）：[archive/2026-11-21-gpu-full.md](archive/2026-11-21-gpu-full.md)。默认候选与插件哈希以 [status](status.md) 为准；调频/功耗见 [performance](performance.md)。

## 现状（2026-11-21）

- **链路**：QuartzCore/backboardd → `HakiosMetal.bundle`（Ken-u MaliMetal 前端 + metal2vulkan `720ef1ce` 旧栈，Fat LTO）→ PanVK（Mesa 26.3，`8d4c086d…`）→ libdrm 垫片 → XNU `tb375fc_mali.cpp`（Panthor 风格 uAPI，移植自 Ken-u `Mali.cpp`）→ GPUEB 上电/调频 + CSF 固件。
- **显示**：双 OVL 零拷贝直扫（IOSurface 预留 4 块连续内存，Mali/OVL 共用物理页），DSI FRAME_DONE 中断（INTID 400/444）单节拍翻页，`fb_hz=144`，CB fence 覆盖仍在 CPU 排队的工作。
- **性能**：24 手势 **131.4 fps**，有效帧间隔 136.7 fps，帧间隔 p50/p95 **6.950 / 6.959 ms**；右滑 134.6、左滑 128.2 fps（左滑前段 `10p` 模糊帧 CPU 串行约 6.4 ms，贴近 6.94 ms 预算）。GPU 每 CB 均值 4.6 ms。
- **调频**：GPU 按负载 265–1400 MHz（参考 `panthor_devfreq.c`）；DRAM 由 DVFSRC 按 GPU 负载 4↔9 档；CPU 2000/2800/2800 MHz。
- **数据**：`/private/var/tb375fc-metal/` 放插件、QuartzCore 17.7.11 metallib（换入 16.5 uber shader）、PanVK；系统卷只放链接。重建 `bash bin/tb375fc-malimetal-build.sh all`，说明见 `devices/tb375fc/userland/metal/README.md`。
- **常用 boot-args**：`tbmali=6 tbmali_ken=8 tbmali_at=15 metal=1 ca_metallib=/private/var/tb375fc-metal/QuartzCore-default.metallib tbfb_scanout=3 tbfb_dsi_irq=1 tbmali_irq=1 tbmali_irq_us=100 fb_beat=1`；诊断加 `tbfb_timeline=2 mali-timeline=1`。stage0 的 XNU `commandLine` 只有 608 B（前面固定约 56 B），超长会被静默截断。
- **验收工具**：`bin/tb375fc-gpu-frames.py`（手势重放与帧统计）、`metal-smoke.lto <插件> --bridge --cb-fence`（期望 `METAL-SMOKE failures=0`）、`tests/host-file-refresh.c`（文件/GPU 用例）、`/redwood/bin/rwtouch`（构建时从源码重编，4 ms 采样）。

## 本机 GPU 事实（LOS 只读，`work/evidence/gpu-g0-20261111T024806Z/`）

| 项 | 值 |
|---|---|
| 型号 | Mali-G615 MC5 r1p3，GPU_ID `0xb8a31030`（arch 11.8），core mask `0x130012` |
| MMIO / 中断 | `0x13000000` 长 `0x480000`；JOB SPI 586 → INTID 618（另 MMU/GPU/EVENT/PWR） |
| CSF 固件 | `mali_csffw.bin` 290816 B，接口 v2.5.0，8 group × 8 stream；构建时编进内核（只在远端） |
| 调频 | 265–1400 MHz 65 档，GPUEB 原厂 `CMD_GET_OPPIDX_BY_FREQ` 选档，必须在 Mali 复位/固件初始化之后选 |
| 电源 | GPUEB（`0x13c00000`，mbox0 `0x13c2fd80`，IPI GPUFREQ pin 1）管 MFG 上电；消息是 8 字新格式（同主线 MT8196），厂商 6.1 源码的 6 字旧格式会被拒 |
| 一致性 | 按非一致设备用：L2 上电前写 `COHERENCY_ENABLE=31`（NONE），AS_MEMATTR `0x4c4c4c4c8c4c8f4c` |

## 里程碑

| | 内容 | 结果 |
|---|---|---|
| G1–G3 | GPUEB 上电、CSF 固件握手、命令流与手写着色器 | 2026-11-11 |
| G4 | IOUserClient + PanVK 计算/三角形 | 2026-11-11，120 作业 0 错 |
| G5 | Metal 前端接 16.5，GPU 合成主屏/设置 | 2026-11-11（`20261111T130819Z`），采用 A 路线（metal2vulkan + PanVK） |
| G6 | 缓存、fence、零拷贝、中断、调频、144 Hz | 冷启首帧 261→37 s；53 fps（11-13）→ 94 fps（1400 MHz，11-14）→ 115 fps（DVFSRC，11-18）→ 121.5 fps（64 B 行距 + A8 零拷贝，11-20）→ **131.4 fps / p95 6.96 ms**（11-21） |

## 必须照做的坑

- 写完 CPU 侧页表/固件要 `FlushPoC_DcacheRegion`；共享接口区只经 `ml_io_map` 的非缓存别名访问。xnu-8796 上 `pmap_set_cache_attributes(WCOMB)` 改不动映射属性，CPU 另建 WC 映射，用物理段描述符；但交给用户态映射的必须是 BO 自己的描述符（否则 `pmap_assert_free` panic）。
- MCU 队列接口和 suspend buffer 必须在共享区 `0x04000000–0x08000000`。
- EL0 读 `ctr_el0` 需要 `SCTLR_EL1.UCT`；Mesa 26.3 需 `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1` 才认 v11。
- 作业末尾先清 L2/LSC 再写 syncobj（`mali-postflush=1`），否则截图缺块；显示翻页前等 backboardd 的 CB fence，否则撕裂。
- Mali-G615 不监听 CPU 缓存：IOSurface 清零、导入的用户页、host image copy 三处都要在交给 GPU 前清缓存行，否则 CPU 读回按 64 B 成块坏。
- 文件页导入：识别文件页须用上游真实实现（weak 空桩会长期 pin 住 vnode，Data 卸载卡 15 s）；只读文件有全局写入者，按 `VNOP_WRITE` 代数事件刷新镜像，忙时沿用上一份完整镜像、不阻塞信号提交（否则跨队列死锁）。
- IOSurface 原分配要在 `addRef/dropRef` 下登记任务/VA，Mali host BO 持有原分配引用，防止缓存提前复用。
- QuartzCore 16.5 缺 `default.metallib`，用 17.7.11 的库；`uchar3` 函数常量按 3 B packed 传；关 `CAEnableDeepFramebuffer`；更新已加载的 Mach-O 先传新文件再 rename。
- 帧率测量：触摸节拍必须高于显示（旧预编译 `rwtouch` 是 8 ms/125 Hz，造成每 7–8 拍空一拍）；手势基准要在 CPU 满频之后开跑；`work/evidence/dsi-cadence/analyze.py` 未检查相邻提交间隔，会把上游空拍误判为 `fence_observed`。

## 试过无收益或未采用（不再重跑）

- metal2vulkan 新栈 `555b13d5` / `7ef17497` / `d9236a8a`：延迟约减半但 CPU 串行链（提交→编码线程提交约 7 ms）不缩短，帧率 78–82 fps 低于旧栈，未启用。新栈要求的堆纹理答案与 ring 余量问题已修在内核里。
- 编码线程优先级、同步编码（−7.7 fps）、自动提交批次 16/128、提前 scheduled 等待（延迟翻倍）、Mesa CSE/fpow、删 `Isrc`/`Ialp` 绘制、VSync 对相（`ca_vbl`）、固定 GPU 1400 MHz、固定 DRAM 9 档、fence 兜底 10→1 ms、硬件 YCbCr 滤波：均在噪声内或更差。
- 每次提交全量刷新文件镜像（33 fps）和逐页比较（4–15 fps）：撤出生产代码。
- 按 scissor 缩小主屏 `renderArea`：采样 pass 全是全屏，需从 CA 拿真实损伤区，未做。
- RG8 900×150 行距 1824 B 纹理来自 QuartzCore no-copy buffer，不是 SpringBoard `LA08` 表面，改分配行距无效；总量约 0.6 次整幅拷贝/帧，不值得再追。

## 冻结 / 剩余

- GCE 首条取指 `irq=0x10`：冻结，DSI 中断翻页已替代。
- 文件镜像版本化：冻结，连续动画下最长延期约 0.6 s，出现可见症状再做。
- 左滑 `10p` 重帧（128 fps）：冻结，有可见卡顿再做。
- 主屏静止 12 Hz 合成（Dock 时钟触发，GPU 每帧约 3.5 ms）的空闲功耗归 [performance](performance.md) 低功耗线。
- `analyze.py` 补提交间隔检查（下次做帧率归因前）。

## 最近两轮记录

- **144 Hz 收官（2026-11-21）**：`fps_info` 实读 `CADisplay`/`UIScreen.maximumFramesPerSecond = 144`，OS 无 120 Hz 上限；原 298 次跨拍 54.7% 来自 125 Hz 触摸拍频、34.9% 来自 CPU 未满频、只有 10.4% 是 GPU 过线。构建改为每次从源码重编 4 ms `rwtouch`，DVFS 改为开机 15 s 起每 5 s 升档（55 s 满频）。新默认 `tb375fc-m4-144hz-default-20261120T170819Z` 验收 `20261120T170843Z`：24 手势 131.40 fps、`active_interval_fps` 136.66、2787 帧、24 次手势 p95 均 ≤7.10 ms；4 轮文件/GPU、跨重启 Data、峰值 66.2 °C 零降档通过。该轮 Metal 冒烟和设置启动命令写错未执行，补测 `20261120T172143Z` 通过（`METAL-SMOKE failures=0`、设置 pid 118、息屏背光 power=0/唤醒 power=1）。证据 `work/evidence/cadence-144hz-default-20261120T170819Z/`（补测在 `fixup/`），诊断轮 `work/evidence/touch-cadence-probe-20261120T165401Z/`。
- **自动提交批次 64→16（2026-11-20）**：120.51 → 120.34 fps，批次不是瓶颈，保留 64。证据 `work/evidence/dsi-cadence/20261120T115908Z/irq100-poll10000/`。

## WebGL 1.0/2.0、Metal 源码编译与内核显存 VA 减半（2026-12-04）

- **插件扩展（`HakiosMetal` `7256152b…`）**：
  - `TB375FCMaliMetal.mm` 放行 `com.apple.WebKit.GPU`、`angle-test` 与 `TB375FC_METAL_ALLOW=1`（`statusThread`/显示时间线仅在 `backboardd` 启动）；
  - `patch-frontend-ios16.py` 将 `newLibraryWithSource:` 默认/上限语言标准钳制为 iOS 16.5 `MTLCompiler` 支持的 **`-std=metal3.0`**（修复原 `-std=metal3.1` 报错），并在 `holdImport()` 跳过 `≥8 MiB` 多平面视频 `IOSurface` 滞留（`backboardd` 4K 峰值显存降 635 MiB）；
  - `TB375FCMetalCA.mm` 为 `QuartzCore.framework` 补齐 `NSBundle URLForResource:withExtension:` 兜底指向 `/private/var/tb375fc-metal/QuartzCore-default.metallib`（修复 `WebKit.GPU` 在 `QuartzCore+0x204d6c` 处 `assert(metallib_url != nil)`）。
- **内核显存 VA 减半（`tb375fc_mali.cpp`）**：`MALI_BO_CREATE` 用户态 BO 走 `needKva=false`（通过 `cachedKva` 一次性清零并 `FlushPoC_DcacheRegion`，省去冗余 `wcMap()` 内核 VA 映射），`backboardd` 可用显存上限由 1,305 MiB 增至 2,299 MiB。
- **实机验收（`20261204T050756Z`，`tb375fc-m4-fullstack-metal-default-20261204T050701Z`，`a486fb46…`）**：`metal-smoke --bridge` `failures=0`；`angle-test` 确认 `[MTLDevice newLibraryWithSource:]` 成功与 `ANGLE Metal Renderer: Mali-G615 MC5` OpenGL ES 3.0.0 精确像素回读（`51,204,102,255`）；原生 `MobileSafari` Canvas 2D（`34,170,85,255`）、**WebGL 1.0 & WebGL 2.0 硬件加速（`link=true`, `err=0`, 稳态 `71.7–72.1 fps`）**与 4K HEVC（稳态连续 210 帧 `0` 掉帧）同轮共存，DSI `commits=2891 timeouts=0 mismatches=0`，温控峰值 `79.3 °C`（`level=0`），0 崩溃。
- **WebGL2 MSAA、全彩 YCbCr 视频、网页字形与 4K 显存压稳（`HakiosMetal 2f06e72e…`，`20261204T064941Z` / `20261204T073318Z`）**：
  - **WebGL2 `antialias: true` 修复**：移植 `AdrenoMetal 76c5eed + 88c2867`（`nmb_render_set_{color,depth,stencil}_store_action`/`nmb_render_set_depth_clip_mode` 延迟 store action + `singleSample()`/`SingleSampleCopy` resolve），修复 Safari 默认 MSAA WebGL2 黑画布，全屏 `2944×1634` 光照旋转 3D 立方体（`aa=true`, `samples=4/4`）实测 **`60.0 fps`**、精确回读（`bg=20,36,71,255`）。
  - **两平面 YCbCr 全彩视频修复**：`ycbcr-metal-test` 二分定位 `M2V_YCBCR_FILTER=exact` 软件滤波在 PanVK 下将 `MTLPixelFormatYCBCR8_420_2P(500)` 编成全黑输出；[TB375FCMetalTrace.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/TB375FCMetalTrace.h) 将默认切至硬件双线性滤波 `M2V_YCBCR_FILTER=device` 后，原生 Safari 4K SMPTE 彩条与 `Photos.app` `2452×1840` 视频全部恢复全彩实拍。
  - **4K 显存防 OOM 与缓存容错**：移植 `AdrenoMetal 397283c`（`NBCommandBuffer` `commit→finish/dealloc` RAII `CountedSurfaceGuard` 替代纹理缓存生命周期计数）+ `gHeldImports` 跳过 `>=4 MiB` `IOSurface` + `METAL2VULKAN_SHADER_CACHE_OPTIONAL=1`（消除偶发 `ShaderCacheError os error 14`）；多标签 + 4K HEVC 压测显存由 `2,447 MiB` OOM 压平至 **8 个 `64800 KiB` 帧池**（稳态连续 375 帧 `0` 掉帧，冷启全栈后 `backboardd` 仅 `202 MiB`）。
  - **Safari 网页文字**：`cg-text-test` 确认 iOS 17 `QuartzCore-default.metallib` 的 `CA::CG` `buffer_image_blit` 与 iOS 16.5 字形记录不兼容；Data 持久化 `WebKit2GPUProcessForDOMRendering=False` 后网页/HUD 文字 100% 锐利且 `WebKit.GPU` RSS `250→68–83 MiB`（`-67%`），WebGL 仍走 Mali-G615 Metal。
- **`CoreImage` Metal GPU 滤镜与 Apple `Maps.app` (`VectorKit`) 3D 矢量渲染（`HakiosMetal 886395c9…` + `system.apfs 04826922…`，`20261204T083030Z` / `20261204T084010Z`）**：
  - 放行 `Maps` 与 `ci-filter-test` 接入 `HakiosMetalDevice`；移植 `AdrenoMetal a38e12a`（`fillBaseLimits` 填充 `_MTLDevice` 基类 `limits` 22 项，修复 `CoreImage` 误判 0×0 纹理上限回退至空指针 `glDisable` 崩溃）；
  - 移植 `AdrenoMetal` `externFunctionNames`（解析 metallib `TYPE==5` 外部链接核）并补齐 iOS 16 `MTLLibrarySPI` `newFunctionWithName:constantValues:pipelineLibrary:error:` / `completionHandler:` 与 `newFunctionWithDescriptor:completionHandler:`；
  - `select-system.py` 保留 `VectorKit`/`CoreImage`/`SceneKit`/`SpriteKit` 共 24 个 `.metallib`（`16.87 MB`）写入 `system.apfs 04826922…`，`EXTRA_JOBS` 加入 `com.apple.geod`；实机 `ci-filter-test`（`CISepiaTone+CIGaussianBlur`）输出精确暖棕 `140,110,53,255`，Apple `Maps.app` 完整渲染 3D 矢量海岸线、地形阴影、高速路网（`G15`/`G228`/`G324`）、地名标注与 `Guides We Love` 卡片，冷启全栈共存峰值 `62.4 °C`、0 缺失方法、0 崩溃。
- **`SceneKit` 3D 与 `SpriteKit` 2D Metal 离屏/纹理渲染实机通过（`20261204T095413Z` / `20261204T095933Z`）**：同版 `HakiosMetal 886395c9…` + `system.apfs 04826922…` 下，`scenekit-metal-test`（`SCNRenderer` 光照 3D `SCNBox`）与 `spritekit-metal-test`（`SKRenderer` 2D 绿块 `SKSpriteNode`）均走 `Mali-G615 MC5` Metal 管线一次通过，`cb status=4 err=none`，精确像素回读（SceneKit `bg=26,51,102,255` / `center=97,9,1,255`；SpriteKit `center=51,216,76,255`），0 错 0 崩。
- **Mali CSF `CS_TILER_OOM` 动态堆扩展与四路重负载 Metal 应用共存（`6d725eb9…` + `HakiosMetal e1339043…`，`20261204T105901Z` / `20261204T110443Z`）**：
  - **内核 `CS_TILER_OOM` 修复**：Apple `Maps.app` 缩放至东京站高密度 3D 建筑群时耗尽初始 5 块 tiler heap，固件置 `CS_TILER_OOM`（bit 26）无人应答导致 tiler 端点卡死；参照上游 `linux-panthor`（`panthor_fw.h`/`panthor_heap.c`/`panthor_sched.c`）在 [tb375fc_mali.cpp](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/gpu/tb375fc_mali.cpp) 补齐 `CsOutput` heap 字段、`heapGrow()` 动态分配 2 MiB 块（`needKva=false` 省内核 VA）、`ackIrqMask = kCsTilerOom` 与 `serviceTilerOomLocked()`；实机东京站 3D 连续双击缩放与拖动实时触发 4 次 `CS_TILER_OOM`（`5→6→7→8→9/64` 块）零卡死、完整渲染街道车道与建筑群；
  - **`Notes`（PencilKit）与 `Photos`（PhotosUICore）接入 Mali-G615 Metal**：[TB375FCMetalCA.mm](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/TB375FCMetalCA.mm) 增加 `/private/var/tb375fc-metal/metallibs/<Bundle>/<name>.metallib` 动态回落（部署从 `rootfs.dmg` 提取的 299 KiB `PencilKit`/`PhotosUICore`/`PhotoImaging`/`NeutrinoCore`/`Freeform` `.metallib`），[TB375FCMaliMetal.mm](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/TB375FCMaliMetal.mm) 默认放行 `MobileNotes` 与 `MobileSlideShow`（并支持 `/private/var/tb375fc-metal/allow.txt` 热测试）；实拍 `Notes.app` 调出 PencilKit 浮动工具栏实时手绘抗锯齿笔触（`"Handwritten note"`）、`Photos.app` Tungsten Metal 相册网格与四路重负载 Metal（`backboardd` 196 MiB / `MobileNotes` 200 MiB / `MobileSlideShow` 111 MiB / `Maps` 195 MiB）+ `Files`/`Sileo`/`Settings` 同轮共存，DSI `1042 commits / 0 timeouts`、DVFS 0 降频、0 崩溃。
- **桌面小组件滑动闪烁/撕裂修复：`SwapWait` 退役同步与硬件 3 缓冲（`d6a738c0…`，`20261204T120629Z` / `20261204T121248Z`）**：
  - **根因**：此前 `MiniIOMobileFramebuffer.cpp` 的 `kFBMethodSwapWait`（selector 6）直接返回 `kIOReturnSuccess` 且缺失 `fb_inuse=1`，导致 QuartzCore 仅分配 2 块扫描表面（`sid=12/13`）并在 OVL 仍在扫描前台表面时提前复用清黑重绘——基线 `20261204T113106Z` 实测 **518/659（78.6%）** 活跃滑动帧发生前台覆写，连拍 `work/evidence/widget-flicker-20261204/r1/shot-0003..0005.png` 清晰可见时钟/日历/备忘录/右上组件被水平撕裂并出现黑色清除带。
  - **修复**：移植上游 `hakios-xnu-mtk-new` `fb_inuse=1`/`fb_queue=3`（[m4-fb-swap-inuse.patch](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/patches/m4-fb-swap-inuse.patch)）与 `zeroninefourfour/iPocOS`（`ios16/kernel-hardware.patch` trial 139）原生 `IOMobileFramebuffer::swapWait()` 退役判定（[m4-fb-swapwait.patch](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/patches/m4-fb-swapwait.patch) + [tb375fc_scanout.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/display/tb375fc_scanout.h) 原子 `gTBScanCurrentSid`）：直扫活跃时 `op=0` 要求 `fShownSwap > id`，`noBlock` 返回 `kIOReturnBusy`，驱动 QuartzCore 自动从 4 槽 `gScanoutPool` 分配第 3 块物理连续扫描表面（`sids=12,13,17`）。
  - **实机验收**：主屏滑动 12 帧连拍（`r2/`）与 Today View 模糊小组件滑动/滚动 + 锁屏息屏唤醒 12 帧连拍（`r3/`）共 24 帧全部零撕裂、零黑带、零闪烁；2,278 次翻页 `ov_q=0 / ov_s=0`、`SwapWait late=0`、DSI `timeouts=0 / mismatches=0 / relatch=0`、息屏唤醒 `underrun=0`、`METAL-SMOKE failures=0`。
  - **VSync 相位锁定调优（`tb375fc-m4-swapwait-vbl` `363abbb2…`，`20261204T123018Z`）**：在 [tb375fc_scanout.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/display/tb375fc_scanout.h) 将 `tbDsiVSyncDue` 周期校至面板实测值 `6958 us`（`143.728 Hz`）并将 `gTBDsiVSyncPhase` 改为可写静态变量暴露 `kern.hakios.tbvsync_us`（避免写 `TUNABLE` 只读段）；开启 `ca_vbl=1` 后单次开机在线扫 `0 / 200 / 500 / 800 / 1500 / 2500 / 3500 / 4500 / 5500 / 6500 us` 确认 **`tbvsync_us=500`** 最优（与 `ipocos` trial 140 一致）：同口径 `gov=1` 下中位帧间隔由 `13.064 → 6.973 ms`（144 Hz 满拍，`<8 ms` 占比 `49.7% → 55.0%`）、活跃均帧 `89.15 → 94.38 fps`（`gov=0` 满频对照 `104.77 fps` / `p95=13.91 ms`）；整轮 16,143 次翻页 `ov_q=0 / ov_s=0`、`SwapWait late=0`、DSI `0 timeouts / 0 relatch`、锁屏唤醒 `underrun=0`、`METAL-SMOKE failures=0`。
- **Metal 幂等构建修复、`AdrenoMetal` PR #79 与 `Photos` Edit 崩溃定位（`HakiosMetal 00bb7c9c…`，`20261204T162130Z` / `163255Z` / `164351Z`）**：
  - 修复 [build-plugin.sh](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/build-plugin.sh) 与 [patch-frontend-ios16.py](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/patch-frontend-ios16.py) 增量重跑累积 9 份 `_countedSurfaces.add`/`release` 与 8 份 `>=4 MiB` guard 的缺陷，改为每次从 `ken-malimetal` 干净重生成且幂等校验通过（`add=1/release=1/guard4m=1`）；移植 `AdrenoMetal` PR #79（`545f65b`，以 `std::mutex _callbackLock` 替换 `NBCommandBuffer` 全部 8 处 `@synchronized(self)` 防死锁）；[TB375FCMaliMetal.mm](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/TB375FCMaliMetal.mm) 默认放行 `Freeform` 与 `Weather`。连续 3 轮实机 `METAL-SMOKE failures=0`、`ov_q=0/ov_s=0`、`SwapWait late=0`。
  - **Photos Edit 崩溃定位（`20261204T164351Z`）**：点击 `"Edit"`（`0.87, 0.048`）后 `MobileSlideShow` 在 `-[NBDeviceMethods newTextureWithDescriptor:] → nmb_texture_new → metal2vulkan_runtime::texture::host_copy::write → panvk_host_copy.c:166 (pan_store_tiled_image)` 处触发写越界页错（`esr=0x92000046`），待下一轮检查 `panvk_host_copy` 的 BO 映射/3D LUT 纹理偏移。
- **`Photos` Edit 并发 `mmap` 竞态修复、`AdrenoMetal` PR #78 与 `RenderBox` metallib 补齐（`PanVK 269847b9…` / `HakiosMetal 2bc4d75c…`，`20261206T174956Z` / `180639Z` / `184612Z`）**：
  - **根因**：实机插桩证实 `MobileSlideShow` 多线程并发调用 `panvk_CopyMemoryToImage` 写入同一 4 MiB 池 BO（`bo_h=14`）的子分配纹理时，`drm_darwin_mmap` 经 `IOConnectMapMemory64` 返回同一任务 VA，先完成的线程调用 `drm_darwin_munmap` 无引用计数直接解映射共享 VA，导致其余线程在 `pan_store_tiled_image` 循环中触发写页错（`esr=0x92000046`/`0x92000047`）。
  - **修复**：新增 [m4-drm-mmap-refcount.patch](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/patches/m4-drm-mmap-refcount.patch) 并在 [build-mesa.sh](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/build-mesa.sh) 接入，为 `drm_darwin_mmap`/`munmap` 增加互斥保护与按 handle/VA 引用计数（仅 `refs == 0` 时调用 `IOConnectUnmapMemory64`）；同时在 [patch-frontend-ios16.py](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/patch-frontend-ios16.py) 移植 `AdrenoMetal` PR #78（`e14b5d0`）失败 CB 派发 `scheduledHandlers`；并在 Data `/private/var/tb375fc-metal/metallibs/` 补齐被裁剪的 `RenderBox.framework` / `CoreImage.framework` / `Metal.framework` `default.metallib`（修复 `Weather` 加载实时预报后 `RenderBox` 缺 metallib `abort()`）。
  - **实机验收**：热推（`20261206T174956Z`）与新默认候选 `tb375fc-m4-daily-20261207`（`f457e4ee…`，`20261206T184612Z`）冷启动均 `METAL-SMOKE failures=0`，`Photos` Edit 完整进入视频/图片编辑界面零崩溃（`work/evidence/photos-edit-fix-20261206/shots/shot-0012.png`、`work/evidence/m4-daily-20261207/shots/shot-0001.png`），`Weather` + `Maps` + `Notes` + `Files` 同轮零崩溃、`ov_q=0/ov_s=0`、`SwapWait late=0`、DSI `0 timeouts`。
- **CoreAnimation 无纹理片元变体匹配修复（`HakiosMetal 7a2eb7f1…`，`20261206T191128Z`）**：
  - **根因**：在 `AppStore` 切换页签时 `QuartzCore` 请求 `TcimA2Xhf_Iclr`（无纹理颜色输入，顶点 `VfxXh` 无 `texcoord0A`），[TB375FCMetalCA.mm](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/TB375FCMetalCA.mm) `hm_ca_nearest` 与 `TcimA2Xhf_Ialp`/`TcimA2Xhf_Idst` 同分后按字典序选中含纹理输入的 `Ialp`（要求 `texcoord0A`），导致 `metal2vulkan` 返回 `UnwrittenFragmentInputs { inputs: ["texcoord0A"] }` 且 `backboardd` 调用 `_abort_with_payload`。
  - **修复**：在 `hm_ca_nearest` 增加 `hm_ca_input_no_uv` 约束，禁止无 UV 输入（`Iclr`/`Idst`）与含 UV 输入（`Ialp`/`Isrc`/…）互相替代，使 `TcimA2Xhf_Iclr` 正确回落至 `TcimA2Xhf_Idst`。
  - **实机验收**：`20261206T191128Z` 日志确认 `TcimA2Xhf_Iclr -> TcimA2Xhf_Idst`，`AppStore` 连续切换 `Today`/`Games`/`Apps`/`Search` + 搜索键盘 + `Files` 搜索键盘全程 `backboardd`（原 `pid 17`）与 `SpringBoard` 零崩溃、`ov_q=0/ov_s=0`、`SwapWait late=0`、`METAL-SMOKE failures=0`。
- **PanVK `CS_TILER_OOM` FBD 保护与前端 `IOSurfaceLock` / `parentRelative*` 加固（`PanVK 20ee157d…` / `HakiosMetal 0bcb4b8a…`，`2026-12-07`）**：
  - **PanVK**：新增 [m4-panvk-tiler-oom-fbd.patch](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/patches/m4-panvk-tiler-oom-fbd.patch)（合入上游 `mesa-panfrost` `e90d508`、`34ce9f0`、`c1584b1`、`141f953` `panvk/csf: preserve FBDs across tiler OOM`）并接入 [build-mesa.sh](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/build-mesa.sh)，防止 `CS_TILER_OOM` 触发后重提交命令缓冲覆写 FBD 导致 `VA 0x0` GPU 翻译页错。
  - **HakiosMetal 前端**：在 [patch-frontend-ios16.py](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/patch-frontend-ios16.py) 移植 `dracen-malimetal` `9145168`/`de64f6e`（`NBTexture` `replaceRegion`/`getBytes` 对 `IOSurface` 加 `SurfaceCpuLockGuard`：`IOSurfaceSetPurgeable(NonVolatile)` + `IOSurfaceLock(AvoidSync)`）及 `AdrenoMetal` PR #78（`parentRelativeLevel`/`parentRelativeSlice`）。
  - **实机验收**：`20261207T065125Z`/`065718Z`/`072705Z` 冷启动与跨深睡唤醒 `METAL-SMOKE failures=0`，`Maps` 3D、`Photos` Edit、`Camera` HW VENC 同轮共存 0 故障，`ov_q=0/ov_s=0`、`SwapWait late=0`、Mali fence `0 timeouts`。
- **合成编码优先级 54 与 `8528 Mbps` VSync 重扫（`HakiosMetal a3315a7f…` + `tbvsync_us=1000`，`20261207T080407Z` / `081123Z`）**：在 [TB375FCMaliMetal.mm](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/TB375FCMaliMetal.mm) 为 `backboardd` 默认启用 `NATIVE_METAL_ENCODE_PRIORITY=54`（实机日志确认 `now 54, result 0`），避免 AMP 4P+4E 下 `native-metal-encode` 与 `SpringBoard`（prio 46）争核落入 E 簇；配合面板门控 DRAM `8528 Mbps` 与 `tbvsync_us=1000`（取代 `500`）及可热写 `kern.hakios.tbfb_timeline`，主屏 16 手势由 `84.88 fps`（`<8 ms` `55.0%`）升至 **`119.57–124.49 fps`（`active 123.02–126.86 fps`，`<8 ms 85.1–88.0%`，`p50=6.950 ms`，Mali fence `3.30 ms`）**，Settings 竖滑 **`118.66 fps`**，8,520 次翻页 `ov_q=0/ov_s=0`、`SwapWait late=0`、`underrun=0`、`METAL-SMOKE failures=0`。
- **沙盒 XPC `MTLCompilerService` 编译与 Panthor MMU/缓存顺序修复（`HakiosMetal e1daaffb…` + `af5ba35e…`，`20261207T104808Z`）**：
  - 在 [patch-frontend-ios16.py](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/userland/metal/patch-frontend-ios16.py) 移植 `dracen-malimetal` `23212f6`，将 `codeGenRequest` 默认经 XPC 路由至 `com.apple.MTLCompilerService`（`targetData={0x1000a,0,0}`、`pluginPath=/System/Library/PrivateFrameworks/AGXCompilerCore.framework/AGXCompilerCore`，避免 `mediaserverd` 等严格沙盒进程内调 LLVM 触发 `SIGKILL`，并保留传输失败回落进程内编译与 `NATIVE_METAL_XPC_COMPILER=only|0` 开关）；实机 `NATIVE_METAL_XPC_COMPILER=only` 严格模式执行 `newLibraryWithSource:` 一次通过（`PASS XPC shader compile: names=kadd`，日志证实 Apple `MTLCompilerService` PID 202 离线拉起编译），`METAL-SMOKE failures=0`。
  - 在 [tb375fc_mali.cpp](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/gpu/tb375fc_mali.cpp) `asDisable()` 合入 `linux-panthor` `9a96e169c926`（先 `UPDATE(UNMAPPED)` 再发 `GPU_FLUSH_CACHES(CLEAN|INV, CLEAN|INV, 0)` 等 `GPU_IRQ_CLEAN_CACHES_COMPLETED`），实机 0 超时 0 页错。
