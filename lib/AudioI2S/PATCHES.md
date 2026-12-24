# AudioI2S 本地补丁记录（v2 —— 3.4.7 基线）

基线（2026-09-28 core2→core3 迁移）：上游 [schreibfaul1/ESP32-audioI2S](https://github.com/schreibfaul1/ESP32-audioI2S) **tag 3.4.7**（IDF5/i2s_std 通道 API，配 Arduino core 3.x / pioarduino）。src/ 为 vendor 副本，`library.json.upstream` 存上游原版（项目仍用本地 `library.json`，库名保持 AudioI2S）。许可 GPL-3.0（LICENSE + LICENSE.upstream）。

**PSRAM 前提**：core3 + qio_opi 后 `psramFound()=1`（8MB OPI），InBuffer/解码器/输出缓冲经 psram_unique_ptr 走 PSRAM——旧基线大量"内部 RAM 硬约束"补丁因此失效或重评。

## v1（3.0.12 基线）补丁去向

| # | v1 内容 | v2 去向 |
|---|---|---|
| 1 | TS 段读水位节流 | **待回归**：3.4.7 重写了 HLS/TS 路径；老台（TS/HLS）若再出回绕覆盖/卡段，按新实现重做节流 |
| 2 | m3u8 master 无 CODECS 行取首 URI | **待回归**：同上，3.4.7 的 m3u8 解析已重构 |
| 3 | 相对 URI malloc +1（NUL 越界） | **待核对**：3.4.7 用 ps_ptr/string 体系，此类裸 malloc 已少见；若仍有裸拼接路径需复核 |
| 4 | AAC SBR 强制关闭（无 PSRAM 必挂） | **失效即成功**：SBR 缓冲可进 PSRAM，不再需要 |
| 5 | setBufsize 统一缓冲 | **API 已移除**：3.4.7 InBuff.init() 自适应（PSRAM 档），NetRadio 侧调用已删 |
| 6 | m3u8 EXTINF 门槛 3→2 | **待回归**：satellitepull 系窗口若再被 stopSong，按 3.4.7 实现重做 |
| 7 | ts_parsePacket AAC 错位自愈 | **待回归**：同 1/2，3.4.7 TS 解析重写 |
| 8 | I2S 输出字节率打点 | **未移植**：诊断用，需要时再加 |
| 9 | getInBufferFilled/Size 转发 | **上游已原生**：inBufferFilled()/getInBufferSize() |
| 10 | 解码任务绑核 core 0 | **上游已原生**：m_audioTaskCoreId 默认 0（xTaskCreateStaticPinnedToCore） |
| 11 | I2S 装载失败降级（m_f_i2sFail） | **部分保留思路**：3.4.7 通道初始化有错误处理；NetRadio 侧 ensureAudio 内存守门（32K 内部位）仍为第一道防线 |

## v2 现行改动（对 3.4.7）

| # | 文件 | 内容 | 状态 |
|---|---|---|---|
| v2-1 | 调用侧（NetRadio.cpp） | ensureAudio 内存守门懒装载；事件回调 audio_info_callback 接线（streamtitle/bitrate/eof/lasthost）；codec 用 getCodec() 快照；audio_process_i2s 新签名（int32 交错、PCM16<<16）做 VU 电平 | **已实施**（门槛 v3.1 修订，见 v2-2） |
| v2-2 | Audio.h + NetRadio.cpp | **P10：DMA_DESC_NUM 32→8**（内部 I2S DMA 64K→16K，8×256 帧≈46ms 深度；大缓冲本就走 PSRAM）。**门槛改双指标**：内部总空闲 ≥40K 且最大连续块 ≥6K 才构造——原"最大块 ≥32K"单指标在 3.4.7 下是误伤（库内部只需要 ≤1KB 级 DMA 块），配网 SoftAP/DHCP/DNS/WebServer 碎片化后的堆永远过不了门槛 → 真机"配网成功后网收一直内存不足播不了"（2026-09-28 串口实证：配网后 maxblk 仅 532B） | **已实施，真机回归通过** |
| v2-3 | Audio.cpp（P11） | **InBuff 提前到 Audio 构造时初始化** + AudioBuffer::init 信号量判空。真机 backtrace 实证根因：配网碎片化堆上首次 connecttohost 才 init InBuff，`xSemaphoreCreateBinary()` 返回 NULL 后 `xSemaphoreGive(NULL)` → queue.c:936 断言 → PANIC 重启（"进页死机"循环观感）。构造点由 ensureAudio 水位守门（堆最充裕），信号量失败改优雅返回 0 | **已实施，真机回归通过** |
| v2-4 | Audio.h + Audio.cpp | **audio_process_i2s 去 weak**：weak 声明经 GCC 属性传染，把使用方（NetRadio.cpp，包含了 Audio.h）的定义也降级为 weak；静态库链接先到先得 → 库内空桩胜出、覆盖方被静默丢弃。elf 反汇编实证：链接进固件的符号是 `entry+retw.n` 两指令空桩（真机左右声道条恒 0 的根因，签名修正无济于事）。处理：删除库内空桩 + 声明去 weak 改强引用，使用方必须提供唯一定义（audio_process_raw_samples 无覆盖方，保留 weak 不动） | **已实施，真机回归通过** |
| v2-5 | Audio.cpp | **InBuff 主环 640K→256K**：上游 PSRAM 默认 `UINT16_MAX*10` 过大（320k 台 16s cushion 冗余，>10s 断流走重连逻辑），且 HLS 门控（BUFFER_TRESHOLD_HLS=64K 开播/×2 补段）下稳态填充仅占总 10~20% → 底栏缓冲条观感近乎空条。256K=320k 台 6.4s（通用流媒体惯例 1~5s 之上，覆盖 WiFi 瞬断 0.5~3s），与 HLS 门配平后稳态 25~50%，条形图恢复可读；PSRAM 占用 705K→320K。上游同值佐证：master 4.0.0t `DEFAULT_MAIN_BUFFER_SIZE = UINT16_MAX*10` 为作者默认，非本地膨胀 | **已实施，真机回归通过**（inbuf=256K 串口实证） |
| v2-6 | 调用侧（NetRadio.cpp） | **连接保活重试**：connecttohost 单次阻塞期（秒级）整任务循环停摆=网收页"按键不跟手"直接来源。改 3 次尝试+150ms 间隙，每次尝试前让位于更新切台请求（s_playReqCat latest-wins）与离页（s_pageActive）；不改库超时（m_timeout_ms=250 为每读超时，调大反而拖长失败）。失败路径仅在仍处页面时回 IDLE/报错，让位退出静默收尾。配套：NetRadioUI 旋转改"停转 600ms 自动切台"（fastTimerCb 落地，菜单/换模式取消），消除每格一次 connect 的连环切台 | **已实施，真机回归通过**（暂停链/连接/VU 三项串口自证） |
| v2-7 | audiolib_structs.hpp + Audio.h + Audio.cpp | **内置 FFT 升级（网收播放页频谱用）**：`FFT_SIZE 256→1024`（bin 宽 46.9Hz@48k；原 256 点低段 4 段无可用 bin）、`FFT_BANDS 6→24` + 对数分频边界表（50Hz~16kHz，25 值；原 6 段固定映射弃用）、更新门 100→40ms（10→25Hz）、权重改按频段中心频率分段（保留原调音意图：低切/中提/高平）、新增公开 `getSpectrumBands()`（24B 快照拷贝）。dfp 初始化随 SIZE 自动（构造期 init(1024)，失败走构造失败路径）。CPU PIE 加速 ≪1%；内存 +12KB（窗口/工作区/缓冲 1024 点，库既有 ps_ptr→PSRAM）。取样在 calculateVUlevel（音量前、VU_LEVEL=true 恒喂）⇒ **静音时频谱仍动**（已知行为） | **已实施，真机回归通过**（频谱真数据可见） |
| v2-8 | Audio.cpp | **分频按 bin 网格运行时重排（真机柱 1/3 恒 0 修复）**：v2-7 静态 Hz 边界在 bin 间距 46.9Hz@48k 下，50~70Hz 与 95~125Hz 两段无 bin 落入（数学可证：bin1=46.9/bin2=93.75/bin3=140.6 恰好跨过这两段）。改贪心分配：按实际采样率计算各段 bin 区间，至少 1 bin/段、给后续段各留 1 个、末段吃满剩余；缓存按采样率失效（44.1k/32k/22k 台同样安全）；权重改按各段真实 bin 中心。低频段=单 bin 为物理极限（贝斯/鼓点驱动最左柱跳动） | **已实施，真机回归通过**（24 柱全活） |
| v2-9 | Audio.cpp | **频谱更新 25→50Hz**（播放页丝滑档①）：processSpectrum 门控 40→20ms；CPU 增量 ≪1%（1024 点 PIE）。配套：NetRadioUI fastTimer 30→20ms（33→50Hz 渲染，丝滑档②）、FFT 柱插值 40%→55%/tick。真机以 [enc] drain worstGap 监控 LVGL 负载（偶发 70ms 停顿若恶化则回退档②） | **已实施，真机回归通过**（worstGap 持平 70ms 无恶化） |
| v2-10 | Audio.cpp | **主环 256K→2MB（D.2 第二步，遥测逐级定向）**：asiafm.hk 直连流真机遥测实证跨境路径 **60s 级完全断供**（断供期 loop() 每 8ms 空转=TCP 零字节，loopMax 2ms）+380kbps 突发回灌，平均吞吐≈码率；256K/512K/1MB 逐级被击穿（buf 放空到 16K→drop）。2MB=吸收窗 ~82s@205kbps 覆盖观测黑障；rssi -67/loopGap 8~20ms 排除本机因素。HLS 台稳态由 BUFFER_TRESHOLD_HLS 封顶不受影响。配套修复（同日）：播放页 FFT 48 对象→单 canvas（真机 backtrace：48 lv_obj 内部 RAM 20K→6K→IDLE0 饿死 task_wdt 5s 重启） | **已实施，真机回归通过**（播放页 120s 零崩溃，int 6K→16K） |
| v2-11 | Audio.cpp | **自适应开播门（开播连环断流修复，两处）→ 已回退**：512K 复测发现开播头 10s 内 pcmDrops=16——直连流原门仅 >maxFrameSize（几 KB 即播，processWebStream），跨境服务器首发跟不上；HLS 门 64K 同病（processWebStreamHLS）。两处统一改自适应门：目标 256K + 8s 超时兜底。**用户真机否决**：选台停 3~8 秒不可接受，回退上游立即开播；开播期少量毛刺属缓冲建立期，随环灌满消失 | **已回退**（选台秒开） |
| v2-12 | 调用侧（NetRadio.cpp） | **音频任务 core0→core1（A/B 消融定位）**：先做三嫌疑消融（按键 2→10ms/FPS 50→10Hz/串口静默，AB 宏留 main.cpp）——pcmDrops 照发=三嫌疑无罪；且 buf 有水(400~600K)仍断流（maxGap 2.5s）→ core0 上 WiFi/lwip RX 风暴（prio23/18）饿死同核 prio2 音频任务。`setAudioTaskCore(1)`（库作者注释本就推荐异核）后稳定播放段 19s/48s 窗仅 1~2 次 84ms 级毛刺 | **已实施，真机回归通过**（音频不卡） |
| v2-13 | Audio.cpp（已回退）+ 调用侧（main.cpp） | **节拍/优先级/核布局实验（真机逐步定档，2026-09-30）**：① 节拍 1ms→10/20/5/2ms/200µs忙等 逐档实测——均无收益或更差（真根因是解码器算力，见 v2-18），**定档 1ms + prio2（上游原样）**；② 音频任务迁核 1（v2-12 `setAudioTaskCore(1)` 保留）；③ **LVGL 迁核 0**（main.cpp 新增 lvgl_task pinned core0 prio2/8KB 栈，loopTask 退化空转休眠）——核 1 音频独占，核 0 = WiFi(23)/lwip(18)/取流(2)/LVGL(2)；已知代价：WiFi RX 突发期短暂 preempt 渲染 | **布局定稿**（用户验收：其他台全顺） |
| v2-14 | 多处 | **内部 RAM 回收 + 硬垫实验**：lvgl 栈 12K→8K / ntp 6K→5K / netradio 16K→14K（水位实据）；FFT 1024→512；DMA_DESC_NUM 8→12（后回退，零收益）。结论：RAM 余量与 DMA 深度均非 AsiaFM 卡顿根因（排障过程价值） | **DMA 实验回退；栈裁剪保留** |
| v2-15 | aac_decoder.cpp | **断供看门狗 + evt_log 接线 + 取证插桩**：库日志（evt_log）原被静默丢弃→接线后可见解码器报错（ AsiaFM 全程零报错=排除解码错帧说）；AAC init/帧样本数/解码耗时插桩（level-3 门控，保留复用）；断供看门狗 gap>2s&&buf<256K→主动重连（goldfm 9 分钟现行取证：40s 零供流旱情→重连恢复），开机 10s 内不启用 | **保留**（防护+取证基建） |
| v2-16 | Audio.cpp（已回退） | 栈 3500→5000→7000 实验：无收益（非栈问题），回退上游 3500 | **已回退** |
| v2-17 | aac_decoder.cpp（已回退） | dontUpSampleImplicitSBR 实验取证：**只改上报速率不阻 SBR 重建**（实证 samples=4096 配 rate=24000=半速怪声），"不卡"真因=半速播放负载减半——由此锁定**解码算力临界** | **已回退**（取证价值极高） |
| v2-18 | libfaad/aac_settings.h | **FIXED_POINT 启用**（原浮点构建）：定点后全速 SBR 41.8ms/帧 vs 预算 42.7ms（**98% 占用=AsiaFM 系卡顿总根因实锤**）；SBR_LOW_POWER 尝试弃（魔改 libfaad 该路径堆损坏崩溃） | **保留**（定点正确性基础） |
| v2-19 | libfaad/aac_settings.h | **SBR_DEC/PS_DEC 编译级关闭（用户验收通过）**：AAC+ 台按 AAC-LC 核心解码，实测 **9.1ms/帧（21% 占用，余量 4.6×）**、rate/samples 自洽音调正确——流畅+音调正常，代价仅 AAC+ 台高频略闷（>12kHz）。与"别人固件"（esp_audio_codec 关 AAC+）同策略。完整音质正解=esp_audio_codec 解码器集成（已立项） | **被 v2-20 取代** |
| v2-20 | lib/EspAudioCodec/（vendor）+ aac_decoder_esp.{h,cpp}（新）+ Audio.cpp + platformio.ini | **esp_audio_codec 官方解码器集成（完整音质+不卡双达标）**：vendor espressif esp_audio_codec 2.6.2（components.espressif.com 预编译 .a，PIO 注册表无此包→手工 -L/-l）；适配层 AACDecoderEsp 实现 Decoder 基类七项接口映射（互审 P1 归并：跨声道总样本口径/mono L/R 复制/ID3 转译/reset≠close-open/raw 模式重建 handle/int16→int32 原位扩展/耗时插桩）。编译宏 USE_ESP_AAC_DEC 双向构建验证通过（faad 保留回退位）。**真机 A/B 数据（S3+S4）**：CNR HLS AAC-LC=4,230µs（9.9%）；asiafm.hk AAC=11,900µs（28%）；Capital958 AAC=25,000µs（58%）；HAO_963 AAC=14,700µs（35%）——全线 2~10× 快于 faad 全速 SBR（41,800µs）；SBR 完整开启=完整音质。8 分钟耐久稳态 drops=0/零崩溃。工作集 48KB PSRAM + 3KB 内部。v2-19 的 SBR_DEC/PS_DEC 关闭在本宏下不再生效（esp 路径替换 faad，faad 仅作回退） | **定档（待用户听感终验）** ✅ |
| v2-22 | Audio.h + Audio.cpp | **ext 文件模式响应 CT 取证 setExtCTProbe(bool)**（默认关）：DLNA 推手机本地文件无声定位——手机本地分享服务（/upnp/service/local/<会话>/）8K 即停+Syncword not found 的服务端行为黑盒；解析到 Content-Type 时打 ERROR 级一条（evt_log 可见）。注：Range 假设已回退（上游 rqh 本就带 Range: bytes=0-，206 亦兼容） | 实施中（2.23.140） |
| v2-23 | Audio.h + Audio.cpp | **按秒定位 seekTo(sec) + 可判定 seekSupported()（DLNA REL_TIME 拖动，§7.9 刀D）**：上游 setAudioPlayTime 三宗罪定制替代——①查 m_f_running（pauseResume 翻转该位=暂停期恒拒且 loop 不跑）；②sec>时长直接 stopSong（「拖到底变切歌」副作用，DIDL 时长与库内估算常不等）；③时长/码率未知仍估算。seekTo：不查运行位（暂停期写 m_resumeFilePos，恢复后首拍 processWebFile Range 重连消费=「暂停 seek 排队」）；越界贴尾绝不 stopSong；dur==0/bitrate==0 宁拒不误停；64 位字节数学区防溢出。写者=netRadioTask 单任务（命令消费点，§11 单写者纪律） | 实施中（2.23.170） |
| v2-25 | Audio.cpp | **§7.14 切源 IDLE 饿死根治（两刀）**：① parseHttpResponseHeader 读头循环空 poll 补 `vTaskDelay(1)`——原自旋 5s（超时墙）占死 core0=IDLE0 看门狗（automation soak 实证 bootcnt 87→112 级联，addr2line 双 backtrace 同卡 available()→lwip_ioctl）；**上游 3.4.7 同为忙等（对照 diff 实证，非移植漏项），master 4.x 重写 readHeader() 才消除**——vendor 升级覆盖本补丁会复活 panic；② processWebStreamTS nextRound ∞ 自旋收口（available()==0 清 f_nextRound 交回 loop，上游同缺陷无兜底，仅 .ts 源可达防患）。语义零变化：5000 次探测/头判据/超时墙全不动（CONFIG_FREERTOS_HZ=1000）。回归：soak 修复后 0 wdt 0 panic（修复前同场景必踩）；同步 FAIL_PATTERNS 补 task_wdt | 实施中（2.23.182） |
| v2-26 | Audio.cpp | **§7.19 i2s DMA 描述符降档梯（「第二次进网收装不上」根因刀）**：真机实测 i2s 需求=desc×frame×8B=8×256×8≈16K **连续 DMA-capable** 内部块；多轮会话后该池碎片化（`dmaFree=12380 dmaLargest=5364`）→ `i2s_channel_init_std_mode` 必败（`[heapwin] extmem 4096 <- i2s-fail`）→ ensureAudio 门随后拒=用户主诉。降档梯 `{settings,4,2}`：失败即 `i2s_del_channel` 并降档重试；选中档回写 `m_i2s_chan_cfg.dma_desc_num`（VU/DELAY 缓冲按实参算）；降档成功打 `i2s dma desc downshift` 取证锚。真机验证：4/4 连续进出网收全部起播成功 | 实施中（2.23.182） |
| v2-27 | Audio.h + Audio.cpp | **§7.28 欠载取证面：i2sWriteTimeoutN()/i2sDmaDescNum() 遥测 getter**——用户报「连续哒哒声但 pcmDrops=0」：pcmDrops 只计 >80ms 停摆，周期性 <80ms 欠载天然不可见；主嫌疑=降档后 DMA 垫量 11.6~23ms + core1 LVGL 渲染停顿（[enc] drain 82~143ms 实证）。i2s 写超时改双口径（5s 窗打印 s_wto 清零照旧 + 单调累计 s_i2sWriteTO 不清零），连同 §7.19 降档实档位一并经 NetRadio tele 行（`dmaDesc= i2sTO=`）上报，下一份用户日志一击定性 | 实施中（2.23.183） |
| v2-24 | 调用侧（NetRadio.cpp） | **网收会话内存模式：heap_caps_malloc_extmem_enable(512)（§7.11，互审 P1-3 定案）**——「≤4096B malloc 走内部堆」的运行期阈值在音频装载前降到 512B：Audio 对象（DWARF 实测 3088B）/sslclient_context（2096B）/decoder 壳等 3K 级块自动进 PSRAM，构造期内部堆消耗显著回落=进网收离开 abort 崩溃线。恢复点=collectExtTerminal 音频卸载后（恢复 CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096；bg 离页 keep-playing 不恢复 ✓）。flash 写窗安全靠 IDF flash API 自挂起双核（外部 RAM 与 flash 同 cache 区，任务上下文经 flash API 即安全）；512=下限（LittleFS cache/NVS 页块 512B 贴线，再低=写窗内不可读）；显式 cap（I2S DMA）不受阈值影响。互审否决逐点搬库方案（sizeof(Audio)=3088B+decoder 壳 64~944B，收益仅 3~4K 且 PsramDeleter 不调析构=AAC 48K 泄漏坑）；配套插桩：extmem/ctor/audio up 三点 (int,psram) free+largest 双维打点+sizeof(Audio) 一次性 | 实施中（2.23.174），效果待真机日志回填 |
| v2-21 | Audio.h + Audio.cpp | 断流自愈事件化（断流死机加固方案 §2.2）：新增 evt_stall 事件（eventStr 14→16）+ suppressAutoReconnect(bool)（文件级 static 旗）；4 处库内自愈重连（streamDetection Stream lost / MP3_NEED_RESTART / HTTP 头超时 / m3u8 头超时）在抑制态改发 evt_stall 不再 connecttohost(m_lastHost)——断流时音频任务(core1)自愈×网收看门狗(core0) doPlay 并发拆建同一 Audio 对象（取锁返回值未检查）=死机主嫌疑，重连收口 netRadioTask 单写者。默认 false=旧行为，NetRadio ensureAudio 显式开启 | 实施中，待真机压测 |

验证基线（2026-09-28 真机，8MB PSRAM）：
- 干净堆（复位后直接进网收，播 CNR HLS m3u8）：audio up `heap=53248 maxblk=51188`（修复前 2860/564），`connecttohost OK heap=48100`，AAC/176K 播放中（读屏取证）。
- 用户流程（配网会话碎片化堆 → 不重启直接进网收）：audio up `heap=32220 maxblk=31732`，doPlay `heap=26620 maxblk=14324`，`connecttohost OK heap=11000`——修复前同路径 `heap=8880 maxblk=4596` → 信号量 NULL → queue.c:936 断言重启；修复后无崩溃。

## v2-28 WMA 解码器接入（2026-10-30，docs/WebDAV订阅播放方案.md M3）

| # | 位置 | 改动 |
|---|---|---|
| 1 | Audio.h:349 | CODEC 枚举加 CODEC_WMA=9 |
| 2 | Audio.cpp connecttohost | 扩展名表加 .wma → m_expectedCodec |
| 3 | Audio.cpp parseContentType | MIME audio/x-ms-wma → CT_WMA → CODEC_WMA |
| 4 | Audio.cpp initializeDecoder | CODEC_WMA → "WMA" + InBuff.setMaxBlocksize(16384)（ASF packet 上限） |
| 5 | Audio.cpp readAudioHeader | CODEC_WMA 同 AAC 透传（ASF 头由 WMADecoder 内核解析） |
| 6b | Audio.cpp parseContentType CT_TXT | octet-stream（本仓库 server.py 形态）按扩展名推定兜底认 CODEC_WMA（复审补登） |
| 6 | Audio.cpp playAudioData | case CODEC_WMA：m_validSamples=getOutputSamples()（交错总样本，对齐 MP3 口径） |
| 7 | 新文件 wma_decoder/wma_decoder.{h,cpp} | WMADecoder：内嵌 lib/WmaDec 内核（Rockbox libwma 定点+asf_stream push 容器），PCM 环形缓冲（8192 int16 PSRAM）交出，int32=int16<<16 交错出口对齐 MP3Decoder |

验证：固件编译 SUCCESS；native 全量 395/395 绿。真机端到端（PROPFIND 浏览+WMA 出声+队列连播）挂账 M5。

## v2-29 WMADecoder 播放断音根修（2026-10-30，docs/WebDAV订阅播放方案.md §8.2）

| # | 位置 | 改动 | 动因 |
|---|---|---|---|
| 1 | wma_decoder.h | `PCM_RING_SAMPLES` 8192→65536 int16（128KB PSRAM=32768 帧/743ms） | 单次喂入 16~35KB 展开 2.6~6.6 万帧，旧环只装 1 个 ASF 包（4096 帧）→ onPcm 每次丢弃 80~93% 音频=「一顿一卡」主因 |
| 2 | wma_decoder.cpp decode() | 喂入预算=环空闲帧数×标称码率（CBR 精确/VBR 乘 0.8），预留 4096 帧头部余量；上限 16384B | asf_stream 半包跨调用交付，PCM 产出一拍滞后，无余量时末 superframe 仍撞环满被整包丢 |
| 3 | wma_decoder.cpp onPcm() | 逐元素判满→**整包写入或整包丢弃**，并记 `m_dropped` | 半帧入环会让读侧按帧配对错位（左右声道互串/杂音） |
| 4 | wma_decoder.cpp decode() | 单次交付上限 4096→**2048 帧（46ms）** | 4096 帧=93ms 超过 NetRadio 80ms 断流判据窗 → pcmDrops 假象；46ms<80ms 语义正确 |
| 5 | wma_decoder.cpp decode() | 热路径 `heap_caps_check_integrity_all`/逐包打印全部移除（诊断入 `WDAV_DIAG`） | 全堆扫描在每 superframe 上跑=吞吐远低于实时，I2S 周期性欠载 |
| 6 | wma_decoder.cpp decode() | feed 后检查 `wma_dec_fatal()` → 返回 -100 | 不支持编码/ASF 结构致命错不再空转 |

验收（真机 40s）：ringFill 68~81%、drops=0、"ring full" 0 次；交付 215040 帧/5010ms（期望 220500，窗口量化内）；覆盖层 0:43/10:53 与墙钟同步；k3 切集 2/3 正常；干净固件 CORRUPT 0。

## v2-30 WMADecoder 交付粒度/DAC 零余量欠载根修（2026-10-30 复验批，docs/WebDAV订阅播放方案.md §8.2.1）

| # | 位置 | 改动 | 动因（真机实测） |
|---|---|---|---|
| 1 | wma_decoder.cpp decode() | 单次交付上限 2048 → **512 帧（11.6ms）** | I2S DMA 仅 8×256 帧≈46ms（P10 省内部 DMA），2048 帧交付=与 DMA 等深=零余量，音频任务抖动直接让 DMA 见底：`starve` 每 5s 40~130ms、偶发 644ms（loopMax 398ms），供流 342~346KB/s vs 理论 352.8 |
| 2 | wma_decoder.cpp decode() | 环空闲不足余量时仍**至少喂 1 字节**（原 `feed=0`） | 小片交付下频繁出现 0 字节消费 → Audio 上层走「framesize is 0」并判解码失败（真机 `ext stop (decode-fail, reason=4)` 连跳三集）；1 字节进 asf 缓冲不产 PCM，安全 |
| 3 | Audio.cpp（WDAV_AUDIO_DIAG 开关内） | 新增 DAC 供流遥测：`i2s_bytesConsumed`/时长→B/s、DMA 深度 ms、`starve`（相邻写间隔超 DMA 深度的累计毫秒）、`maxGap`、`loopMax`（音频任务循环间隙） | 机制层"环填充/帧率"不能证明 DAC 没断供；这组指标把"假象 vs 真欠载"钉死（默认不编译） |

复验（真机 240s 连续播放 / 52 个 5s 窗口）：连续段 starve=0ms、maxGap 40~43ms（<46ms）、供流 349.8~354.5KB/s≈理论 352.8、pcmDrops 0；仅 2 次空档且全部在换集瞬间（47ms/608ms）。ring full 0、CORRUPT 0。

## v2-31 ASF 头部就绪即开闸（2026-10-30 内容比对批，docs/WebDAV订阅播放方案.md §8.2.2）

| # | 位置 | 改动 | 动因（真机+native 对实测） |
|---|---|---|---|
| 1 | asf_stream.h / asf_stream.c | 新增 `asf_header_cb` + `asf_st_set_header_cb()`；header 解析完成（alloc_packet_bufs 之后）**当场**回调 | 原 `audio_gate` 在 `asf_st_feed()` 返回后才置位 → 同一趟 feed 里紧随 header 的 packet 全部落空；丢几个随喂入块大小变化（native 4096B 丢 1 包、设备 16KB 丢 ~5 包 ≈ 每集开头 ~0.5s 无声） |
| 2 | wma_api.cpp | 抽出 `wmaTryInit()`（init+meta+开闸），注册到 `on_header`；`wma_dec_feed` 末尾保留兜底调用 | 让"头部就绪→初始化→开闸"发生在包解析之前，喂入切块不再影响解码起点 |

验证：设备首帧与 native 参考一致（`[pcmcrc] f0=0,0`）；native 全量测试 `test_wmadec`/`test_webdav` 仍 PASS。
遗留（已量化）：两侧 PCM 多数帧差 1~2 LSB、个别帧 ~18%，解码参数完全相同 → 疑 `pow_m1_4` 浮点路径平台差异，判定需 ffmpeg 参考。

## v2-32 Basic Auth b64encode 显式长度硬化（2026-11-02 订阅播放 P0 取证附带）

| # | 位置 | 改动 | 动因 |
|---|---|---|---|
| 1 | Audio.cpp `b64encode()` | 拷贝/终止改用 `base64_encode_block` + `base64_encode_blockend` 的**返回长度**（len+1）；调 blockend 前先按上界（含最多 3 字符补齐 + NUL）校验容量；不再用 `strlen(buffer)` 决定长度 | 订阅播放（WebDAV Basic Auth）开启时 `multi_heap_free (head != NULL)` 断言；崩溃点在 `Audio::connecttohost` 的 ps_ptr 析构；**关闭认证时 0 崩溃**。原实现长度依赖 strlen、容量无显式校验=潜在越界点 |

状态：单一硬化未消除 P0（3 连测仍各 1 断言）→ 已由 v2-33 的定长组装修复取代；本硬化作为安全加固保留。

## v2-33 Basic Auth 头一次性定长组装（2026-11-02 订阅播放 P0 修复，**已真机验证**）

| # | 位置 | 改动 | 动因 |
|---|---|---|---|
| 1 | Audio.cpp `connecttohost()` | 删除 `authorization` / `toEncode` 两个 ps_ptr 局部对象与三段 `rqh.append`；改为**栈上定长缓冲**（plain[128] + b64buf[192] + authLine[224]）+ 显式容量校验 + 单次 `rqh.append(authLine)`；凭据超限/编码失败时打一条错误日志（不再静默丢头） | 触发面由消除法锁定在 **Basic Auth 头构造段**：同环境开关认证 → 断言 0/1 差异；凭据长度敏感（`r=1` 不崩、`radio/1234` 崩、20+10 长凭据不崩）。**根因细节如实说明**：插桩看到坏尾落在 auth 相关短命缓冲邻域、canary 低字节被写 0（`0xbaad5678→0xbaad5600`），但块尺寸观测在不同轮次为 16B/48B 不一致（且 boot 时 PSRAM 已有 92B 块损坏），**具体写者未取得单点铁证**；本修复用"取消这两个堆对象+定长组装"消除该构造段的越界面 |

验证（真机 COM38，release 构建，认证由 8080 服务器强制校验=头部正确性同时被验证）：
- `_p0_verify` 3 循环：每轮 `doPlay ext=1` + `connecttohost OK` + `[handoff] first-pcm` + **0 断言/0 重启**；
- 单曲连续 55s：0 断言；
- **30 分钟混合长稳**（WebDAV 起播/离页 + 网收 + FM，29 循环）：**0 断言、0 重启、内存持平**（互审后重建版复跑一次，两轮一致）；
- 离页 `[netradio] cmd STOP (full teardown)` 正常；无认证对照仍正常起播。
**遗留**：~~12s 短曲未见自动换集~~ 已澄清：单次 J3 起播后 s01→s02 正常换集（`term reason=4 eof=1` + `start_next posted cur=1`），此前"未触发"系测试脚本第二次 J3 落在播放覆盖层=暂停；WMA 长曲单曲 30min 未单独跑。

## v2-34 octet-stream 兜底扩展（FLAC/WAV/OGG/M4A）（2026-11-02 P1-4 修复，**已真机验证**）

| # | 位置 | 改动 | 动因 |
|---|---|---|---|
| 1 | Audio.cpp `parseHttpResponseHeader()` 的 `CT_TXT` 分支 | `application/octet-stream` 兜底从「AAC/MP3/WMA」扩到「AAC/MP3/WMA/**FLAC/WAV/OGG/M4A**」（按扩展名 `m_expectedCodec` 映射） | P1-4 真机实锤：`webdav_server.py`/NAS 对 `.flac` 回 `application/octet-stream` → `m_codec=NONE` → `unknown content found at:` → `stopSong()` → 起播约 200ms 后 `ext stop (decode-fail)`、无 PCM。MP3/WMA 因已有兜底不受影响，FLAC 漏配 |

验证（真机 COM38）：`~u` 直链 `http://…/b.flac` 与 WebDAV 点播 `_fmt/b.flac` 均 **`[handoff] first-pcm` 正常**、无 `unknown content`、0 断言；同目录 `a.mp3` / `c.wma` 不回归。


## v2-35 I2S DMA 档位 8→12（2026-11-07 用户试听调档）

| # | 位置 | 改动 | 动因 |
|---|---|---|---|
| 1 | Audio.h audioSettings.DMA_DESC_NUM | 8→12（8×256×8B=16K/46ms → 12×256×8B=24K 连续/69ms@44.1k） | 用户反馈「播放不太顺畅」要求加大 DMA 试手感；P10 曾 32→8、v2-14 曾试 12 零收益（当时根因=断供）。本次先做对照：QTFM MP3 直链与 CNR ngcdn001 HLS 均 0 掉帧 0 断供（buf 66K/315K），故障台 satellitepull HLS=服务器会话 URL 短时效+1.1KB 空 TS，与 DMA 深度无关——加大属试听验证 |
| 2 | Audio.cpp i2s_config() 降档梯 | {设定值,4,2} → {设定值,8,4,2}（12 失败→8（旧 16K 档）→4→2） | 24K 连续内部 DMA 在多次会话后更易碎；保留 8 档作为首选降档，尽量维持原 16K 深度 |

验证：真机 COM44 起播遥测 dmaDesc=12（降档未触发）+ 网收出声；AirPlay adopt 按实值（s_adDescs=12）走硬件延迟模型。

## v2-36 M4A 解析修复（2.25.0 三源订阅化 P0，2026-11-09 **真机原始喜马拉雅链验证**）

| # | 位置 | 改动 | 动因 |
|---|---|---|---|
| 1 | `Audio.cpp` `read_M4A_Header` M4A_ESDS | 原实现只认 Apple 四字节长度描述符 `tag 80 80 80 len`；改为按 ISO 14496-1 逐层解析（短/长长度都支持）：ES_Descriptor(0x03)→DecoderConfig(0x04)→DecoderSpecificInfo(0x05)，并从 ASC 取 `AOT/sfi/channelConfig`；mp4a 盒值仅兜底 | 喜马拉雅 m4a 用标准 1 字节长度，原搜索全 miss → `m_M4A_*` 恒 0 → `findNextSync` 兜底 44100，而流 ASC=22050 → 每帧 `ESP_AAC_DEC` 失败 |
| 2 | 同上（原 3093~3095） | `m_M4A_sampleRate/chConfig/objectType` 改以 ASC 为准；AOT>4（HE-AAC）仍拦截并明确日志 | 部分文件 mp4a 写 44100/2，ASC 实际 22050/1；错配置必挂 |
| 3 | `Audio.cpp` M4A_CHK/M4A_MDAT | `sizeof_mdat` 已是 payload 长度，删除 M4A_MDAT 的二次 `-8`；64-bit 扩展尺寸在 CHK 统一换算 | 尾部少 8 字节 → 末帧截断 |
| 4 | `Audio.cpp` `processLocalFile/processWebFile` | EOF 判定改 `m_audioFilePosition >= m_audioDataStart + m_audioDataSize` | 原比较漏 dataStart（绝对位置 vs 块长），moov 前 m4a 尾部提前判 EOF |
| 5 | `Audio.cpp` `connecttohost`/evt_eof | 新增 `m_requestHost`（原始请求 URL，重定向不变），`evt_eof` 用它作会话身份 | 302 到 CDN 后 evt_eof 携带 CDN 地址，netradio stale 判据把合法 EOF 丢弃 → ext 走 decode-fail |
| 6 | `Audio.cpp` evt_eof 发送点 | `info(evt_eof); get_info();` 同步派发 | stopSong 后 netradio 任务不再调 `loop()`，队列里的 evt_eof 永不派发 |

验证（真机 COM43，2.25.0）：原始 `jt.ximalaya.com` 302 链 **0 decode errors**、`[handoff] first-pcm`、45s 样本完整播完 → `[audio] eof` + `ext stop (eof, reason=1)`；单声道 aacv2 样本 0 错误；HLS/ADTS AAC 回归 0 错误。
补丁备份：`tools/patches/audio_m4a_2.25.0.patch`。

## v2-37 播客 373 集「起不来/无声/编码不支持」全链根修（2.25.1，**真机网收界面 89 集抽样验证**）

| # | 位置 | 改动 | 动因 |
|---|---|---|---|
| 1 | `Audio.cpp` `setDefaults()` | 加 `memset(&m_m4aHdr, 0, sizeof(m_m4aHdr))` | `read_M4A_Header` 在 M4A_BEGIN 复位**之前**读 `m_m4aHdr.retvalue`；上一会话残留垃圾值（实测 1012273880）触发 `audioFileSeek` → `http range response was not successful` → 头解析中断 → 无 PCM → 库内重连+网收层反复重播（「启动中/播放中倒腾」根因之一）。 |
| 2 | `Audio.cpp` `read_M4A_Header()` 跳段段 | >64KB 原子（长集封面/moov 大表）在网络流下改**按块流式消费**（`retvalue -= len; return len`），仅 `AUDIO_LOCALFILE` 保留 seek | 原实现一律 `audioFileSeek→HTTP Range`；喜马拉雅 CDN 对部分集 Range 应答失败 → 头解析中断（同 #1 表象）。短原子路径本就走流式，行为一致化。 |
| 3 | `Audio.cpp` M4A_STSZ + `findNextSync` + ESDS | stsz 采样表**流式捕获到 PSRAM**（`m_M4A_stsz/m_M4A_stszN/m_M4A_stszRead/m_M4A_stszFixed`）；ESDS 解析 ASC 后置 `m_M4A_useAdts = (sbr || ch == 1)`；M4A 且 useAdts 时 `m_decoder->setAdtsParams(...)` 而非 raw 参数 | HE-AACv2（`-aacv2-48K`，ASC 核心 22050/单声道，SBR/PS 隐式）在 esp_aac_dec **raw(m4a) 路径不出 PCM**（无错误码、无 first-pcm）；ADTS 路径可解（AAC+ 台已实证）。 |
| 4 | `aac_decoder_esp.cpp` 新增 `setAdtsParams()`/`decodeAdts()`/`adtsWriteHeader()` | 按 stsz 逐帧攒满后补 7B ADTS 头（`0xFFF1` + profile=AOT-1 + sfi + ch + 帧长）喂 `esp_aac_dec_decode`；**每次只解一帧**（`m_outBuff` 4608×2 容量约束）；mono 输出 L/R 复制，int16→int32<<16 扩展 | 设备端帧级重封，无需 PC/代理；`m_adtsAcc` 8200B 走 PSRAM，`clear()` 释放。 |

验证（真机 COM43，2.25.1，网收界面）：
- m4a 解析：jt 302 链 0 decode error、first-pcm、完整 EOF；
- **89 个独立 track 起播全部 first-pcm（aacv2 76 / LC 13），0 decode error / 0 stall，覆盖 89/373=23.9%**（`zu` 逐集 90 轮 + `U160 <idx>` 定点）；
- 时长取证：跨区段 10 集各驻留 13s，first-pcm 2.07~3.04s，遥测 `pcmDrops=0 pcmMaxGap=0ms aVol=21 dmaDesc=8`（连续 PCM）；决定性一轮 75 集 × 10s 见 docs/三源订阅化方案.md §16.4。

## v2-38 连播多集后 TLS 握手失败（esp-aes DMA 分配）根修（2.25.2，**真机 UI 连切 74 轮 0 失败验证**）

| # | 位置 | 改动 | 动因 |
|---|---|---|---|
| 1 | `Audio.h` | 新增 `AUDIO_TLS_DMA_RESERVE 1792` + 成员 `void* m_tlsDmaReserve` | IDF `esp_aes_dma_core.c` 的 `AES_MAX_CHUNK_WRITE_SIZE=1600`：每次 DMA 加/解密要 `heap_caps_aligned_alloc(1600, MALLOC_CAP_DMA\|MALLOC_CAP_INTERNAL)`。连播多集后内部 DMA 堆被切碎，largest<1600 → `E esp-aes: Failed to allocate memory` → `ssl_client data_to_read(): -1` → `available()` 关连接 → `[Audio.cpp:5167 parseHttpResponseHeader] timeout`（5s）→ 界面永远「启动中」；失败握手还残留碎片，之后**每一集都失败**直到重启。真机实证：2.25.1 连切 2~13 集后必现，`maxblk=1332~1588` 差几十字节。 |
| 2 | `Audio.cpp` `connecttohost()` | 握手前：若无预留块先尝试分配（`DMA\|INTERNAL\|8BIT`）→ **立即释放**（保证握手窗口有连续块）；`m_client->connect()` 后**补回**预留块供下一集；`[tls] dma largest=N reserve=P` 诊断打印 | 预留块在会话期持有=防止本会话分配把它切碎；连接前归还=握手可用。注：此处位于 `setPinout/i2s_config` 之后，不会挤占 I2S 首建的 16K DMA 块。 |
| 3 | `Audio.cpp` 析构 | 释放 `m_tlsDmaReserve` | 会话可重入构造；避免每会话泄漏 1.8K DMA |

验证（真机 COM43，2.25.2，网收界面 `zu` 连切）：
- 2.25.1（修前）：连切 2~13 集后 `esp-aes` 必现，随后每集 `parseHttpResponseHeader timeout`、0 PCM；
- 2.25.2（修后）：**74 轮连切（29+45）0 次 esp-aes、0 次 TLS 超时、74/74 first-pcm**；`[tls] dma largest` 恒 1780、预留块常驻。
- 遗留：长压测中出现过 1 次设备重启（第 30 轮，2.25.2、与 TLS 无关），随后 45+120 轮未复现；无 Backtrace 抓到，挂账观察。

## v2-39 https 直播流「只出 lasthost 无 PCM」——TLS-DMA 预留回调门（2.25.5，**真机 QTFM 签名流验证**）

| # | 位置 | 改动 | 动因 |
|---|---|---|---|
| 1 | `Audio.cpp` `connecttohost()` 连接后补预留块 | 补回 `m_tlsDmaReserve` 前先校验 `heap_caps_get_largest_free_block(MALLOC_CAP_DMA) >= AUDIO_TLS_DMA_RESERVE + 1600`；不满足则不补 | v2-38 原实现无条件补回 1792B，但 **TLS 每条记录解密**（不只握手）都要 AES-DMA 1600B 连续块；真机电台大列表下 DMA 池更紧（补回后 largest=1396）→ `esp-aes: Failed to allocate memory` → `ssl_client data_to_read -1` → 只出 lasthost、`buf=0K`、8s 后 stall，无任何解码错误。修后同台 `buf=65K(8s)`、first-pcm 正常。 |

验证（真机 COM43，2.25.5）：修复前 cat3/5/7 首台全败（lasthost 后 esp-aes 失败）；修复后 8 类首台 6/8 直接出声（余 2 台为源站/慢启动，抽样轮单独统计）；`[tls] dma largest` 在会话内保持 ≥1600。
