# WebDAV 订阅播放方案（NAS 音乐播放器）

- 立项：2026-10-30（用户需求：主菜单新增「定阅播放」，WebDAV 网盘 NAS 音乐播放器，支持 mp3/.wma/.flac）
- 状态：v3 复审修订版（v2 经 opt-review-ds4pro 复审 **PASS-WITH-NITS**，3 项必须修正 + 7 项 P2 已全部吸收，放行 M0/M1）
- 基线：0efbb8e（chore: WebDAV 订阅播放立项前基线快照）
- 关联：docs/网络收音机播放页方案.md（播放覆盖层先例）、docs/音频推送终极形态方案.md §7.18（资源对照先例）、lib/AudioI2S/PATCHES.md（vendor 库补丁成规）

---

## 1. 用户需求原文（不可裁剪）

> 在主菜单中增加一个独立的菜单，就叫 定阅播放，交互方式大约为：进入页面，加载目录（一级目录为分类，比如三体一，三体二，二级目录为具体的音乐文件），选择二级目录，查看可播放的音乐文件，点击一个就进入队列播放模式。
> 支持 mp3、wma、flac 三格式。基于 WebDAV 网盘协议的 NAS 音乐播放器。
> 目前没有 WebDAV 服务器，自行实现（WMA 资源参考 H:\迅雷下载\《三体》全集1\*.wma，实测 58 个 WMA 文件）。
> 可全网搜索 ESP32-S3 类似项目借鉴，但依托当前项目技术栈。

## 2. 可行性评估结论

**结论：可行，编码落地。** 全网检索（GitHub/Web）无现成「ESP32-S3 WebDAV 音乐播放器」项目可整体借鉴；最接近的架构共识 = WebDAV GET 即普通 HTTP 流 + ESP32-audioI2S 流式解码 + I2S DAC——与本项目 AudioI2S 资产吻合。**唯一缺口是 WMA 解码器**，移植路径见 §3。

### 2.1 资源现状（Explore 全库通读 + 互审逐条复核）

| 维度 | 现状 | 评估 |
|---|---|---|
| Flash | 71.7%（4.70MB/6.55MB） | 余 ~1.85MB，本功能预计 +200~300KB（含 wmadata.h 码表 const 数据，实测后登记），充足 |
| 内部 RAM | 静态 30%（98KB/320KB）；运行期内部堆贴线（装载门 free≥28K 且 maxblk≥6K，NetRadio.cpp:71-77） | **紧**。WMA 解码 ~190KB static 缓冲必须 static→PSRAM 改造（§2.3）；加栈是静态 BSS，上限单列 |
| PSRAM | 8MB OPI，运行期空闲 ~6.6MB | 富余，WMA 工作集/目录缓存全放 PSRAM |
| MP3/FLAC 解码 | AudioI2S（ESP32-audioI2S 3.4.7 vendor+补丁）内置软解已编译在用（Audio.cpp:469-484 createDecoder 表含 MP3/FLAC/OPUS/VORBIS/WAV/AAC） | 现成可用 |
| WMA 解码 | **全库零 wma 资产**：AudioI2S 扩展名表无 .wma（Audio.cpp:892-904）、esp_audio_codec 2.6.2 impl 目录无 WMA | **缺口，走 Rockbox libwma 移植（§2.3）** |
| HTTP 播放传输 | `connecttohost(url, user, pwd)` 原生 Basic Auth（Audio.cpp:846-866）+ `Range: bytes=0-` 恒带（Audio.cpp:860） | 基本零改动；.wma 分派等七项接线见 §3.1-v |
| 目录浏览传输 | PROPFIND 无现成客户端；Weather.cpp:293-317 有 HTTPClient+addHeader 模板（**但阻塞，禁用于 LVGL 任务**，见 §3.1-vii） | 新写 lib/WebDav |
| 播放实例 | **Audio 全库单实例**：I2S 通道文件级 park/adopt 单例（Audio.cpp:402-435）、`audio_process_i2s` 强符号唯一定义在 NetRadio（Audio.cpp:51-57、NetRadio.cpp:3236）、断流抑制注释明示「Audio 单实例由 NetRadio 保证」（Audio.cpp:31-32）、双实例=双 2MB 环+第二次 i2s_new_channel 必败 | **WebDAV 播放必须走 NetRadio ext 通道，禁止自建 Audio 实例（P0-3，§3.1-ii）** |
| 三声源仲裁 | cast_arb_take/release（CastService.h:19-26、CastService.cpp:666-715）；ext 会话抢播三向已核验全通（进网收页 extStopFull(SUPERSEDED) NetRadio.cpp:1423-1425 / FM 入口 RadioUI.cpp:2238-2240 / 推送接管 CastService.cpp:240,518 / OTA 停服 otaTeardownStart / 睡眠定时 SleepTimer.cpp:59） | 复用 CAST_OWNER_NET，零新仲裁 |
| 主菜单 | 横向轮盘 8 项（MainMenu.cpp:58 ITEM_N=8），加项需新 SLOT_CX9 表（9 项档有退役先例，MainMenu.cpp:50-53） | 可加；`menu_set_icons` 签名与 `mmi_set_f3d[8]`、MainMenu.cpp:571 兜底分支须同步（§3.1-ix） |

### 2.2 WMA 实际资源格式（tools/_wma_probe.py 实测 H:\迅雷下载\《三体》全集1）

- 容器 ASF，音频 codec **0x0161 = WMA v2**，44100Hz 立体声，nAvgBytesPerSec=24000（≈192kbps CBR），block_align=1114，单集 172~1168s / 5.6~40MB。
- WMA v2 是 Rockbox libwma（wmadeci.c）的标准支持域（version=0x161 分支）；WMA Pro/Lossless/未知 fmt tag → 跳过下一首不 crash（§3.2-4）。
- 每帧 2048 样本 → 单帧解码预算 **46.4ms**（24000B/s ÷ 1114B/帧 ≈ 21.5 帧/s）；解码耗时门见 §3.1-iv。

### 2.3 WMA 解码选型：Rockbox libwma 定点实现（含改造清单）

- 来源：Rockbox 官方仓库 `lib/rbcodec/codecs/libwma/`（wmadeci.c 46KB，FFmpeg 2002 血统 LGPL）+ `lib/rbcodec/codecs/lib/`（fft-ffmpeg.c 13KB / mdct.c / mdct_lookup.c / vlc.c / fixedpoint.c / ffmpeg_get_bits.h 20KB）+ codec 入口范式 `wma.c` 7.3KB。
- **移植面（互审 P1-3 修正后的完整清单）**：
  - 解码核心：wmadeci.c + wmadata.h（Huffman 码表+噪声表 const 数据，具体体积以拉取后实测为准）+ wmadec.h + wmafixed.c/h
  - 缺失依赖补齐（v1 快照缺）：**mdct.c**（ff_imdct_calc/ff_imdct_half 定义）、**vlc.c**（init_vlc_sparse，wmadeci.c:151 调用）、**fixedpoint.c**（fsincos，wmadeci.c:485 生窗用）、头文件 platform.h/codecs.h/fft.h/asf.h/wmadata.h/codeclib_misc.h
  - **ASF 容器**：不移植 asf.c 的 `ci->` pull I/O 层（21 处回调依赖连续缓冲，与 AudioI2S push 模型不兼容）；**新写 asf_stream.c** push 状态机（在 decode() 里就地吃连续段、跨调用保留半包，复用 context 内 last_superframe 16KB 缓冲），asf.c 的 packet 解析逻辑作参考改写
  - shim 头：codeclib.h 的宏替换（malloc/strlen→codec_*）、IBSS_ATTR/MEM_ALIGN_ATTR/ICONST_ATTR 等 Rockbox 宏等价定义
- **RAM 口径（互审 P0-2 修正）**：wmadeci.c 大缓冲全是文件级 static——coefsarray 16KB（:36）、frame_out_buf 32KB（:38）、stat0..4 15.5KB（:41-45）、runtab/levtab 9.6KB（:51-54）、vlcbuf1..4 36.3KB（:56-67）、noisetable_exp 32KB（:498-512，s->noise_table 直指）、WMADecodeContext ~50KB（含 last_superframe[16388]；Rockbox codec_wma.c 注 x86 上 120152B）——**合计 ≈190KB，若 vendor 原样编译全部进内部 BSS**，叠加现 98KB 静态 → ~90%/320KB，远超 v2.23.36 事故线（63%，AGENTS 坑 9）。**必须源码改造**：上述 static 数组改指针 + init 时 heap_caps_malloc(MALLOC_CAP_SPIRAM)（上游注释 wmadeci.c:455-458 "Since we don't have malloc, just statically allocate this" 正是要改的位置），改造点逐条登记进 lib/WmaDec/PATCHES.md。
- **热路径定点**（v1 表述修正）：解码热路径全 fixed32 定点；仅 init 段少量 float（wmadeci.c:594-608 LSP pow 初值），S3 有 FPU 无碍。
- **解码耗时门（互审 P1-4 新增，复审 P2 改 RTF 口径）**：项目已有"解码吃满 CPU"实证（PATCHES.md v2-18：AAC SBR 41.8ms/帧 vs 42.7ms 预算=98%）。WMA 判据 = **RTF ≤50%（1s 音频数据的解码耗时 ≤500ms，块长 2048/1024 皆适用），连续 60s 无 pcm 断供**；真机用单调累计计数器打点（§11.3 禁限频打印式读数教训），PSRAM 随机读（VLC 表逐符号）计入实测。
- 许可：wmadeci.c=FFmpeg LGPL 血统；wmafixed.c/mdct_lookup.c=GPLv2（Rockbox）→ 固件整体按 GPLv2 义务对待，源码保留版权头；OTA 端点为公网（ieomkg.myds.me），在 项目规范.md 第 5 节登记并注明源码仓库可得。个人自用固件无商业分发。

### 2.4 播完（EOF）事实基础（互审 P0-4 查证，v1 前提已证伪）

- **Audio 库 webfile（Content-Length 直链）播完不发 evt_eof**：`DlnaLogic.h:114-131` 四轮真机反证注释原文——「正常播完被 NetRadio 探针收尸成 DECODE_FAIL(800ms)/STALL(2s)」；`dlnaEndedAsEof()` 是 evt_eof 缺失的**兜底**而非同源。WebDAV 直链同走 processWebFile，同样不会有 evt_eof。
- **实际可用终态通道**：`evt_eof/evt_stall → NetRadio::onAudioEvent 的 s_extMode 分支 → extStopFull(why, reason)（NetRadio.cpp:3191-3210）→ s_extEnd.store(reason)（:717）→ netradio_ext_ended_consume() 单消费者破坏性读（:2703 exchange(NONE)）`；800ms decode-fail 探针（NetRadio.cpp:2218-2230）是文件播完的常规收尸者。
- **终态单消费者冲突（互审 P1-1）**：Dlna::tick() 每 500ms 无条件 consume（Dlna.cpp:453-454）——推送协议=DLNA 时 WebDAV 终态会被 Dlna 抢先消费，连播随机失效且仅 DLNA 开启时复现。**必须先改造**：ext 终态快照增加「发起者 tag」（DLNA 发起的 ext 会话 tag=DLNA，WebDAV 发起 tag=WEBDAV），consume 加 tag 过滤（消费者只取自己 tag 的终态），改动集中在 NetRadio.cpp 终态打包/消费 + Dlna.cpp 消费处加 tag（见 §3.1-i）。

## 3. 总体架构

```
主菜单（第9项「定阅播放」）
   └─ WebDavUI（lib/WebDavUI，新）  三态页：分类列表 → 文件列表 → 播放覆盖层（队列连播）
        │ 浏览: PROPFIND Depth:1（独立工作上下文，非 LVGL 任务）
        │ 播放: 队列指针 cur + auto-next（终态驱动，§2.4 判据）
        ▼
   NetRadio ext 通道（既有基建，唯一 Audio 实例归属）
        │  netradio_cmd_play_ext(url, name)  ← 含 IO3 静音窗→DAC 上电→功放闸→
        │     netTcpProbeUrl 预检→ensureAudio 水位门→终态全收 全链
        │  终态: ext_ended_consume(tag 过滤) + 近尾 DECODE_FAIL 兜底 + 超时强停
        ▼
   WebDav（lib/WebDav，新）  WebDAV 客户端（URL percent-encode/decode、PSRAM 条目数组）
        ▼
   AudioI2S（vendor+补丁 v2-28，七项接线 §3.1-v）
        │  connecttohost(url, user, pwd) 直播 WebDAV 文件流（Basic Auth）
        ▼
   WmaDec（lib/WmaDec，新）  Rockbox libwma 改造移植（static→PSRAM + shim + asf_stream）
        │  asf_stream push 状态机 → superframe → fixed32 PCM → int16
        ▼
   I2S 输出（既有路径，仲裁/静音/功放闸全复用）
```

### 3.1 改动面清单（互审后完整版）

**i. NetRadio 终态 tag 化改造（M0 前置，互审 P1-1/P0-4 + 复审最小集写实）**

读写点全集（复审核清：3 写 1 读）：
```
写点 :717   extStopFull(reason)   → 写「当前会话 tag」的槽
写点 :1536 NCMD_STOP             → 写「当前会话 tag」的槽（无会话则不写；现无条件写 SUPERSEDED 必须一并纳入 tag 化）
写点 :1687 NCMD_PLAY_EXT         → 只清「本次入参 tag」的槽 + s_extTag=入参 tag
读点 :2703 netradio_ext_ended_consume → 按 tag exchange
```
最小改动集（6 条）：
1. `NetRadio.h`：`#define NET_EXT_TAG_DLNA 0 / NET_EXT_TAG_WEBDAV 1`；新增 `void netradio_cmd_play_ext_ex(const char* url, const char* title, uint8_t tag)`；**老 `netradio_cmd_play_ext()` 内部转调 tag=DLNA** → Dlna.cpp 调用点零改动。
2. `s_extEnd` 单值 → `std::atomic<int> s_extEnd[2]` + `std::atomic<uint8_t> s_extTag`（会话归属，会话期稳定）。双槽各写各读=无竞态（**明确否决 peek+ack**：两个消费者对同一原子 TOCTOU）。
3. **新增 `uint8_t netradio_ext_owner(void)`**——双用途必要项：WebDAV 自检判据（复审 N-2：ext_active() 可能为 true 但会话是 DLNA 的）+ 防 DLNA 串台（见 5）。
4. `netradio_ext_ended_consume` 保留旧签名（=DLNA 槽，Dlna.cpp:454 零改动），新增带 tag 形态。
5. **Dlna.cpp 六处门（复审核实）**：:454 consume、:512 写回 PLAYING、:434 id3 快照、:843 stopStream 的 netradio_cmd_stop()、:780/:795 动作门、:1111 转接自检——均加 `netradio_ext_owner()==TAG_DLNA` 判据；否则 WebDAV 播放期已订阅 DLNA 控制点会看到假 PLAYING（Dlna.cpp:512），且手机一次 Pause/Stop 会停掉 WebDAV 文件——**只有开 DLNA 时复现的玄学串台，M0 必须一起修**。
6. `CastSvc.cpp` 零改动：netradio_ext_active() 保持"ext 会话任意在跑"语义（CastService.cpp:494/1073 判据是对的）。

回归：DLNA T1-T4 连播矩阵 + "DLNA 开启且无 DLNA 会话时，WebDAV 播放不产生 GENA STOPPED/PLAYING 事件"（M0 验收证据）。

**ii. WebDAV 播放通道（互审 P0-3 定案 + 复审 P1-A 仲裁归属纠正）**
- 播放走 `netradio_cmd_play_ext_ex(url, name, TAG_WEBDAV)`（dlna_srv 先例：NetRadio.cpp:2662-2671 自旋 2s 可阻塞，**唯一安全调用方=非 LVGL 任务**）；WebDavUI 自带轻量工作上下文（独立 FreeRTOS 任务，参照 DLNA 放 dlna_srv 的先例 Dlna.cpp:1085-1105），LVGL tick 只置旗。
- **仲裁由调用方负责（play_ext 内不含仲裁——NCMD_EXT_ENTER 只做 WiFi 持网）**：WebDavUI 在用户按播放时（LVGL 上下文、投 worker 之前）同步调 `cast_arb_take(CAST_OWNER_NET)` + `radio_cmd_power(false)`，对齐 `netradio_cmd_play` 先例（NetRadio.cpp:2574）与 DLNA 先例（Dlna.cpp:285-288 先 s_arbFn(true) 再 play_ext）。不修必出双声源同写 PCM5102（v2.23.121 爆音形态）。
- 禁止第二个 Audio 实例（五条依据见 §2.1 播放实例行）。

**iii. 连播状态机（WebDavUI worker，复审 N-1/N-2/N-3 修正版）**
- 四态机 `IDLE / PENDING / PLAYING / STOPPING` + `STOP_BY_USER` 来源位：
  - **起播无条件受理**（用户点文件即投 play_ext，latest-wins；不受 `!ext_active()` 门槛限制——否则 DLNA/推送在播时用户永远起不了播）；PENDING 期只等自检**不重投**（in-flight 守卫：play_ext 投递到 NetRadio 任务消费前 active() 仍 false，且每次 NCMD_PLAY_EXT 都清终态槽 :1687，重投会反复吃掉刚到的终态）。
  - 自检判据：**`netradio_ext_owner()==TAG_WEBDAV`**（非 ext_active()——DLNA 插队时 active() 假通过会挂死连播）；`selfCheckMs=now+2000` 到点 owner 仍非 WEBDAV → 起播失败前进下一首。
  - 终态分类（consume 自己 tag 的槽）：`EXT_END_EOF → 续播`；`EXT_END_DECODE_FAIL 且 playSec+3 ≥ dur（dlnaEndedAsEof 判据，DlnaLogic.h:124-131；playSeconds 已核实逐会话复位 doPlay :1070，多曲连播判据成立）→ 续播`；`EXT_END_STALL → 重试 1 次后跳`；**`EXT_END_SUPERSEDED → 停队清状态；若 STOP_BY_USER（自己离页发起）不进失败推进分支`**（防离页瞬间再起一首）；`EXT_END_CONNECT_FAIL → 报错跳下一首`。
  - **dur==0 退化路径**（复审 N-3）：extDurSec 未上报/头缺省时，近尾判据与 dur+20s 兜底全失效 → 退化为「playSeconds 连续 90s 不增长且 owner 非 WEBDAV → 强停并前进」。
  - 正常兜底：预期时长+20s 无终态 → 强制停队并提示。
  - 曲间转接等待 `netradio_collect_pending()==false`（上限 3s；NetRadio.cpp:745-746 收集窗）。

**iv. WMA 性能门（前置修复，互审 P0-1 + 复审 P2 量测口径）**
- **先修既有遥测 bug**：NetRadio.cpp:2370 `audioTask=` 打印 ×4 虚报（portSTACK_TYPE=uint8_t，Xtensa portmacro.h:88，NetRadio.cpp:90-95 自证）、Audio.cpp:8149-8151 getHighWatermark "dwords" 注释错——两处修正后，M1 真机抓 MP3/FLAC 播放期音频栈真实 high-water 作基线。
- 音频任务栈现值 **3500 字节（3.4KB，非 14KB；AUDIO_STACK_SIZE 单位=StackType_t=uint8_t）**。WMA 栈量测三件套（native 高水位不可迁移到 Xtensa）：**`xtensa-esp32s3-elf-gcc -fstack-usage` 静态求和（取最深调用链）→ 真机 `uxTaskGetStackHighWaterMark` 实测 → 保持 ≥20% 余量**。超限优先深栈大对象下沉 PSRAM；加栈按"静态 BSS 代价"逐 KB 评审（v2-16 的 5000/7000 实验是回退结论"无收益"，不是可行先例）。
- 解码耗时门改 **RTF ≤50%**（"1s 音频数据的解码耗时 ≤500ms"；块长 2048/1024 两种都适用，绑死 23ms 在 1024 块下会变 100% 预算）；真机按单调累计计数器打印（§11.3 禁限频打印式读数教训），PSRAM 随机读（VLC 表逐符号）计入实测。

**v. AudioI2S vendor 补丁（PATCHES.md v2-28，互审 P1-5 七项）**
1. `Audio.h:349` CODEC 枚举加 `CODEC_WMA`
2. 扩展名→codec 表加 `.wma`（Audio.cpp:892-904）
3. `readAudioHeader()` 加 WMA 分支（Audio.cpp:1558-1605）——不做则 m_controlCounter 不到 100、playAudioData 直接 exit（Audio.cpp:4833），**永不出声**
4. `getAudioDataStart()` 接线（Audio.cpp:5668-5669）——WMADecoder 返回 ASF data object 偏移，否则 m_audioDataReadPtr/Size 记账错位（EOF 早触发或永不触发）
5. `getAudioFileDuration()`——连播判据+进度条（ASF File Properties dur）
6. `parseContentType()` 加 `audio/x-ms-wma`（Audio.cpp:5297+）+ `determineCodec()` webfile 推定核对（Audio.cpp:7811-7820）
7. `createDecoder` 加 `"WMA"` → WMADecoder（新文件 `lib/AudioI2S/src/wma_decoder/wma_decoder_esp.{h,cpp}`，仿 aac_decoder_esp 先例）；initializeDecoder 加 CODEC_WMA maxBlocksize（16384）；WMADecoder 内嵌 asf_stream push 状态机 + 帧尺寸/消费字节数按 §11.3「跨 codec 复用播放循环逐项核对」对账（m_outBuff 4608×2 int32=36KB ≥ 2048×2ch 输出，容量核过）

**vi. lib/WmaDec 移植（§2.3 清单）+ native 测试**
- test/test_wmadec/：**合成样本为主**（ffmpeg 生成 1~2s WMA v2 192kbps 立体声 ~20KB，避免 MB 级版权样本进 git），真实三体样本仅头解析用；golden PCM 哈希/相关系数校验（不依赖 ffprobe 在场）
- native 五坑登记（互审 F 节）：library.json 不写 platforms 限制 + 显式进 [env:native] lib_deps（AirPlay 反例：lib_ignore 注释）；shim 头先行；int32_t/int64_t 显式（MinGW long=32 位已踩过）；fixed32 与指针混用逐处核对
- **native 只验 decoder 内核**；集成面（Audio 单实例/readAudioHeader/getAudioDataStart/欠载）必须 M3 真机打点门：首帧 PCM 出现时刻 + 单调累计解码耗时 + pcmDrops 三项

**vii. lib/WebDav 客户端**
- PROPFIND（Depth:1）XML 流式扫描 `<D:href>/<D:getcontentlength>/<D:collection>`；**执行上下文=独立 worker 非阻塞短轮询**（§9a；禁止 HTTPClient 在 LVGL 任务阻塞 5s 级 Weather 先例）；**DNS 单独预算**（netTcpProbeUrl 明确把 DNS 排除在预算外，NetRadio.cpp:781 注释）——门户配置页建议填 IP 或 mDNS 名，首次解析超 3s 报错并提示改填 IP。
- URL percent-encoding：只编码非 unreserved 且非 '/'；href 解码存 UTF-8；URL 513B / 路径 2048B 双上限校验；中文深路径告警。
- 条目数组 PSRAM 单块运行期 malloc；目录条目数上限（256）+ 单条目名 ≤128B（防超长 href）；**截断时 UI 显式"已截断"提示**（防用户以为丢文件）。
- 浏览期 WiFi：进页 `netradio_cmd_ext_enter()` 持网（s_wifiWant，WifiCreds owner=NETRADIO）；**页删除回调（LV_EVENT_DELETE，netDeleteCb 先例 NetRadioUI.cpp:1543-1579）无条件 `netradio_cmd_stop()`**——幂等，一次钩子同时完成"持网释放（extStopFull 清 s_wifiWant+挂关网窗 :727-740）"与"离页即停播"（P1-8 机制落地）。只浏览不播放再退页不得长期挂 WiFi。
- 配置 NVS（wd_url/wd_user/wd_pwd）由门户写入；**WebDAV 凭据不进 #EXPORT_V1 导出容器**（现容器只有 [FM]/[NET]/[WX]，天然满足，明文写死）。

**viii. 设备配置门户（lib/WifiProv + ConfigStore + 生成链全套）**
- 「订阅播放」段：URL/用户名/密码三字段，POST /api/webdav/cfg 原子写；改动面=tools/gen_prov_page.py → lib/WifiProv/prov_page.h 生成物 + sim/portal/index.html + sim/portal/pure.js + sim/portal/mock_server.py + check.js 用例（现 171 例基线）
- 门户是 WIFI_AP_STA（WifiProv.cpp:1232-1237），进门户必然停播——UI 注明"改配置需停止播放"（冷配置）

**ix. 主菜单（lib/MainMenu 全套同步）**
- ITEM_N 8→9；ITEM_TITLES/ITEM_ICONS 加「定阅播放」；新增 SLOT_CX9[9] 停位表 + slot_cx() 显式分支（MainMenu.cpp:141 防越界成规）
- `MainMenu.h:19 menu_set_icons(const lv_image_dsc_t *const set[8])` 签名 8→9 + `menu_icons_f3d.h:19 mmi_set_f3d[8]` + 48px 新图标（gen_menu_icons 工具链）
- **DIAL_CLICK 分发：MainMenu.cpp:571 现为 else（d==7 关于本机）兜底——必须改 else-if 链加 d==8，否则新卡静默打开"关于本机"**
- 剔卡机制行 4/5 硬编码（MainMenu.cpp:517-518）——新行插末位（行 8）不触碰
- main.cpp 串口 'A<页>' 直达表加 9=webdav（真机自动化验收用，main.cpp:694-706）

**x. 字库与 UI 文案**
- 新增静态文案（「定阅播放」「加载中」「队列」等）跑 `bash tools/gen_fonts.sh`（check_font_chars.py --fix 自动并入）
- **动态文件名**（NAS 有声书含繁体/二级字必缺字）：列表/覆盖层每次显示文件名调 `uiFontNoteMissing()`（UiFont.cpp:30-88，严格 UTF-8 只记 CJK）→ 心跳 &miss= 上报 → tools/pull_missing_chars.py 并库闭环；三体文件名字符集批量并入 CHARS 列 M4 交付项（否则第一眼方块）
- 文件名显示走 WebDavUI 自有条目（不指望 status 的 EXT_REQ_TITLE_CAP=48 截断口径）

**xi. sim 双脚本 + webdav_stub**
- sim/webdav_stub.cpp：假目录树（三体一/三体二 × N 文件）+ 假播放状态机
- **tools/build_sim.py 与 tools/build_sim_win.py 两份源码清单都要加**（互审提醒：两脚本各维护一份，漏一即"改了 A 出旧 B"）
- 音频路径打印纪律（§11.3 每行 ~5ms 阻塞）：WmaDec 胶水与 asf_stream **全静默禁逐帧打印**，强制项

### 3.2 交互设计（用户指定交互展开）

1. 主菜单轮盘 →「定阅播放」→ WD_LIST 一级目录（分类）列表，拨轮/点击选择，加载中提示；未配置/无 WiFi 空态页。
2. 点分类 → WD_FILES：可播放文件过滤（.mp3/.wma/.flac，其余隐藏），文件名+大小。
3. 点文件 → 队列播放模式：从选中项按目录顺序连播到底；播放覆盖层（复用 NetRadio 播放覆盖层范式：非独立 AppPage 防离页停流契约，NetRadioPlayUI.h:3-7）显示文件名跑马灯/进度/队列序号；长按退出回 WD_FILES；下一首/上一首物理键语义与网收一致。
4. **离页即停播（互审 P1-8 拍板 + 复审 P1-B 机制）**：页删除回调（LV_EVENT_DELETE）无条件 `netradio_cmd_stop()` → worker 收 STOP_BY_USER 的 SUPERSEDED 停队 → 持网释放（机制见 §3.1-vii；文件播放器心智；后台播+顶栏标识工作量大，本期不做）。
5. 任意层级短按返回回上一级；WMA Pro/Lossless/未知 fmt tag → 自动跳下一首并提示「跳过不支持格式」。
6. **worker 任务资源**（复审 P2）：`xTaskCreateStaticPinnedToCore` 静态栈 6~8KB（core0 prio1，参照 WifiProv.cpp:60 注释先例），按需创建+空闲 30s 自灭；静态栈计入 BSS 预算（内部堆贴线，不能留白）。

### 3.3 仲裁与生命周期（对照项目终极目标五要素）

- WebDAV 播放 = 网络音频播放入口之一，以 NET 角色瞬时占用，**无常驻服务、无第四声源、顶栏不新增协议图标**——不改变三声源互抢格局（在 AGENTS 章节概览登记此口径，防下轮评审误判）。
- 抢播：**WebDavUI 起播前显式 cast_arb_take(NET)+radio_cmd_power(false)**（§3.1-ii；play_ext 不含仲裁），IO3 静音窗（首 PCM 解静音）由 doPlay 链提供；反向被抢全链已核验（§2.1 仲裁行）。
- 内存策略：全 PSRAM 运行期 malloc（§2.3 改造清单+BSS 禁令）；播放退出全 free；装载走 heap_caps_malloc_extmem_enable 窗（NetRadio 先例）。
- OTA/睡眠定时/停服链：SUPERSEDED 停队判据保证不僵尸续播（§3.1-iii）。

## 4. 分阶段实施计划

- **M0 前置修复**：NetRadio.cpp:2370 栈遥测 ×4 + Audio.cpp:8151 注释（P0-1）；NetRadio ext 终态 tag 改造（P1-1）。
- **M1 WMA 解码器**：lib/WmaDec 移植（含 static→PSRAM 改造 + shim + 依赖补齐 mdct.c/vlc.c（ffmpeg_bitstream.c）/fixedpoint.c + asf_stream.c）+ native 测试（合成样本 golden 校验 + 栈量测（-fstack-usage 静态求和 + 真机 HWM）+ RTF ≤50% 门）→ 可行性最终钉死；真机 MP3/FLAC 栈水位基线。
- **M2 WebDAV 链路**：tools/webdav_server.py（Python 标准库 OPTIONS/PROPFIND/GET+Range/Basic Auth，**用户侧实际部署组件**——README 含 Windows/NAS 启动方式与 Range/中文文件名验收）+ lib/WebDav + native 测试（真实 PROPFIND 样本入库）。
- **M3 播放接线**：AudioI2S v2-28 七项 + WMADecoder + 队列连播数据面（终态驱动）+ 真机打点门（首帧 PCM/解码耗时/pcmDrops）。
- **M4 UI**：主菜单第 9 项全套 + WebDavUI 三态页 + 门户段（生成链全套）+ 字库刷新 + sim 双脚本 stub 重编（自动刷新纪律：build_sim.py + build_sim_win.py 都要）。
- **M5 真机**：烧录 COM3（板载 ESP32-S3 内置 USB-Serial/JTAG，VID 303A:1001；用户口中的 COM38 为历史枚举号，现场按 VID 扫描定位）→ §5 全验收。

## 5. 真机验收标准（用 tools/webdav_server.py 共享 H:\迅雷下载\《三体》全集1）

1. 主菜单出现「定阅播放」，轮盘 9 卡布局无交叠、动画正常；点新卡进 WebDAV 页（不进"关于本机"）。
2. 进入页面 → 一级分类列表加载成功（PROPFIND+Basic Auth）。
3. 进分类 → 58 个 WMA 文件列表（名称可读，缺字经 miss 链上报）。
4. 点任一文件 → **首个 PCM ≤5s（ext 冷起动最坏 2~3s 等槽+建任务+连接+首帧）**；稳态切曲 ≤2s；播放覆盖层信息（文件名/进度/队列序号）正确。
5. 连播：单集播完自动下一集（终态驱动+近尾兜底）；手动下一首/上一首正常；**DLNA 推送协议开/关两种状态下连播都正常**（终态 tag 过滤回归）。
6. 三格式回归：目录混放 mp3/flac/wma 各 ≥1 文件，全部可播且自动连播不中断。
7. 抢播回归：WebDAV 播放中切 FM/网收/推送正常抢占；WebDAV 播放踢掉在播推送/AirPlay 正常；无暴音；**切 FM/OTA/睡眠定时后无僵尸续播（SUPERSEDED 停队）**。
8. 离页即停播；退出后 [MEM] 水位回落，进出 10 次对比无泄漏。
9. 长稳：连续连播 ≥30 分钟不死机不卡断；解码 RTF 打点持续 ≤50%。
10. 门户配置段：写入→设备生效→重读回显；密码不进导出容器。

## 6. 风险与对策（互审后更新）

| 风险 | 等级 | 对策 |
|---|---|---|
| WMA 解码栈需求超音频任务 3.4KB 栈 | **高** | M0 先修栈遥测虚报拿真实基线；native 量测；优先深栈大对象下沉 PSRAM，加栈逐 KB 评审（v2-16 回退教训） |
| 190KB static→PSRAM 改造引入回归 | 中 | 改造点逐条登记 PATCHES.md；native golden PCM 对比改造前后一致 |
| 解码 CPU 超 RTF 50%（PSRAM 随机读拖累） | 中 | M1 耗时门 RTF≤50%；超限分析热点（VLC 表换内部 RAM 小窗口/降采样率路标） |
| vendor 库 decoder 接口与 WMA 包驱动形态不匹配 | 中 | WMADecoder 内嵌 asf_stream 状态机；§11.3 消费字节数对账 |
| 终态 tag 改造波及 DLNA/AirPlay 既有路径 | 中 | M0 单独提交+回归 T1-T4（DLNA 连播矩阵） |
| 中文文件名 URL 编码 | 低 | §3.1-vii 规则 + native 用例 |
| WMA Pro/Lossless 文件 | 低 | fmt tag 门 → 跳过下一首 |
| 字库覆盖 | 低 | miss 链闭环 + 预期字符集批量并入 |

## 7. 变更记录

- 2026-10-30 v1 初稿：评估结论可行，架构/阶段/验收成文，送互审。
- 2026-10-30 v2 互审修订：opt-review-ds4pro FAIL→全吸收。P0×4（栈单位 3500 字节非 14KB+遥测 ×4 修复前置、190KB static→PSRAM 改造清单、播放实例归属=netradio_cmd_play_ext 通道、EOF 判据改 ext 终态+近尾兜底+SUPERSEDED 停队）；P1×9（终态 tag 过滤防 Dlna 抢消费、连播转接移出 LVGL、移植面补 mdct/vlc/fixedpoint+asf_stream 重写、耗时门 RTF、AudioI2S 七项接线、WiFi owner、uiFontNoteMissing、离页即停播、URL 编码规则）；P2 全修（许可口径/native 五坑/门户生成链/sim 双脚本/菜单路由 else-if/A<页> 9 等）。
- 2026-10-30 v3 复审修订：PASS-WITH-NITS 放行。必须项×3 吸收——§3.1-ii 仲裁归属纠正（play_ext 不含仲裁，WebDavUI LVGL 侧显式 cast_arb_take+power(false)，不修必双声源）；§3.1-iii 四态机 IDLE/PENDING/PLAYING/STOPPING（起播无条件+in-flight 守卫防重投吃终态、自检判据 owner==WEBDAV、dur==0 退化路径 90s 不增长强停、STOP_BY_USER 来源位）；§3.1-i M0 tag 化最小集写实（3 写 1 读全集、s_extEnd[2]+s_extTag+play_ext_ex+netradio_ext_owner()、NCMD_STOP 写点纳入、Dlna 六处门防假 PLAYING 串台）+ LV_EVENT_DELETE 无条件 stop（持网释放+离页停播同一钩子）。P2×7：165KB 表述删除、栈量测三件套、RTF 门、DNS 单独预算、worker 静态栈 6~8KB 计 BSS、首 PCM ≤5s、条目截断显式提示。
- 2026-10-30 v4 真机两问题根修（用户复核项，§8 详述）：①目录名方块 = 行 label 未设 uiFontBody（与 LV_SYMBOL 混排退化 Montserrat）+ 行几何写死 20px 与大字档 cn_24 26px 行高冲突 + LONG_DOT 只限宽不限高致折行，三因叠加；②播放"一顿一卡" = PCM 环仅 1 个 ASF 包容量（8192 int16/4096 帧）而单次喂入 16~35KB（展开 2.6~6.6 万帧）→ onPcm 每次整段丢弃 80~93% + 逐帧堆全扫诊断拖慢吞吐。修法：图标/名称分 label、几何走 uiListRowH/Step、label 限宽限高；环 128KB/32768 帧、按码率预算喂入+4096 帧头部余量、整包写/整包丢、单次交付 2048 帧、诊断入 WDAV_DIAG 开关。附带修 rbuf 无 NUL 越界读、cfgLoad 覆盖 RAM 配置、worker 命令先置后 kick。
- 2026-10-30 v5 复验追加（§8.2.1）：补字节级 DAC 供流遥测（WDAV_AUDIO_DIAG）后暴露第二层根因——I2S DMA 仅 46ms 深而单次交付也 46ms（零余量）→ 每 5s 40~130ms 物理静音、偶发 644ms。改单次交付 512 帧（11.6ms）+ 修小片下"环余量不足即 0 字节消费"误判解码失败（feed 恒 ≥1B）。240s 真机复验：连续段 starve=0ms、供流≈理论 352.8KB/s、pcmDrops 0，仅换集瞬间有过渡间隙。

## 8. 2026-10-30 真机两问题根修与验收（用户复核项）

用户反馈：①主界面目录名称显示方块；②播放声音"卡一声、停约 1s、再卡一声"。

### 8.1 「方块」三因叠加

| # | 根因 | 证据 | 修法 |
|---|---|---|---|
| 1 | 列表行 label 从未设 `uiFontBody()`，继承父容器默认 Montserrat_14（早期为保留 `LV_SYMBOL_DIRECTORY` 图标而混排）——cn 字体不含私有区字形、Montserrat 不含中文，混排必有一边退化为豆腐块 | 旧真机抓屏 `003□□□2007□□□□.wma`（ASCII 正常、中文全方块） | 图标与名称拆两个 label：图标恒 `font_montserrat_14`、名称恒 `uiFontBody()`（标准/大字档互换零缺字） |
| 2 | 行几何写死 20px。真机处于**大字档**：`uiFontBody()`=cn_24（行高 26px）> 行盒 20px，每行字被上下裁掉 → 残缺块/行间重叠 | 真机抓屏每行字呈"水平条带"；同一份代码在标准档 sim 正常 | 行高/行距/可见行数走 `uiListRowH()/uiListStep()`（24/26 与 30/32）；列表顶线 = 标题行盒 + 2（`lv_font_get_line_height`），防大字档压标题 |
| 3 | `LV_LABEL_LONG_DOT` 只设宽度不设高度：LVGL 按自动高度整段排版，长文件名折行压到下一行 | 大字档 sim：`.wma` 被折到第二行、行间互相覆盖 | 名称 label 限宽 286 + 限高 `lv_font_get_line_height(uiFontBody())`，DOT 按行尾省略号截断 |

验收：真机抓屏「三体一/三体二」与「003三体-【2007年】台…」均正常；sim 新增场景 `wdav`/`wdavfiles`（标准档 5 行全名）、`wdavbig`/`wdavfilesbig`（大字档 4 行省略号截断）。

### 8.2 「一顿一卡」三因

| # | 根因 | 数据 |
|---|---|---|
| 1 | PCM 环形缓冲仅 8192 int16 = 4096 帧（=1 个 ASF 包），而 Audio 单次喂入实测 16384~35900B（192kbps 立体声展开 2.6~6.6 万帧）→ `onPcm` 环满整段丢弃，每喂一次丢 80~93% 音频（内容跳跃=听感断裂主因） | 三体实测：包长 3200B、每包 2 superframe×2048 帧、avgbps=24000 |
| 2 | 定位期临时插桩把 `heap_caps_check_integrity_all`（全堆扫描）放在每 superframe/per-packet 热路径 → 解码吞吐远低于实时，I2S 周期性欠载 | 统计：CORRUPT 检查 2709 次/分钟级 |
| 3 | 单次交付 4096 帧=93ms，超过 NetRadio 断流判据 80ms 窗 → `pcmDrops` 每秒十几次的假象（并非真实断流） | 交付 2048 帧后计数降到 ~0.7/s（残留为 I2S 写重入期不回调的固有量化） |

修法：
- `PCM_RING_SAMPLES` 8192 → **65536 int16（128KB PSRAM = 32768 帧 = 743ms）**；
- `decode()` 按「环空闲帧数 × 标称码率」折算喂入预算（CBR 精确、VBR 取标称值再乘 0.8），并预留 **4096 帧头部余量**——asf_stream 会把半包攒着跨调用交付，PCM 产出一拍滞后，无余量时末个 superframe 仍会因环满被整包丢弃；
- `onPcm` 改**整包写入/整包丢弃**（早期逐元素判满会留下半帧，读侧按帧配对错位=左右声道互串/杂音）；
- 单次交付 **2048 帧（46ms）** < 80ms 断流判据窗；
- 全部热路径诊断收进 `WDAV_DIAG` 编译开关（默认关，发布固件零开销）。

验收数据（真机 40s 连播）：
- `ringFill` 稳定 68~81%、`drops=0`、`ring full` 0 次；
- 交付速率 215040 帧/5010ms（期望 220500，窗口量化误差内≈实时）；
- 播放覆盖层 `0:43/10:53` 与墙钟同步；`k3` 切下一集 → 覆盖层 `2/3` 且新 URL 起播正常；
- 干净固件 `CORRUPT HEAP` 0 次。

### 8.2.1 复验追加：DAC 供流速率取证与"零余量"欠载根修（2026-10-30 同日晚）

8.2 的验收只有"解码侧跟得上"的机制证据（环填充/帧率），不能证明 DAC 没断供。补一条**字节级 DAC 供流遥测**（`WDAV_AUDIO_DIAG` 开关，playChunk 内统计 `i2s_bytesConsumed`/时长 与"相邻写间隔超出 DMA 缓冲深度"的累计毫秒 `starve`），真机实测暴露第二层根因：

| 观测 | 数值 | 判读 |
|---|---|---|
| I2S 实际接受字节 | 342~346 KB/s（理论 352.8 KB/s） | 比实时低 2.6~3.1% |
| DMA 深度 | `8 desc × 256 帧 = 2048 帧 ≈ 46ms`（P10 为省内部 DMA 从 32 降到 8） | 缓冲很浅 |
| 单次交付 | 2048 帧 = 46ms | **与 DMA 深度相等 = 零余量**：音频任务任何 >0ms 抖动都直接让 DMA 见底 |
| `starve`（物理静音累计） | 每 5s 40~130ms，偶发 644ms（`loopMax` 398ms） | 真欠载，可听 |

**修法**：单次交付 2048 → **512 帧（11.6ms）**，把"一次交付=一整条 DMA"改成"每 9~10ms 喂一小片"，DMA 恒保 ~4 片余量吸收调度抖动；同时补 8.2 引入的小片副作用——环空闲不足余量时 `feed=0` 会让 Audio 上层走「framesize is 0」路径并误判解码失败（真机 `ext stop (decode-fail, reason=4)` 连跳三集实锤），改为**只要还有输入就至少推进 1 字节**（1 字节进 asf 缓冲不产 PCM，安全）。

**复验（真机 240s 连续播放，52 个 5s 窗口）**：
- 连续播放段 **starve=0ms / maxGap 40~43ms（< DMA 46ms）/ 供流 349.8~354.5 KB/s ≈ 理论 352.8**；
- `pcmDrops` 全程 0（换集瞬间 1 次，属正常过渡）；
- 52 窗口中仅 2 次空档，且**全部落在换集瞬间**（换集 47ms / 608ms，见方案 §5 切曲 ≤2s 口径）；
- `ring full` 0、`CORRUPT HEAP` 0；播放覆盖层进度与墙钟同步、`k3` 切集 2/3 正常。

### 8.2.2 内容保真度比对（2026-10-30 复盘）——修两处、留一项

为回答"出来的是不是这个文件的正确声音"（不只是"没断流"），新增**设备↔native 逐样本比对**：
设备在 `decode()` 里对实际送出的 int16 PCM 做窗口 CRC/能量统计（`WDAV_AUDIO_DIAG`），native
用同一份 WmaDec 源码写独立参考工具（`tools/_wma_crc.cpp` + `tools/_build_wma_crc.sh`）解同一文件。

**比对中查实并已修（本轮）**：
1. **头部之后的前几个 ASF 包被整包丢弃**：`audio_gate` 在 `asf_st_feed()` **返回后**才置位 → 同一趟
   feed 里紧随 header 解析出的 packet 全部落空，丢几个取决于喂入块大小（native 4096B 丢 1 包、
   设备 16KB 丢 ~5 包 ≈ 每集开头 ~0.5s 无声）。修法：`asf_stream` 新增 `on_header` 回调，header
   解析完成**当场**通知上层 `wma_decode_init`+开闸（`asf_st_set_header_cb`）。修后设备首帧与
   native 对齐（f0=0,0）。
2. 顺带证实"喂入块大小不影响解码结果"的前提只在开闸正确时成立（本条修好后两侧首帧一致）。

**遗留（已量化，未定论）**：剔除起始对齐后，设备与 native 的 PCM 仍非逐样本一致——
多数帧只差 **1~2 LSB**（不可闻），但个别帧差 **~18%**（例：superframe#8 首样本 native −4628 /
设备 −5455），逐秒能量比 1.06~1.26。取证已锁定面色：每帧解码参数（`channel_coded`/`ms_stereo`/
`block_len`/`max_exponent`）两侧**完全相同**，说明码流解析一致、差异在算术层；可疑点是解码器里
唯一的浮点路径 `pow_m1_4`（高频带/噪声增益，`ftofix32` + float 位操作）在 Xtensa 与 x86 上的差异。
判定哪侧正确需 ffmpeg 参考 PCM（本机无 ffmpeg 可执行文件，native golden 只比过 peak）。
复现方式：`bash tools/_build_wma_crc.sh && python tools/_run_crc.py`（native 侧）+ 打开
`-D WDAV_AUDIO_DIAG` 看设备 `[pcmcrc] w1/g#/smp#` 行。

### 8.2.3 **根因定案（2026-10-30 晚）：WMA 解码内核输出的是噪声，不是音乐**

用 ffmpeg（`imageio_ffmpeg` 自带 7.1 可执行）做第三方参考，对**我们自己用 ffmpeg 编出来的标准 WMA**（440Hz 纯音）做闭环，逐样本比对暴露出比"卡顿"严重得多的事实：**我方解码输出是宽带噪声**（频谱 441Hz 分量仅占 RMS 2.9%，过零率 0.31；ffmpeg 同文件 55.7%/0.027）。这解释了用户"听不到正常的内容"。

定位到 **4 个真 bug（全部已修）**：

| # | 位置 | 缺陷 | 后果（因果链） |
|---|---|---|---|
| **W13** | `rb_compat.h` | `#define ROCKBOX_BIG_ENDIAN 0` 而 vendor 代码一律写 `#ifdef ROCKBOX_BIG_ENDIAN`（只判有无、不判值）→ **小端机器走进大端分支** | `IntTo64/fixtoi64` 字节序反转 → `wma_decode_init` 里 `bps=bit_rate/(ch*rate)` 得垃圾 → 44.1k/128kbps 被判成低码率 → **`use_noise_coding` 该关却开着** → 每帧去读码流里根本不存在的"高频带标志位" → 位流全程错位 → 噪声（主因） |
| **W14** | `wma_get_vlc2_safe`（自写 VLC 查表） | 只把最后一层码长计入 `gb.index`，**漏掉每进一层子表消耗的 7 位** | 每个走子表的指数码之后位流错位（实测同符号：ours 消耗 3 位 / 库存 `get_vlc2` 10 位）→ 系数全错。已改为调用库存 `get_vlc2`（保留边界防御） |
| **W15** | `wma_decode_init` | `s->bit_rate = wfx->bitrate`（WFX 的 nAvgBytesPerSec=**字节/秒**），FFmpeg 口径是**比特/秒** → 漏 ×8 | bps 小 8 倍 → 进一步强化 W13 的误判（即使端序修好也必须修这条） |
| **W16** | `wma_api.cpp f32_to_i16` | 右移 **18**（早期"golden 校准"拿噪声解码当参考），正确是 **14** | 幅度小 16 倍（实测我方 RMS/ffmpeg RMS 恒 = 1/16）：早期把"更响的错误"调成"很轻的错误" |

**修复验证（三方闭环）**：
- ffmpeg 现造标准 WMA（440Hz）：我方 vs ffmpeg 解码，**细搜偏移后样本级相关 0.99999**（偏移 2342 帧=编码器延迟），RMS 2023 vs 2048、峰值 2922 vs 2918；
- 真实三体文件（003，192kbps）：**设备 w1 窗口（0~5s）与 native 参考逐位一致** —— `crc=F94BAE5F abs=175220677 sq=665900400059 max=13692 aL=87621424 aR=87599253` 全等（`ab` 差值是喂入 lookahead，属正常）；
- native 全量测试 `test_wmadec`/`test_webdav` PASS；干净固件真机连播正常。

**逐窗口量化（真实文件 003，设备 vs native 参考，每窗 220500 帧）**：

| 窗口 | 设备 CRC | 参考 CRC | 判定 | 能量差 | 峰值 |
|---|---|---|---|---|---|
| W0 (0~5s) | F94BAE5F | F94BAE5F | **逐位一致** | 0 | 相同 |
| W1 (5~10s) | A29E5B70 | A29E5B70 | **逐位一致** | 0 | 相同 |
| W2 (10~15s) | 35FC0104 | 34E16EEB | 有差异 | **0.0010%** | 相同 |
| W3 (15~20s) | 988E628B | BC22DAFB | 有差异 | **0.0001%** | 相同 |
| W4 (20~25s) | 8A7C2C75 | 4338511C | 有差异 | **0.0018%** | 相同 |
| W5~W7 (25~40s) | — | — | **逐位一致** | 0 | 相同 |

即：8 个窗口里 5 个与参考**逐位相同**，3 个（内容复杂度更高的段落）仅个别样本存在 LSB 级差异、
能量差 ≤0.002%、峰值完全相同 → **不可闻**。无 superframe 解码失败、无环满丢帧。
结论：**解码内容正确**；残余差异属固定点↔浮点路径的微小舍入差，后续如需可继续用逐 superframe CRC 收敛。

### 8.2.4 长稳发现并修复：换集瞬间"陈旧 EOF"把新会话误判为播完（2026-10-30 晚）

场景：整集 717s 播完 → 队列自动切到下一集。真机 830s 长稳日志实录：

```
[wdav] doPlay ext=1 ... 004 ...        <- 新曲已起播
[netradio] connecttohost OK
[audio] eof: http://.../003...wma      <- **上一集的 EOF 此刻才上报**
[netradio] ext stop (eof, reason=1)    <- 被当成当前会话结束 → 停播，页面退回列表
```

根因：Audio 实例跨曲复用，旧流的 EOF 事件会**迟到**到新曲连接成功之后才投递；`evt_eof` 分支
未比对"事件属于哪条流"，于是一到就 `extStopFull("eof")` → 连播死在第二集（用户感知＝播完一集
就没声了）。

修法（`lib/NetRadio/NetRadio.cpp` evt_eof 分支）：把 EOF 携带的 URL（`m.msg`）与当前 ext 请求
URL（`s_extReqUrl`，`s_statusMutex` 保护）比对，不同即判定为旧流残留 → 打印
`[netradio] stale eof ignored` 并丢弃，不终结会话。

回归方式（无需等 12 分钟）：共享目录临时放一首 10s 的
`000_短测试.wma`（ffmpeg lavfi sine 现造），起播后 10s 自动换集——修复前会在第二次 doPlay 后
立刻 `ext stop (eof)`；修复后实测 **doPlay 两次、`stale eof ignored` 0 次（该次 EOF 未迟到）、
换集后 `[wdav] pcm … drops=0 ringFill=90%` 持续解码**，播放不中断。测试文件已从共享目录删除。

**方法论沉淀**：①"peak/RMS 对得上"不能证明解码正确（噪声与真音都可以有相似 RMS）——必须**逐样本相关/CRC**；②自定义 FIXED-POINT 辅助函数的位计数/端序必须与参考实现 A/B 对账；③`#ifdef X` 与 `#define X 0` 是两回事，跨平台宏要按"有/无"语义设计。


结论：曲内**无欠载、无丢帧、供流实时**；听感断音（"卡一声停 1s"）的机制根因（环容量 + 零余量）均已消除，只剩换曲过渡的固有间隙。

### 8.3 顺带修复（本轮审查发现）

- **PROPFIND 响应缓冲越界读**：`rbuf` 无 NUL 终止就 `strstr` → 改 48KB+1 且每次读入后补终止符。
- **cfgLoad 覆盖 RAM 配置**：RAM 已有配置（门户刚写入/sim 场景注入）时不再从 NVS 回填。
- **worker 命令先置后 kick**：`davCreate`/`enter_dir`/`go_parent_dir` 均改为先写 `s_wcmd` 再 `worker_kick()`（旧序在同步假体下会丢首载；真机为 100ms 轮询故未暴露）。

### 8.4 遗留（**非本功能引入**，已取证、待后续收敛）

开机检查点（setup 末尾）即存在：PSRAM 一个 92B 分配块（`0x3c529da0`，payload 84B）尾部 canary 被 4 字节零写（`Bad tail at 0x3c529df8 got 0x00000000`）。WMA/WebDAV 全链路地址（ring/arena/ctx/pkt/acc/conv/outBuff/resamples/inbuff）与坏块无关；坏块邻域为 ConfigStore manifest JSON 缓冲。取证工具：`lib/WdavDiag`（`-D WDAV_DIAG` 打开，检查点 boot/page-pre/page-created/list-done/play-pre/audio-init/audio-conn + PSRAM 块地图全量打印）。下一步：在该块装 Xtensa 数据观察点，或按 boot 阶段二分定位写者（4 字节零写、常见于"写满+1 元素"的数组/结构体收尾）。
## 9. 门户「WebDav 播放」配置段 + https 浏览支持（v2.1 复审收敛版，2026-10-30）

> v1 互审 **FAIL**（5 P0/12 P1/15 P2）→ v2 全量吸收 → 复审 **PASS-WITH-NITS**（N-1..N-12），
> 本版 v2.1 收敛全部 N 项（2 必修 + 5 建议全收 + 5 挂账注记）；
> 关键修：播放 Basic 凭据接线（P0-1）、初始目录落地状态门（P0-2）、https 内存门重定标（P0-3）、
> pwd 缺省语义钉死（P0-4）、凭据缓冲扩容（P0-5）、url 禁路径、归一化收口、TLS 短命任务兜底。

### 9.0 范围与命名（用户定案）

配置门户新增「WebDav 播放」章节，四字段：**播放地址 / 用户名 / 密码 / 初始目录**；播放地址校验
接受 `http://` 与 `https://`，且 https 必须真实可用（浏览层换 TLS；播放层已有 https 分支只回归
+ 接上 Basic 凭据）。串口 `w` 钩子向后兼容。**命名口径**：门户段名「WebDav 播放」，设备页名
「定阅播放」保持现状（历史名不动，避免本批引入菜单文案变更）。本批改 WebDavUI 落地态与错误
文案 ⇒ 按模拟器纪律**必须重编 build_sim.py + build_sim_win.py 两个模拟器**（P1-8 修正 v1 误判）。

### 9.1 现状事实（已核实 + 互审补正）

| 事实 | 位置 / 数值 |
|---|---|
| gz 预算 | `GZ_BUDGET=30720`，当前 gz=30449（余 271B）；互审实测"最小段落"已 +811B，全量估 +1.0~1.4KB |
| 播放侧 Basic | **`netradio_ext_set_auth` 无任何调用点（v1 误写"已消费"，实为断链）**——本批 P0-1 修复 |
| 初始目录 | `davCreate` 恒 `s_state=WD_LIST`；WD_LIST 单击无条件 `enter_dir`（不判 isDir）——P0-2 |
| TLS 内存实测 | `docs/电台可用性实测.md:13`：SSL 握手需 ~40KB，播放态余 36KB 即 -32512（v1 引"47~53KB"无出处，作废） |
| 凭据缓冲 | `s_cfgUser[48]/s_cfgPwd[48]`（实容 47）；浏览层 `cred[110]→raw[80]` 撞穿风险——P0-5 |
| write guard | `apiWriteGuard` 限流返回 **429**（非 409，v1 笔误） |
| 固件体积 | 当前 5.43MB / 槽 6.25MiB（v1 引 5.05MB 过时） |
| check.js 基线 | 171/171 绿（本批后目标 ≥186） |
| mock | `mock_server.py` 存在重复 `/api/ota/cfg` 分支（GET 175/192、POST 309/359），先清理再挂新分支 |
| 调用方 | `webdavui_cfg_set` 调用方**三处**（门户/`w` 钩子/sim main.cpp:1507） |

### 9.2 门户段 UI（gen_prov_page.py）

新折叠段 `secWd`「WebDav 播放」，插在 secOta 之后：

- 播放地址 `wdu`：placeholder `例 http://192.168.1.10:5005/ 或 https://nas:5006/`；**只允许
  `scheme://host[:port]/`（禁路径/查询/锚点/userinfo）**，文案明示「填 WebDAV 根，不带路径；
  带路径网关（如 /dav/）本批暂不支持」；空=清除整段配置
- 用户名 `wduser`：可空；**禁 `:`**（Basic 分割符）
- 密码 `wdpwd`（type=password）：**GET 永不回传**，仅 `pwdSet` 布尔；已设置 placeholder=`已设置（留空=不修改）`
- 初始目录 `wddir`：placeholder `例 /三体/（留空=根目录）`
- 清除凭据：**显式复选框** `wdclrpwd`「同时清除已保存的用户名/密码」（=同时清 user+pwd，N-6
  钉死；密码不可回显 ⇒ 清除是不可逆操作，必须有显式意图载体）；**清空播放地址=四字段全清**
  （防幽灵凭据复用），页内 DOM 二次确认。**`pwd:\"\"` 且无 `clrPwd` → 422 "pwd clear needs
  clrPwd"**（对齐 confirm 风格，不留二义）
- hint：校验规则 + 「https 不校验证书（内网防嗅探，不防中间人）」+「保存后重进定阅播放生效」
- reload + `wdmsg`；全程页内 DOM 弹窗（iOS CNA 纪律）

**pwd 发送语义（P0-4 钉死）**：页面**仅当 `wdpwd` 输入非空**才在 POST body 带 `pwd` 字段；
复选框勾选时才发 `pwd:""`（清除）。整段保存（保存所有配置）同规则——**缺字段=设备不动该键**，
杜绝"改目录顺带清密码"。

JS 接线沿 saveSegment 段族新增 `wd` 段：dirty/collectErrors/send/refreshGet/applyDevice/semOf
全链；**posted 与 saved 一律取 wdCfgClean 输出（提交即归一）**，保证回读语义对账不再恒冲突（P1-2）。

### 9.3 校验函数 wdCfgClean（三端同源，C 权威，带容量出参——P1-1）

C 版入 `lib/WebDav`（native 测试），JS 版入 pure.js（check.js），用例同名双侧同步：

```
typedef struct { char url[100]; char user[68]; char pwd[68]; char dir[WDAV_DIR_CAP];
                 bool pwdSet; bool has; } WdCfgOut;   /* WDAV_DIR_CAP=129 本批新增常量，登记 WebDav.h */
int wd_cfg_clean(const char*inUrl,const char*inUser,const char*inPwd,const char*inDir,
                 bool clrPwd, WdCfgOut*o);
/* 返回 0=过；<0=首错字段码（WD_E_URL_..../WD_E_USER_.. 等，错误串表共用）。
 * N-7：**出参强制**（o=NULL → WD_E_INTERNAL），不设"只校验"模式——防 P3.1 out=NULL 复辙；
 * pwdSet/has 属运行态，不进本纯函数，归 webdavui_cfg_get() 出参。 */
```

| 字段 | 规则（顺序钉死；上限=字节数，NUL 计入缓冲口径明示） |
|---|---|
| url | trim → 空=clear（曾配置需 confirm；**clear=四字段全清**）→ 小写 `http(s)://`+主机非空 → **允许路径**（2026-11-19 OpenWrt 兼容批：WebDAV 可挂 `/dav`、`/webdav` 等子路径；压缩连续 `/`、补尾 `/`；禁 `?` `#` `@` `%` `"` `\`）→ 可见 ASCII → **≤128 字节** → 存归一形（尾恒 `/`）。**存量超限值（w 钩子原始写）**：GET 侧打 `legacy:true` 警告标记，允许清空覆盖、不允许原值再保存（N-9） |
| user | trim → 空=无鉴权 → **禁控制字符与 `:`** → ≤**63** 字节（缓冲 64，P0-5） |
| pwd | 无字符集限制 → ≤**63** 字节（缓冲 64）；空串只在 `clrPwd` 或 url 清空时出现 |
| dir | trim → 空=根("") → 补头 `/` → **压缩连续 `/`** → 补尾 `/` → UTF-8 合法（逐字节首/续位校验，**不截断**：非法即拒）→ ≤128 字节 |

配套扩容（P0-5 + N-1 自洽数值）：`s_cfgUser/s_cfgPwd` 48→**64**；NetRadio `s_extAuthUser/Pwd`
同步 64；浏览层 `cred[110]→128`、`raw[80]→128`、`enc[120]→176`、`auth[160]→200`
（63+1+63=127 凭据 → base64 172B + 头尾 24B = 196 ≤ 200 ✓）。**手写 base64 循环加边界检查**
`if (eo + 4 >= sizeof(enc)) return -1;`（原无界写是既存隐患，本批收口）；
§9.8-4 补用例「用户 63B + 密码 63B 可成功 PROPFIND」。

### 9.4 设备 API 契约 `/api/webdav/cfg`

- **GET** → `{"url","user","dir","has":bool,"pwdSet":bool}`（**无 pwd 字段**）；读侧走新访问器
  `webdavui_cfg_get(url,urlCap,user,userCap,dir,dirCap,&pwdSet,&has)`（与 cfgLoad 同源，P1-7）。
  **N-3：访问器首行调 `cfgLoad()`**（其 `s_cfgUrl[0]` 早返回保证幂等）——开机未进过定阅播放页
  也能读到 NVS 值，RAM 态不再是"重启即空"。handler 首行 `s_lastReqMs=millis()`（P2）。
- **POST** body `{url?,user?,pwd?,dir?,clrPwd?,confirm?}`（≤**512B**），契约七条（对齐 hOtaSet + 本域特有）：
  ① 出现字段全显式 `is<const char*>`；② 全员预校验（**真 WdCfgOut 缓冲**，防 P3.1 out=NULL 复辙），
  任一失败零写入 422 带字段前缀；③ **缺字段=不动该键**（pwd 不出现=密码原样）；④ 全缺=400 "no field"；
  ⑤ url 清空且曾配置 → 须 `confirm:true`，**且执行=四字段全清**（P1-12）；⑥ user/pwd/dir 清空
  （`user:""` / `clrPwd:true` / `dir:""`）免 confirm；⑦ 不做 CAS/版本号（与 ota 同口径，
  last-write-wins，P2-4）。Content-Type 不校验（非 JSON 体=400 "bad json"）。
- 写成功 → `webdavui_cfg_set(...)`（RAM+NVS）+ **`netradio_ext_set_auth(user,pwd)`（空凭据也调，
  复位残留——P0-1 接线点①）**；生效时机=下次进页（hint 已注明）。
- **凭据按发起者隔离（N-2）**：NetRadio 消费侧判据从 `ext && s_extAuthUser[0]` 改为
  `ext && s_extTag==NET_EXT_TAG_WEBDAV && s_extAuthUser[0]`——**杜绝 DLNA 点播把 WebDAV 的
  Basic 凭据发给局域网第三方媒体服务器**；§9.8-4 补抓包用例。
- NVS 四键独立提交非原子（掉电可半写）——**声明可接受**（与 ota 同口径，P2-5）。

### 9.5 NVS、消费与状态门（WebDavUI）

- `webdav` 域增键 `dir`；`cfgLoad`/`webdavui_cfg_set` 四字段化（签名加 `dir`）；**三处调用方同改**
  （门户/`w` 钩子/sim main.cpp）。
- `w` 钩子：`w<url>|<user>|<pwd>
`（3 段，dir 不动）与 `w<url>|<user>|<pwd>|<dir>
`（4 段，
  **以最后一个 `|` 分隔**，pwd/dir 不得含 `|`——文档钉死）双格式；钩子写入**置 pending 标志、
  下次 davCreate 生效**（不在 main 上下文直改 worker 正在读的 RAM，P2-11）。
- **davCreate 状态门（P0-2）**：`s_cfgDir` 为根("") → `WD_LIST`（现状）；非根 → **`WD_FILES`**
  且 `s_pendingPath=s_curDir=s_cfgDir`。验收补：初始目录内**单击文件=直接播放**、**长按=回上级**
  （可逐级上翻到服务器根，越出初始目录合法——行为钉死：允许上翻到底）。
- **Basic 凭据接线（P0-1 接线点②）**：`play_from`/`start_next` 投 `play_ext` 前
  `netradio_ext_set_auth(s_cfgUser,s_cfgPwd)`（空也调）；串口已有 `[wdav] set_auth` 打印作取证。
- **路径拼装收口（P1-5）**：worker 入口统一「合并连续 `/` + 目录补尾 `/`」一处收口（影响 http 与
  https 两条路径——http 回归项补"双斜杠/无尾斜杠"两用例）；`go_parent_dir` 产出的无尾斜杠中间态
  在收口层补齐，消除 NAS 301 风险。

### 9.6 https 浏览支持（worker_propfind_impl）

- scheme 识别：`https://` → TLS 分支；`http://` → **socket/IO 逻辑零改动**（回归资产）；
  **路径拼装层两条路径统一收口**（N-8 措辞澄清：§9.5 收口是 http 的**行为变更点**，
  §9.8-6 的双斜杠/无尾斜杠两用例即为该变更的回归项，不得按"零改动"跳过）。
- **TLS 载体改短命任务（互审 P2-15 采纳，替代 v1 的 setTimeout 兜底）**：worker 收到 https 请求时
  `xTaskCreate`（栈 **16KB**、prio 同 worker+1、`WiFiClientSecure+setInsecure+setHandshakeTimeout(5000)`）
  逐字节回填共享 rbuf，主 worker `uiMillis` 计 **8s 硬超时 → vTaskDelete 兜底**——因本构建
  lwip `select` 超时语义不可信（§11.1 实证），任务级强杀是唯一可靠防线。任务结束自删。
  **N-5 强杀回收**：fd 由父子共享结构 `{volatile int fd; volatile bool done;}` 持有——父任务
  强杀后 `close(fd)` 并释放父侧 rbuf；mbedtls 上下文随任务 TCB 堆回收（栈分配对象随任务删除
  释放）。§9.8-7 补用例「连续 3 次黑洞地址超时后浏览仍可用、int 堆不单调下降」。
  §11.1 豁免论证：短命专用任务、8s 有界、无 accept 常驻、音频任务零交集——注释登记。
- **内存门口径（P0-3 + N-4 去重复计账）**：先创建短命任务（16KB 栈从内部堆分配），**创建后**
  再判 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL) ≥ 44KB`（=握手 ~40KB + 4KB 余量；不足则
  自删任务返 **-115**）。**播放会话进行中（`netradio_ext_active()`）一律拒 https 浏览**（-115
  "播放中暂不支持 https 浏览"）——音频自身 TLS 已占 30~40KB，双 TLS 并存实测必 OOM。对齐 §7.29
  的 4KB TLS 保底块借用/归还。mbedtls 内存失败（-32512 等）单独映射 -115（不与 -114 混淆）。
- 错误码：-114 TLS 连接/证书失败；-115 内存门/播放中限制。**WD_FILES 空态新增错误文案标签**
  （P1-11）：`浏览失败(码)` + 常见三码一行提示；字符集过 `check_font_chars.py` 核对，
  缺则并入 CHARS 重跑 `gen_fonts.sh`。
- worker 主栈维持 8192（TLS 已剥离到短命任务 16KB 栈，P1-3 重定标；`url/pathEnc` 两 2KB 局部
  本批不动——16KB 短命任务不与主栈叠加）；短命任务栈 `heap_caps_malloc(MALLOC_CAP_INTERNAL)`
  用毕释放（非常驻）。
- 301/308：`webdav_parse_response_head` 透传码值，worker 对 301/308 打印 `Location` 行（P2-12，
  排障可见，不做跟随）。

### 9.7 测试与工具

- `tools/webdav_server.py` 增 `--tls CERT KEY`；README 注释给 openssl 自签一行式；本地
  **https+Basic** 全链自测（浏览/点播/换集）——P0-1 修复后点播必须带 Basic 才 200。
- `mock_server.py`：**先清重复 ota 分支**，再挂 GET/POST `/api/webdav/cfg`（镜像七条契约，
  含 confirm/422/400/413/429 限流最小实现）。
- `check.js` 增 wdCfgClean 用例 **≥15 条**（含：url 带 `?`/`#`/`@`/路径段拒、user 含 `:` 拒、
  pwd 63/64 边界、dir 四归一例、非法 UTF-8 拒、clrPwd 语义）；`test_webdav` native 同名 C 用例。
- 真机 curl 矩阵 **14 项**（§9.8）。

### 9.8 验收标准（全量化）

1. 门户段渲染/保存/回显：四字段保存 → 页内 toast ok；重载回显 url/user/dir 归一值 + 密码位
   「已设置（留空=不修改）」；GET 响应**不含 pwd**（抓包取证）。**N-12 归一用例**：输入
   `http://nas:5005`（无尾 `/`）→ 保存后回显 `http://nas:5005/` 且不亮脏标。
2. curl 矩阵 14 项：①GET 初态两段（**NVS 已配置但未进页 → 回四字段原值**；全新设备 →
   has=false 全空）②合法 http POST+回读 ③合法 https POST
   ④url 非法四态（大写/FTP/带路径 `/dav/`/97B）422 零写入（GET 不变取证）⑤清 url 无/有 confirm
   （有=四字段全清：GET 回 has=false,pwdSet=false）⑥dir 归一四例 ⑦pwd 永不回显 ⑧**不带 pwd 的
   POST → pwdSet 保持 true** ⑨`clrPwd:true` → pwdSet=false ⑩导出容器无 webdav 凭据 ⑪`w` 3 段
   旧格式兼容（dir 不动）+4 段新格式 ⑫body 513B→413 ⑬全缺→400 ⑭连点两次→**429**。
3. 初始目录状态门：配置 `/三体一/` 重进页 → 首屏直接列该目录**文件**（WD_FILES）；单击文件即播；
   长按逐级上翻到根；配置根 → 现行为（WD_LIST 分类）。
4. **Basic 全链（P0-1 核心验收）**：本地 http+Basic 服务器 → 浏览 207 ✓ **点播出声 ✓**（串口
   `[wdav] set_auth user=...` 取证）换集续播 ✓；**用户 63B+密码 63B 长 CD 凭据可成功 PROPFIND**
   （N-1）；改密码→错密码点播 401（不崩）；**WebDAV 带凭据播过 → DLNA 点播抓包无
   Authorization 头**（N-2 隔离取证）。
5. https 端到端（自签+Basic）：浏览 ✓ 点播 ✓ 换集 ✓；错端口→-114 文案；**播放中触发 https 浏览
   → -115 提示**（日志取证）；内存门低水位→-115。
6. http 回归：演示服务器全链 + 双斜杠/无尾斜杠目录两用例 + `w` 脚本全绿。
7. 内存/栈：空闲态 https 浏览 ×3，int 堆差回基线（短命任务/连接无泄漏）；**播放中 https 浏览
   被 -115 拒（不 OOM）**；TLS 短命任务 HWM ≥3KB（16KB 栈）；**连续 3 次黑洞地址 8s 超时后
   浏览仍可用、int 報不单调下降**（N-5 强杀回收取证）。
8. gz 预算：**30720→32768（+2048，对齐先例步进）**；生成器注释登记实测前后值；固件 5.43MB/6.25MiB
   槽，+2KB=0.03%。
9. node check.js（≥186）/ native / pio test 全绿；两个模拟器重编出图（wdav 场景含初始目录态）。

### 9.9 风险与对策（v2）

| 风险 | 等级 | 对策 |
|---|---|---|
| gz 超预算（互审实测最小段 +811B，全量 +1.0~1.4KB） | **必发** | 提额 +2048→32768；生成器登记实测值；二次余量=精简 OTA 段 placeholder |
| 双 TLS 并存 OOM（播放中浏览） | 高 | 播放中一律拒 https 浏览（-115）+ 44KB 水位门（任务创建后判）+ 短命任务用毕即释 |
| 16KB 任务反复分配失败（碎片化） | 中 | 备选 N-11：进页创建一次、离页释放（次数 N→1），若 §9.8-7 偶发失败即切换 |
| §11.1 纪律（select 超时不可信） | 高 | 短命任务 + 8s vTaskDelete 硬兜底（比 setTimeout 可靠，P2-15） |
| 初始目录状态门回归 | 中 | §9.8-3 三态验收 + 两个模拟器 wdav 场景出图 |
| pwd 误清（整段保存） | 中 | 「缺字段=不动」契约 + 页面仅非空才带 pwd + ⑧⑨ 两用例 |
| 带路径网关（Alist /dav/） | 中 | 本批禁路径（校验拒），base-path 剥离挂账 §9.10 |
| `w` 钩子 RAM 竞态 | 低 | pending 标志 + 下次进页生效 |
| NVS 四键非原子 | 低 | 声明可接受（ota 同口径） |
| 密码含 `\|` 时 `w` 4 段歧义 | 低 | 文档钉死禁 `\|`；门户路径不受影响 |

### 9.10 挂账（本批不做，登记在案）

1. **base-path 剥离**（url 带路径网关：Alist `/dav/`、Nextcloud）——校验层先拒，后续独立批。
2. TLS 证书校验（CA/用户导入证书）——维持 setInsecure 口径。
3. 301/308 重定向跟随——本批仅日志可见。
4. `w` 钩子并入 wdCfgClean 归一（现为原始写；GET 侧 legacy 标记已按 N-9 兜底存量）。

## 10. 页面交互对齐方案（2026-10-31，用户两决策已拍板）

### 10.1 问题与调研结论

用户反馈：定阅播放页**没有基本交互，进页后无法退出**。三路调研结论：

- WebDavUI 现状（WebDavUI.cpp `davOnEvent`）：只处理旋转滚列表/短按确认/长按（播放态停播、
  文件态回上级、**列表态长按为空**），全页无任何退出手势；`DIAL_HOLD_*`、`DIAL_DOUBLE_CLICK`
  完全未处理。
- 本项目退出惯例（逐文件核实）：**简单页=拨轮长按回主页**（SettingsUI.cpp:875、
  WeatherUI.cpp:652）；复杂页（网收/收音机）长按开菜单、菜单「主页」退页——定阅播放是简单页，
  取长按回主页。
- 网收播放页惯例（NetRadioUI.cpp `NU_PLAY`）：短按=暂停、旋转=换台（600ms 停稳）、
  按住旋转=音量弹窗。
- 暂停能力核实：`doPauseToggle`（NetRadio.cpp:1387）对 ext 会话生效（extSess 仅影响静音窗
  分支），WebDAV 播放走 `NET_EXT_TAG_WEBDAV` ext 会话 → `netradio_cmd_playpause()` 直接可用；
  `NetRadioStatus.playState` 已含 `NP_PAUSED`（NetRadio.h:36）。
- 顺带发现的残留问题：① `davKeyRaw` 忽略 gesture 参数（WebDavUI.cpp:1339，播放态长按/双击
  键2/3 也被吞）；② worker 的 `WCMD_QUIT` 有处理分支但全文件无发送方，离页后 worker 常驻空转
  （头注释「空闲 30s 自灭」实际不会发生）。

### 10.2 手势总表（用户拍板：播放态短按=暂停；退页=离页即停）

**列表态（WD_LIST 分类 / WD_FILES 文件）**

| 手势 | 动作 | 变更 |
|---|---|---|
| 旋转 | 滚焦点（回绕） | 保留 |
| 短按 | 进目录 / 播放文件 | 保留 |
| 双击 | 文件态=返回上级；分类态=无动作 | ★新（原长按职责移交） |
| 长按 | **回主页** `app_ui_go_home`（离页即停） | ★核心修复 |
| 按住旋转 | 音量弹层（步进 0~31） | ★新 |
| KEY1 | 落全局矩阵（收藏列表/收藏切换） | 不变 |
| KEY2/KEY3 单击 | 落全局矩阵（透传旋转） | 不变 |

**播放态（WD_PLAYING 播放覆盖层）**

| 手势 | 动作 | 变更 |
|---|---|---|
| 旋转 | 上一集/下一集（停稳后提交，防连转连切；候选存相对偏移，提交时按当时 s_cur 重算钳位；`candidate==s_cur` 取消不重投） | ★新（对齐网收旋转换台） |
| 短按 | 暂停/继续 `netradio_cmd_playpause()`（门：`s_cur>=0`） | 改（用户拍板） |
| 双击 | 停播回列表 `stop_playback()` | 改（原短按职责移交） |
| 长按 | 回主页（离页即停） | ★核心修复 |
| 按住旋转 | 音量弹层 | ★新 |
| KEY2/KEY3 | 上一集/下一集 | 保留，修 gesture 门（仅 KG_CLICK 消费；边界曲不消费不回退） |

**通用**

- 播放覆盖层状态字支持「已暂停」（`st.playState==NP_PAUSED`）。
- 列表态标题显示当前目录名（WD_FILES 态；WD_LIST 恒「定阅播放」；enter_dir/go_parent 时更新）。
- 未配置态提示文案补「长按返回主页」指引。
- KEY1 落全局矩阵实际语义（CTX_GLOBAL 出厂列）：单击=KA_MENU（本页无菜单实现，静默）、
  双击=收藏列表页、长按=收藏切换（本页无收藏对象，静默）。

### 10.3 实现要点

1. **旋转换集停稳锚**（照抄网收 `s_settleAt` 惯用法，NetRadioUI.cpp:815-827）：播放态
   `DIAL_UP/DOWN` 只把**相对偏移**记入 `s_dialOff`（±1 累计、跳过目录项、按当前 s_cur 钳位）
   并盖 `s_dialAtMs` 时间戳，覆盖层曲名即时预览；`tickTimerCb` 里停稳 ≥600ms 才提交（复用
   300ms tick，实际提交延迟 600~900ms，验收不卡表）。提交时按**当时** `s_cur` 重算目标并钳位：
   `目标==s_cur → 取消不重投`（防键2/3 边界回退落旋转通道同曲重启）；`目标!=s_cur →
   s_cur=目标 + start_next()`。WWS_PENDING 连接中/空闲态旋转均允许，提交即重投（latest-wins
   槽，NetRadio.cpp:1694-1721）。start_next 为 LVGL 直调（与 play_from 同一阻塞面，先例已验收，
   接受）。候选偏移与 worker EOF 自动前进无竞态（提交时重算）。
2. **音量弹层 `ui_vol_popup`**：半透明小窗（标题「音量」+ 数值），`HOLD_UP/DOWN` 每格步进
   **有符号中间量 + 双向钳位 0~31**（`int v=volmap_get(); v=v>0?v-1:0;` 防 uint8 下溢回绕
   0→31 爆音）→ `volmap_set` + `netradio_cmd_volume`；**弹层期模态**：普通 `DIAL_UP/DOWN`
   亦步进音量（对齐网收 NU_ADJ 模态先例），`DIAL_PRESS_UP`（松开）后 1s 自动关（tick 检查），
   单击关闭；列表态/播放态同层。音量真源=VolumeMap（0~31 全局，先 set 后 cmd 防丢步，
   NetRadioUI.cpp:1459-1464 同款），离页 `volmap_flush()` 落盘（对齐 netDeleteCb:1566）。
   HOLD 手势无串口注入码（J/z 表均无），验收第 6 条手测。
3. **davKeyRaw gesture 门**：`gesture != KG_CLICK` 直接 return false 落回绑定矩阵
   （`KeyGesture` 定义 HwKeys.h:46；CTX_GLOBAL 键2/3 长按/双击=KA_NONE 静默，无副作用）。
   播放态边界曲（首曲键2/末曲键3）也 return true 吞掉（防落矩阵透传旋转回退通道）。
4. **worker 自灭闭环**：`davDeleteCb` 补 `s_wcmd=WCMD_QUIT`（现有处理分支
   WebDavUI.cpp:865-884 原样生效，任务删自身句柄），下次进页 `worker_kick` 重建。
   **QUIT 分支复位后补发一次 `netradio_cmd_stop()`**（幂等）——收口「worker start_next
   在途 vs 离页 STOP 队列逆序 → 无页僵尸声源」竞态：worker 是最后的投递方，QUIT 消费后再停
   保证 STOP 落在它自己投的任何 PLAY_EXT 之后。自删前最后复查一次 `s_wcmd`（TOCTOU 加固）+
   vTaskDelete 前补 `[wdav] worker down` 打印（验收观测点）。davCreate 补 `s_stopByUser=false`
   （快速退/进残留防误判）。
5. **双击手势**：`DIAL_DOUBLE_CLICK` 播放态=停止回列表、WD_FILES=回上级；拨轮手势层真双击时
   第一击 CLICK 不发（DialEncoder.h:36 双击窗确认语义），无「先暂停再停止」时序问题，与网收
   单击暂停+双击轮盘共存同理。
6. **sim 桩补齐**：`netradio_cmd_play_ext_ex` 桩（radio_stub.cpp:231）补
   `g_net.playState = NP_PLAYING`（对齐 netradio_cmd_play 桩 :1100 同款），否则 sim 播放
   覆盖层状态字恒错显。

### 10.4 验收清单（真机串口钩子：A9 进页 / J3 短按 / J4 长按 / J5 双击 / k<键><手势> 按键，
0=单击 1=双击 2=长按；**HOLD 无注入码，手测**）

1. 长按（任意态）→ 回主菜单；播放中长按退页 → 声音停、`[wdav]` 停播日志、worker 自灭
   （**30s 空转窗后** `[wdav] worker down` 日志）。
2. 播放态短按 → 暂停/继续翻转，覆盖层显示「已暂停」；暂停中进度不走（playSeconds 暂停不计）。
3. 播放态双击 → 停播回列表，列表焦点/滚动位置保持（双击第一击不触发暂停）。
4. 播放态旋转 → 曲名即时预览，停稳后切集（连转 3 格只切 1 次；提交延迟 600~900ms 不卡表）。
5. 文件态双击 → 回上级目录；根目录文件态双击 → 回分类态。
6. 按住旋转 → 音量弹层步进，松开 1s 自动关；弹层期普通旋转也步进音量（模态）；
   离页后音量保持（volmap 落盘）。
7. 播放态 KEY2/KEY3 单击（k20/k30）=上/下一集；**边界曲**（首曲键2/末曲键3）不换曲且不落
   旋转通道（同曲不重启）；长按（k22/k32）不再误吞（落全局矩阵静默）。
8. 未配置态长按可退页；提示文案含退出指引。
9. 加载目录中长按退页（QUIT 覆盖在途 LOAD_DIR）不卡死；**QUIT 30s 窗内重进页** worker 复用
   不重建、目录正常加载。
10. 暂停中旋转切集正常（看门狗挂起）；暂停 >90s 不被停滞判死误杀。
11. 音量 0 处按住向下 → 钳在 0（不回绕 31 爆音）。
12. 两个模拟器重编出图：列表态/文件态/播放暂停态/音量弹层 4 张；sim.exe 手势链全通。

### 10.5 风险与对策（互审后更新）

| 风险 | 等级 | 对策 |
|---|---|---|
| worker start_next 在途 vs 离页 STOP 队列逆序 → 无页僵尸声源 | 中 | QUIT 分支复位后补发幂等 `netradio_cmd_stop()`（worker 是最后投递方，STOP 必落在其自投 PLAY_EXT 之后） |
| 暂停后 worker 停滞看门狗误判（dur==0 分支按 playSeconds 90s 不增长判死，暂停不计秒） | 高 | worker 判停滞前读已取快照 `st.playState==NP_PAUSED` 则豁免（仅豁免停滞判死，终态消费分支照常）；dur+20s 分支按 playSeconds 判不受暂停影响 |
| 音量步进 uint8 下溢（0-1=255→31 爆音） | 高 | 有符号中间量 + 双向钳位 0~31 |
| 停稳提交候选与 worker EOF 自动前进竞态 | 低 | 候选存相对偏移，提交时按当时 s_cur 重算钳位；`目标==s_cur` 取消不重投 |
| 双击窗 250ms 内单击延迟体感 | 低 | 拨轮手势层真双击不发第一击 CLICK，无时序问题；与网收页同手感 |
| 音量弹层与播放覆盖层叠加遮挡 | 低 | 弹层置顶（晚创建），半透明不盖全屏 |
| WCMD_QUIT 与在途 LOAD_DIR 竞态 | 低 | 单槽命令后写覆盖先写（覆盖=放弃退出继续服务，正确行为）；worker 自删前复查 s_wcmd（TOCTOU 加固） |
| start_next LVGL 直调冷启动 2s 自旋窗 | 低 | 与 play_from 同一阻塞面（真机验收过先例），热路径零阻塞，接受 |

## 11. 门户 WebDav 段死接线根修（2026-10-31，用户实机暴露：四框灰死不可改）

### 11.1 现象与根因

用户在配置门户实机发现「WebDav 播放」段四个输入框（播放地址/用户名/密码/初始目录）全部
禁用灰死——而这是设备外配置 WebDAV 的**唯一入口**。三路调研定性：**半完工接线**。

- 固件 API 完备：GET /api/webdav/cfg 返回 {url,user,dir,has,pwdSet}（WifiProv.cpp:1179-1194），
  POST 七条契约（hWdavSet :1196-1308）。
- 页面保存管道完备：wd 预检/applyDevice/send(含 clrPwd+confirm)/refreshGet 全在
  （gen_prov_page.py:1788/1831/1852/1872）。
- **入口接线全缺**：四 input HTML 硬编码 disabled（:150-156）且全文件无 enable 语句；无
  loadWd()（GET 从未发出）；启动行 :2301 不加载；重载链接误路由 else loadWx()（:2290-2291）；
  wd 脏检测是 otaDirtyCalc 里 return 后的死代码（:1494-1498）；保存流 want(:2022)/segs
  (:2070-2082)/dirtyCount(:1544)/refreshBadges(:1549) 全无 wd → 保存永不 POST；文档 §9.6
  承诺的 clrPwd 复选框未落地。

### 11.2 为什么没核对出来（系统性缺口，与根修一并封堵）

| 门 | 现状 | 缺口 |
|---|---|---|
| check.js 193 例 | 全部纯函数断言（wdCfgClean 21 例含边界） | 零 DOM 态断言——「逻辑完美+页面全灰」可同时成立 |
| mock 走查 | mock_server.py 无 /api/webdav/cfg（GET 落 {err:mock}、POST 恒 ok） | §9.7 明文要求未实施；mock 对 wd 段不可走查 |
| 浏览器走查 | 最近门户走查停于 9/30（iOS 兼容批） | 本批（10/31 ba8a728）未执行 |
| 设备 curl 矩阵 | 七条契约 14 项全过 | 测的是 API 不是页面 |

全页对照（OTA/天气/FM/电台/网络电台五段 load→enable→重载链完整）：wd 是唯一死接线段。

### 11.3 修复方案（互审 FAIL（轻）全吸收后定稿——审出 saveSegment wd 分支 8 处确定性缺陷，
###       不修则 wd 首次保存必现整页死锁；mock 往返降级为回归验证而非发现手段）

1. **saveSegment wd 分支 8 处确定性缺陷（P0，逐处修）**：
   a. `:1897` savedNow 三元链补 wd；b. `:1901` 回写 else 链补 wd（否则 WX.saved=undefined 污染
   导出与回显）；c/d/e. semOf(`:1888`)/semPost(`:1928`)/reconcile postTextSeg(`:1971`) 补 wd，
   统一走 canonical 四段串；f. **`:1934` conflictPanel 只传 4 参（cb 落 mineText 槽→三按钮全死
   →done 永不回调→saving 锁死）补第 4 参 mineText**；g. refreshGet(`:1872-1876`) 改回四段串
   `url\nuser\ndir\npwdSet01`（applyDevice `:1831-1838` 零改动，其本按 parts3[3]==="1" 设计）；
   h. applyDeviceNoGet(`:1943-1950`) 补 wd 分支（否则吞用户未保存的天气编辑）。
2. **segs 推入契约（P0）**：wd 必带 `s.posted={url,user,dir,pwd,clrPwd}`（wdCfgClean 归一后，
   url 清空 confirm 由 send `:1856` 承担）+ `s.oldSaved`（四段串，POST 前采集）；`:2095` posted
   三元链补 wd 兜底（缺 posted=TypeError→saving 死锁）；抽 `wdCollect()` 单一来源
   （precheck `:1789`/segs 推入/`:2095` 共用）。canonical 定案：**四段含 pwdSetNext 预测**
   （`(clrPwd||url==="")?"0":(pwd 非空?"1":WD.pwdSet?"1":"0")`——顺带验证设备真执行了 clrPwd）。
3. **loadWd 范式**（照抄 loadOta :1495-1520）：GET→填 url/user/dir+WD 五态+enable 四框+
   wdpwdHint/placeholder 动态化（pwdSet ?「已设置（留空=不修改）」:「未设置」，**不预填圆点**）；
   失败保持四框全禁用+重新加载；启动行 `:2301`+重载分支（wd 从 `else loadWx()` 误路由里救出）。
4. **wdDirtyCalc + 复选框全链（P1）**：dirty=WD.loaded&&(url/user/dir 变值||密码框非空||clrPwd
   勾选)；wdclrpwd 挂 change 监听；precheck 的 wdCfgClean 第 5 参传复选框态（现硬编码 false）；
   `:2023` 零修改 gate 与 `:2035` precheck 调用同步加 wd（机械加 ：2022 会漏）。删 WD_SENTINEL
   （`:1492`）——密码框恒空，杜绝哨兵被 `:1789` 当真密码发出的隐患。
5. **P1 披露与命名**：segName 补 wd=「WebDav 播放」；conflictPanel 标题补 wd；摘要行文案钉死：
   改密码→「WebDav 播放：更新密码（设备不回显）」；clrPwd→「⚠ …清除已存用户名与密码」
   （若同输新密码加「输入的新密码将被忽略」）；url 清空→「⚠ …清空播放地址（用户名/密码/
   初始目录一并清除）」；常规→归一 url。
6. **byteLen 对齐（P1-F1）**：JS wdCfgClean 的 user/pwd/dir 长度检查改 `byteLen()`（现 UTF-16
   length，CJK 超限放行→真机 snprintf 截断、CJK 密码 63 字节处劈字符→Basic 恒 401 无解释）；
   check.js 补 CJK 边界用例；C 侧 trimCopy 截断语义（WebDavCfg.c:51-69）登记挂账待拍板。
7. **mock 契约镜像**（mock_server.py，§9.7 补账）：GET 内存态 `{url,user,dir,has,pwdSet}`；POST
   镜像 hWdavSet 七条契约（413/400 no-field/422 clear-needs-confirm/422 pwd-clear **精确镜像
   `!hasUrl` 不对称**（WifiProv.cpp:1255）/422 字段校验/缺字段不动/clrPwd 只清 pwd（hWdavSet
   语义，非 wdCfgClean 连 user 清）/url 清空四清）；429=进程级 500ms 时间戳（镜像全局写限流）；
   顺带清 ota 重复分支（§9.1 老账）。
8. **渲染态不变量**（check.js，制度化封堵）：表格化全段不变量 secs=[fm,net,rd,ota,wx,wd]——
   每段断言 `function loadX(` 存在+启动行含 `loadX();`+重载链含 `sec === "X"`（rd 标懒加载例外）；
   HTML 带 disabled 的 input id ↔ JS 逐 id 显式 enable 赋值（`id")\.disabled\s*=\s*false`，
   minify_js 不改写表达式已验证）；HTML id ↔ JS 引用配对（wdu/wduser/wdpwd/wddir/wdclrpwd/
   wdpwdHint/wdmsg）；`.reload` 作用域**排除 .ahead 的 data-sec="wifi"**（无 reload div 会假失败）；
   want/segs/dirtyCount/refreshBadges 含 wd；既有 gz 字节一致+wdCfgClean 用例保留。
9. **验收（补缺席的门）**：gen 重生成（gz 32768 贴边，超则精简 OTA 段 placeholder，再超按先例
   +2048 提额）→ node check.js 全绿 → browser-use 对 mock 走查（回显/保存/422 确认流/clrPwd/
   重载/死锁探针=连续两次保存）→ 双模拟器重编 → pio+烧录 → 真机：串口 'G' 开门户会话 →
   浏览器直达设备 IP → wd 段回显真实配置（ieomkg…/radio//home/）且可编辑；**保存流只做原值
   回存**（归一后与 GET 恒等=不脏不 POST，顺带验收 N-12）或 mock 已覆盖为主，不动现有配置。
   挂账登记：C trimCopy 截断语义、§9.3 N-9 GET legacy:true 未落地。

## 12. 2.23.230 真机播放死机/连播断裂取证与修复计划（2026-10-31 用户实机报告）

### 12.1 用户报告与取证现状

用户：230 版本真机，连 ieomkg.myds.me:5005（radio）→ 有声小说 → 打开目录 → 选 wma
→ **直接死机重启**。要求：真机功能测试 → 修复计划 → 互审 → 修复 → 基础功能回归。

真机取证（COM38，已 USB 直烧 230 验证 bootcnt=1220）：

| # | 测试 | 结果 |
|---|---|---|
| 1 | 精确用户路径（标准档 /home/→有声小说→三体目录→播 000） | **绿**：first-pcm、零 crash |
| 2 | 12min 连播内容扫描（自动换集） | **异常**：`[netradio] ext stop (decode-fail, reason=4)` 后**连播死**（doPlay=1，worker 零前进零重试），无 panic |
| 3 | decode-fail 定向复跑 ×2 | 未复现（网络时变，~400s 处一次） |

设备版本之谜：用户机上 230（死机后）现读 229——**疑 OTA 回滚**（crash 在验窗内→自动回退），
或用户测试的升级重启被感知为死机（见 H1）。USB 反复开关口致设备侧 CDC 楔死（err 31），
**需断电重上电恢复取证**（bugtest 坏文件+诊断日志已备好，断电后 30s 出结果）。

### 12.2 三假设与修复方案（互审 FAIL 修订版——B1 定案根因）

**H2（互审 P0 定案，已实锤的潜伏竞态——连播死真根因）：退位判定陈旧快照死信竞态**。
时序（行号已核）：extStopFull（终态槽+s_taskExitReq）→ netRadio 任务下一拍**循环顶先快照
extIntentValid（此刻=false）**→ collect（内含 60ms delay）→ 退位判定**复用陈旧快照**判退栈；
同一 60ms 窗内 worker（100ms 周期，命中概率 ≈55%/每次换集终态）消费终态→start_next→
play_ext_ex→ext_enter 见 s_taskRunning 仍 true **跳过创建**→置 intent（已晚）→postCmd
EXT_ENTER+PLAY_EXT→任务按陈旧快照退栈→**两命令死信**→worker PENDING 2s 自检失败→
IDLE+s_cur=-1=实测签名（连播死零前进零重试无 panic）。git diff 证实 228→230 连播链零
改动（NetRadio 仅 +extHold）——**非 230 回归，潜伏竞态**；EOF 换集同走 extStopFull+退栈，
同窗共存；228 的 830s 通过属小概率幸运。已排除：s_stopByUser（写点仅 UI 双击/离页）、
play_ext dropped（五槽任务启动 calloc 后全库无 free 点）。修复双修：
- **根修一行**：退位判定处现读 `s_extIntent`/`s_extIntentMs` 重算 extIntentValid（勿用循环顶快照）；
- **worker 兜底**：PENDING 2s 自检失败限次重投 start_next（failStreak 门控 ≤2 次），把任何
  静默丢变成前进。
- 顺带（互审 B5）：ext_enter 的 netradioTaskCreateLocked 缺 take s_taskCreateMutex
  （give 未持互斥=UB）——补 take/give 配对。

**H1（用户死机最可能，时序已修订）：OTA 升级碰撞**。修正两点（互审 A1/A2）：①心跳不做
版本发现（ota_heartbeat_once 只上报）——发现=check_cycle（6h tick 或手动检查），且
**WebDAV 持网期 owner=NETRADIO 时 check_cycle 被门拦截**——升级只可能发生在进 WebDAV
之前已进入下载/写刷阶段（mode2 自动升级无进度页无输入锁，esp_restart 落在选曲后）或手动
检查触发；②「死后读 229」自洽故事=**90s 验窗回滚**（CONFIG_BOOTLOADER_APP_ROLLBACK_
ENABLE + ota_mark_tick 90s 无条件基线）：升级重启→230 启动→90s 内再次崩溃→回退 229——
**推论：用户机上 230 可复现崩溃，H3-a 取证权重上调**。验证改平台侧：该设备 hb 记录
（fw=230 心跳是否存在）、固件下载流量、bootcnt 跳变；并向用户确认：更新模式是否=自动、
死机次数与时刻、死机前是否见「正在停止后台服务」。
**H1 修复推荐案**（动 2.23.210 用户定案，单独拍板）：mode2 自动升级在 extMode 播放中→
登记 pendup 下轮 6h 重试（与响铃期豁免同款一行条件，延后≠拒绝）；手动升级维持「不问直接
停」（主动操作=预期内打断）；顺手更正 main.cpp:1261 注释漂移。

**H3（待排）：坏文件 panic / 大字档 cn_24**。bugtest 复现同时覆盖 H3-a（坏文件链是否
panic）；大字档（④行动过 cn_24，96.8% WARN）切档后重跑全链覆盖 H3-b。

### 12.3 修复与回归清单（互审 C 项补缺版；串口恢复后执行）

1. bugtest 复现 → H2 双修验证：判据=`[wdav] start_next posted` 后**同拍**出现
   `[netradio] cmd EXT_ENTER/PLAY_EXT`（死信识别键）；诊断日志转正（低频事件）；楔死期
   日志缺失≠动作未执行（setTxTimeoutMs(0) 静默丢弃）——定论以干净串口为准。
2. **decode-fail ≥3 次 × ≥3 轮**注入（bugtest 概率性竞态单次通过不定案）。
3. 大字档复测（H3-b）；连续换集 8+ 集。
4. **基础功能回归**（用户指令）：WebDAV 全链 + **推送↔WebDAV 抢播**（SUPERSEDED 分支）+
   **FM↔WebDAV**（cast_arb_take 链）+ 进网收页拆会话再返回 + **门户 softAP 会话后立即
   播放**（WiFi owner 切换）+ **播放中手动 OTA**（附录 T.7 补 WebDAV 条目）+ 暂停>90s
   看门狗豁免回归。
5. 全绿后发版（beta 跳号 231），H1 拍板项单独呈报。


## 13. 2026-11-11 WebDAV 播放全挂 + 转圈 + 封面三项修复（2.26.3）

### 13.1 现象与真机取证（COM43）

用户报：① WebDAV 播放不正常；② 加载转圈「刷新图标绕圈跑」；③ 播放页封面固定
「三体 / 全集 1」。真机路径 A9 → /home → 有声小说 → 《三体》全集1 → 播 000：

- `[wdav] doPlay ... user='radio' pwd_len=6` 后紧接
  `[audio-log] basic auth header skipped (creds too long or encode fail)`；
- `connecttohost OK` 后无 first-pcm，`[netradio] ext stop (decode-fail, reason=4)`
  逐集连跳；
- 后续播放 URL 出现 `/%0D%0A1f40%0D%0A/home/...`（chunked 块头混入 href）；
- 目录 PROPFIND 原始 48614B（含块头）只解析 45 条；PC 侧标准客户端对照 **57 条**。

### 13.2 根因

1. **Basic Auth 被误杀（P0）**：Audio::b64encode 的 v2-32 硬化预检
   `len + 3 + 1 > cap` 过严。`radio:AbCdEf` = 12 字节（3 的倍数、无 `=` 补齐），
   block 输出 16 + NUL 恰为 expected_len+1，却被「再加最坏 3 字符」判失败 →
   `Authorization` 头丢弃 → 每集 401 网页 → 解码失败连跳。凡「user:pwd」长度
   为 3 的倍数必中（天然隐藏：其他长度凭据不触发）。
2. **PROPFIND chunked 未解码**：Synology 回 `Transfer-Encoding: chunked`；原实现
   只认 Content-Length，把块头（`\r\n1f40\r\n`）原样喂给 XML 扫描器——块界
   落在 `<D:href>` 文本中间时播放 URL 被污染；同时 48KB 缓冲把 58KB 响应截断。
3. **转圈公转**：`transform_rotation` 未设 pivot（默认 0,0=左上角）→ 图标绕
   左上角公转；且 300ms tick 一次 90° 跳变。
4. **封面硬编码**：m7 皮肤的 `book/bookSub` 是 build 时写死的「三体」「全集 1」，
   从未在 `wdps_refresh` 更新。

### 13.3 修复

- `Audio::b64encode`：预检改为只校验 block 输出 `len <= cap-1`
  （`base64_encode_expected_len` 已含补齐位；blockend 后置校验同口径）。
- `WebDav`：新增纯逻辑 `webdav_head_is_chunked` / `webdav_dechunk_inplace`
  （体原地压缩，不补 NUL）；http/https 两条 PROPFIND 路径在扫 XML 前先去分块。
  响应缓冲 48KB→**384KB**（PSRAM 临时，浏览结束即 free；实测
  约 1KB/条，256 条上限约 256KB+chunk 块头，384KB 留 ~1.5 倍余量；57 条实测 58KB）。
- `WebDavUI` 转圈：`transform_pivot_x/y = LV_PCT(50)` + 独立 50ms 定时器
  18°/拍（1s/圈，20fps，无离屏 layer 抖动）；阶段文本前重复的刷新图标删除。
- `WdPlaySkin` m7 封面：书名=目录名去掉全部《》与「全集…」后缀（UTF-8 边界
  安全，绝不劈汉字）；副行=「共 N 集」（单集=「单集」）；随队列实时刷新。

### 13.4 验收

- native：test_webdav 22/22（新增 head 判定 + 块界跨 href 去分块 2 用例）；
  全量 478 用例 477 过 / 1 预置 skip。
- 真机：`dechunk 58210 -> 58118`、propfind **57/57**（与 PC 对照一致）；
  播 000 集 `connecttohost OK` → `first-pcm` → buf 738K/2048K、零 decode-fail；
  封面「三体 / 共 57 集」。
- 注：串口 `Q` 读屏是 `lv_snapshot` L8 重渲染路径，小对象旋转会出横向条纹/
  残影（诊断伪影）；面板实际 RGB565 渲染以 sim 帧为准（干净无伪影）。

### 13.5 影响面（全局影响分析）

- **Audio 认证链**：仅 `Audio::b64encode` 的容量预检口径变化；唯一调用点是
  `connecttohost` 的 WebDAV Basic Auth 头组装。网络电台/播客/DLNA/本地播放均不传
  user+pwd，零行为变化。b64 输出与旧实现逐字节一致（只放宽误判），不改变 HTTP 头格式。
- **WebDAV 浏览链**：只动 PROPFIND 响应解析（chunked 去壳 + 缓冲容量）与 m7 播放页
  文案；目录嵌套/连播队列/双击/长按/音量弹层/抢播仲裁/离页停播均未改。
- **内存**：浏览期 PSRAM 临时多占 ~384KB（原 48KB），浏览结束 free；内部堆零新增，
  不参与推送会话/音频链的内存门（那些走内部堆/DMA 口径）。AirPlay/DLNA/网收不受影响。
- **UI**：仅 WebDAV 加载态与 m7 封面；m1-m6 皮肤、列表页、设置页、主菜单零改动。
- **回归范围**：webdav native 22 用例 + 全量 478；真机 WebDAV 全链（列表/进目录/播放/
  连播/封面/转圈）；既有稳定链路（FM/网收/推送）因代码路径不重叠按全场景回归抽样即可。

## 14. 2026-11-19 OpenWrt 兼容批（服务器兼容矩阵 + 修复）

用户反馈「OpenWrt 下的 WebDAV 插件不支持」。用与固件相同的请求字节实测真实服务端
（rclone v1.76 / alist latest / lighttpd 1.4.49），并用设备端解析链离线复现，
确认三类必挂形态并修复。完整方案见 [WebDAV兼容性修复方案.md](WebDAV兼容性修复方案.md)。

### 14.1 兼容矩阵

| 服务端形态 | 修复前 | 修复后 | 根因 |
|---|---|---|---|
| Synology / rclone 根挂载（D: 前缀 + chunked） | ✅ | ✅（逐字节等价） | — |
| alist `/dav` 子路径（URL 带路径） | ❌ 配置被拒/405 | ✅ 列表/进目录/播放 206 | URL 语义（href 当后缀）+ 契约禁路径 |
| alist `/dav`（根 URL + 初始目录 `/dav/`） | ❌ `//dav/` 405 | ✅ | 请求路径双斜杠 |
| filebrowser `/webdav`、nginx location 前缀 | ❌ 前缀重复 404 | ✅ | 同上 |
| lighttpd ≤1.4.54（href 为绝对 URL） | ❌ `http://host/http%3A//...` 404 | ✅ | 绝对 URI 未识别 |
| 默认命名空间 / 任意前缀 XML | ❌ 0 条 | ✅ | 扫描器硬编码 D:/d: |
| LF-only 响应头 | ❌ -111 | ✅ | 只认 CRLF |
| Digest 认证 | ❌ 提示「密码错误」 | ⚠️ 明确提示「要求 Digest 认证，暂不支持」(-402) | 本期不实现 Digest |
| gzip 响应 | ❌ 静默 0 条 | ⚠️ 明确提示 (-117) | 本期不做解压 |

### 14.2 关键语义（改 WebDAV 必读）

- `D:href` 是**服务器根相对路径或绝对 URI**（RFC 4918），不是 `cfgUrl` 的后缀；
  设备端统一归一为「挂载点相对路径」再拼 `origin + basePath`。
- `cfgUrl` 允许带路径（`/dav/`、`/webdav/`）；`basePath` 即其路径部分，请求路径必须
  **单斜杠**拼接（alist 对 `//dav/` 实测 405）。
- 初始目录仍为挂载点相对（空=挂载根），同时作为**上翻下界**（防形态 B 上翻到服务器根 405）。
- 扫描器按 local name 匹配且校验标签名边界（防 `<D:responsedescription>` 误配）。

### 14.3 验收

- native `test_webdav` 36/36；门户 `check.js` 331/331；固件编译过；sim 双编 +
  `wdavdav` 场景出图（无假目录）。
- 真实服务端 E2E 四场景（rclone 根 / alist URL 带 `/dav/` / alist 根 URL+初始目录 /
  lighttpd 绝对 href）：列表 207、进目录 207、播放 206 全通过。
- 真机待用户确认插件与 URL 形态后验收（A11）。
