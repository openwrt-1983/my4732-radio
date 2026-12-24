# AirPlay 接收功能集成方案（调研版 v1.1）

> 状态：**调研+设计稿，待用户拍板后立项**。本文档不含任何已实施内容。
> 日期：2026-10-15（v1.1：互审 FAIL 后全面修订，P0×4/P1×9 已吸收，见 §11 互审记录）。
> 上游参考项目：[rbouteiller/airplay-esp32](https://github.com/rbouteiller/airplay-esp32)（592★，活跃维护，v0.2.1）。
> 结论速览：**技术上可行，中高风险，工作量评估 14~22 个工作日（含真机回归缓冲）**。四大利好（S3R8+8MB PSRAM 恰是上游推荐配置 / 本项目 esp_audio_codec .a 实测已含 ALAC 解码器且上游同样用 esp_audio_codec / **libsodium 已随 Arduino core 预编译、本固件 map 实测已在链接——上游加密依赖零替换** / 音频双核分工与上游完全一致）；三大硬约束（**会话期任务栈按上游实践必须留内部 DRAM ~27-35KB，与网收播放态 ~40K 空闲贴线** / Arduino 烘焙 sdkconfig 三项与上游调优值不符且不可改 / I2S 通道独占交接是 P2 的主要设计与崩溃面）。

---

## 1. 需求与目标

把本机（ESP32-S3 收音机，PCM5102 I2S DAC + 功放）变成 AirPlay 接收音箱：iPhone/iPad/Mac 在控制中心直接看到设备并投流播放，音频从本机功放输出。与现有 FM/SSB 收音、网络收音机构成第三个音源。

非目标：视频/照片投屏（上游也仅音频）、多房间同步输出（协议保留但不作为验收项）、AirPlay 发送端。

## 2. 上游项目调研（rbouteiller/airplay-esp32）

### 2.1 项目概况

| 项 | 事实 |
|---|---|
| 定位 | 独立实现的 ESP32 AirPlay 2 音频接收固件（协议逆向，非 Apple 授权） |
| 支持芯片 | ESP32 / S2 / **S3** / C5（蓝牙 A2DP 仅经典 ESP32，S3 不涉及） |
| 构建框架 | **ESP-IDF**（PlatformIO `framework=espidf`，platformio/espressif32 ^6.12 = IDF 5.5.0；本机 core 3.3.12 = IDF 5.5.5，差距极小） |
| 维护状态 | 活跃：531 commits、CI、mkdocs 文档站、23 open issues（2026-10-15 复测） |
| 推荐硬件 | ESP32-S3 + 8MB PSRAM + PCM5102A DAC（README 列出的标准方案之一，与本机硬件完全一致） |
| 许可 | **Non-commercial use only**（非商业使用免费，商用需作者书面许可）——本项目为个人 DIY，满足 |
| 明示风险 | "Not guaranteed to work with future iOS or macOS versions" |

### 2.2 架构与双流模型

音频管线：`AudioReceiver(RTSP) → decoder → AudioBuffer → AudioOutput(I2S)`。双核分工 **display 核0 / audio 核1**（`audio_stream_realtime.c` AUDIO_TASK_CORE=1）——与本机现状一致。

两条流路径（发送端自动选择）：

| 流 | 协议 | 编解码 | 缓冲 | 时序阈值 |
|---|---|---|---|---|
| Buffered（AirPlay 2 主路径） | AAC over **TCP** | AAC | 深度抖动缓冲 | 10ms |
| Realtime（AirPlay 1 兼容路径） | ALAC over **UDP** | ALAC | 几乎无缓冲 | 50ms |

配对层（AirPlay 2 特性广播下必需）：HAP（HomeKit Accessory Protocol）——pair-setup 走 **SRP-6a**（上游 srp.c，基于 **mbedtls bignum**，3072-bit N 自带常量），pair-verify 走 Curve25519/Ed25519 + HKDF-SHA512 + ChaCha20-Poly1305（**libsodium**）；RTSP 侧 FairPlay legacy 加密（mbedtls RSA）。上游另带 `CONFIG_AIRPLAY_FORCE_V1` 运行期开关（NVS 写入重启生效，广播降级为纯 AirPlay 1、绕过 HAP/加密）——**这是现成的兼容性退路**，无需砍代码。

时钟同步：软件 PTP over UDP 组播（ptp_clock.c，21KB）+ NTP 备用。播放控制回传：DACP 客户端（音量/曲目）。

### 2.3 代码构成与规模（main/ 全量 ~806KB 源码，互审 clone v0.2.1 实测；下表分项为近似占比，与总量口径差来自两代快照与头文件计入方式）

| 子目录 | 处置 |
|---|---|
| rtsp/（~135KB） | **全保留**（协议核心，rtsp_handlers.c 70KB 最大） |
| audio/（~245KB） | 保留核心 ~180KB（receiver/stream/timing/buffer/decoder/crypto/resample）；**砍** a2dp_sink 37KB（S3 无经典蓝牙）、spdif 15KB、usb 7.7KB；audio_output 的 I2S 后端**重写对接本机音频链**（见 §6.3） |
| hap/（~55KB） | **全保留**（含 SRP 源码） |
| plist/（~73KB） | **全保留**（RTSP 报文必需；注意其 malloc 节点式分配，Arduino 下 >4KB 才落 PSRAM，节点多为内部小块） |
| network/（~136KB） | 保留 mdns_airplay/ptp/ntp/socket_utils；**砍** web_server 51.6K、wifi、ethernet、dns_server、ota |
| 根目录（~129KB） | 保留 alac_magic_cookie/playback_control/dacp_client；settings 21KB 改造 NVS；**砍** buttons/led/bt_coex/main.c |

**可移植核心 ≈ 500KB 源码**（约 1.3~1.6 万行 C），编译后估 +300~450KB flash。另需兼容层：上游 `CONFIG_*` 宏面实测 58 个（裁剪后子集约 38 个）需 compat 映射或 sdkconfig 等效确认。

### 2.4 依赖面与框架差异（互审复核后修正版）

| 上游依赖 | Arduino 框架下现状（实证） | 处置 |
|---|---|---|
| lwip socket / freertos / esp_log / NVS / i2s_std | 直接可用（core3.3.12 = IDF 5.5.5） | 零改动 |
| **libsodium**（ChaCha20-Poly1305/HMAC-SHA512/Ed25519/scalarmult） | **libespressif__libsodium.a（4.58MB，libsodium 1.0.21）已随 core 预编译；nm 实测导出全部所需符号（71 个）；本固件 firmware.map 已在链接它** | **零替换直接用**。⚠️ 唯一待验证：预编译库的 SHA512 走 mbedtls 包装，而上游 sdkconfig 专门关闭该包装（注释：ESP32 硬件 SHA 加速与 libsodium 状态管理模式不兼容）——P0 PoC 以配对握手成功实证 |
| SRP-6a | 上游 srp.c 直接用 mbedtls bignum（已确认） | 零改动（mbedtls mpi 可用） |
| mbedtls RSA（FairPlay） | 可用；`MBEDTLS_DEFAULT_MEM_ALLOC` 上游开（MPI 可溢 PSRAM）、Arduino 烘焙内部 | 配对期少量内部占用，接受 |
| espidf mdns 组件 | 底层组件已编入 core，头文件与 `-lespressif__mdns` 均在编译/链接行内 | 适配层 ~150 行，**直接用 mdns.h 原生 API**（比套 ESPmDNS 封装更贴近上游代码，省一层翻译） |
| sdkconfig 定制 | **见下表：3 项与上游调优值不符且不可改（预编译固化）** | 部分接受+部分缓解 |
| SPIFFS webui 配置 | — | 砍掉，配置走本机 NVS + 门户 |

**sdkconfig 差异表（不可改项，预编译 liblwip/libmdns 固化）：**

| 上游调优 | 上游理由 | Arduino 烘焙值 | 后果与缓解 |
|---|---|---|---|
| `LWIP_UDP_RECVMBOX_SIZE=64` | 默认 6 下 realtime ALAC 突发丢包 ~8%，改后 1~2% | **6**（不可改） | realtime 路径丢包率回升；缓解：`LWIP_SO_RCVBUF=y` 烘焙恰好已开（上游同款依赖）+ 高优先收包线程 + `LWIP_MAX_SOCKETS=16` 烘焙已满足。buffered/AAC 主路径走 TCP 不受影响 |
| `SPIRAM_MALLOC_ALWAYSINTERNAL=1024` | >1KB 分配挤出内部 DRAM | **4096**（不可改） | 会话期 1~4KB 小分配全落内部堆，内部预算需多留 ~10% |
| `MDNS_TASK/MEMORY_*_SPIRAM=y` | mDNS 移出内部 | 内部（MDNS_TASK_CREATE_FROM_SPIRAM not set） | 待机 mDNS 占用锁死内部（量级 4K 栈+对象，与下文预算一致） |
| （对照）`SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY` | — | **=y**（烘焙已开） | PSRAM 任务栈技术上可用（本项目 NetLogo 已有先例），但**上游实践是全部任务栈留内部**（见 §6.2） |

## 3. AirPlay 生态兼容性现状（2026-10 口径）

- **iOS 26.0（2025-09）曾大范围破坏第三方 AirPlay**，**26.2+ 修复大部分**（Prowise 支持公告、Firecore 社区）。经验教训：协议逆向接收器随 iOS 大版本波动是常态，上游活跃跟版是存活关键（2025~2026 持续更新，Reddit 近期用户报告 S3 实机"working very well"）。
- shairport-sync（最大开源接收器）至今维护，classic AirPlay（=realtime 路径）仍被 Apple 设备支持；上游 `AIRPLAY_FORCE_V1` 开关提供同款退路（运行期可切，无需改代码）。
- 法律面：协议逆向社区实现存续 10+ 年，Apple 未针对开源接收器行动，但保留权利；上游非商业许可与本项目个人 DIY 定位匹配。

## 4. 本项目资源底账（实测，HEAD d8afd25 = v2.23.89）

### 4.1 内存

| 项 | 数值 | 来源 |
|---|---|---|
| 内部 DRAM 静态占用 | **96.3KB**（data 24.6K + bss 71.7K）/ 333KB 段 | firmware.map 段解析（size -A 实测） |
| OTA 升级全程内部堆空闲 | ~114K（升级场景实录，非开机态） | docs/OTA与心跳上报方案.md §8 实录 |
| **网收播放态内部堆空闲** | **~40K**（=播放态 15-20K + drawbuf 下放净释 25.6K 的推导值，`src/main.cpp:1007`） | 代码注释实录 |
| 停播可释放项（内部） | 音频任务栈 3.5K + AudioI2S DMA 缓冲 ~16K（通道关闭后）+ 库内少量对象；`Audio` 对象本身常驻不释放（`NetRadio.cpp:1036`） | 互审逐项核对 |
| PSRAM | 8MB 运行期 malloc（LVGL 池 + drawbuf + **音频环 2MB**（PATCHES.md v2-10）+ 台标池等），**剩余量 P0 实测**（预计 MB 级） | 坑 9 纪律：无静态段 |
| 内部堆碎片化历史 | 台标战役期总空闲 26K、最大连续块 ~2.5K | docs/网络收音机台标图方案.md:269 |

### 4.2 flash

app0 当前 **4.75MB / 6.25MB** 分区，余 ~1.72MB；+AirPlay 核心估 300~450KB → **移植后仍余 ~1.3MB**，可承受。

### 4.3 现有设施与冲突面

| 设施 | 现状 | 与 AirPlay 关系 |
|---|---|---|
| ALAC/AAC 解码 | **libesp_audio_codec.a 实测导出 esp_alac_dec_***(Apple 参考实现完整)；上游 audio_decoder.c 用的也是 esp_audio_codec | **解码零新增依赖**，同一 esp_audio_dec API |
| mDNS | **未使用**（全仓 grep 零命中） | 干净接入；lwip IGMP 组件已编入 core |
| 音频输出 | lib/AudioI2S vendor（i2s_std，库内私有 i2s_channel_write，DMA_DESC_NUM=8≈16KB 内部缓冲）；**公有 API 无裸 PCM 写入口** | AirPlay 需 I2S 通道独占交接（§6.3，P2 主要设计项）；功放门控真入口=`radio_cmd_amp_hold()`（Radio.h）+ `netDacPower()`（NetRadio.cpp），`applyAudioStateLocked` 为 Radio 内部 static 非跨模块口 |
| WiFi 延时关断（§17.15） | `g_wifiOwner` 五态单字节仲裁（WifiCreds.h:21-29）+ WifiCloseDelay + netSvc 空闲窗双门；空闲窗实际 **120s** | **需新增 AIRPLAY owner 态 + 改 ≥4 处门**（P3 工作项，非旗标级改动） |
| CPU | 核0=LVGL+主 loop+netRadio 编排任务；核1=音频解码（setAudioTaskCore(1)）；netSvc 未绑核 | AirPlay 音频任务互斥复用核1。解码 CPU 预算按本项目真机实测口径：esp_audio_codec AAC 单帧 4.23~25ms（9.9%~58% 单核，PATCHES.md v2-20 表）——AAC 主路径可能占核1 约 1/3，互斥设计下可接受 |
| 主菜单 | 6 项数据表 + 运行期 5/6 剔卡机制（MainMenu.cpp:43），已支持按开关剔项 | 加项成本低于预期（机制现成），见 D4 |

## 5. 可行性总结论

**可行，但内存"贴线"，非"充裕"（v1.1 修正）**：

1. **硬件匹配**：上游推荐配置就是 S3 + 8MB PSRAM + PCM5102（本机 = S3R8N16 + 8MB OPI PSRAM + PCM5102）。
2. **解码与加密零新增**：ALAC/AAC 均在已定档 esp_audio_codec 内；libsodium 已随 core 预编译且本固件已在链接（map 实证）。
3. **内存贴线**（关键修正）：上游实践**全部任务栈留内部 DRAM**（spiram_task.h 注释：SPI flash 操作期禁 cache，PSRAM 栈有 assert 风险；audio/RTSP 任务栈实配全内部）。会话期内部栈 realtime≈35K（8+3+12+4+4+4）/ buffered≈27K，另有常驻 rtsp_server 4K + mDNS 4K。对照网收播放态 ~40K 空闲：**不动互斥必超线；做了互斥（停网收释放栈 3.5K+DMA 16K→空闲回 ~55-60K）则贴线可过**，且 ALWAYSINTERNAL=4096 使 1-4KB 小分配也挤内部，需再留 ~10% 余量。PSRAM 栈是技术选项（SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y，NetLogo 有先例）但须显式决策并自担 flash 操作期风险（上游不这么做）。**P0 用上游固件实测水位是本项的唯一校准途径。**
4. **框架差异收敛**：libsodium/mdns/NVS/日志四点中 libsodium 已免费；剩余=mdns 适配、settings→NVS、CONFIG 宏 compat 映射（~38 个）、sdkconfig 三项不可改（两项已缓解一项接受）。
5. **不可行项**：无硬性不可行点；"零移植直用上游固件"仅作 P0 验证工具，不作产品形态（上游是独立整机固件，无 LCD/收音机/本机 UI）。

## 6. 集成设计（路线 A：源码级移植为 lib/AirPlay）

### 6.1 模块落地形态

```
lib/AirPlay/            # 移植自 airplay-esp32（裁剪+适配），保留上游版权头
  ├─ rtsp/  hap/  plist/   # 协议核心近乎原样（esp_log 直接可用）
  ├─ audio/               # receiver/stream_realtime/stream_buffered/timing/buffer/crypto
  │                        # audio_output.c 重写：I2S 通道接管（见 §6.3）
  ├─ ptp/  ntp/           # 时钟（纯 lwip）
  ├─ compat/              # CONFIG_ 宏映射 + mdns 适配（ESPmDNS 注册 _raop/_airplay + TXT）
  ├─ AirPlay.h/.cpp       # 对外门面：airPlayStart/Stop/onSession/onState 回调
  └─ library.json
```

### 6.2 任务与内存布局（v1.1 修正：以上游实践=内部栈为基线）

| 任务 | 核 | 优先级 | 栈 | 内存 |
|---|---|---|---|---|
| AP 监听（RTSP accept + mDNS 保活） | 1 | 中 | 4KB | **内部**（常驻） |
| mDNS 任务（core 组件自带） | 0 | 低 | 4KB | **内部**（烘焙锁定不可移 PSRAM） |
| AP 会话任务（RTSP 事件 + HAP 配对） | 1 | 中高 | 8KB（对齐上游 rtsp_client） | **内部**（会话期） |
| AP RTSP 事件处理 | 1 | 中 | 3KB（对齐上游 rtsp_handlers） | **内部**（会话期） |
| AP 音频任务（RTP 收包+解码+时序） | 1 | 高（同网收音频档位） | 12KB（对齐上游 audio_recv） | **内部**（会话期） |
| AP 控制任务 | 1 | 中 | 4KB | **内部**（会话期） |
| AP 回放控制（DACP） | 1 | 中 | 4KB | **内部**（会话期） |
| AP PTP 时钟 | 1 | 中 | 4KB | **内部**（会话期） |
| 缓冲（RTP 环+抖动缓冲 512KB~1MB+解码帧） | — | — | — | **全 PSRAM**（>4KB 分配自动落） |

**内部堆预算**：常驻（开关开）≈ 12-18K（mDNS+监听 socket+组播+rtsp_server 栈）；会话期增量 ≈ 35K 栈 + ~5-10K lwip/小对象，**前提=网收已停**（停播释放栈 3.5K + DMA 16K + 解码态缓冲）→ 会话期总占 ~45-55K 对空闲 ~55-60K，**贴线可过、无冗余**。退路选项（若 P0 实测证伪）：PSRAM 栈（技术可行+风险自负）或砍 buffered 只留 realtime（-8K 栈）。**RTSP 是明文 TCP + 应用层加密（FairPlay/HAP），无 TLS 栈开销。**

### 6.3 会话仲裁与音频链对接（P2 主要设计项）

- AirPlay = 第三个音源，与网收/收音机互斥；仲裁对齐真入口：`radio_cmd_amp_hold()` / `netDacPower()` + 本库自有 amp 接管（参照功放交接战役四要素：声明/释放/守卫吞点/重试兜底，禁直调 Radio 内部 static）。
- **I2S 独占交接协议**（AudioI2S 公有 API 无裸 PCM 写入口，两案二选一，P2 开工前定）：
  - 案 a：给 lib/AudioI2S vendor 增加"裸 PCM 直写模式"（复用其 i2s 通道+音量管线，改动集中在库内 ~200 行，PATCHES.md 记档）；
  - 案 b：AirPlay 会话期自建 i2s_std 通道，网收侧先优雅停流并**关闭通道释放 DMA 16KB**，结束再还。
  - 交接时序：请求→网收优雅停（500ms 互斥重发机制反向复用）→通道释放确认→AirPlay 建→**失败回滚**（建失败=归还网收/静默回待机，双端状态机都有兜底态）。
- 投流到来：停当前音源（D8 定抢占行为）→ 接管 → UI 自动切 AirPlay 会话页；断流→看门狗（复用网收断供看门狗思路）→归还音频链。
- **禁止**音源并行（内部堆/核1 物理不支持双出）。

### 6.4 网络与发现

- mDNS：`_raop._tcp` + `_airplay._tcp`（TXT 特性位与上游对齐）。
- **WiFi 保活改造**（非旗标级）：`g_wifiOwner` 新增 AIRPLAY 态 + WifiCloseDelay/netSvc 空闲窗/门户 CAS ≥4 处门同步改；空闲窗 120s 语义在 AirPlay 开启时豁免（范围 D3）。**第二代价**：§17.15.4 已载"MW/SW 收听+WiFi 关联的 RF 底噪风险未知、真机验收项⑤专测"——AirPlay 常驻=该未知面从窗口期扩为常驻，列入风险 R4。
- 配网门户 softAP 期间 mDNS 不工作——接受，STA 恢复后自动生效。

### 6.5 UI 与配置

- UI 呈现按 D4 拍板（主菜单加项成本已低于旧账预期：6 项数据表+剔卡机制现成）。
- **音量归属**（D6，v1.1 新增决策点）：上游走 RTSP SET_PARAMETER volume（dB 衰减→线性）+ DACP；本机全局音量 0-31 + 响度曲线（VolumeMap 真源闭环）。需定映射表与真源归属，且遵守本机"静音中调音量不得出声"既有语义。
- 会话页：台名=发送端设备名、音量条、状态，复用网收播放页组件风格；串口 `'A'` 钩子（对齐 'N'/'G' 钩子族）。
- NVS：`airplay/en`（默认关）、`airplay/name`、**`airplay/hap_pub|hap_sec`**（HAP Ed25519 密钥对持久化——上游 hap.c 存 NVS，缺此键掉电重建=iOS 侧残留重复配对记录）、`airplay/force_v1`（退路开关直通上游语义）。

## 7. 分阶段实施（立项后；v1.1 修订工作量）

| 阶段 | 内容 | 出口判据 | 预估 |
|---|---|---|---|
| **P0 PoC（先行，清单已扩容）** | 上游原生固件（独立 espidf 环境）按本机引脚改板级后烧真机：①`I2S_GND_IO` 默认 14 **必须改 -1**（否则拉低 IO14=关断 PCM5102 电源，本机 Pins.h 高有效语义相反；可反手用 `I2S_VCC_IO=14` 供电）②`I2S_SCK_IO` 默认 8 也设 -1（GPIO8=本机 PIN_LCD_WR，PoC 虽不点屏但不应白占/乱驱动该脚）③BCK/DO 默认 11/12 与本机相反需对调 ④AMP_EN(IO10) 上游 S3 板级无配置项，需 3 行补丁拉高 ⑤MUTE(IO3) 用 `MUTE_GPIO=3 + MUTE_GPIO_LEVEL=1` 配置化 ⑥`-t uploadfs` 刷 WebUI（WiFi 凭据只能从其门户填）⑦烧录走 tools/esptool412 四段（`pio run -t upload` 对内置 USB-JTAG 不可用，按上游 partitions.csv 偏移） | iPhone 直投**出声** + iOS 26.x 实机兼容确认 + **配对握手成功**（实证 libsodium SHA512 包装无害）+ `[MEM]` 口径记录上游运行水位（PSRAM/内部堆，反哺 §6.2 预算） | **1~2 天** |
| P1 协议核心移植 | rtsp/hap/plist/ptp 入 lib/AirPlay + CONFIG compat 映射 + mdns 适配 + settings→NVS 重写（libsodium 免替换省 1~2 天，与宏面/include 依赖（dac.h/led.h/settings.h/boards）拆链相抵） | pio 编译链接过 + **真机 RTSP OPTIONS/ANNOUNCE 报文回放**（sim 链不编 WiFi，桌面冒烟无台架，判据落真机）+ iPhone 能发现+配对握手过 | 4~7 天 |
| P2 音频对接 | I2S 交接协议（§6.3 案 a/b 择一）+ 会话仲裁 + 功放门控 + 失败回滚 | 真机出声、投流/断流/抢占三链路稳 | 2~4 天 |
| P3 UI/设置/互斥收口 | 会话页/NVS/菜单/WiFi owner 态改造/'A' 钩子/音量映射（D6 落地）/sim 场景 | sim 出图 + 真机全链 | 2~3 天 |
| P4 回归验收 | 三音源互斥矩阵 + WiFi 保活/RF 底噪专项（§17.15.4 验收项⑤口径）+ OTA beta 通道 | 挂账清零 | 1~2 天 |

**合计 ~10~18 个实施日 + 回归缓冲 ≈ 14~22 个工作日**（前提：P0 水位实测不推翻 §6.2 预算；若证伪则内部堆重排另计）。

## 8. 风险清单（v1.1 增补 R8/R9，修正 R2/R4）

| # | 风险 | 等级 | 缓解 |
|---|---|---|---|
| R1 | iOS 大版本再破坏兼容（26.0 先例） | 中高 | 上游活跃跟版；`AIRPLAY_FORCE_V1` 运行期退路；锁版本维持 |
| R2 | espidf→Arduino 移植隐藏坑（IDF 5.5.0 vs 5.5.5 极小差异；CONFIG 宏面 38 个待映射） | 中 | P0 先行；逐文件编译门；互审已证 libsodium 免费 |
| R3 | **内部堆贴线**（会话 35K 栈 + ALWAYSINTERNAL=4096 挤占 + 碎片化 2.5K 块历史） | **中高** | 互斥会话释放网收内存；水位门禁（对齐台标 MEM_LACK 惯例）；PSRAM 栈退路；P0 实测校准 |
| R4 | WiFi 保活改造面（≥4 处门）+ **RF 底噪常驻**（§17.15.4 未知面扩大）+ 待机功耗 | 中 | AIRPLAY owner 态显式改造；真机 MW/SW 对比听测列 P4 专项 |
| R5 | 协议逆向法律灰区 + 非商业许可 | 低 | 个人 DIY；不商用；保留版权头 |
| R6 | PTP 时序精度受 WiFi 省电（DTIM）影响 | 低 | 会话期关调制解调器省电（上游同款） |
| R7 | 与五崩排查战役（canary 期）叠加，真机定位面变大 | 中 | AirPlay 独立库+独立任务+canary 网不动；beta 通道隔离 |
| R8 | **I2S 独占交接崩溃面**（交接失败/重开失败谁恢复） | 中 | §6.3 交接时序+双端兜底态+失败回滚；参照功放交接战役四要素 |
| R9 | **PSRAM 带宽竞争**（AirPlay RTP 环+抖动缓冲+解码输出 ~176KB/s 级连续读写 × LVGL 全 PSRAM 渲染 × 台标解码叠加） | 中 | 会话页降重绘；缓冲尺寸实测调参；沿用 pcmDrops/loopGap 遥测观察 |
| R10 | 深睡/定时休眠与 AirPlay 待机冲突（深睡=AirPlay 死） | 低 | D7 拍板（开启时屏蔽休眠或提示） |

## 9. 决策点（请用户拍板；v1.1 增 D6~D8，修正 D1/D2/D4）

| # | 问题 | 选项 | 建议 |
|---|---|---|---|
| D1 | 集成深度 | A1 全量 AirPlay 2（双流+HAP），退路=`airplay/force_v1` NVS 键运行期切（上游现成开关，非砍码） / A2 直接以 FORCE_V1 常开形态集成（无加密无多房间，iPhone 仍可见） | **A1**（上游现成，v1 退路保留但不砍码） |
| D2 | 待机策略 | B1 开关开即 mDNS 常驻（随时可投；常驻 ~12-18K 内部 + WiFi 保活 + RF 底噪常驻）/ B2 进 AirPlay 模式才广播（零待机成本，投流前需先上设备开模式） | **暂推荐 B1，待 P0 水位实测后终裁**（若实测余量 <15K 则转 B2） |
| D3 | WiFi 保活范围 | C1 AirPlay 开=全程豁免 120s 关断 / C2 仅会话期豁免（B1 下待机不可投，实际配 B2） | **C1**（B1 伴随决策；代价=R4 专项验收） |
| D4 | UI 呈现 | E1 主菜单加第 7 项"AirPlay"（6 项数据表+剔卡机制现成，成本低）/ E2 仅设置页开关+投流自动切页现身（主菜单不动） | **E2**（互斥语义清晰+菜单不膨胀；E1 留作体验升级后手） |
| D5 | P0 PoC 是否先行 | F1 先烧上游固件验证再立项 / F2 直接移植 | **F1**（1~2 天买四重实证：音频通道+iOS 兼容+配对握手+水位基准） |
| D6 | 音量归属（新增） | G1 iOS 推子为真源（映射到本机 0-31+响度曲线，设备旋钮变动回报 DACP）/ G2 设备为真源（iOS 推子只显不控）/ G3 各管一段（iOS 控衰减层、设备控主音量，乘算） | **G3**（AirPlay 惯例体验+本机响度曲线都保留；映射表 P3 出细案） |
| D7 | 休眠交互（新增） | H1 AirPlay 开启=屏蔽定时休眠/深睡（到点只提示不睡）/ H2 照睡（睡醒 AirPlay 自动恢复待机） | **H1**（深睡丢会话+mDNS，醒了重建体验差；投流中被闹钟/定时打断另列） |
| D8 | 投流抢占行为（新增） | I1 自动停当前音源并切页（无感抢占）/ I2 首次弹确认（本机按键批准）/ I3 拒绝（音源在播时不响应投流） | **I1**（AirPlay 核心价值=随手投；I2 作为设置项后手） |

## 10. 实现状态

**P1~P4 已全部实施（2026-10-15/16，beta 链 2.23.101~104），待真机投流出声验证。**

| 阶段 | 版本 | 内容 | 状态 |
|---|---|---|---|
| 入口 | 2.23.100（id=103） | 主菜单 8 卡 AirPlay 卡（设置前）+占位页+三风格自绘图标 | 已发版 |
| P1 协议核心 | 2.23.101（id=104） | lib/AirPlay（上游 v0.2.1 裁剪移植）：rtsp/hap/plist/ptp/音频链/ALAC+AAC 入固件（+176KB）；compat 桩（ap_dac/ap_settings/ap_wifi/ap_led）；长按返回=DIAL_LONG_PRESS 修复（原误绑 HOLD_*） | 已发版 |
| P2 音频对接 | 2.23.102（id=105） | **案 c**：ap_output 会话级自建 I2S 第二通道（16bit PHILIPS 44.1k，DISCONNECTED 拆通道还引脚）+playback task（q15 斜坡音量防 zipper）+三源仲裁（RTSP 事件驱动，仲裁反转 setArbitration 钩子：PLAYING=停网收/停 FM/IO14 上电；DISCONNECTED=归还）+hap_init | 已发版 |
| P3 收口 | 2.23.103（id=106） | 音源互拦（用户选网收台/进收音机页→abortSession 让位，保 mDNS）+会话状态页 500ms 刷（等待 iPhone 连接/正在接收:歌名）+FORCE_V1 NVS 运行期化（airplay/force_v1） | 已发版 |
| P4 开关 | 2.23.104（id=107） | 接收开关（NVS airplay/en 默认开）+页面交互（短按=切开关/长按=返回） | 已发版 |

**与 §7 原计划差异**：P0 PoC（烧上游原生固件验证）未单独执行——直接源码级移植后在真机 beta 链迭代（libsodium SHA512 包装兼容性等 P0 验证点并入真机投流验证）。**决策点落地**：D1=A1 全量 AirPlay 2（force_v1 退路 NVS 化）；D4=主菜单加项（用户拍板，E1 路线）；D6 音量=流内 q15 斜坡（iOS 推子直控，设备音量链不动——G3 简化版）；D8=I1 自动抢占。**D2/D3/D7 未单独立项**：现状=进 AirPlay 页即广播（无独立常驻开关语义，进页即 B1 等价）、WiFi 保活未改造（AirPlay 页活跃期间用户在场，120s 窗影响小——真机验证后按需补 owner 态）、休眠交互未处理（投流中被定时休眠打断=会话断，体验问题挂账）。

**真机验证清单（待用户执行）**：①OTA→104 ②进 AirPlay 页显示"等待 iPhone 连接"③短按开关试开/关 ④iPhone 控制中心选 MyRadio 投流 ⑤FM/网收自动停+出声+iOS 推子调音量+页面"正在接收:歌名" ⑥异常插 COM3 取 [AirPlay]/ap_output/ap_settings 串口日志。**验证通过后收尾**：git 提交（全工作区，含收藏系统——已随 99~104 发布）、挂账=NVS en 开关与设置页联动/WiFi 保活 owner 态/休眠交互/I2S 竞态观察。

---

## 11. 互审记录

- **v1.0 互审**：opt-review-ds4pro，结论 **FAIL**（4 P0 + 9 P1 + 8 P2）。关键裁定：libsodium 已随 core 预编译（map 实证，原"mbedtls 替换"路线在烘焙下反而不可行——预编译 mbedtls 无 ChaCha20/Poly1305/Ed25519）；上游任务栈实践全内部（spiram_task.h 注释），v1.0"栈全 PSRAM+会话增量 20K 充裕"论证不成立；sdkconfig 三项不可改差异；AudioI2S 无裸 PCM 入口+I2S 独占交接未设计；主菜单实为 6 项+剔卡机制；WiFi 空闲窗实为 120s 且保活=owner 态改造非旗标；P0 PoC 清单缺引脚陷阱（I2S_GND_IO=14 反语义）等六项。v1.1 全部吸收，工作量 9~14 天修正为 14~22 天，决策点 5 个扩为 8 个。
- 复核方式：上游 v0.2.1 clone 逐文件核对 + 本项目 nm/size/map/预编译 sdkconfig 复验（P0-2 libsodium 符号 71 个、P0-3 sdkconfig 四项、P0-4 static/菜单现状均经主代理独立复核确认）。
- **v1.1 复审（同代理）：PASS-WITH-NITS**——4 P0 全部实质消除（libsodium 上游 17 个 API 逐函数 nm 交叉验证差集为空），9 P1 无回归；3 条 P2 nit（§6.2 任务行少列一个 4K/§2.3 分项与总量口径差/P0 清单补 I2S_SCK_IO=8 撞 PIN_LCD_WR）已随手修入本文档，mDNS 适配改用 mdns.h 原生 API 的建议亦采纳。可交用户拍板。

### 附：调研证据索引

- 上游 README/platformio.ini/目录树/.gitmodules/hap_crypto.c/spiram_task.h/sdkconfig.defaults/audio_stream_realtime.c/srp.c：GitHub WebFetch + 互审 clone（v0.2.1，2026-10-12 HEAD）
- 上游文档站架构页：rbouteiller.github.io/airplay-esp32/reference/architecture/
- iOS 26 AirPlay 破坏与修复：Prowise 支持公告（2026-02，建议 26.2+）、shairport-sync issue #1942
- PSRAM 为 AirPlay 2 硬需求：timiliris/esp32-airplay-speaker fork 文档、Elecrow Louder ESP32 Pro 硬件背书
- 本项目底账：firmware.map 段解析（2026-10-15 00:19 产物，HEAD d8afd25）、libesp_audio_codec.a nm 符号导出实测、`C:/.platformio/packages/framework-arduinoespressif32-libs`（libespressif__libsodium.a 符号/烘焙 sdkconfig 四项/flags 链接行）、src/main.cpp [MEM] 口径

---

## 附录 A：真机验证手册（2.23.104+）

### A.1 验证步骤

1. **升级**：beta 通道设备心跳自动升 2.23.104（串口验证：`[OTA] init v2.23.104`；串口烧录则 bin SHA256 前 8 位=`311c2c2a`）。
2. **进页**：WiFi 已连 → 主菜单拨到 AirPlay 卡短按进入 → 应显示「**等待 iPhone 连接**」（顶上 AirPlay 大标题+音频接收）。
3. **开关自检**（可选）：短按拨轮=「接收已关闭」（全停）→ 再短按=「接收已开启」回到广播态；长按 600ms=回主页。
4. **投流**：iPhone 控制中心 → 隔空播放选 **MyRadio** → 播放音乐。
5. **验收四项**：①FM/网收若在播自动停 ②**本机出声** ③iPhone 音量键/推子实时调音量 ④设备页变「正在接收：<歌名 - 歌手>」。

### A.2 故障速查（按现象）

| 现象 | 首查 | 串口关键字 |
|---|---|---|
| 控制中心找不到 MyRadio | 设备页是否「等待 iPhone 连接」（IDLE=开关关/WiFi 未连）；iPhone 与设备须同一 WiFi 网段（AP 隔离拦 mDNS 组播） | `mdns_airplay` 注册行、`force_v1=0` |
| 找到但连接失败/超时 | HAP 配对链（libsodium SHA512 包装兼容性=头号待实证点） | `[AirPlay] state ->`、`hap` |
| 配对成功但无声（FFT/推子动） | I2S 通道仲裁：IO14 电平、第二通道是否建起 | `ap_output started`、`PLAYING：三源仲裁接管` |
| 有声但 FM/网收没收音 | 仲裁停源链（`radio_cmd_power(false)`/`netradio_cmd_stop` 执行情况） | `netradio` 停播行、`amdiag` |
| 声音断续/爆音 | WiFi 信号（上游明示 decent WiFi required）；PSRAM 带宽竞争（R9） | `ap_output` underruns 增速、`pcmDrops` |
| 投流中设备重启 | 内部堆贴线（R3）——crashlog rs= 已有心跳通道 | `[MEM] int=`、crashlog |

### A.3 取证

异常时插 COM3（USB-Serial/JTAG），`pio device monitor`（115200）抓 `[AirPlay]`/`ap_output`/`ap_settings`/`mdns_airplay` 行；崩溃走心跳 `rs=` 通道（SSH 2222 autopull）。

### A.4 平台侧已核（2026-10-16）

beta active=2.23.104（sha256 前 8=311c2c2a）✓、项目 online=1（设备心跳在线）✓；设备明细（哪台/何版本）需 admin 登录（发版 token 作用域不足）。

### A.5 2.23.127 断连根因战报（2026-10-17）

**症状**：连接后播放 ~1 分钟必断（recv error 113）、手机断开、再连「无法连接」、重启才能重来一次；语速 ~2× 快；屏幕「断」数值大。

**根因 1（断连，铁证级）**：`src/main.cpp` netSvcCycle 心跳尾 `WiFi.disconnect+WIFI_OFF`（own 时）无任何持有守卫——netSvc 每 ~125s 一轮心跳，跑完就杀网。网收/天气持网时 own=false 不杀（历史从未暴露）；AirPlay 只 WiFi.begin 不认领 owner，其 g_wifiBorrowed 借位旗又被天气任务每 100ms 覆写互拍且 netSvc 根本不读借位 → 每轮心跳杀网=会话 113。日志铁证：每轮 `[netsvc]→[OTA]→[rbsync]` 后紧跟 `[AirPlay] wifiBegin`；第一次会话 60.5s 开播 →130.3s 心跳 →141.2s recv 113（11s=TCP 重传超时）。

**修**：①WifiCreds 新增网保持位图 `g_wifiHoldBits`（WIFI_HOLD_AIRPLAY 位，AirPlayUI tick 维护）+ 统一谓词 `wifiHoldActive()` 接入全部关网点（netSvc 尾/WiFiProv 不动/NetRadio wifiIdleCloseNow+FORCE_OFF+keepTick/Weather）；②netSvc 开场 `!wifiHoldActive()` 才接管，尾部 hold 活跃保留连接只还归属；③心跳放宽为借用态也跑（百字节共享连接），rb_sync/自动升级仍限独占或投流让路；④AirPlayUI 释放收尾：位清+无他方持有 60s 宽限后关网还窗（防 6h 常连回归）；⑤WiFi 断连事件打 reason 码（10s 限频）+掉线 >10s 拆会话残局（RTSP listening socket 随 netif 已废）。

**根因 2（语速 ~2×，探针取证中）**：硬测量互斥（dec=3.000×rx=269 chunks/s 入队 vs I2S 消费 125 chunks/s vs 队列稳 890-902 vs playhead 88,150/s=2.0000×44100），固件反汇编确认二进制=源码。本轮装分项探针定案：Playout 行 `pace/hold/dry/trim`、[out] 行 `w=req/got dry`、[buf] 行 `mm(解码样本数≠包RTP时长截断计数)/ov(队列静默逐出)`+入队前 RTP 时间线一致性校验（失配时信任 RTP 截断守底，播放速率回 1×）。完整修复（解码器/重采样路径）待下一轮日志。

**同版顺修**：OTA mode2 自动升级播放判据补 AirPlay 投流（此前投流中被判空闲即刷=esp_restart 打断）；native lib_ignore 补 AirPlay（platforms 过滤对 native LDF 不生效）；AirPlay::enabled() NVS 读加 RAM 缓存；NTP 阻塞 10s→3s。

**复核修订（同版，PASS-WITH-NITS 全吸收）**：掉线去抖复位（连上即清计时，stop 移出事件任务由 tick 执行）；心跳共享门窄化到「AirPlay 持网且未投流」（网收/天气借用态维持历史独占纪律）；try_start 同步置位（消 500ms 窗口）；span 校验双向计数（short 形态=2× 最直接方向）+ 64 样本下限守卫；三处 flush 清 prev_rtp 基线；NetRadio 连接超时拆除加持有守卫；release 回调 owner 收窄 NONE；手动升级门与话术补 AirPlay；WifiCreds 注释口径对齐。真机回归三场景：①投流跨心跳窗确认 `[netsvc] wifi kept` 不断流；②页开→关→重开确认 release 不误杀；③真掉线看 reason= 与 `wifi down >10s` 只在真断时出现。

## 附录 B：真机战役全记录与经验沉淀（105→130，2026-10-15~17）

26 个真机版本，四条主线战役，全部收官（130 用户验收「基本可用」）：

| 战役 | 版本链 | 根因 | 成规 |
|---|---|---|---|
| 连接即崩/无声 | 105~115 | dacp NULL 崩、UAF、slot 3s、V1 FLUSH 误开门 | 移植 init 逐项对账；socket close 排在任务退出后 |
| 接收睡死 | 116~119 | lwip 阻塞读超时全灭、数据到达也不醒 | 非阻塞轮询唯一存活（§11.1） |
| 语速/卡顿 | 120~124、126~128 | V1 消极停发→切 V2；帧尺寸 352/1024；时序门贴线；打印自激；DMA 延迟写死；**pipeline_us 量纲错=50% 丢帧** | 移植接口逐个对语义（§11.2） |
| 断连 | 127 | netSvc 心跳尾杀网无持有守卫 | WiFi 生命周期位图+关网谓词（§11.1） |
| 暂停不恢复 | 129~130 | 手机暂停即挂起，恢复=新连接，accept 阻塞拒收 | 修睡死遍历全部等待点（§11.1） |

完整技术细节见 git log 各版提交信息与 memory（airplay-integration-plan）。通用成规已沉淀至 项目规范.md §11。


## 附录 C：2026-11-11 AirPlay2 TCP buffered 无声根修（2.26.4）

### C.1 用户现象与真机日志

「AirPlay 协议推送没有声音：显示节目接收成功、进度条在跑，但完全无声」。
串口日志（iPhone 真推，603s 窗口）：

- 每秒 `[buf] rx=608 dec=936 drop=296 q=33` → 数秒后 `q=534` **无界增长**；
- 全程**没有一行 `[out] gain=... frames=...`**（播放泵 1Hz 电平表）；
- `[handoff] mute-off who=3 reason=pcm ap_decoded=1104` 正常（硬件静音已释放）；
- `[rtp]` 统计不存在，说明本会话走的是 **buffered(TCP) 流**（AirPlay2），不是
  realtime(UDP)。

### C.2 根因

2.25.30「会话任务合并」把原独立播放任务 `ap_play` 删除，泵函数
`audio_output_pump()` 改为由 **realtime receiver_task 每收一包调用一次**。
但 AirPlay2 的 buffered 流由 `buffered_audio_task` 收包/解码，**该模式根本没有
receiver_task** → 解码后的 PCM 只入环形缓冲、无人写 I2S：进度/元数据正常、
`q` 一直涨、完全无声。realtime 路径（RAOP/UDP，`raop_send.py` 覆盖）不受影响，
所以此前自动化全绿掩盖了该缺口（iPhone 真推是遗留待验项）。

### C.3 修复

- `audio_output_is_started()`（ap_output.c）：暴露输出建立状态。
- `buffered_audio_task` 每轮收包前调用 `buffered_pump_output()`：`while (环内
  块数 > 0) audio_output_pump()`，把解码块按序写 I2S；I2S 有界写（100ms）本身
  即实时限速，TCP 背压仍由 `audio_buffer_is_nearly_full` 承担。
- 泵调用放在 nearly-full 等待**之前**，并在等待循环内继续泵——否则队列满时
  只 delay 不消费=永久死锁。
- 泵返回 false（通道被抢占停车/连续停顿 800ms）→ 本任务退出，与 realtime
  receiver 同语义。

### C.4 验证与影响面

- 2.26.4 已烧录；realtime 回归（raop_send 8s）：`[out] first I2S write` +
  `[out] frames` 持续增长，无回归。
- buffered 真机验收需 iPhone 重推：判据=`[buf] q` 稳定在个位数 +
  每秒 `[out] gain=... frames=...` 递增 + 扬声器出声。
- 影响面：只改 AirPlay buffered 收包任务的消费侧；realtime、RTSP/元数据、
  三源仲裁、WebDAV/网收音频链零改动；不新增任务/不新增常驻内存。


## 附录 D：2026-11-11 真 AirPlay2 客户端（pyatv）暴露的三处控制面根修（2.26.5）

### D.1 为什么换测试端

自制 `raop_send.py` 只覆盖 RAOP v1（UDP、无 HAP、无事件/数据通道），不能代表
iPhone。改用 **pyatv 0.18**（真实 AirPlay 客户端：HAP pair-setup/verify、
AirPlay2 initial SETUP、事件通道、type=130 数据通道、ChaCha 音频）后，同一台
设备立刻暴露三处控制面缺陷——此前所有「AirPlay 全链 PASS」都是 v1 路径的假绿。

### D.2 根因与修复

1. **事件端口任务 select 卡死（首次推能连、第二次 SETUP 500/重启）**
   `event_port_task` 用 `select(1s)` 等 accept/掉线，违反项目规范 §11.1
   （lwip select 超时永不触发、shutdown 未必唤醒）。第一次会话的事件任务永久
   卡住，下一次 SETUP 的 `rtsp_start_event_port_task()` 等 1s 不退 → 500；
   客户端重试/资源耗尽 → 死机重启。
   修：监听 socket 非阻塞 + `accept` 50ms 轮询 + `recv(MSG_DONTWAIT)` 轮询，
   停止标志 50ms 内必达（rtsp_handlers.c）。

2. **type=130 数据/控制通道被当成音频流（真客户端连接被拒）**
   AirPlay2 在事件通道之后发 `SETUP streams[type=130]`，接收端应回一个 TCP
   `dataPort` 供 HAP 数据通道连接；旧实现把 130 当音频流，回的是 UDP 音频端口
   → 客户端 TCP connect 被拒（WinError 1225）→ 推流中止。
   修：130 单独分支——开 TCP 监听、回 `streams[0].dataPort`、收包排空（基础
   推流不依赖数据通道响应）；130 不覆盖音频 codec/加密配置；会话结束收口。

3. **ct=1（raw PCM）未注册**
   codec 注册表只有 2/4/8/64；AirPlay2 客户端发 `ct=1`（L16 PCM）时被默认成
   ALAC。修：注册表加 `{"PCM", 1}`。

### D.3 真机回归（pyatv 0.18，真实 AirPlay2 客户端）

- pair-setup M1-M4 全 200（PIN 3939）；
- initial SETUP → event port；事件通道 TCP 连上；
- `SETUP type=130` → data channel TCP 连上；
- `SETUP type=96` → `Configured codec: PCM (ct=1)` → RECORD → RTP → `[out]
  frames` 持续增长（44.1k/s）；
- **连续第二次推**同样全链成功；推流中打开推送页保持页面（无自动退出）；
- 零 500、零 panic/重启、事件端口/数据通道任务均随会话退出。

### D.4 仍待办

- pyatv 的 realtime 加密 PCM 路径目前 `[out] peak=0`（RTP 时间轴大量
  `Skipped stale start frame` → 实际音频被静音填充）；属 v1 realtime 时序/丢包
  问题，与 iPhone 的 buffered(type=103) 路径不同。iPhone 真推验收仍以
  `[buf] q` 稳定 + `[out] frames` 递增 + 出声为准。


### D.5 2.26.7 退推送页终止手机连接（用户报「退页没断手机」）

- 现象：退出推送页后手机仍显示已连接/仍在推。根因不是回归——2026-10-26 定案的
  退页语义=abortSession 只拆输出面（RTSP/数据/事件通道保活，重推即回）；此前
  AirPlay2 会话根本立不起来（500/死循环），退页总是伴随会话自亡，用户看到的是
  「会终止」；2.26.5/2.26.6 修好控制面后会话健康存活，退页不断连第一次可观察。
- 修：退页（长按）在 abortSession 之外补 `rtsp_server_drop_clients()`（与抢占
  路径同款全拆：置旗+shutdown，client 任务自清，事件/数据通道随 cleanup 收口）。
  mDNS 广播/侦听保留=重推即回。新门面 `cast_push_drop_clients()`（CastSvc），
  CastUI 退页 AP 分支调用。
- pyatv 回归：推流中长按退页 → 客户端立即 `RuntimeError: not connected to
  remote`（会话被终止）；设备零崩溃、`ap=listen` 保持、mDNS scan 仍可见（重推
  即回前提成立）。
