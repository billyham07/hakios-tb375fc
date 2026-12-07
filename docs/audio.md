# 音频（MT6897 / AW88394）

## 本机连线与参考

- 4×AW88394，芯片ID `0x2049`，I2C6 `0x11280000`，地址0x34–0x37；reset GPIO78–81。LK把reset留在IO_JTAG，必须切GPIO并拉低1ms/拉高2ms。
- LOS FDT：AFE `0x11050000/0x9000`；`mediatek,spk-i2s=<25 24>`即I2S_OUT4/IN4；ETDM四槽，OUT异步、IN同步；GPIO4/5/65为IN4时钟/反馈，GPIO62为OUT4数据，function 5。
- 本机 `spk_id=1`，厂商驱动据此选 `/vendor/firmware/aw883xx_acf_yc.bin`。两份ACF已保存在远端 `work/evidence/audio-20261116/`。
- 参考 `lenovo-mt8792-modules@60283c0/sound/soc/codecs/aw883xx/` 与 `sound/soc/mediatek/mt6897/`；上层参考 HakiOS `redwood_audio.c` / `redwood_speaker.c` / `audio_plugin.c`。2026-11-16接续fetch两仓无新提交。

## 已通过（2026-11-16）

- devloop `20261116T053258Z`：复位后4颗ID和默认寄存器可读。
- devloop `20261116T063625Z`：`tbamp=3` 从本机Music profile写入每颗46个寄存器，保持输出关闭/静音；RAM时钟切内部OSC，ROM读回 `0xf7fe`；DSP固件 `0x8c00` 1978字、参数 `0x9c80` 712字逐字写入并全部读回一致；4颗 `prepare=OK`。引脚恢复，主屏运行，返回LOS和boot/misc恢复通过。
- 候选 `work/artifacts/tb375fc-m4-audio-profile-20261116T063604Z`；原始USB日志 `work/logs/devloop/20261116T063625Z/usb-stream.log`。

实现：`devices/tb375fc/drivers/audio/tb375fc_amp.h`；`bin/tb375fc-audio-acf.py` 按厂商ACF目录和嵌套bin格式提取Music，校验CRC8/段长度/校验和。寄存器用LE解析，DSP用16位字转为I2C大端；私有生成头在XNU构建目录，不把固件放进设备源码。

构建时指定 `TB375FC_AUDIO_ACF=$PWD/work/evidence/audio-20261116/aw883xx_acf_yc.bin`，再运行现有Darwin构建器；未指定则编译无profile的数据桩，`tbamp=1/2`探针仍可用。实际本轮入口 `work/evidence/audio-20261116/run-profile.sh`。

## AFE / TDM / PCM（2026-11-16）

- `20261116T064240Z`：LK已打开AUDIO电源域（`PWR_CON=0xc200000d`）、PERI时钟和GPIO4/5/62/65；top mux已选APLL2/4、APLL2和APLL2/2，但APLL2还在隔离/断电（PWR=`0x80000002`），AFE模块门全关。
- `20261116T064649Z`：按厂商 `clk-pll.c` 开APLL2（PCW/24位小数和/16后为196.608MHz），清AFE模块门，开AFE/APLL2 engine，配四槽32bit 48k ETDM_OUT4主时钟/IN4同步；4颗功放PLL均 `0x0011`，DSP运行后 `0x0311`、WDT计数有效。O116/117、O118/119分别执行低音量正弦试播，再恢复。候选 `tb375fc-m4-audio-sine-20261116T064629Z`。
- `20261116T065052Z`：DL0从真实物理内存 `0x14187c000` 的4KiB S16LE立体声环播放750/1500Hz，经CONN116–119复制到四槽；DMA游标连续前进，硬件L/R监视寄存器读回生成的正负PCM值；4颗功放保持 `0x0311`，I/V反馈及捕获计数可读。停止后engine/OUT4/DL0恢复为 `0/0x009ff800/0x00310068`，引脚/PLL恢复，正常返回LOS。候选 `tb375fc-m4-audio-pcm-20261116T065032Z`。
- 本机GZ对厂商音频SMC返回 `-5`；已证实不挡DL0物理DMA。正弦/PCM硬件链已运行，听感尚未验收。

## CoreAudio 接入与当前卡点

- 复用已有 `/dev/hakios-audio` / `HakiosAudio.driver`；`tbafe=5` 接16KiB DL0环、有界FIFO和2ms补PCM/静音worker，复用HAL音量。返回前注销sink、停DMA、释放内存、恢复寄存器，watchdog等待音频worker退出。`20261116T065528Z` 裸写144000帧全部accepted/sent，refused=0、underruns=0，空闲补静音及停机通过。
- 默认精简jobs没有 `com.apple.mediaserverd`，导致AudioSession服务缺失；构建器对音频候选已补加载。`TB375FC_AUDIO_LOG=1` 将媒体stderr写到 `/private/var/tmp/tb375fc-mediaserverd.log`；`ipad-audio.jobs` 自动跑真实raw/AVAudioSession/AudioQueue。
- `20261116T071136Z` 日志证明HAL已加载，空路由来自J207 VirtualAudio的 `ActuatorSettingsFactory` 异常；隐藏iPhone Actuator还不够，alternate-VAD也无条件调用工厂。`tb375fc_audio_compat.c` 对该20F66模块UUID `2cf65abd-9b1d-3523-ba79-8cf67376fc60` 的一条指令，跳到它已有的空/default设置分支，不改产品身份。`20261116T072507Z` 已实机修通延迟初始化（Allowing all devices），Speaker/Hawking/Codec端口发布；AudioQueueStart=0、43次回调。但系统输出route仍为空，HAL送硬件帧数未增加，继续定位。
- 后续发现原厂资源提取器硬编码 `Library/Audio/Tunings/D22/`，iPad缺全部J207 VAD/AU配置。已修 `bin/ipados-tb375fc-ipad-profile.py`，新profile按board选择；现有profile已从原rootfs.dmg补提取83个J207文件（584651B），更新system.files/manifest。`20261116T073715Z` 新系统卷 `b0f9641c…` 已写入并回读通过，J207缺资源的日志已消失；但AudioQueue仍走空route，HAL帧数未增加。标准 `AudioQueue CurrentDevice=Speaker` / `AVAudioSession overrideOutputAudioPort` 均未送入硬件。后续补回原生 `/product/audio` 两属性并去掉不存在的haptics节点（`bin/tb375fc-identity-header.py` / `stage0/xnu_boot.c`，`20261116T075913Z`），元数据正确但空route仍在。
- **空route根因与修复**：Data卷上持久化的MobileGestalt缓存（`/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist`）是在stage0还发 `/product/haptics` 节点时生成的，一直回答 `DeviceSupportsHaptics=true`。VirtualAudio据此建iPhone专属的 Actuator/SpeakerAlert alternate-VAD，Speaker端口更新时向J207路由库查不存在的 `cbkg` 分类而抛异常，route为空。先用mediaserverd内interpose把该键答false验证（`20261116T083053Z`：`cbkg` 归零，route=Speaker，两次AudioQueue使sink accepted 144000→438912→733824，零拒收/欠载）；再在线移走缓存（备份 `/private/var/tmp/MobileGestalt.plist.bak-20261116`），`mg_test` 即答false，系统重建缓存后用**不带interpose**的旧候选 `tb375fc-m4-audio-reference-hal-20261116T081553Z` 复跑（`20261116T084539Z`）同样 route=Speaker、accepted=438912。interpose已从源码移除。**改动stage0身份/设备树能力节点后要删这份缓存**。HAL用完整参考设备集（构建器默认；`TB375FC_AUDIO_NO_COMPANIONS=1` 才精简）。功放启动序列已清PWDN/AMPPD/HMUTE（-24 dB），听感未验收。
- 此前排除的方向：`cbkg→csav` 别名（只换成RoutingManager:2891前置条件失败）、只暴露Speaker、通用transport/UID（缺 `lcID`，VirtualAudio拒收设备）、强制 `CurrentDevice=Speaker` / `overrideOutputAudioPort`；补回原生 `/product/audio` 属性与去掉haptics节点保留（元数据正确）。
- **音量与提示音（`20261116T090202Z`）**：`AVSystemController setVolumeTo:forCategory:`（音量键/HUD走的同一路径）设置并回读成功；J207扬声器是软件音量，功放寄存器不变（`volume generation` 保持1），送进DL0的样本峰值随之缩放：1.0→3977、0.5→199、0.1→6（sink的peak已改为每5秒窗口重置）。`AudioServicesPlaySystemSound(1104)` 使sink新增104448帧。测试入口 `tb375fc-audio-test volume <0..1>` / `sound [id]`。
- **mediaremoted（`20261116T093707Z`）**：自 `071136Z` 加入mediaserverd起，SpringBoard一直约245% CPU（MediaRemote的XPC处理循环重连不存在的 `mediaremoted`，spindump见 `work/evidence/datavol-20261116/sb-spin.txt`），CPU到85–90 °C降频，手势帧率94→71 fps。构建器为音频候选一并加载 `com.apple.mediaremoted` 后SpringBoard回到11–22%，手势94.0 fps、零降档，音频route与帧数不变。
- **音量键（`volkeys` 轮）**：`rwtouch button voldown×2 / volup×3` 使系统音量 0.5→0.4→0.55，截图1301顶部出现音量HUD条（`work/evidence/datavol-20261116/volkeys/`）。系统音量已留在1.0。
- **无声根因：ETDM配置（`etdmlos` 轮 `20261116T1137xxZ`）**：首次试听无声，播放中功放I/V反馈为0。抓了LOS出声时的基线（`los-playing.txt` 4颗功放寄存器、`los-playing-afe.txt` 整段AFE regmap、`los-start-dmesg.txt` 厂商启动日志；LOS侧先 `mount -t debugfs`，用Twelve经 `content://media/external/audio/media/<id>` 播放），再用 `tbafe_dump=1` 在本机播放中打印同样内容做差分（`ampdump/afe-diff.txt`、`amp-diff.txt`）。此前按源码推出的ETDM IN4/OUT4 CON1–CON4/CON8、cowork（`0x1544/1550/13c4/13c8/13cc/13d0/13e0/15e0/1204`）与LOS全不相同，已改为LOS实测值；0x34/0x36的I2SCTRL CHSEL改为left。之后播放中4颗功放I/V均有实值（如I=0147 V=015e），`0x20` 与LOS一致。上限由Music−24 dB放到−12 dB。
- **听感验收通过**：用户在 `etdmlos` 轮确认听到间断试听音（`tb375fc-audio-test queue 900 16000`，系统音量1.0）。正式候选 `tb375fc-m4-audio-ok-20261116T114050Z` 全套回归通过。
- **麦克风硬件与 HAL 接入（`20261203T175301Z`）**：新增 `devices/tb375fc/drivers/audio/tb375fc_mic.h`（参考 `ipocos` `hakios.mtk_audio.c` + `buntos-TB375FC` `0162/0163`），在 MT6368（SID 5）AIN0 + MT6685 XO_BBCK5（SID 9 `0x79e`）+ MT6897 AFE ADDA_UL0→VUL0（AFE SRAM `0x11060000` 16 KiB）上提供按需启停的 `/dev/hakios-mic`（48 kHz S16LE 单声道）。首轮实机即通：内核 500 ms 硬件探针 23892 帧、`RC=0x0d`、`nz=23299/23892`；`/dev/hakios-mic` 2s 裸读 125284 帧；`mediaserverd` + `HakiosAudio.driver` 自动发布 `iPad Microphone`（`Built-In Microphone`）并完成 2.04s/2.04s/3.54s 连续读取（0 short reads），`m1a_state=3` 正常返回。
- **四喇叭左右分轨验证、麦克风去直流瞬态与 `AudioQueueNewInput` 声学闭环（`2026-12-07`，`20261207T064440Z`/`065125Z`/`065718Z`/`072705Z`）**：
  - **四喇叭槽位与柔和默认衰减**：在 [tb375fc_pcm.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/audio/tb375fc_pcm.h) 将默认硬件衰减上限由 `-12 dB` 调至 `-18 dB`（`kern.tbamp_atten=144`，对照 `buntos-TB375FC` `HiFi.conf`），并新增 I2C6 锁保护的 16 点峰值反馈 `kern.tbamp_iv`。实机播音中段测得：静音 `0x34..0x37` `Ipk/Vpk = 8/8, 5/9, 8/11, 10/9`；纯左声道 **`0x34` 左上 `45/70`、`0x35` 左下 `44/78`**（右 `9/8, 8/12`）；纯右声道 **`0x36` 右上 `47/73`、`0x37` 右下 `40/73`**（左 `11/9, 7/8`）；立体声四喇叭均衡起振（`26/31, 23/32, 22/28, 22/29`），四颗全响且左右声道映射完全精确。
  - **麦克风去直流瞬态与 `AudioQueueNewInput` 客户端闭环**：在 [tb375fc_mic.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/audio/tb375fc_mic.h) `tbm_start_locked()` 启动后等待 `80 ms`（35 Hz ADDA UL0 HPF ~17 τ 稳态）再对齐 `tbm_tail`，并在停止时保护活跃扬声器的 `0x0014` AFE 位：实机启动 `-18000` 直流瞬态彻底消失（`tbmic_probe=500` `min=-73 max=288 mean=6 rms=33`、`mic-raw` `mean=0.5 rms=19.3 peak=246`）。补齐 `kTCCServiceMicrophone` 签名并移植上游 `hakios-xnu-mtk-new` `origin/common:components/audio/audio_plugin.c` 无锁 `get_zero_time_stamp()` 后，`tb375fc-audio-test` `record-only`/`record` 均实收 `97,280` 帧（0 short reads），低音量声学环回 1 kHz Goertzel 能量提升 **11.3×**（`2.0 → 22.6`），`record_test`（`AVAudioRecorder`）实时电平 `-32/-23 dB`。
  - **耳机说明**：核实 TB375FC 无 3.5 mm 耳机孔，有线耳机为 USB-C 模拟音频（`FSA4480` 开关），随 USB-C/TCPC 后移。
- **扬声器冷播放爆音定位与修复（`2026-12-07`，`20261207T085418Z` → `20261207T090536Z`）**：
  - **实机麦克风复现与根因**：在基线候选 `fa4e0ce9…` 上经本机麦克风实时录音对比 `raw-1024`（21.3 ms 块）/ `raw-4800`（100 ms 块）冷播放（静默 ≥ 1.2 s 后发 10 ms 余弦淡入 440 Hz 正弦波）：AW88394 唤醒本身无硬件尖峰，但**首块音频结束处必现 10–16 ms 硬零断层与重启尖峰**（`raw-1024` `42→64 ms` 断层 `rms 82→16→114`、`peak 180`、`d1 62`；`raw-4800` `+100 ms` 处 `rms 73→29→124`、`peak 192`）。根因在 [tb375fc_pcm.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/audio/tb375fc_pcm.h)：`silent_ring` 唤醒后将 `produced = consumed + 256` 并立即向 `consumed + 1024` 急切填充，首块数据被瞬间抽走 768 帧导致下一周期到达前 FIFO 排空并被硬填入 ~768 帧（16 ms）零样本；同时 `tb375fc_afe.h` 在 DL0 DMA 启动前即解除 `HMUTE`、缺少 `-90 dB` 阶梯淡入淡出。
  - **修复与实机验收**：在 [tb375fc_pcm.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/audio/tb375fc_pcm.h) 改为双阈值环形缓冲（冷启预留 `AF_COLD_PREFILL=512` 帧、实音频最大超前 `AF_MAX_LEAD=2048` 帧、仅当 FIFO 空且 `produced < consumed + 256` 才填零、以 `silent_frames >= nframes` 精确切回 `silent_ring`、断流/欠载 64 帧线性淡出、64 B 对齐刷新、`consumed = cur0` 相位对齐，以及 6 dB/1 ms 硬件音量阶梯淡入淡出）；在 [tb375fc_afe.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/audio/tb375fc_afe.h) 改为先启全零 DL0 DMA 再按 `-90 dB` 解静音并清 `SYSINT`，停机先淡出至 `-90 dB` 并置 `HMUTE` 等 4 ms 后再下电；[tb375fc_amp.h](file:///root/tb375fc-adb/ipados-port/devices/tb375fc/drivers/audio/tb375fc_amp.h) 进入流循环前即写入 `kern.tbamp`。候选 `tb375fc-m4-audio-coldpop-20261207`（boot `37321134…`）实机复测：`raw-1024`/`raw-4800` 26 ms 精确起声、全程 0 断层 0 尖峰（`peak ≤ 145`、`d1 ≤ 38`）、`queue-cold` 150 ms 平滑起声、`record-only` 97,280 帧 0 错、`underruns=0`。
- 后续可选：AW88394 阻抗/vcalb 校准与低电量限幅（`buntos` `0164–0167`）、DSP CRC 校验与旧补丁清理。
