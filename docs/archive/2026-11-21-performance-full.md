# 硬件性能只读调查与计划（2026-11-10）

数据来源：`devices/tb375fc/drivers/probe/tb375fc_probe.h`（tbprobe=1，只读）轮 `20261110T014104Z`（60 s / 240 s 两次采样）；LOS 侧 `work/usbnet/perf-survey-los.txt`、`ufs-survey-los.txt`。

## CB fence、CPU 链与 Fat LTO（2026-11-15）

GPU1400MHz、fb_hz=144、24次同样手势，证据 `work/evidence/cb-fence-20261115/`。正常/提前等待使用同一插件 `a4dd8103…`，LTO只改Rust编译配置；CPU3.2GHz轮使用原默认 `e31be358…`。

| 配置 | 窗口fps | 重放 / 提交→scheduled ms | GPU/CB ms | SwapEnd→翻页均值 / p95 ms |
| --- | ---: | ---: | ---: | ---: |
| 正常等待、无LTO、CPU2.8 | 92.97 | 6.153 / 7.567 | 9.276 | 13.475 / 20.928 |
| 提前等待、无LTO、CPU2.8 | 93.94 | 6.416 / 7.979 | 9.932 | 25.521 / 39.748 |
| 原插件、CPU3.2 | 95.99 | 5.827 / 7.295 | 9.612 | 14.148 / 25.999 |
| **Fat LTO、正常等待、CPU2.8（默认）** | **94.25** | **5.715 / 7.215** | **9.541** | **14.581 / 27.360** |

- 提前等待只把串行等待移到swap反压/呈现排队，吞吐无实质收益、延迟近翻倍，Data开关文件已删。按手势窗口核验，正常2016个CB的重放起点全在P核，提前轮亦几乎全在P核；不用再试“小核误调度”假设。
- 上游 `ken-malimetal@ed4d549` 默认Fat LTO/单codegen，本机构建曾遗漏。补齐后重放 **−7.1%**，插件 **29.82→21.56MB**，帧率仍约94；相同手势跨度的完整15s CPU窗，backboardd约74.33→71.62%（3/4个样本），kernel约24.1→24.2%。
- CPU3.2GHz仅约96fps，峰值86.13°C；2.8GHz无LTO基线74.34°C，LTO冷验83.66°C，均无降档。保留CPU2000/2800/2800与GPU1400MHz；没有上调CPU默认频率。
- 最终LTO冷验4轮文件/GPU、票号回绕/离屏、跨重启Data、主屏/设置/息屏唤醒通过；Mali/DSI超时0、Data400ms/error=0、boot/misc恢复。当前默认候选和插件见 [状态](status.md)。下一步仍是5.7ms编码重放和6/10-pass重CB，不再重复提前等待。

## GPU 瓶颈 A/B 与 1400 MHz 默认（2026-11-14 晚）

同一内核构建、fb_hz=144（另注者除外）、24 次主屏手势各一轮；基线为 `work/evidence/m2v555-20261114/final/{old,new}`。

| 轮次 | 窗口 fps | 间隔 p50 / p95 ms | GPU/CB ms | swap→翻页 均值 / p95 ms | >25 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| 旧栈 1013 MHz（基线） | 85.3 | 13.9 / 20.9 | 12.0 | 20.8 / 36.0 | 24 |
| **旧栈 1400 MHz** `144627Z` | **93.8** | **7.0 / 13.9** | 9.4 | 12.8 / 19.4 | 14 |
| 新栈 1013 MHz（基线） | 82.1 | 13.9 / 20.9 | 9.4 | 12.2 / 19.0 | 14 |
| 新栈 1400 MHz `145108Z` | 81.7 | 13.9 / 20.9 | 9.1 | 12.0 / 18.5 | 13 |
| 新栈 1013 MHz，fb_hz=72 `145600Z` | 63.8 | 13.9 / 20.9 | 9.7 | 12.6 / 19.4 | 28 |
| 旧栈 1013 MHz，`mali-postflush=0` `150053Z` | 85.7 | 13.9 / 20.9 | 12.0 | 20.8 / 35.8 | 23 |

- 旧栈卡在 GPU：1400 MHz 帧率 +10%、延迟减半。新栈卡在 CPU 串行出帧链：提频不动。
- 两个栈的 GPU/CB 都停在约 9 ms，没有按频率比例继续降；原因未查（推测含 pass 之间等 CPU 的空档）。
- 作业末尾的 postflush 没有可测代价；fb_hz=72 锁不住帧，间隔更差。
- 1400 MHz 两轮零降档，实时峰值 71.9 °C，末段电池约 −900 mA（1013 MHz 约 −600 mA）；负载窗约 3 分钟。
- **驱动默认 `tbmali_freq` 760 → 1400 MHz**（`tb375fc_gpu.h`），温控梯子从 1400 起降。旧栈 1400 MHz 之后手势内间隔约 10.2 ms，已接近 CPU 链（swap 后 2.5 ms 提交 + 约 7 ms 到 scheduled）；再往上要改这条链。

证据 `work/evidence/gpu-ab-20261114/`（`ab.sh`）。

## 当前命令缓冲硬件时间戳与性能档（2026-11-14）

`mali-timeline=1` 复用MaliMetal真实Vulkan时间戳，每2秒输出完成CB。解析器按commit uptime对齐手势标记，GPU start延迟为commit→GPU首时间戳，覆盖编码重放/提交阶段；各区间独立展示。760MHz基线`183945Z`与1013MHz初验`184441Z`为同内核/同插件代码、同24手势；另两次1013MHz冷验包含精简插件及group代数诊断修正。

| 指标（ms，均值，注明者为p95） | 760MHz基线 | 最终1013MHz冷验 |
| --- | ---: | ---: |
| 创建→commit | 0.640 | 0.628 |
| 编码重放延迟 | 5.326 | 5.157 |
| 运行时提交 | 1.409 | 1.326 |
| commit→GPU首时间戳 | 9.224 | 5.891 |
| **GPU时间 / p95** | **14.061 / 20.100** | **10.943 / 15.5** |
| GPU结束→完成回调 | 0.334 | 0.324 |
| presenter排队 | 4.080 | 0.437 |
| Mali fence剩余等待 | 11.923 | 9.897 |
| DSI提交等待 | 3.627 | 3.592 |
| **SwapEnd→翻页 / p95** | **20.470 / 43.795** | **13.936 / 19.824** |
| 原窗口 / 手势内间隔fps | 54.01 / 57.10 | 54.79 / 57.98 |

同源码频率对照的初验为GPU11.114ms、呈现14.085ms/p95 20.082ms；后两次性能档复验均约14ms/20ms。常见重CB为6 pass/约10645 kpx与10 pass/21247 kpx，760MHz约13/20ms，1013MHz约10/15ms。硬件YCbCr滤波14.101ms对精确滤波14.061ms无收益，默认保留exact。

性能档使用 `tbmali_freq=1013000`，GPUEB原厂OPP24、PLL实读1,012,999kHz、VGPU/VSRAM 0.825V；沿用现有温控、降档梯度和返回恢复。三个性能档冷验最高72.672°C、无降档；**默认持续档仍760MHz**。下一步减少约5.2ms编码重放与重CB，并做性能档长时功耗评估。

最终1201个CB硬件计时均有效、clock_inconsistent=0；正式四轮16次文件/GPU、96手势与UI/干净卸载通过。完整uTrace曾耗尽32MiB clone池并触发backboardd重启，已撤出最终插件；旧进度探针按group ID继承计时的误报也已用Group.serial修复，探索失败单列在汇总中。证据：`work/evidence/gpu-cb-20261114/summary.json`，passed=true；候选见[GPU](gpu.md)。

## DSI单节拍基线（2026-11-14）

实机 `174812Z` 软件节拍基线 → `180006Z` DSI 单节拍最终版，均为默认 CPU/GPU 档、Mali 100 µs 完成通知合并、24 次同样手势。每帧从 SwapEnd 起计时，`tbfb_timeline=2`；完整数据在 `work/evidence/gpu-profile-20261114/summary.json`。

| 阶段（手势帧均值，ms） | 软件节拍 + DSI | 仅 DSI 节拍 |
| --- | ---: | ---: |
| SwapEnd hook / 入队反压 | 0.947 | 0.732 |
| presenter 排队 | 7.856 | 3.938 |
| Mali fence 等待 | 6.809 | 12.000 |
| IOSurface 等待 | 0.001 | 0.001 |
| 软件节拍等待 | 6.549 | 0.000 |
| DSI 翻页等待 | 3.510 | 3.596 |
| **SwapEnd→翻页完成** | **25.673** | **20.272（−21.0%）** |
| 同一总延迟 p95 | 43.746 | 43.806 |
| 原标记窗口 fps | 52.73 | 53.49 |
| 手势内相邻帧间隔 fps | 55.66 | 56.46 |

帧率保留两个口径：原窗口包含 sysctl/手势命令交接与首帧空档；新增 `active_interval_fps` 只按同一手势内实际相邻帧算，不把两者互相替代。移除软件等待后更早开始等待 GPU，fence 等待成为主项（p95 17.351 ms）；呈现长尾仍约43.8ms，下一步细分命令缓冲/重 pass。

最终 1136 个手势帧均为硬件单节拍，复制回退/无 DSI IRQ 时保留旧软件节拍；`tbfb_hw_pace=0` 可切回原路径。kernel 22.03%→22.00%、backboardd 39.33%→39.27%，CPU 基本不变。三轮共12轮文件/GPU、72次手势及 UI/干净卸载通过，设备恢复 LOS；当前候选见 [GPU](gpu.md)。

## 现状

| 项 | LOS | iPadOS（LK 交接后） |
|---|---|---|
| CPU 拓扑 | 4×A510（cpu0-3，最高 2.2 GHz）+ 3×A715（cpu4-6，3.2 GHz）+ 1×A715 超大核（cpu7，3.35 GHz），sugov_ext + mtk-cpufreq-hw | 8 核全部 online，但全在 cluster 0、type 0（对称，不分 P/E 核） |
| CPU 频率 | 动态 400-3350 MHz | 固定：小核 1300、大核 1300、超大核 1200 MHz（PERF_STATE 9/20/22，therm_sram 0x210-0x218 吻合；实测每核约 1300 MHz）。cpufreq-hw ENABLE：domain0=0x301，domain1/2=0 |
| 温度 | 约 68 个 thermal zone，23-30 °C | therm_sram 可读（MCUPM 在跑）：CPU 35-38 °C，最高值 60 s 38-40 °C → 240 s 41-43 °C（还在升）；GPU/APU 温度槽是无效值；MT6685 NTC 原始值可读 |
| GPU Mali-G615 | 空闲时断电（MFG0=0） | **MFG0 上电**（SPM_XPU_PWR_STATUS=0x3，MFG_RPC=0x01ff8120），没有驱动，白白耗电发热 |
| 显示 | GPU 合成 | MiniIOMobileFramebuffer 2944x1840@60，CoreAnimation 走 CPU 软件渲染（HakiOS 的 Metal 只支持 Adreno） |
| UFS | HS-G4 x2，1 MiB 直读约 1.4 GB/s | 链路同为 HS-G4 x2 rate B（驱动从 LK 的 PWM-G1 x1 切上去）；驱动每次一条 4 KiB 轮询命令，约 225 µs/条，约 18 MB/s |

## 排序计划（收益 / 风险）

1. **UFS 驱动吞吐**（收益最大、风险低）：链路已经满速，瓶颈在驱动。改成多块传输（单条 CDB 最多 256 KiB，PRDT 多段）+ 多槽排队 + 完成中断/批量轮询。目标 >300 MB/s。写保护白名单不变；只改读路径。风险：DMA 描述符错误只会读出错，不会写盘。
2. **关掉 GPU 电源域**（低成本，省电降温）：按 LOS 的 MFG 下电顺序（mtk-mfg/gpufreq）把 MFG 断电，显示不依赖 GPU。风险：顺序错误可能挂总线，需要先在只读轮确认 LOS 下电顺序；要用户同意（写寄存器）。
3. **温控保护**（必须在提频之前做）：内核线程读 therm_sram CPU 温度 + 电量计温度；超阈值（如 CPU 85 °C / 电池 45 °C）降频、限充电、最后安全返回 LOS。只读部分现在就能做。
4. **CPU AMP 调度**：在 ADT 里给 cpu0-3 标 E 核、cpu4-7 标 P 核（不同 cluster_id/type），XNU 的 AMP 调度器（Edge）就会区分。风险中：调度器 AMP 路径依赖 cluster 级别的 PMU/IPI 设置，可能需要补丁；失败表现为开机卡住→看门狗返回。
5. **CPU DVFS**：经 cpufreq-hw（MCUPM 管电压）写 PERF_STATE 选档，CPU 电压由固件随档位调，不直接碰 PMIC。先做静态档（如大核 2.4 GHz），再接 XNU 的性能控制器。依赖第 3 项。要用户同意。
6. **GPU 驱动**（成本极高）：Mali-G615 CSF 需要 CSF 固件、MMU、作业调度和用户态 Metal/GL 栈，iOS 用户态无现成实现。短期不做；CPU 渲染靠第 4/5 项提速。

## 风险说明
- 以上写操作都只碰寄存器，不写分区；每轮仍按 330 s 定时返回 LOS。
- 提频必须有温控；超大核 3.35 GHz 在被动散热的平板上会很快升温。
- 27/UniXNU M5 冻结，不涉及。

## 实现结果（2026-11-10 10:14-11:15 台北时间）

| 项 | 轮次 | 结果 |
|---|---|---|
| UFS 读路径 | `20261110T021432Z`、`20261110T024129Z` | 每条命令最多 16 块（64 KiB，数据页连续性先验证），去掉多余清零/CRC。基准 512×64 KiB：每条 1 块 54-58 MB/s → 每条 16 块 **559-591 MB/s**（原来约 18 MB/s），err=0。写路径没改。boot-arg `tbufs_blocks`、`tbufs_bench` |
| 温控保护 | `20261110T021432Z`（测试阈值 30 °C） | `drivers/thermal/tb375fc_therm.h`，每 500 ms 读 therm_sram。紧急：连续 2 次 ≥ `tbtherm_max`（默认 70 °C）或电池 ≥ 50 °C → 先恢复 DVFS/GPU/充电到 LK 值 → 卸数据卷 → `loader_return_early`。测试轮 200.9 s 触发，234.4 s 回到 LOS，restored |
| 温度传感器结论 | `20261110T030752Z` | 0x00-0x1c 是实时每核温度；0x220-0x228（CPU_MAX_TEMP）是 MCUPM 的峰值保持，升了以后不回落（实时 40 °C 时还保持 64.8 °C）。节流改为：实时 ≥ 60 °C 或峰值 ≥ 65 °C（`tbtherm_warn_cl`）；紧急仍看全部传感器 ≥ 70 °C |
| GPU 电源域 | `20261110T023026Z` | `drivers/gpu/tb375fc_gpu.h`（tbgpu=1）。回读发现 LK 已经把 GPU 断电：MT6368 VBUCK2 EN(0x240 bit2)=0，MT6363 VSRAM_MDFE EN(0x243 bit5)=0，SPM_SOC_BUCK_ISO 0x700 位已置，MFG1-14 关。只剩 MFG0（GPUEB 所在域，SPM 显示上电），没动。驱动只写本来没设的位，所以这轮实际零写入；放电电流无变化（约 −700 mA）。**结论：没有可省的 GPU 功耗**，之前"GPU 上电白白耗电"的判断不对 |
| AMP 调度 | `20261110T024129Z` | `board_config.h`（BCM2837）MAX_CPU_CLUSTERS 2 + `__ARM_AMP__`（`patches/m4-amp-topology.patch`），stage0 ADT 给 cpu0-3 `cluster-type`='E'、cpu4-7 'P'。XNU：cluster 0 type E mask 0xf，cluster 1 type P mask 0xf0，sched_amp。用户线程默认去 P 核，内核/后台线程在 E 核。XNU 只有 E/P 两类，超大核 cpu7 在 P 簇里（靠更高时钟区分） |
| CPU 提频 | `20261110T025137Z`、`20261110T030752Z` | `drivers/cpufreq/tb375fc_dvfs.h`（tbdvfs=1），写 cpufreq-hw PERF_STATE（MCUPM 管电压），每 15 s 最多 +300 MHz，每步回读 therm_sram 当前频率并在 E/P 两簇各绑 4 个线程测周期 |

### 提频测量（`20261110T030752Z`，tbchg=0，所以放电电流就是整机功耗）

| 档位（小/大/超大 MHz） | 实测 est_mhz（cpu0-3 / cpu4-6 / cpu7） | 电流 | 温度（实时最高 / 峰值） |
|---|---|---|---|
| LK 1300/1300/1200 | 1300 / 1300 / 1195 | −710 mA 空闲 | 39.6 / 47.2 °C |
| 2000/2200/2100（空闲） | 2021 / 2206-2227 / 2081 | −743 mA | 40.6 / 47.2 °C |
| 2000/2200/2100，8 核满载 13 s | 2001 / 2201-2224 / 2081 | **−1056 mA** | 约 55 → 60.4 / 64.8 °C → 节流 |
| 节流后 1700/1900/1800 | 一直保持到 285 s | −715 至 −728 mA 空闲 | 40-41 / 64.8（保持） °C |

- 单核性能：小核 +54%，大核 +69%，超大核 +75%（相对 LK 的档位）。
- 第一轮目标是 2000/2400/2400（`025137Z`）：升到 2400 后 15 s 内峰值传感器从 45.7 跳到 67.2 °C，节流一路降回 LK 档。所以默认目标定为 2000/2200/2100。
- 满载功耗约 +1.3 W（4.13 V × 约 0.35 A）。被动散热，8 核满载 13 s 实时温度就到 60 °C。持续负载只能撑在 1700-1900 MHz。
- 285 s 时（以及紧急时）PERF_STATE/ENABLE 恢复为 9/20/22、0x301/0/0，回读 1300/1300/1200 MHz。

### 还可以做
- 节流后温度回落时再升档（现在只降不升，偏保守）。
- 接 XNU 的性能控制器（按负载调频），不要一直固定在高档。
- 超大核单独限频。

### 回升滞回与默认开启（11:35-11:57 台北时间）

- 温控：0x220-0x228 是不衰减的峰值保持，现在只在**新峰值越过 `tbtherm_warn_cl`（65 °C）时触发 10 s**，不会永久挡住回升；是否“已经凉了”只看 8 个实时传感器（`t_live_mc`）。
- 提频：降档后保持；实时温度连续 `tbdvfs_cool_s`（30 s）低于 `warn − tbdvfs_hyst`（8 °C）才重新按每步 +300 MHz 升回目标。默认目标改成实测稳定的 2000/2200/2100 MHz（2026-11-12 已改为 2000/2800/2800，见下节）。
- `20261110T033537Z`（负载 45 s，warn 60）：live 最高约 55.7 °C、峰值保持 64.5 °C，没触发降档，负载下 2003-2007 / 2204-2229 / 2081 MHz。
- `20261110T034258Z`（测试用 warn 50）：120 s 时 53.3 °C → 降到 1700/1900/1800，负载提前停止；170 s live 41.2 °C 持续 30 s → 回升到 2000/2200/2100（1 次降档、1 次回升）；285 s 定时恢复 LK 值。
- 稳定性 `20261110T034956Z`（默认 ARGS + tbdvfs=1，AMP）：3 步升到 2021-2028 / 2221-2249 / 2080 MHz，无降档、无 panic，backboardd 30 s 起、SpringBoard 到 135 s 仍在建 surface，定时恢复 LK 档后 390.6 s 回到 LOS，restored。
- **`tbdvfs=1` 已加入 `work/datavol/build-cand.sh` 默认 boot-args**（AMP 本来就编进内核）。`tbdvfs=0` 可以关掉。

### 分级（step_wise）DVFS 与持续默认档（2026-11-12）
- **调速器**（`drivers/thermal/tb375fc_therm.h` `t_gov_step`，仿 Linux `step_wise`）：每次判决读实时传感器；≥ `tbtherm_trip`（85 °C）且比上次不降（>−0.3 °C）→ 降一档，在 trip 上但正在降 → 保持；≥ `tbtherm_warn`（90 °C）→ 降两档；低于 trip − `tbtherm_hyst`（5 °C）持续一段时间 → 升一档并重新计时；其间保持。100 °C 连续两次紧急返回 LOS 不变。
- **CPU**（`tb375fc_dvfs.h`）：每 `tbdvfs_gov_s`（4 s）判决一次，用最热核；每档 `tbdvfs_drop`（200 MHz），不低于 LK 档；回升需 `tbdvfs_cool_s`（15 s）。上升阶段的 15 s 间隔一旦到 trip 立即进入调速。
- **GPU**（`tb375fc_gpu.h`）：Mali 初始化后用原厂 `CMD_GET_OPPIDX_BY_FREQ` 建梯子，从目标档到 OPP 64：`0:1400 6:1300 12:1200 18:1100 24:1000 31:900 37:800 42:700 47:600 52:500 57:400 60:330 64:265`；每 `tbmali_gov_ms`（2 s）判决，用 8 个 CPU 传感器的**均值**（本机 GPU 温度槽无效），回升需 `tbmali_up_s`（10 s）；每 30 s 打印档位、温度、电池电流和各档停留时间。
- **原厂最高档对照** `20261112T155356Z`（2200/3200/3350 + GPU 1400，最热核驱动 GPU）：热点 cpu7 在 3.35 GHz 下 0.5 s 内 65↔90 °C；GPU 共降 18 次到 330/265 MHz，热点不降、fps 也不变（三批各 50 次主屏手势 27.56 / 28.02 / 27.74 fps）；CPU 在 3200/3200 ↔ 3000/3000 间摆 6 次；峰值 91.7 °C，90 °C 命中 8 次，电池平均 −474 mA。结论：此负载帧率不受 GPU 频率限制，热源是超大核；GPU 不该跟着 CPU 热点降，故改为按均值。
- **新默认（已写进驱动默认值）**：CPU 目标 **2000/2800/2800 MHz**（A510 / A715 / A715 超大核），GPU **760 MHz**（`tbmali` 开时；`tbmali_freq=0` 保留 LK 时钟）。验收 `20261112T160652Z`：600 s 常驻、150 次手势，**零降档**（CPU 0 / GPU 0），峰值 80.8 °C，传感器均值 ≤73 °C，**26.71 / 26.78 / 26.80 fps**（比最高档低约 3%），150 s 后电池平均 −341 mA（USB 接着，负值为放电）。
- 3 轮（含 `154858Z`：帧工具单次最多 50 次手势，参数被拒，提前正常返回）均有序返回并恢复 boot_a/misc。证据 `work/evidence/thermal-gov-20261112/`（`longload.sh` 长负载脚本）。旧驱动备份 `work/patches/bak/gov-20261112/`。

### 按线程 CPU 占用（2026-11-13，`20261112T164052Z`）

在默认档（CPU 2000/2800/2800 MHz、GPU 760 MHz）下，用内核按线程统计（`tbcpuacct`，每 15 s 打 Recount 时间差和 5 ms 抽样到 USB 日志）跑了与 `160652Z` 相同的 150 次主屏手势。634.9 s 有序返回，26.86 / 26.92 / 27.06 fps，峰值 79.0 °C，零降档。

负载窗（t=135–555 s、busy≥200%，27 个周期）平均 busy **249%**（P 128% / E 121%）：

- **backboardd 190.4%**（P 113.4 / E 77.0）是绝对大头。其中 `com.apple.coreanimation.display.primary` 单独平均 **40.4%**，几乎全在 P 簇，last CPU 分散在 cpu4–7，并不钉在超大核上。其余约 150% 来自一群未命名、tid 常换的 backboardd 工作线程（每个约 14%，P/E 大约各半），最像 CoreAnimation / Metal→Vulkan 工作池——没有独立的 MaliMetal/PanVK 进程，翻译发生在 backboardd 里。
- **kernel_task 42.6%，全部在 E 簇**。命名的 MiniIOMobileFramebuffer 拷贝线程（`frames to the panel` + 两个 helper）抽样合计约 **0.21 核**，与此前每帧 3 线程拷贝约 0.2 核一致。另有无名 kernel tid 0xbf 稳定 17%。
- **SpringBoard 14.3%**，几乎全在 P 簇。
- **cpu7 在负载下平均 70% 空闲**；P 簇整体约 66% 空闲。先前 3.35 GHz 时烤超大核，是因为那一档电压高、调度把 CA 线程放在最快核上；2800 MHz 默认档下负载已经摊开。

抽样里 kernel tid 0xcc 在四颗 E 核上都很高，但 Recount 从未把它列入 top 线程，也不可能同时占用 4 核，故不采信为热点。

结论：要提帧、降温，收益最大的是减少 backboardd 这一路的 CPU 开销（CA display.primary + 未命名工作池）。零拷贝排第二（约 0.21 个 E 核 + 带宽）。完成中断仍然最小（本轮 Mali fence waits 仍是 0）。代码：`devices/tb375fc/drivers/cpufreq/tb375fc_cpuacct.c`（`tbcpuacct=0` 可关）。证据 `work/evidence/cpuacct-20261113/`。首轮 `20261112T163803Z` 因内核栈溢出已修复（排序缓冲改为静态）。

### backboardd 未命名工作线程（2026-11-13，`20261112T173031Z` / `20261112T174427Z`）

在 `tbcpuacct` 上增加用户态回溯采样（`tbcpuacct_ustack=1`），并在负载中对 backboardd 做 10 s / 5 ms 的 `spindump`。同一 150 次手势、默认档。时间均为 Asia/Taipei。

诊断轮 `20261112T173031Z`（01:30:31–01:40:49，有序返回 614.8 s，boot_a 已恢复）：26.98 / 26.73 / 27.01 fps，峰值 78.2 °C，零降档，GPU 一直 760 MHz。负载窗 27 个周期平均 busy 248.1%（P 127.3 / E 120.7），backboardd **188.5%**（P 112.0 / E 76.4），`display.primary` **40.0%**，未命名线程每条约 14.0%，kernel 42.5% 全在 E，SpringBoard 14.3%。与 `164052Z` 基线（190.4% / 26.86–27.06 fps / 79.0 °C）一致。

这些未命名、tid 常换的线程是 **GCD `com.apple.root.default-qos` 工作线程**（约 13 条，另有十来条空闲队列线程被 spindump 省略）。它们经常被临时改名为 `com.apple.coreanimation.display.primary`。10 s 窗口里 backboardd 占用 20.3 s CPU，其中该队列合计约 12.5 s。热路径在 **QuartzCore**（层树递归，经 `libhakios.dylib` 的 `_my_render_update`）和叶子上的 **vImage / libsystem_m / libsystem_platform（memmove）**，不是 MaliMetal→PanVK 翻译：`HakiosMetal`、`libvulkan_panfrost` 在 spindump 中为 0 次。内核 ustack 对正在跑的用户线程常常只留下 `workq`/`pthread` 入口（保存现场偏旧）；少数非陈旧样本的 PC 与 spindump 的 `QuartzCore+1845616`（滑后 `0x18e5bd970`）一致。Nov 12 这几轮 `mali: user:` 遥测仍为 0（插件 `consoleLine` 对 IOKit 只尝试一次），Mali fence waits 仍是 0。

验证轮 `20261112T174427Z`（01:44:27 起，有序返回 611.8 s）：把 `libhakios` 的 `my_renderer` 从“第一次 `orig_renderer` 返回 NULL 就永远走软件光栅”改为约 0.5 s 重试、两分钟后才放弃（怀疑 Metal 插件晚于 backboardd 第一次询问）。26.70 / 26.65 / 26.86 fps，峰值 81.0 °C，零降档，GPU 仍 760 MHz，负载窗 backboardd **189.1%**（`display.primary` 40.1%，未命名 14.1%）。spindump 仍是同一条 default-qos + QuartzCore + vImage 路径，HakiosMetal 仍为 0。**没有测到收益**——要么渲染器本来已经成功，190% 就是 CA 的 CPU 合成/blit；要么 `orig_renderer` 一直失败，需要别的方式把 WindowServer 接到 Mali。代码：`userland/src/inject.c` 的 `my_renderer`；内核采样 `tb375fc_cpuacct.c`。证据 `work/evidence/bbd-cpu-20261113/`（含 `bbd-r2.spin` / `bbd-r3.spin`）。

下一步仍是减 backboardd 这一路：优先削减 CA 在 default-qos 上的 CPU 合成与全表面 vImage/blit（并查清为何手势负载下看不到 HakiosMetal），零拷贝其次，完成中断最后。

### 双 OVL 零拷贝长负载（2026-11-13，`20261113T022830Z`）

候选 `tb375fc-m4-ovl-direct-r2-20261113T022153Z`，实际 P1 的 20F66 用户态树，完整实现见 [gpu](gpu.md#g6-双-ovl-零拷贝2026-11-13)。同 P1 的 150 次手势 / 三批 + spindump，默认 CPU 2000/2800/2800、GPU 760 MHz。

下表统一按首次手势 mark 后 15 s 至最后 mark，取 15 s 计数窗均值（P1/R3 各 30 窗）；panel 为每核运行线程采样合计。此口径与下节旧汇总不同。原始计算：`work/evidence/ovl-direct-20261113/comparison.json`。

| 项 | P1 拷贝 | R3 零拷贝 |
|---|---:|---:|
| 三批手势 fps | 52.34 / 52.18 / 52.33 | **53.65 / 53.83 / 53.69** |
| 系统 busy（100%=一个核） | 104.22% | **64.36%** |
| kernel_task | 51.65% | **18.52%** |
| panel + helpers 采样占用 | 35.26% | **6.78%** |
| backboardd | 40.19% | 34.99% |
| 实时温度采样峰值 | 72.662 °C | 77.132 °C |

R3 **15810 次翻页、OVL 边界超时 0**，Mali fence 10581 次等待、超时 0；零降档、无 panic、无物理手势重叠；主屏截图和 boot/misc 恢复通过。R2 `022312Z` 另覆盖设置、锁屏黑屏、唤醒设置截图（24 次手势 53.30 fps）。主要收益是消除全屏 CPU 搬运，而非大幅提高 fps。

**新核实的既有问题**：R1/R2/R3 返回时 Data 卸载均达到 15 s 超时；回查 P1/P2 原始 `xnu.log` 也是如此。这些轮次的分区镜像恢复与 Data 干净卸载分别记录。**review 接续已修复**：超时最早从 G5 的真实 GPU 合成就已存在；`025849Z` 栈定位到 `LegibilityMemoryPool-*` 的 `ubc_destroy_named`，根因是 Mali 缺失真正的文件页识别 helper、长期 pin 住 vnode 页。接入 UniXNU-evb10 的文件页复制判定后，`20261113T030627Z`（多应用 + 72 次手势 + 48 轮表面缓存扰动）仍为 53.80/52.93/53.68 fps，Data 700 ms/error=0，HFSX 卷头干净。连续预留池也已从普通 LRU 分离，详见 [GPU review 接续](gpu.md#review-接续文件页导入与保护池2026-11-13)。

### GPU 合成重测与显示 fence 等待（2026-11-13，`20261113T012221Z` / `20261113T014029Z`）

根因：近期 20F66 的 `root.apfs` 没有 `/redwood/lib/HakiosMetal.bundle` → Data 的符号链接，系统卷上的 Extensions 链接悬空，CA 一直走 CPU 合成（即上一节 190% / ~27 fps 的画像）。P0 给 `build.sh` 补上 `TB375FC_METAL_DATA` 链接与硬失败检查，写 APFS 改为先写临时文件再改名（避免覆盖 36 个硬链接的旧产物），`devloop` 在 `metal=1` 且 60 s 内核时间戳内没有 `registered HakiosMetalDevice` 时把该轮标为 `invalid`。`TB375FC_METAL_DATA=1 SYSTEM=1` 重建后的 root SHA256 `d7b8a414…`，树内新 system 为 `9fe75084…`（未写入设备；super 尾部仍是已含 Extensions 链接的 G5 卷 `fe0ee51c…`，块数相同）。后续 kernel/root 构建不再自动设置 `SYSTEM=1`；系统卷重建、刷入均显式进行。36 个受旧原地写入影响的候选 `root.apfs` 不得用于重新打包；回退使用各自已嵌入 root 的完整启动镜像。

P1 验收轮 `20261113T012221Z`（09:22:21–09:33:31 Asia/Taipei，有序返回 666.1 s，boot_a 已恢复）：`HakiosMetalDevice` 在 34.8 s 注册。同一 150 次手势、默认档（CPU 升到 2000/2800/2800，GPU 全程 760 MHz，零降档）：

- 手势窗 fps **52.34 / 52.18 / 52.33**（均值 52.28，p50 间隔约 16.6 ms），约为软件合成基线 `164052Z`（26.86–27.06 fps）的两倍。
- 负载窗系统 busy **102.7%**（P 50.7 / E 52.0），相对基线 249% 腰斩。backboardd **30.9%**（基线 190.4%），其中 `native-metal-encode` 19.3%、`display.primary` 6.6%、`metal2vulkan-queue-wait-0` 4.9%；kernel **48.8%**（`frames to the panel` 及相关 helper 约 35%），SpringBoard 8.8%。spindump 中 HakiosMetal 581、libvulkan 205，vImage/memmove 为 0。
- 显示路径：驱动内每帧约 **3.5 ms** CPU（拷贝），Mali fence 平均 **6.3 ms/次**（≥500 µs 才计数，22.9 次/s，超时 0），5 s 窗约 10 次晚一拍刷新。`vkpipe` 96 条管线、失败 0、`wait_us=0`，shader cache hit=95 miss=0。
- 温度：30 s 快照的负载窗最热核均值 52.6 °C、最高 59.7 °C；驱动按 500 ms 采样记录的实时峰值 `peak=` 为 **72.7 °C**，不是簇历史 `history=`。P2 同负载 `peak=` 达 **82.8 °C**。两轮均低于 85 °C trip、零降档，默认档在 GPU 合成负载下验收通过；快照最高值不能当作全程峰值。

P2 按画像先做显示等 GPU：把 `tbMaliFenceWait` 的 `IOSleep(1)` 换成 `mali_fence_wait()`，200 µs 内短自旋、之后 100 µs 阻塞切片（`tbfb_fence_poll_us`），并留 `mali_fence_wakeup()` 给尚未接线的完成中断（`kJobIntMask` 仍为 0）。验证轮 `20261113T014029Z`（09:40:29 起，有序返回 668.0 s）：插件 35.0 s 注册，fps **52.48 / 52.38 / 52.53**（均值 52.46），backboardd 31.0%，fence 均值 6.5 ms/次，超时 0；手势窗 p95 间隔仍约 23 ms。**与 P1 无实质差异**——6.3–6.5 ms 主要是 GPU 作业本身，毫秒级轮询只占其中很小一部分。完成中断接线后最多再削切片粒度（约 100 µs），不值得为这一点再烧一轮。下一步按原计划把**零拷贝显示**提前（每帧约省 3.5 ms 驱动 CPU、约 0.35 个 E 核的 panel 线程），0041 / metal-flow 和跨管线缓存（负载下已 95/0 命中）靠后。证据 `work/evidence/bbd-cpu-20261113/`（`bbd-p1.spin`、手势与 USB 日志）。另：内核构建必须使用 hakios 树的 `XNU_SRC`；继承 20F66 userland 的 `XNU_SRC` 时 `xnu-build.sh` 会 cd 失败并误用旧 `hakios-kernel`，`darwin-build` 已钉死该路径。

## CoreAnimation 刷新率（2026-11-14）

面板实为 144 Hz（DSI EOF 间隔 6.94 ms，`scanout_ms` 最大 6.97）。`fb_hz` 默认 60 时，CA 节拍落在 2/3 个 vsync 上（间隔 p50 13.9 / p95 20.8 ms）。同一内核（`efe3049b…`）、1013 MHz、24 次主屏手势各一轮：

| fb_hz | 轮次 | 窗口 / 手势内 fps | swap→scanout 均值 / p95 |
| --- | --- | --- | --- |
| 60 | `20261113T185859Z` | 54.9 / 57.9 | 14.1 / 20.1 ms |
| 72 | `20261114T063227Z` | 65.1 / 67.9 | 16.3 / 31.4 ms |
| 120 | `20261114T064203Z` | 84.3 / 88.7 | 20.6 / 36.2 ms |
| **144** | `20261114T063723Z` | **85.4 / 89.7** | 20.9 / 36.0 ms |

三轮都全部 DSI 硬件翻页，零降档、无 STALL/fault，Data 卸载 error=0。`fb_hz=144` 已写进 `ipados-tb375fc-m3-darwin-build.py` 的 `RUNTIME_ARGS`。代价是排队多了约 7 ms（GPU 单帧约 12 ms，跟不上 6.94 ms 节拍），触控到画面的延迟尚未实测。证据：`work/evidence/fbhz-20261114/`（`round.sh`、`cmp.py`）。
