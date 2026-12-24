# DLNA 音频渲染器方案（DMR 接收端）

> 版本：v1.1（2026-10-17，互审 FAIL 意见全吸收）　状态：互审修订完，进入实施
> 对标：本机 AirPlay 接收端的使用体验（安卓/华为手机经 DLNA 推送音频到本机播放）
> 上游调研结论存档：memory `android-casting-feasibility.md`（2026-10-17）

## 1 需求与目标

- 安卓/华为手机在**同一局域网**内，通过支持 DLNA 的播放器 App（BubbleUPnP、VLC 等）把音频（本地文件/网络电台/网盘直链）推送到本机播放。
- 只做音频，不做视频（需求收窄定案 2026-10-17）。
- **控制逻辑跟 AirPlay 对齐**：主菜单入口 → 独立功能页（状态/曲目/操作提示）→ 推送即接管音频会话（停 FM/网收/AirPlay）→ 离页后台播放（宽限释放链）→ 拨轮交互退出。
- 不装 AirMusic、不做整机音频镜像（DLNA 是文件/URL 推送语义，非实时采集）。

### 1.1 验收标准

| # | 场景 | 判据 |
|---|---|---|
| A1 | BubbleUPnP 扫描 | 已进 DLNA 页且开关开时，设备列表出现本机，秒级 |
| A2 | 推送本地 MP3 | 手机选本机→推一首→本机出声，≤5s；**从未进过网收页的新开机路径必须可用**（P0-1） |
| A3 | 手机控制 | 暂停/续播/停止/音量/重推（=重新 SetURI）全部生效；Pause 幂等（连按不反转，P1-4） |
| A4 | 会话互斥 | 推送时网收/FM/AirPlay 任一在播被让位；反向（FM 进页/AirPlay 投流/网收页选台）DLNA 被让位且不残留 |
| A5 | 格式矩阵 | MP3/WAV/AAC(M4A)/FLAC/OGG 可播；不支持格式/连接失败 → 手机端显式报错不静音挂死（P1-3） |
| A6 | 文件播完 | 本机转 STOPPED **不得循环重播**。前置：普通文件推送带 Content-Length 且无 ICY 走库内 eof；无长度/带 ICY 的流由 decode-fail 探针兜底（P1-2） |
| A7 | 离页后台 | 推送后退出 DLNA 页播放不断，宽限期内 WiFi 保持；期间进出网收页之外的任意页面不中断 |
| A8 | 长稳 | 连续推送 10 首 + 暂停恢复穿插 + 暂停中 Stop，无死机无泄漏（stop/start 内存对账平衡） |

## 2 调研结论（上游与协议）

### 2.1 无现成 ESP32 DMR 整包

GitHub 无可整包复用的 ESP32 DLNA renderer（SoapESP32 / ESP32-DLNA-Client / i2s-upnp-bridge 均为客户端或反方向；Tasmota #20741 讨论停在设想）。**控制面自研**，量级 ~2K 行；协议为成熟公开文本（UPnP Device Architecture 2.0 + UPnP AV:MediaRenderer:1）。

### 2.2 DMR 最小协议面

| 组件 | 内容 | v1 取舍 |
|---|---|---|
| SSDP 发现 | UDP 239.255.255.250:1900；应答 M-SEARCH（ssdp:all / upnp:rootdevice / device:MediaRenderer:1 / service:AVTransport:1 / uuid:）；启动/IP 变化 NOTIFY alive 批、停止 byebye；**alive ~15min 周期重发**；socket = SO_REUSEADDR + IP_ADD_MEMBERSHIP + IP_MULTICAST_TTL | 全做；M-SEARCH 应答在主循环每拍**最先**处理（先 SSDP 后 HTTP，防 SOAP 挡应答窗，MX 取 1 保守） |
| 设备描述 | `GET /description.xml`：root device MediaRenderer:1 + friendlyName + UDN + 3 服务 + `dlna:X_DLNADOC DMR-1.50` | 全做（静态模板 + IP/USN 注入） |
| AVTransport | SetAVTransportURI / Play / Pause / Stop / GetTransportInfo / GetPositionInfo / GetMediaInfo | 全做；SCPD 精简静态版 |
| RenderingControl | GetVolume / SetVolume（0~100 ↔ 全局 0~31 线性映射） | 做 |
| ConnectionManager | GetProtocolInfo（Sink 声明格式矩阵） | 做 |
| GENA 事件 | SUBSCRIBE/UNSUBSCRIBE | v1 = 订阅回 200 带 `SID` + `TIMEOUT: Second-1800`、UNSUBSCRIBE 回 200，**不 NOTIFY**（控制点降级轮询；真机抓包若状态不跟手再补 LastChange 最小事件，挂账 D1） |
| SOAP 形状 | 成功=`<u:{Action}Response xmlns:u="{serviceType}">`（无出参动作也要空响应元素）；错误=HTTP 500 + `s:Fault`/`UPnPError`（402 Invalid Args / 701 Transition not available / 714 Illegal URI——https URI 用 714） | 按规范实现（native 用例锁形状） |
| 传输 | 控制面 TCP :49152；媒体面=本机作为 HTTP 客户端拉流（Audio::connecttohost 现成）。**https 推送：库能力上有（clientsecure.setInsecure 已设），v1 主动收窄仅 http（证书/内存面外），v2 挂账放开** | v1 仅 http:// |

### 2.3 手机侧控制点（预期管理）

- **DLNA 音频没有系统级一键投**（华为「无线投屏」=Cast+ 视频镜像发现不了 DMR）；推送动作发生在播放器 App 内。
- BubbleUPnP（2025 仍活跃，本地/网络/队列/音量遥控全支持）、VLC（本地文件推送）为主力；海贝只收不发；国产音乐 App 的 DLNA 推送基本已下线。
- 华为 HarmonyOS 4.x 及以下可装上述 APK；**HarmonyOS NEXT 装不了安卓 App——用户手机侧可用性是烧录验收前置条件（已向用户交底）**。

## 3 本项目资源底账

- **解码**：DLNA 拉流复用网收播放引擎（lib/AudioI2S `Audio`，v3.4.7 vendor）：MP3/AAC(USE_ESP_AAC_DEC→esp_audio_codec)/M4A/FLAC/OPUS/VORBIS/OGG/WAV 解码器**已全部编入**（Audio.cpp:20-29 无条件包含）。输入环形缓冲库自动定尺寸（3.4.7 起 setBufsize 已移除，不写死容量约束）。ALAC-in-M4A 不在 AudioI2S 支持内 → v1 不声明 ALAC，挂账。
- **内存**：控制面新增仅 1 任务（栈梯 {6144,5120,4096}）+ 请求/响应缓冲 ~8KB（malloc，随 start/stop 对账）；媒体面零新增。
- **flash**：无新库（SSDP/SOAP 自研纯代码），无风险。
- **端口**：TCP 49152 + UDP 1900，与门户 WebServer(80)/AirPlay RTSP(7000) 无占用（已核实）。
- **lwip 面**：lwip 头可直接 include（AirPlay 先例 socket_utils.c 走 POSIX 头 / audio_receiver_internal.h 直 include lwip/sockets.h）；`LWIP_IGMP=1` 在预编译 lwipopts.h 硬定义、liblwip.a 内 igmp 实现齐备——**业务代码不得用 `#if CONFIG_LWIP_IGMP` 条件编译**（app 侧 sdkconfig 未定义该宏会判 0）。
- **UDN**：uuid 由 WiFi MAC 确定性推导（无 NVS、重启稳定）：`uuid:94732f4d-a04d-4000-8000-<MAC 12 hex>`。

## 4 可行性总结论

**可行，余量大**。控制面（SSDP+SOAP+XML）是纯文本协议、字节量小；媒体面 100% 复用已真机验证数月的网收链路（HTTP 拉流/重连/ICY/解码/I2S/看门狗）。唯一自研新面（SSDP 多播 + SOAP HTTP 服务）落在 AirPlay 已趟平的非阻塞 socket 纪律内。

## 5 集成设计

### 5.1 模块落地形态（平行复制 AirPlay 范式）

```
lib/Dlna/                协议库（无 LVGL）
  Dlna.h/.cpp            门面（全静态，AirPlay.h 同款 API 形态）
  DlnaLogic.h            纯逻辑核（native 可测：SOAP/XML/状态机/时长/音量映射/UDN/SSDP 报文）
  src/dlna_ssdp.c/.h     SSDP 应答 + alive/byebye（UDP 1900，非阻塞轮询）
  src/dlna_http.c/.h     SOAP HTTP 服务器（TCP 49152，单任务非阻塞 + 连接时限）
  src/dlna_xml.c/.h      描述/SCPD 静态模板 + 转义胶水
lib/DlnaUI/              AppPage 页（AirPlayUI 范本：仲裁钩子 + WiFi 保障/宽限释放 + 500ms 状态定时器）
test/test_dlna/          native 单测（DlnaLogic.h 全覆盖，目标 ≥30 断言）
```

门面对外 API（对齐 AirPlay.h 形态）：

```cpp
class Dlna {
  enum class State : uint8_t { IDLE, ADVERTISING, CONNECTING, PLAYING, PAUSED };
  // 状态语义：IDLE=未 start；ADVERTISING=已广播待推送；CONNECTING=Play 受理、
  // connecttohost 进行中（hold 判据纳入本态，P1-5）；PLAYING/PAUSED=引擎态映射
  static bool start(const char *deviceName);   // 建 SSDP+HTTP 任务；失败记 s_startErr/Stage
  static void stop();                          // byebye + 任务收停 + 内存对账打印
  static State state();  static bool streaming();  // streaming = CONNECTING|PLAYING|PAUSED
  static bool enabled(); static void setEnabled(bool);   // NVS dlna/en（enabled() 带缓存）
  static const char *metaTitle();
  static const char *lastStartErr(); static const char *lastStartStage();
  static void setArbitration(ArbitrateFn);     // DlnaUI 注入，协议库不反向依赖 UI
  static void onState(StateCb);                // 状态变化回调（UI 定时器轮询兜底双保险）
  static void tick();                          // DlnaUI 定时器驱动：引擎门闩消费→DMR 态迁移
  static bool playUri(const char *uri, const char *title);
  static void pause(); static void play(); static void stopStream();
  static void setVolume100(int v); static int volume100();
};
```

### 5.2 任务与内存布局

- `dlna_server` 任务 ×1（优先级 5，栈梯 **{6144,5120,4096}**，全败打 free/largest 剖面——131 成规）。HTTP accept 与 SSDP 收发同任务分时轮询，**不需要每连接任务**。
- **全部等待点非阻塞**（§11.1 铁律）：listen fd `fcntl(O_NONBLOCK)`，accept EAGAIN→100ms 轮询；recv `MSG_DONTWAIT`+20ms 轮询，EAGAIN 就地判读；SSDP socket 同款。**实现后 grep `recv\|accept\|select\|read(` 复核零阻塞调用**（129 教训）。
- **连接时限**（P1-8）：单连接请求读取空闲窗 1s、总生命周期 ≤800ms；响应 `send` 用 `MSG_DONTWAIT` + drain 总 deadline 300ms，超时直接 close——慢客户端占不住唯一任务，SSDP 应答窗不被吃。
- 缓冲策略：请求读缓冲 2KB + 响应组装 2KB + SSDP 报文 1KB + URL 槽 513B，全部 start 期 malloc / stop 期 free，**stop/start 内存对账打印** `[Dlna] stop memory: int X->Y psram A->B`（132 成规）。
- init/deinit **配对并全接线**：`Dlna::stop` = byebye→关 sockets→free 缓冲→任务收停（收停旗 + 500ms 轮询退出，禁 portMAX_DELAY），任何一段失败记 `s_startErrStage`。

### 5.3 媒体面：复用网收引擎 + ext 外源会话契约（互审重写）

DLNA 推送的是 HTTP URL，与网收播放同构 → **不建第二套 Audio/I2S 实例**，给 NetRadio 加一条「外源播放」通道。**ext 会话完整状态机契约**（互审 P0-1/2/3 定案）：

1. **会话建立**（P0-1）：新增 `netradio_cmd_ext_enter()`——网收任务未建则按 `netradio_cmd_page_enter` 同款创建（**不复用 page_enter，不置 s_pageActive**），置 `s_wifiWant=true`（WiFi 上升沿由网收任务 wifiMachine 现成水位门路径接管，NetRadio.cpp:706-708）。`play_ext` 命令受理前先保证 ext_enter 已走。
2. **URL 旁路槽**（P1-1）：`s_extReqUrl[513] + s_extReqTitle[48] + s_extReqPending`，写者（Dlna 协议任务）与读者（netradio 任务）共用 `s_statusMutex` 拷贝，latest-wins；命令队列只投 `NCMD_PLAY_EXT` 信号不带载荷。
3. **清理写点全表**（P0-2，用户/他源明确意图 ⇒ 清 ext + 门闩置 SUPERSEDED）：
   - `netradio_cmd_play`（含进页自动起播路径的同一入口）
   - `NCMD_PAGE_ENTER` 处理器（冷进页自动起播前）
   - `NCMD_STOP` / `netradio_cmd_stop`（OTA 自动升级、SleepTimer 到点均经此口，期望行为）
   - 断流看门狗停播终态（stall-stop）
4. **判据点全量替换**（P0-3，抽象 `static bool sessActive(){ return s_pageActive||s_bgPlay||s_extMode; }` 后逐点替换，实现后 grep `s_pageActive` 复核零漏点）：
   - doPlay 连接重试让位（:575）、失败分支状态兜底（:583 起）
   - **`NCMD_PAGE_LEAVE` 主路径处理器（:861-903）**：ext 会话活跃时跳过 stopSong/amp 释放/`s_wifiWant=false`（互审实锤：方案原稿漏的恰是这里）
   - 主循环离页兜底（:1119-1122，`!sessActive()` 才发 STOP）
   - 断流看门狗（:1251-1313）：ext 下**禁用 s_pendingPlay 重播循环**；stall 终态=stopSong+门闩 STALL_STOP
   - `NCMD_WIFI_FORCE_OFF` 忙判定（:950-951）：ext 计入忙
   - 500ms 周期互斥重发（:1169）：ext 计入（P2-2）
5. **EOF/失败语义**（P1-2/P1-3，门闩带原因码）：
   ```c
   enum NetExtEnd { EXT_END_NONE=0, EXT_END_EOF, EXT_END_STALL, EXT_END_CONNECT_FAIL,
                    EXT_END_DECODE_FAIL, EXT_END_SUPERSEDED };
   bool netradio_ext_ended_consume(int *reason);  /* 读清门闩 */
   ```
   - `evt_eof`（带 Content-Length 的 web 文件路径）→ 门闩 EOF + snapPlay(NP_IDLE)，**不置 s_pendingPlay**（A6 防死循环）
   - `evt_stall` → 立即 stopSong + 门闩 STALL_STOP（文件流语义：坏了就停，手机端决定重来）
   - 连接失败分支：ext 下写 snapErr + 门闩 CONNECT_FAIL + snapPlay(NP_IDLE)（防状态卡 NP_CONNECTING）
   - **decode-fail 探针**：库内解码器初始化失败会内部 stopSong 且不发事件（Audio.cpp:5127-5170，m_f_running=false → 主循环不再调 loop、看门狗不启用=静默挂死态）；ext 主循环拍检测「快照=NP_PLAYING 但 `!isRunning()` 持续 >800ms」→ 门闩 DECODE_FAIL + snapPlay(NP_IDLE)
6. **暂停语义**（P1-4）：新增 `NCMD_PAUSE_SET(bool)`（幂等置位，DMR Pause/Play 独立动作映射）；`NCMD_PAUSE` 翻转制保留给网收页。ext 下 Pause **不挂 IO3 静音窗**（对齐 bg 暂停取舍，P2-1；防一致性守卫 LEAK 日志噪音）。**暂停中 Stop**：NCMD_STOP 先清 s_paused 再 stopSong（消暂停洞残留，真机 A8 覆盖）。
7. **WiFi 生命周期**（P0-5）：ext 会话期间 `s_wifiWant=true`；`netradio_wifi_idle()` 判据补 `&& !s_extMode`；`netradio_wifi_release_request` 在 ext 下 no-op。netSvc 心跳共享门（main.cpp:862-877）扩为 `(g_wifiHoldBits & (WIFI_HOLD_AIRPLAY|WIFI_HOLD_DLNA))` 且 DLNA 分支要求「Dlna 未 streaming」——防复现「页常开=OTA/心跳永停」（2.22.1 存量症状）。
8. **进度/时长**（P2-3）：NetRadioStatus 增 `extDurSec`（任务侧 ext 播放中读 `Audio::getAudioFileDuration()`），位置秒用现成 `playSeconds`；GetPositionInfo 从快照取。
9. **防循环依赖**：Dlna→NetRadio 单向（NetRadio 不 include Dlna；EOF 经门闩访问器上浮，零回调）。
10. **进网收页=终结 DLNA 会话**（P1-9 取 (a)）：NCMD_PAGE_ENTER 清 ext 即自动起播记忆台——用户进入网收页=明确意图切换音源（对齐 AirPlay 成规）；网收页内选台同理（netradio_cmd_play 清 ext）。

### 5.4 会话仲裁（AirPlay 镜像）

- **DLNA 接管**（SOAP Play 受理路径，DlnaUI 注入仲裁钩子）：`if (AirPlay::streaming()) AirPlay::abortSession();`（NetRadio.cpp:1493 网收先例同款顺序）→ FM 让位由 doPlay 内 `radio_cmd_power(false)` 兜住 → 走 doPlay 正常闸门链（NetRadio.cpp:561-564 已核实逐行吻合）。AirPlay 旧会话异步归还与 connecttohost 3s 时长天然错峰（网收已验证此竞态可接受）。DLNA 复用网收闸门链，**不置 g_dacHold**（与 AirPlay 反向：网收停播链的 DAC 时序要原样工作）。
- **被让位**（互审修正引用）：AirPlay 投流 `apArbitrate` 会 `netradio_cmd_stop()` → ext 同被停+门闩 SUPERSEDED → DMR 态转 STOPPED（手机端如实显示）。**FM 侧**：`RadioUI.cpp:2156`（radioCreate 停网收链）停 ext 同理；Radio.cpp:3129-3130 是 `radio_cmd_page_enter` 内的 AirPlay abort（不涉 DLNA，原稿引用有误已改）。
- **WiFi 持网**：`WIFI_HOLD_DLNA 0x02`（WifiCreds.h:50 位表追加）；DlnaUI tick 按 `enabled && (pageOpen || streaming)` 置/清（AirPlayUI.cpp:79-84 同款；streaming 含 CONNECTING/PLAYING/PAUSED，P1-5）；playUri 受理前同步置位防 500ms 窗被杀网（AirPlayUI.cpp:319-321 同款）。
- **页内 WiFi 保障**（互审修正引用）：复制 AirPlayUI.cpp **240-263 整函数**（owner 门 :245-246 + 内部堆 `<25000` 水位门 :244 + 5s 节流 :248 + `setSleep(false)` :257 + WiFi.begin :259，133/134 成规；函数 void 型注意 `return;`）。
- **释放宽限关网链**（P1-6）：镜像 `apWifiRelease`（AirPlayUI.cpp:265-287，60s 宽限 + 四条件复查）——DLNA 页关、非 streaming 持续 60s → Dlna::stop()（byebye）+ 清 hold 位 + 条件复查后关网；防 WiFi 常开（功耗回归）。

### 5.5 网络与发现细节

- SSDP socket：`SO_REUSEADDR` + 绑定 1900 + `IP_ADD_MEMBERSHIP`（239.255.255.250）+ 发送 `IP_MULTICAST_TTL`；应答单播回源；M-SEARCH ST 与本机五元组逐一匹配应答；MX=1。
- alive 批（rootdevice/uuid/MediaRenderer/AVTransport 四对）在 start、IP 变化（轮询检测）与 ~15min 周期重发；byebye 在 stop 发送。
- HTTP 服务器：仅 `GET /description.xml`、`GET /scpd_<svc>.xml`、`POST /ctrl/<svc>`（SOAPACTION 头分派）；其余 404；请求 >4KB 即断。连接时限见 5.2。
- XML 注入防护：friendlyName/曲目标题等一切动态文本进 XML 前过转义（DlnaLogic 纯函数覆盖）。
- URI 上限 512B（超长 714 拒绝）；metadata 上限 2KB 仅提取 dc:title 后即弃。

### 5.6 UI 与配置

- **主菜单第 9 卡「DLNA」**（用户指定入口），改造全清单（互审 P0-4 扩容，照 a91d916 全改动面含 sim/图标表）：
  ① `lib/MainMenu/MainMenu.cpp`：ITEM_TITLES/ITEM_ICONS 追加、`ITEM_N` 8→9、**`SLOT_CX9` 新槽位表 + `slot_cx()` 显式加 9 分支**（防 SLOT_CX8[8] 越界读）、s_map/s_itemN 逻辑核对、DIAL_CLICK `d==8` 分支 `app_ui_go(&dlnaPage,...)`；
  ② `tools/gen_menu_icons.py`：ITEMS 加 `dlna` → **走生成链重产三套表至 [9]**（生成物注明勿手改，禁手改 C 表——P2-9）；
  ③ 图标 PNG 源：`tools/make_dlna_icon.py`（照 make_airplay_icon.py 自绘链，48×48，通用「接收/投送」意象，不用 DLNA 商标图形），三套集共用同一 PNG 源（tw/om 仅 sim 审核用）；
  ④ `lib/MainMenu/MainMenu.h` 的 `set[8]` 形参/注释同步 `[9]`；
  ⑤ sim 侧：`sim/menu_icons/menu_icons.h` + `mmi_tw_table.c`/`mmi_om_table.c` 随生成链更新；`sim/main.cpp:2171-2176` 的 8-idx 公式与 `:2183-2187` 只认 0~7 的场景解析同步扩 0~8。
- **DlnaUI 页**（AirPlayUI 范本）：状态行（待推送/连接中/播放中/已暂停/已停止/错误）+ 曲目跑马灯 + 操作提示 + 开关行（页首，NVS dlna/en）+ 拨轮交互（短按=暂停/续播，长按=停止并回主页）；静态挂屏指针 + `LV_EVENT_DELETE` 清空 + toast；500ms 状态定时器设备侧不删（页关监控：hold 位/宽限释放/tick 同步，同 AirPlayUI）；create 期 try_start + WiFi 上升沿补起（P1-5）。
- **音量**：DMR SetVolume(0~100) → `netradio_cmd_volume(v*31/100)`；GetVolume 反向映射；全局音量弹窗同样生效。
- **物理键/睡眠/亮度**（P2-5）：DLNA 页不接 KA_FAV_ADD（无收藏对象语义）；睡眠定时到点经 netradio_cmd_stop 停 DLNA 进深睡（期望行为，写入手册）；亮度闲置熄屏与音频无交互。

### 5.7 构建体系接线

- platformio.ini：固件 env build_flags 追加 `-I lib/Dlna -I lib/Dlna/src`；native env `lib_ignore` 追加 `Dlna`（镜像 AirPlay 条目；DlnaUI 不入 native lib_deps，若 LDF 意外卷入再补 ignore）。
- build_sim.py / build_sim_win.py：`-I` 加 `lib/Dlna`、源列表加 `lib/DlnaUI/DlnaUI.cpp`（协议库不进 sim）；sim 桩：`sim/radio_stub.cpp` 追加 Dlna 门面空实现（照 :1272-1307 AirPlay 桩形状）+ 场景注入钩子（页三态出图）。
- `include/FwVersion.h` → 2.23.135。
- native 测试 include：`test/test_dlna/test_main.cpp` 走相对路径 `#include "../../../../lib/Dlna/DlnaLogic.h"`（test_wakeguard 先例）。

## 6 分阶段实施

1. **P1 协议核**：DlnaLogic.h（SOAP 分派/XML 提取转义/状态机/时长/音量映射/UDN/SSDP 报文/SOAP 响应形状）+ test/test_dlna 全绿（native）。
2. **P2 传输面**：dlna_ssdp + dlna_http（含连接时限/drain deadline）+ 门面 start/stop；pio 编译过；`[Dlna]` 日志骨架 + 阻塞调用 grep 复核。
3. **P3 媒体面**：NetRadio ext 契约全项（5.3 十条）+ 门面 playUri/pause/play/stopStream/tick 接线；native 回归。
4. **P4 UI 面**：图标生成链 → MainMenu 9 卡 → DlnaUI 页 → main.cpp 心跳门扩容 → 双 sim 重编 + 场景出图（菜单 9 卡几何必须 sim 出图验证轮盘不重叠）。
5. **P5 收口**：全量回归（pio + native + 双 sim）→ git commit（不发版不烧录，真机验收由用户执行）。

## 7 风险清单（参考会话逐条落防）

| # | 风险（来源） | 防线 |
|---|---|---|
| R1 | socket 睡死（118/129/130） | 5.2 全等待点非阻塞+轮询清单化；实现后 grep 复核零阻塞调用 |
| R2 | 漏配对 deinit/半截接线（132） | stop 链清单 + 内存对账打印 + startErrStage |
| R3 | WiFi 低水位 begin abort（133/134） | 页内 begin 复制 AirPlayUI 240-263 整函数；不新增第 6 个裸 begin 入口 |
| R4 | EOF 死循环重播（A6） | ext 旁路 s_pendingPlay + 门闩原因码，native 用例锁死 |
| R5 | AirPlay 异步归还竞态切断 DAC | 沿用网收已验证顺序；仲裁钩子只在 Play 路径触发 |
| R6 | 任务栈不够（XML 组装深） | 栈梯 {6144,5120,4096}+高水位回传；大缓冲全走堆 |
| R7 | 手机端推 https URI | v1 判 ERROR（714）显式报错；库有 https 能力，v2 放开挂账 |
| R8 | 多播被路由器/AP 隔离吞 | 真机验收项；热点直连场景实测（附录 A） |
| R9 | 音频路径打印阻塞 | 控制面日志限频；媒体面零新增打印 |
| R10 | 并行会话发版/构建撞车 | 本轮只 commit 不发版；编译前 tasklist 查 pio.exe |
| R11 | ext 僵尸会话污染全仓 | 5.3.3 清理写点全表 + grep s_pageActive 复核 |
| R12 | 慢客户端占死唯一服务任务 | 连接时限 1s/800ms + send drain 300ms deadline |
| R13 | 「页常开=OTA/心跳永停」回归（2.22.1 存量） | netSvc 心跳共享门扩容（5.3.7） |

## 8 决策点（默认取值，可推翻）

- **D1** GENA v1 只回订阅确认不 NOTIFY；真机抓包若控制点状态不跟手再补 LastChange 最小事件。
- **D2** 主菜单位置=末位追加 index 8。注：bootpage 值域 0-3 与菜单项序号无关（main.cpp:1134-1140），菜单加项本身不涉开机默认页迁移；末位追加为的是语义序稳定。
- **D3** friendlyName v1 固定 `My4732Radio`，NVS 可配挂账。
- **D4** 格式矩阵 = MP3/WAV/AAC/M4A(AAC)/FLAC/OGG-Vorbis；ALAC 挂账 v2；**https 已放开（2.23.142 D4 v2 兑现）**——AudioI2S clientsecure（网收 https 台同路径已真机验证），GetProtocolInfo 增 https-get Sink。
- **D5** ext 暂停用 NCMD_PAUSE_SET 幂等制；暂停期不挂 IO3 静音窗（对齐 bg 取舍）；暂停中 Stop 清暂停位后关流。
- **D6** 进网收页/网收选台 = 终结 DLNA 会话（用户明确意图优先）；DLNA 页不接收藏物理键。

## 9 实现状态

- [x] P1 协议核 + native 测试（test_dlna 23 用例全绿；全 native 25 套件 299 用例绿）
- [x] P2 传输面（SSDP/HTTP/SOAP；等待点 grep 复核 4 处全非阻塞）
- [x] P3 媒体面（NetRadio ext 契约十条全落地；sessActive() 判据收口）
- [x] P4 UI 面（图标三套生成链 + 主菜单 9 卡 SLOT_CX9 + DlnaUI + netSvc 心跳门扩容）
- [x] P5 全量回归（pio 固件 SUCCESS / native 299 绿 / build_sim.py+build_sim_win.py 双重编）
- sim 场景：mm（9 卡默认）/ ic3d8（聚焦 DLNA 卡验证图标+槽位几何）/ dlna（待推送）/ dlna_play（播放+曲目跑马灯）/ dlna_pause（暂停）/ dlna_conn（连接中）——出图验收无叠字（170px 四行布局：曲目与提示行同槽互斥）
- 实施修正记录（编译链暴露）：DlnaLogic.h 枚举/结构体改内联 typedef（.c 实现文件裸类型名）+实现区 static 化（头内实现跨 TU ODR）；C 头加 extern "C" 卫兵；门面 Dlna.h/.cpp 迁 src/（PIO LDF 对含 src/ 的库只编 src/，根目录文件被忽略——AirPlay 同款布局）；free_ctx 私有静态成员（异型指针禁连锁赋值）
- 挂账（真机验收后处理）：gen_fonts.sh 曲目名生僻字缺字形（既有字库子集口径，附录 S 缺字上报机制覆盖）

## 10 互审记录

**第 1 轮（opt-review-ds4pro，2026-10-17）：FAIL → 全吸收后进入实施。**

- P0-1 ext 无 ensure 路径（从未进网收页推送无响应）→ §5.3.1 `netradio_cmd_ext_enter()`。
- P0-2 ext 无清理点（僵尸 URL 重播污染选台/收藏/OTA/睡眠）→ §5.3.3 清理写点全表。
- P0-3 让位判据漏 PAGE_LEAVE 主路径等 ≥6 点 → §5.3.4 `sessActive()` 全量替换 + grep 复核纪律。
- P0-4 菜单 9 卡图标表/生成脚本/sim 侧未列全（创建即越界读风险，a91d916 前科）→ §5.6 全清单（slot_cx() 9 分支/生成链三套/sim 0~8）。
- P0-5 WiFi 归属未定义 + netSvc 心跳共享门未扩 → §5.3.7/§5.4。
- P1-1~P1-9：URL 槽并发契约（互斥拷贝）/EOF 判据前置+探针兜底/门闩带原因码/PAUSE_SET 幂等制+暂停洞/Dlna 生命周期与 CONNECTING 态/宽限关网链/SUBSCRIBE SID+TIMEOUT/连接时限+send drain/网收页语义取 (a)——全部落 §5.2/5.3/5.4/5.5/8-D1/D5/D6。
- P2-1~P2-9：IO3 窗取舍/周期重发判据/进度时长快照扩展/SOAP 形状+X_DLNADOC+alive 15min/物理键与睡眠行为/native include 风格/https 口径修正/SSDP socket 选项+SSDP 先行/图标链口径——全部落 §2.2/5.3/5.5/5.6/5.7。
- 方案与代码不符点 6 处已改：Radio.cpp:3129 引用改为 RadioUI.cpp:2156；AirPlayUI 复制区段改 240-263 整函数；离页兜底行号 1119-1122 且标注兜底性质；D2 机理表述改 bootpage 值域 0-3；缓冲容量改「库自动定尺寸」；a91d916 六件套扩为全改动面（含 sim/图标表）。
- 复核通过项：NetRadio.cpp:561-564 闸门链、doPlay:575/583、evt 处理 1873-1891、NetRadio.cpp:1493、WifiCreds.h:50、AirPlayUI 79-84/207-233/319-321、Audio.cpp:20-29、lwip IGMP 符号级可用（业务码禁 `#if CONFIG_LWIP_IGMP`）、端口 49152/1900 无占用、OTA 判据间接覆盖（前提 ext 清理落地）。

## 12 稳定性整治（2.23.138，真机三连崩后的系统性方案）

### 12.1 事故链复盘（三条独立病根）

| 版本 | 现象 | 根因 | 状态 |
|---|---|---|---|
| 135 | 投送即 PANIC（multi_heap_free assert / PC=0） | dlna_srv 栈溢出踩堆（dispatch+handleSoap 链 ~9K > 栈 6144） | 136 已修（hwm=5348 证栈健康） |
| 136/137 | 手机「连接即断开」 | SOAPACTION 规范引号未剥 → 服务解析恒败回 500 | 137 已修待真机验证 |
| 136 | **点「关闭」/退页即 CORRUPT HEAP**（Bad head got 0x3fcb4e4c=指针值写进块头） | **运行期越界写者踩堆**，在 stop() 的 free 处引爆（`[dlna] ssdp byebye` 后立即断言） | 本轮整治 |

崩溃取证（串口全文，ELF 352837c87=136）：两次同模式「进 DLNA 页正常运行数分钟 → 用户操作关闭 → byebye → CORRUPT HEAP」，crashlog boot 行 `pc=0x4037ec44 bt=4037ec09/403861c2/40384ddf/40376fb3`（=panic_abort→esp_system_abort→__assert_func→multi_heap_free），LVGL 任务栈内 stop()→free_ctx()→free 命中坏块。**初判「运行期越界写者」被互审推翻——真凶=stop() 内 135 遗留裸 free + free_ctx 双焚（确定性 double-free，见 12.6）；本节取证描述保留，归因以 12.6 为准。**

### 12.2 P0-1 生命周期单写者收敛（结构性加固）

现状：srv 任务收尾关 sockets、UI 任务 stop() free 三块（s_ssdp/s_http/s_scratch）——双任务跨旗协作，已有等旗窗口但仍是双写者模型；stop() 2s 超时路径「仍然 free」是暴力点（任务未退就焚上下文=必然 UAF）。

改造（单写者）：
1. **srv 任务收尾时自己 free 三块**：byebye→ssdpClose→httpClose→`free_ctx()`→`s_ctxFreed=true`→vTaskDelete；UI stop() 只发旗+等 `s_ctxFreed`（≤3s）+读对账打印。
2. **stop() 超时不再 free**：超时=放弃焚毁并置 `s_zombie=true`（打印现场 free/largest 剖面），下次 start() 前若 zombie 则强制清扫（此时旧任务确定已死：置旗超 3s+50ms 节拍必退）。
3. **stop() 幂等哨兵**：`s_stopping` 原子防 setEnabled(false)+外层 stop() 双入双打对账。
4. start() 前置清理：s_ctxFreed=false 且存在遗留 ctx（zombie 路径）→ 先 free 再起。

### 12.3 P0-2 越界写者定位（三扳手）

1. **三块 canary 自检**：start 期对 s_ssdp/s_http/s_scratch 块首尾各填 8B 魔数；dlna tick（500ms）+stop 前校验，命中即打印「哪块、何时还完好」——把踩踏时刻钉到 500ms 窗。
2. **写点全清单复核**（自查已核 11 处：ssdpPoll rx/n、httpPoll recv 界、getHeader、NotifyAll buf512、XmlFindTag memcpy 截断、scratch 四分区 cap、escape/unescape 截断、dispatch 栈、snprintf 全员、tx520、sendDrain）——互审独立再核一遍防漏。
3. **对照实验**：不开 DLNA（NVS dlna/en=false）长时间运行是否复现 CORRUPT——排除 lv_label(7a)/NetLogo 既有踩堆老线混入（memory 在案的两条历史堆损坏线）。

### 12.4 P1 全景审计清单

- DlnaUI：页关宽限 stop 与手动 stop 双入（s_stopping 收口）；tick 在 stop 后调 Dlna::tick()/streaming() 的短路；DELETE 回调指针清空（已有）复核。
- netradio ext：EOF 门闩/清理写点回归（137 后无改动，编入回归）。
- 观测：crashlog 对 dlna_srv 任务名的水位记录（本次 boot 行 hwm=3312 是崩时 LVGL 任务水位，加深标注任务名）。

### 12.5 验收增补

- 新增稳定性用例：DLNA 页「开关循环 20 次」「进/退页 20 次」零 CORRUPT（真机）。
- canary 校验 500ms 周期无告警（长挂 1h）。
- 原 A1~A8 不变。

### 12.7 D1 挂账兑现：GENA 事件通知（2.23.139）

真机 A4 验证实锤（2.23.138 串口）：FM 播放中手机推送，设备只收到 `Stop accepted`×2、**无 SetURI/Play**——控制点流程=订阅→Stop 复位→**等首条 NOTIFY**→才推歌；v1 只回订阅成功不发事件=App 永停复位段（D1 当初预留的触发条件已命中）。落地：SUBSCRIBE 记回调地址（CALLBACK 头解析，按服务分 AVTransport/RenderingControl 两槽）+置脏；dlna_srv 任务补发首条/状态变更事件（transport 变更检测+新订阅幂等重发）；NOTIFY 走非阻塞 TCP（connect EINPROGRESS+600ms 发送窗自灭，lwip 纪律）；LastChange/propertyset 为 native 可测纯函数。UNSUBSCRIBE/stop 清订阅者。

### 12.8 华为音乐本地内容兼容（2.23.141，全网取证+互审）

**取证（华为官方文档，非推测）**：
- [下载歌曲格式](https://consumer.huawei.com/cn/support/content/zh-cn00446770)：VIP/付费歌曲=**加密格式，仅 App 内+会员期内可播**；仅免费歌曲为普通 .mp3。华为音频服务「缓存音频加密，仅授权场景可播」。
- 真机日志吻合：华为音乐本地推送（/upnp/service/local/<会话>/N.mp3）字节流**非合法 MP3**（read_ID3_Header Syncword not found 反复）、缓冲 5→21→0K 抖动=解码器当垃圾耗掉；QQ 音乐在线推=CDN 标准 MP3=同设备正确出声。
- **结论：加密内容任何第三方渲染器都解不了（官方版权设计），不是设备解码缺陷**。

**设备侧真实缺陷（P0，互审修订版）**：解不了的内容会「假装播放」——现有 decode-fail 探针只覆盖 isRunning=false；PCM 看门狗有 s_pcmArmed 前置（**零 PCM 开局=看门狗盲区**，且 s_playMs 与 PCM 无关照常前进、终态 evt_eof 还会伪装「完整播完 OK」）。修：ext 会话「无 PCM 保持窗探针」——判据 `s_extArmed && !s_paused && isRunning && !s_pcmArmed` **连续保持 >8s** → extStopFull(DECODE_FAIL) → TransportState=STOPPED + TransportStatus=ERROR_OCCURRED（精确映射，App 显式报错）。互审两处关键修订：①判据禁用 s_lastPcmMs==0（该变量从不复位，第二次推送起永久失效）——用 !s_pcmArmed（doPlay 复位/首 PCM 置位=本会话零 PCM 口径）；②一次性窗口改连续保持窗（一次性窗在「暂停>5s 续播」时必误杀——恢复分支复位 s_pcmArmed+PCM 异步投递+同圈探针执行）。与 decode-fail 探针（!isRunning/800ms）构成完备互斥分区。

**GENA 生命周期收口（2.23.142 #5）**：SUBSCRIBE 新订/续订统一刷新 s_cbAt；tick 过期清理（40min=1800s 宣告+漂移）；UNSUBSCRIBE/stop 清槽。

**判定流程**：2.23.140+ 推华为本地文件 → 串口 `resp CT:`（v2-22 探针）+ ≤8s `ext stop (no-pcm, reason=4, buf=NK)`（buf>0=有流无声/加密；buf=0=真断供）→ 手机端显式报错。CT 对照表：audio/x-m4a|flac=CT 与内容矛盾再修解码路径；application/octet-stream|text/html=加密/拒绝直连实锤，文档记录「华为音乐 VIP/缓存内容不可投」。

**用户指引（互审 P1 条件式修订；https 已于 2.23.142 放开——③的 https 限制解除）**：①华为音乐 VIP/缓存歌曲因版权加密不可投任何第三方渲染器（官方口径）②本地标准 mp3/flac 用 BubbleUPnP 推（其代理服务标准 HTTP）③华为音乐**在线歌曲**推送（CDN 直链 http/https 均可）④免费下载的 mp3。

**用户指引（附录 A 增补）**：华为音乐 VIP/缓存歌曲因版权加密不可投任何第三方渲染器（官方口径）；可用路径=①华为音乐**在线歌曲**推送（CDN http 直链）②本地标准 mp3/flac 用 BubbleUPnP 推（其代理服务标准 HTTP）③免费下载的 mp3。

### 12.6 互审记录

**第 1 轮（opt-review-ds4pro 密钥过期 → general-purpose 代审，2026-10-18）：FAIL → 意见全吸收后实施（2.23.138）。**

- **P0-1 归因被推翻（本方案最大错误）**：§12.1 原判「运行期越界写者踩堆」错。真凶=**stop() 内 135 初版遗留裸 free(s_ssdp)/free(s_http) 未删，free_ctx() 二次 free 同块=确定性 double-free**（块头被 multi_heap 改写成空闲链表指针 0x3fcb4e4c=double-free 标准签名；「两次同模式一关就炸」全自洽；135 从未活到 stop 因投送先炸，136 才首次触达）。取证回溯含 free_ctx 帧恰是双 free 签名而非越界写者证据——审查员用我自己的证据反证了我的假说。
- **P0-2 方案完全遗漏**：getHeader 行首锚定 `p[-2]=='\n'` 笔误（应为 p[-1]，同仓 dlna_ssdp.c hdrVal 自证）→ SOAPACTION/CONTENT-LENGTH 恒提取失败 → **137 的引号修复到不了执行路径，烧上去投送照样断**；CONTENT-LENGTH 恒 0=body 永不等收齐=大 DIDL 截断。gcc 复刻实证三形态全失配。
- **P0-3**：CONTENT-LENGTH 失效使 137 的 8K 放宽被架空。
- **P1**：start() 四处错误路径同模式双 free；zombie「50ms 必退」无上界证明；srv 收尾自焚顺序须写死（byebye→close×2→SetHandler(NULL)→free_ctx→ctxFreed→vTaskDelete）；canary「块首尾填魔数」与结构体事实冲突（块首=sock/listenFd，块尾=resp.body 满写即误报）→ 改结构体内置 magic 字段+scratch wrapper。
- **P2 吸收**：s_stopping 降级为防御性哨兵（LVGL 单任务无并发）；s_taskExited/s_ctxFreed 改 std::atomic 统一口径；等旗 100→50ms 缩冻结窗；sendResponse 截断头整包弃发；inner 栈数组与 scratch 指针同名遮蔽=非缺陷但改口径防误改（复核通过项清单在案）。
- **实施期复现器再抓一坑**：dlnaHeaderFind 首版候选发现用 strstr（区分大小写）→ 大写 HOST 查 Host 漏——改为逐字符 ci 扫描+行首锚，独立复现器三路验证过。
- 通过项独立复核：scratch 四分区边界、unescape 原地安全、FindTag close[80]、sendDrain deadline、NetRadio ext 侧（extStopFull 无堆写/旁路槽互斥/extDurSec 锁内）。
- 落地：2.23.138——唯一焚毁路径 free_ctx（srv 自焚单写者）+stop 只等 ctxFreed（超时 zombie 由 start 清扫+确认死）+canary 三块+getHeader 提纯 dlnaHeaderFind 入 native 测面（端到端 CRLF 用例锁规范形态）。


## 附录 A 真机验收手册（烧录后执行）

1. 开机日志核对 `[Dlna] init`、`[Dlna] start ok port=49152`（ELF sha256 对账——设备停在旧版白测成规）。
2. A1~A8 场景表逐条过；BubbleUPnP 路径：应用内「渲染器」列表选本机 → 播本地音乐。
3. 无 Content-Length/带 ICY 的推送源（部分 DLNA 服务器/电台直链）：播完行为依赖 decode-fail 探针兜底（P1-2），如表现异常属已知边界（D4 挂账）。
4. 拔网重连/手机切 WiFi 后 10s 内 M-SEARCH 重新可发现（IP 变化 republish 生效）；路由器开 AP 隔离则不可发现（R8 属网络环境非设备故障，热点直连可交叉验证）。
5. 长稳后核对 `[Dlna] stop memory` 对账行（触发方式：页内关开关或 60s 宽限期到）。
6. 睡眠定时到点停 DLNA 进深睡；OTA 自动升级期间推送会被停止（期望行为）。
