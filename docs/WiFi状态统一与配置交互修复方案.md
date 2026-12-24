# WiFi 状态统一与配置交互修复方案（v1.1，v2.23.197 交付）

> 2026-10-24。用户五问题合集：①设备配置页短按退出失效 ②「设为优先」不触发连接
> ③WiFi 设置缺「连接信息」④WiFi 图标三态语义混乱 ⑤网收播放中主菜单图标灰。
> 基线 v2.23.193（aa66d1f）；交付版本 v2.23.197（194~196 被外部会话占用，其
> NetRadio M-A v2 随树合流收编、本会话固件实测含此改动）。
> v1.1：吸收互审（opt-review-sol）4P0+7P1+3P2，见 §7 处置表；用户明示全链授权
> 「开工→自测（真机）→过→发 beta」（AGENTS 出图确认门由本次指令豁免）。

## §8 实现状态与验收记录（2026-10-24 定稿）

**全部五修已实施并验收，OTA beta 已发。**过程中新增两项方案外发现与修复：
1. **单凭据仓行 0 隐性 bug**（真机点亮）：savednet `onNetRow` 判式 `s_rowN>2` 在
   n=1（行表=[网络,返回]）把行 0 误判空仓提示行=短按无动作——旧「idx0 静默」
   语义掩盖，新功能行 0=触发连接依赖行 0 可达而暴露。改按 `wifiStoreCount()`
   判定；sim 场景 `setsaved1` 固化回归锚。
2. **真机测试方法论教训（记档）**：设置页 `moveFocus` 为回绕式（`%s_rowN`），
   「旋 N 格钳位」假设无效；串口驱动确定性导航的正确姿势=从不点返回行（
   s_retSettings/s_retWifi 恒 -1）→ 每次 A5/J3 焦点恒 0。

**验收矩阵**：
- native 372 绿；双 sim 重编（build_sim.py + build_sim_win.py）。
- sim 像素断言 18/18（tools/_wconn_scene_check.py）：三 位面×三态、连接信息页
  两态、优先连接 toast 链、清除武装行宽比、单凭据场景。
- 真机（COM38，实机=用户设备，DLNA 常驻侦听态）：
  T1a 配网 AP up（My4732Radio-0468）/T1b 短按退出生效/T1c 长按退出生效 ✓；
  T2 kick→`ok ip=192.168.68.211 hwm=2732`（任务栈水位健康）/T2b busy 拒收
  （`owner=NETRADIO nrIdle=0` 理由完整）✓；T3 连接信息页值列 491px ✓；
  T4 DLNA 侦听经配网 AP 模式双重打断后自愈（`dl=listen`+SSDP 应答 M-SEARCH，
  无洪泛）✓；T5 菜单图标绿 64px ×3 轮重进稳定（s_wifiSig 幽灵灰修复实证）✓；
  全程零 panic。真机换凭据全路径（双凭据切换）受设备单凭据限制未实测，逻辑
  由 netSvcConnect 同款序列+sim 覆盖，待用户添加第二网络后观察。
- FM 页完整视图三态由 sim 断言覆盖；真机设备常用 §31 简约视图（全屏面板无
  顶栏图标，设计使然非缺陷）。

---

## §9 图标档位迭代档案（v2.23.198，用户四轮拍板）

197 交付后用户提出「数字角标不直观，应用点+弧线档位」，四轮迭代：
1. Material Icons 经典版（实心扇形）→ 用户否「效果不好；有没有分弧线的」；
2. Bootstrap 档位弧 + FA 满格（家族缺关态形）→ 用户否「为什么两种字体」；
3. Remix Icon 单字体四态齐→ sim 链接数据不落地（exe 无新 cmap，排查无果挂账），用户否「别折腾了」；
4. 定稿=自绘 16x16 A8 掩膜 C 数组（DSEG7 先例）：点+1/2/3 弧描边风格，关=满格+斜杠灰，
   未连=满格暗青+红!角标，已连=绿弧；掩膜由 tools/_wifi_mask_gen.py 生成与预览同源；
   组件=UiTheme uiWifiIconCreate/Draw（canvas 16x16，双槽缓冲轮替），三位面统一接入。

**教训记档**：①lv_font_conv 产物在 sim 链接中数据不落地的根因未查明（符号在/数据全/链接行干净但 exe 无新 cmap）——后续若再动 sim 字体必须先用二进制扫描法验证数据真正入 exe；②场景名禁用前缀歧义（mmwifi* 撞 mmN 解析）；③构建 rc 必须程序化核对，禁 `| tail -1` 假像（本战役两次被假 OK 误导）。

---

## §1 修复①：三特殊页拨轮中键被吞（P0 回归，3afe5d3 引入）

**根因**（已查证）：`app_ui_handle_event`（lib/AppUI/AppUI.cpp:116-132）把拨轮中键
（键4）三手势改为先查绑定表；`wifiProvPage`（lib/WifiProvUI/WifiProvUI.cpp:257）等
三特殊页未设 `keyLock`，出厂透传值 `KA_D_CLICK` 经 `execKeyAction` 被
`pageBlocksKeys`（AppUI.cpp:199-222）第一行拦截静默吞掉 → 页面收不到 CLICK/LONG。
实际波及：**配网页短按/长按退出、OTA 进度页终态短按返回**（SettingsUI.cpp:2530
`otaprog_on_event` 用 DIAL_CLICK）。**开机动画不受影响**（互审 P2-2：其跳过走
`DIAL_PRESS_DOWN`，不经键4 重映射——keyLock=1 对 bootPage 保留为键1-3 输入锁的
显式化，行为等价）。

**改法**：三个页定义补 `keyLock=1`（SettingsUI.cpp:3044 按键设置三级页先例）：
`WifiProvUI.cpp:257`、`BootAnim.cpp:310`、`SettingsUI.cpp:3053`。
keyLock 语义（AppUI.cpp:122/276）：键4 原生拨轮语义直达页面 + 键1-3 全吞——与
`pageBlocksKeys` 对这三页既有意图完全重合，净效果=只恢复拨轮，键1-3 行为不变。
`pageBlocksKeys` 名单保留不动。

**验收**：配网页短按/长按均退出；OTA 终态页短按返回；键1-3 仍无动作。

---

## §2 修复②：「设为优先」触发连接并回显结果/IP

### §2.1 新模块 lib/WifiConn（固件专属，不进 sim/native 源表）

```c
typedef enum { WIFICONN_IDLE=0, WIFICONN_CONNECTING, WIFICONN_OK, WIFICONN_FAIL } WifiConnPhase;

typedef struct {
    bool up; char ssid[33];
    char ip[16], mask[16], gw[16], dns1[16], dns2[16];
    int8_t rssi; uint8_t channel; uint8_t level;   /* level 同三档口径，未连=0 */
} WifiLinkInfo;
void wifiLinkInfo(WifiLinkInfo *out);

bool wifiPrioKick(void);                    /* 受理见下 */
WifiConnPhase wifiPrioPhase(void);
void wifiPrioResultIp(char *buf, size_t n);
```

**归属与竞态（互审 P0-1/P0-2 收口）**：
- kick 在 **LVGL 上下文内同步完成「查门 + 收 owner + 置 CONNECTING**」（检查与
  收权零窗口，同线程无让出）：门过 → `g_wifiOwner=WIFI_OWNER_SETTING`（枚举尾追，
  RAM volatile 不落盘）→ phase=CONNECTING → give 信号量 → 返回 true。
  其余任务侧写点（网收覆写/netSvc 先查后收）对 SETTING 的既有语义=把他方当
  「有人持有」，不新增 CAS 全局重构（超出本期战场，记 §7 处置）。
- 任务体只在 **结算时且 owner 仍==SETTING** 才动作：OK/FAIL 置相位；FAIL 才
  `WiFi.disconnect(false,true)` 止损；owner 归还 NONE。**中途 owner 被抢**
  （如用户进网收页触发覆写）→ 只置 FAIL 结束自身，**不断网、不碰 owner**
  （那是新 owner 的资产，WifiCreds.h:6 生命周期原则）。
- 相位/IP 跨任务契约（互审 P1-3）：互斥锁护快照；先写 IP 后发相位；kick 受理时
  锁内清旧 IP+置 CONNECTING。

**kick 受理门**（任一命中即拒，返回 false → 调用方 toast「网络被占用，稍后再试」）：
```
wifiPrioPhase()==CONNECTING            → 返回 true（在途合并，不重复起）
g_wifiOwner != WIFI_OWNER_NONE
|| ota_busy()
|| cast_airplay_session_active() || cast_dlna_session_active()
|| !netradio_wifi_idle() || !weather_wifi_idle()
```
推送 enabled 仅空闲侦听（无 STREAMING 会话）→ 允许换网（终极目标常驻态恒拒会让
功能永久不可用）；窗口期防护见 §2.3。

**任务形态**：常驻单任务惰性创建；`static StackType_t s_stack[4096] __attribute__
((aligned(16)))`（Xtensa=uint8 字节数组不除4，§7.13.7 P0-1）+ StaticTask_t +
静态二值信号量，`xTaskCreateStaticPinnedToCore(core0)`；每轮结算打
`uxTaskGetStackHighWaterMark`（互审 P1-4）。

**任务体流程**（复用 netSvcConnect 教训，main.cpp:890-923）：
1. 内部堆水位门 ≥25000（§7.30⑤ 同款），不足→FAIL `low mem`（owner 归还）。
2. 已连同一 SSID（`WiFi.SSID()==仓[0] SSID && WL_CONNECTED`；未连时 SSID() 返回
   空串不误判）→ 直取 IP 判 OK。
3. 否则 `WiFi.disconnect(false,true)`+150ms 落地（main.cpp:897 铁证）→
   `WiFi.mode(WIFI_STA)`+`WiFi.setSleep(false)` → `WiFi.begin(idx0)`（空密码单参）
   → ≤12s 轮询 200ms，owner 被抢→FAIL `owner lost`（§2.1 竞态规则）。
4. 串口锚：`[wificonn] kick/merge/ok ip=/fail:<reason>/busy(owner=%d)/hwm=<n>`。

### §2.2 设备端 UI（savedNetPage）

短按网络行（含 idx0——「已优先静默」旧定案被本需求取代）：
```
idx!=0: wifiStoreTop(idx) 失败→toast「操作失败」终止（互审 P1-5）；成功→kick
idx==0: kick（本就优先，只触发连接）
kick true  → toast「正在连接…」+ 300ms 轮询 timer（SettingsUI timer-owner 范式：
             s_prioPoll/s_prioPollOwner，共享 page_delete_cb 归属校验清理，互审 P0-4）
             phase!=CONNECTING → OK:toast「已连接 <IP>」/ FAIL:toast「连接失败」→ 停表
kick false → toast「已设为优先（网络占用中）」（置顶动作仍完成）
```
连接在后台任务完成；用户离页 timer 随页删，仅结果 toast 不再弹（可接受）。

### §2.3 推送窗口期防护（互审 P0-3 收口——实证驱动，不做投机手术）

SETTING 窗口期（典型 3~8s）内三处避让（跟随既有模式各 +3 行）：
- `castWifiEnsure`（CastService.cpp:724）：`g_wifiOwner==WIFI_OWNER_SETTING → return
  false`（防 begin 对撞，与 PROV/OTA 避让同列）。
- `castAdmitAp/castAdmitDl`（:556/:593）：同判据早拒+日志（防换网半程受理新会话）。

换网后控制面自愈（mDNS 重宣告/SSDP LOCATION）依赖 esp-mdns/netif 事件自愈 + cast
tick；**不做自动协议重启**（同值 `cast_set_push_proto` 不触发重建、跨值切换=NVS 写+
全栈重启，代价与风险不成比例）。以真机 T4 为发布门：换网后设备侧核验 RTSP 监听
存活/无 cast 异常洪泛；iPhone 端发现性为人工项随 beta 附注。若 T4 实证死亡，再
追加手术（记档）。

### §2.4 已知边界（记档不处理）

- netSvc 尾随关网：无人持网时下轮心跳收尾按既有模型关网（图标回灰）——既有语义。
- 门户 `/api/wifi/top` 维持纯重排（配网会话 owner==PROV，自有连接闭环）。

---

## §3 修复③：WiFi 设置新增「连接信息」三级页

- 行表（SettingsUI.cpp:1452）4→5 行：`扫码配网/已保存的网络/连接信息/清除WiFi配置/
  返回`；`ROW_B_CLEAR 2→3`、新增 `ROW_B_INFO 2`；返回焦点链同步。
- 新页 `wifiInfoPage`（savedNetPage 同款骨架）：8 行 `网络名/IP地址/子网掩码/网关/
  主DNS/备DNS/信号/返回`；值列 28B 槽，SSID 走 wstoreClipUtf8 防劈（互审 P1-5）；
  1s 轮询 `wifiLinkInfo()`（s_linkPoll/s_linkPollOwner 同范式）；未连值列 `--`、
  网络名 `（未连接）`；短按=返回、长按=回主页。
- `SettingsUI.h` 补 `extern const AppPage wifiInfoPage`；`library.json` 依赖补
  `WifiConn`（互审 P1-5 构建面）。
- sim 桩：`sim/wifi_prov_stub.cpp` 增同签名假体 + `uiSimSetWifiLink(...)` /
  `uiSimSetWifiPrio(phase,ip)` 注入钩子。

---

## §4 修复④⑤：WiFi 图标三态统一 + 主菜单缓存 bug

### §4.1 三态语义（用户定案）

| 态 | 判据（唯一口径 `uiWifiStateGlobal()`） | 裸图标（主菜单） | 色块（FM/网收列表顶栏） |
|---|---|---|---|
| 关 | `getMode()==WIFI_MODE_NULL` | `uiHexDim` 灰，无角标 | 块底 `LED_OFF_COL`，图标 bg 色，无角标 |
| 开未连 | STA 且未连 | `uiHexDataDim` + 红底白字「!」角标 | 块底 `uiHexDataDim`，图标 bg 色，「!」同左 |
| 已连 | `WL_CONNECTED` | `UI_OK` 绿 + 黑底白字强度角标 | 块底 `UI_OK`，图标 bg 色，强度角标同左 |

**修 `uiWifiLevelGlobal()` 既有 bug**（互审 P1-1）：现 `rssi<=0→0` 把一切合法负
dBm 判 0 档（角标永不显示）；改 `rssi>=0→0`（0/正=无效哨兵），负值走 -60/-70 三档。

### §4.2 三处刷新点

1. **主菜单**（MainMenu.cpp:258-283）：三态色映射+分态角标（红底「!」/黑底档位）；
   **`menu_create` 补 `s_wifiSig=0xFF`**（对齐 :467 s_chipSig）+ `s_wifiLbl` 创建时
   设初始色（双保险，根治问题⑤幽灵灰）。
2. **FM 页**（RadioUI.cpp:1873-1927）：判据换 `uiWifiStateGlobal/uiWifiLevelGlobal`；
   **缓存签名 state*8+level**（互审 P1-2，在线强度变化可刷）；块底/图标/角标三件套
   recolor；AP 分支保留+注释「全局口径不可达」（互审 P2-2）。
3. **网收列表页**（NetRadioUI.cpp:561-575）：同款。播放页无 WiFi 图标、NET/ERR 块
   为会话语义，不动。会话口径 `NW_*` 保留业务语义位（NET 块/文案/预取门）。

各页 500ms 级轮询 + 直读 WiFi.status()，统一口径后天然同步。

### §4.3 sim 侧

- wifi/wifi2/wifi4、netwifi_off 等图标场景改注入 `uiSimSetWifiGlobal`（radio_stub
  :205 桩现成）；新增 `wifiinfo`（连接信息页两态）、`savednet_conn`（连接 toast/
  结果态）、`icon3` 系（三态 × 主菜单/FM/网收列表对照）。

---

## §5 字体 / 测试 / 版本 / 发版

- 字体：`check_font_chars.py --fix` **独立跑**（互审 P2-3：--fix 成功并入仍退 1，
  禁与 gen_fonts.sh 用 && 串联）→ `bash tools/gen_fonts.sh` → 覆盖率复查。
- native：现有用例全绿回归（WifiConn 固件专属不进 native；其状态机以真机 T 矩阵
  覆盖——互审 P1-6 部分采纳，处置记 §7）。
- 双 sim：`build_sim.py` + `build_sim_win.py` 均重编（纪律），出图随交付。
- `pio run`（`env -u MSYSTEM`）核对 RAM%/BSS 增量（新增静态栈 4K+TCB）。
- 版本 `FW_VERSION_PATCH 194`；`tools/.ota_notes_223194.txt`；`release_fw.py` 发
  **beta**（stable 不碰），公网 manifest 核对。
- 真机测试矩阵（串口 `'A'<页>'`/`'J'<手势>`/`'H'`/`'Q'`）：
  - T1 配网页退出（J3/J4）；OTA 终态页短按返回（若可构造）；boot 动画键1-3 仍哑。
  - T2 优先连接：非 idx0 行 J3 → toast 正在连接 → `[wificonn] ok ip=` + toast 已连接
    IP；idx0 行 J3 同验；**busy 分支×3**：网收播放中 / 天气拉数中 / OTA 在途 →
    toast 网络被占用；**重复 kick 合并**；**owner 被抢**：连接中进网收页 →
    `[wificonn] fail: owner lost` 且网收正常起播不断网。
  - T3 连接信息页：Q dump 与真值核对（SSID/IP/掩码/网关/DNS）；未连态 `--`。
  - T4 换网+推送：推送 enabled 空闲态执行 T2 → 设备侧 `[cast]` 无异常洪泛、RTSP
    监听存活；iPhone 发现性人工项记档。
  - T5 主菜单缓存回归：连接态 A8↔A1×3+，图标恒绿+档位角标在（旧版二次进页即灰）；
    配合 Q dump。附加：断网态/关态（`C` 清凭据后）图标灰、红!角标各验一次。
  - 全程 `[MEM]` 监视 + 无 panic/bootcnt 增长。

---

## §6 改动面清单

| 文件 | 改动 |
|---|---|
| lib/WifiProvUI/WifiProvUI.cpp:257 | keyLock=1 |
| lib/BootAnim/BootAnim.cpp:310 | keyLock=1（显式化，行为等价） |
| lib/SettingsUI/SettingsUI.cpp | otaProgress keyLock=1；行表 5 行；wifiInfoPage；savedNetPage 触发链；两 timer-owner |
| lib/SettingsUI/SettingsUI.h / library.json | wifiInfoPage extern；+WifiConn 依赖 |
| lib/WifiConn/（新） | WifiConn.h/.cpp + library.json |
| lib/WifiCreds/WifiCreds.h | 枚举尾追 WIFI_OWNER_SETTING |
| lib/CastSvc/CastService.cpp（:556/:593/:724） | SETTING 窗口避让×3 |
| lib/MainMenu/MainMenu.cpp | s_wifiSig 复位+初始色；三态+角标 |
| lib/RadioUI/RadioUI.cpp / RadioUiHw.h | 判据换全局+签名缓存+三态；rssi>=0 修 |
| lib/NetRadioUI/NetRadioUI.cpp | 网收列表页三态 |
| sim/wifi_prov_stub.cpp、sim/radio_stub.cpp、sim/main.cpp | 假体+钩子+场景 |
| 字体产物/gen_fonts.sh、FwVersion.h、.ota_notes_223194.txt | 字库/版本/发版 |

---

## §7 互审处置表（v1.1）

| 编号 | 处置 |
|---|---|
| P0-1 owner CAS | 采纳变体：kick 内 LVGL 同步查+收（零窗口）；全仓 CAS 重构超战场记档不做 |
| P0-2 失主清理 | 全采纳：仅 owner==SETTING 才 disconnect/归还 |
| P0-3 推送换网 | 采纳窗口避让×3；控制面重绑以 T4 实证门替代投机手术；失败再立项 |
| P0-4 timer 生命周期 | 全采纳：SettingsUI timer-owner 范式 |
| P1-1 rssi<=0 | 全采纳（既有真 bug，主菜单角标从未显示的根因之一） |
| P1-2 FM level 缓存 | 全采纳：签名 state*8+level |
| P1-3 相位契约 | 全采纳：互斥快照+先 IP 后相位 |
| P1-4 栈对齐 | 全采纳：aligned(16) 字节数组+hwm 日志 |
| P1-5 构建面/失败路径/SSID | 全采纳 |
| P1-6 native 覆盖 | 部分采纳：真机 T 矩阵扩 owner 竞争/合并/被抢/三 busy；native 纯逻辑抽取记档 |
| P1-7 确认门 | 用户本轮明示授权全链至 beta；sim 出图随交付呈上 |
| P2-1（boot 根因表述） | 采纳：§1 已修正（PRESS_DOWN 不受影响） |
| P2-2 AP 死分支 | 采纳：保留+不可达注释 |
| P2-3 --fix 退出码 | 全采纳：分步执行 |
