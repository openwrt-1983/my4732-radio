# WiFi 配网方案（扫码配网 v1）

状态：**已实施（2026-09-28），真机验收待做**（烧录与验收清单见 §11.3；烧录命令见 AGENTS.md）。
设计经 opt-review 代理复审，阻断项已全部吸收进正文，修订对照见附录 A。

实施状态速览：

| 项 | 状态 |
|---|---|
| lv_conf.h 开 LV_USE_QRCODE/LV_USE_CANVAS | ✅ |
| WifiStoreLogic.h / WifiProvLogic.h 纯逻辑 + native 双测试 | ✅ 68/68 绿（含既有回归；v1.1 后数） |
| WifiCreds NVS 凭据仓（ver=1/skip，互斥锁）+ 四消费端替换 | ✅ |
| WifiProv 任务（25ms 循环/CAS owner/事件 reason/acked 收尾） | ✅ |
| 手机配置页（gzip 2.4KB PROGMEM，gen_prov_page.py 生成，JS 语法已校验） | ✅ |
| WifiProvUI（QR 120²，sim 四状态出图核验）+ SettingsUI | ✅ |
| sim 接入（wifi_prov_stub；prov/prov_conn/prov_ok/prov_fail/settings 场景；win 键 P/S） | ✅ |
| 固件编译 | ✅ RAM 56.9% / Flash 32.6% |
| 真机验收（§11.3 11 条） | ⬜ 待烧录执行 |

与设计稿的实施差异（3 处，均已回写正文）：

1. QR 120²（非 128²）：sim 出图实测 128 压底部状态行；③ 行文案缩为「或访问 192.168.4.1」。
2. `WiFi.setCountry` 在 Arduino core 2.x 不存在 → `esp_wifi_set_country_code("CN", false)`。
3. SettingsUI 时间源用 `lv_tick_get`（sim 无 Arduino.h；与设备 millis 同源）。
   另：WifiProvUI 退出目的地改为注入式（`wifiProvUI_setExitPage`），避免 PC 模拟器拖入 MainMenu 依赖。

## 1. 背景与目标

当前 Wi-Fi 凭据硬编码在 `lib/WifiCreds/WifiCreds.h` 的 `APP_WIFI_CREDS[]`（开发者自家路由器），
`WifiCreds.h` 头注也写明"v2 设置页时并入生成管线"。产品化后设备到了用户手里没有这些凭据，
日历天气 / 网络收音机 / NTP 全部不可用。

本方案目标：

1. **扫码配网**：设备屏显二维码，手机扫码 → 加入设备热点 → 自动弹出（或手动访问）配置页 →
   选择周边 Wi-Fi 并输入密码 → 设备连网成功。全程无需在设备端逐字输入 SSID/密码。
2. **两个入口**：
   - **初次引导**：NVS 无凭据时，启动动画结束直接进入配网页（跳过后不再自动弹，见 §8.4）；
   - **设置菜单**：主菜单「设置」项从占位页变为真实设置页，内含「Wi-Fi 配置」项，随时可进。
3. **凭据入 NVS**：`APP_WIFI_CREDS` 硬编码删除，NVS 成为唯一凭据来源（最多 3 组，带去重置顶）。

非目标（本期不做）：蓝牙配网、ESP-Touch/SmartConfig、云平台绑定、配网页修改天气城市等业务配置
（业务配置走 docs/配置文件支持方案.md 的管线，互不影响）。

## 2. 总体流程

```
上电
 └─ 启动动画（BootAnim，不变，可拨轮跳过）
     └─ boot_finish → app_ui_go_home()
        home = wifiStoreCount()>0 或 已跳过 ? menuPage : wifiProvPage   ← 唯一改动点
                                    │
              ┌─────────────────────┴─────────────────────┐
              ▼ (配网页)                                   ▼ (菜单 → 设置 → Wi-Fi 配置，同页面)
   WifiProvStart()：softAP + DNS + WebServer
   屏显：二维码(内嵌热点凭据) + 热点名 + PIN + URL
              │
   手机扫码 → 加入热点 → iOS/Android 强制门户自动弹页（或浏览器访问 192.168.4.1）
              │
   配置页：异步扫描周边 AP → 列表(按信号排序) → 选网 + 输密码 → POST /api/save
              │
   设备 APSTA 下发起 STA 连接（AP 保持，15s 超时）
     ├─ 成功：凭据写 NVS(置顶) → 屏显 ✓+IP → 等手机 /api/status 确认收到"成功"
     │        （≤15s 兜底）→ 停 AP/DNS/STA → 回菜单（换信道致手机瞬断时由兜底收尾）
     └─ 失败：手机页显示原因，可重选重输；设备回到等待态
              │
   退出路径：成功 / 短按退出 / AP 等待阶段累计 5 分钟会话超时 → wifiProvStop() → 回菜单
```

## 3. 技术选型（全部零新增依赖）

| 需求 | 选型 | 依据 |
|---|---|---|
| 热点 | `WiFi.softAP()` APSTA 模式（Arduino core 自带） | 配网期间需同时收手机请求 + 试连目标 Wi-Fi |
| 强制门户 | `DNSServer` 通配解析 → 192.168.4.1 + `WebServer` 404 重定向 | iOS/Android 加入无网热点会自动探 portal 并弹页 |
| 配置页 | 单页 gzip HTML 存 PROGMEM（`server.send_P`） | 无外部资源，离线可用；预计 <8KB flash |
| 扫描 | `WiFi.scanNetworks(async=true)`，页面轮询取结果 | 阻塞式扫描 ~2s 会卡 WebServer，异步+轮询 |
| 二维码 | LVGL 9.6 自带 `lv_qrcode` 组件（canvas 实现） | 需在 lv_conf.h 增 `LV_USE_QRCODE 1` + `LV_USE_CANVAS 1`（两者现默认 0）；qrcodegen 源码随 lvgl 发行，无新依赖 |
| 凭据存储 | `Preferences.h`（NVS，core 自带） | 现有 NetRadio/Weather 已用 NVS 存台号/缓存，惯例一致 |
| QR 内容 | `WIFI:T:nopass;S:<热点名>;;`（v1.1 热点开放无密码，用户修订） | iOS11+/主流 Android 相机原生识别 → 弹"加入网络"，一键入网后 portal 自动弹出，单次扫码完成全部跳转 |
| 任务节奏 | 网络轮询 25ms / 状态机按时间判定 | `server.handleClient()` 与 `dnsServer.processNextRequest()` 必须高频轮询，门户探测响应慢会直接导致弹窗失败；状态机逻辑（超时判定等）按时间戳判定，不绑 tick 数 |

网络相关：`WiFi.setCountry("CN")`（保证 12/13 频道可见）、softAP IP 固定 192.168.4.1、
热点名 `My4732Radio-XXXX`（XXXX=MAC 后 2 字节 HEX，避免多台设备同名为"设备找不到哪台是自己的"）。

## 4. 模块划分

沿用"业务任务 + UI 轮询"既有架构（同 NetRadio/Weather：queue/快照、任务内做耗时网络操作、
UI 只读快照，符合 AGENTS.md 坑 5）。

```
lib/WifiCreds   改造：删除 APP_WIFI_CREDS 硬编码；新增 NVS 凭据仓 API（§5）；
                      WifiOwner 枚举加 WIFI_OWNER_PROV（配网任务持有 Wi-Fi 期间，
                      NTP 任务等既有仲裁逻辑自动避让）
lib/WifiProv    新增：配网业务任务（AP/DNS/WebServer/扫描/STA试连/状态机），
                      纯逻辑（QR payload 转义、热点名/PIN 生成）抽 WifiProvLogic.h（可 native 测）
lib/WifiProvUI  新增：AppPage wifiProvPage（QR + 信息 + 状态行 + 拨轮退出）
lib/SettingsUI  新增：AppPage settingsPage（设置列表：Wi-Fi 配置 / 清除 Wi-Fi 配置 / 返回）
sim/wifi_prov_stub.cpp  新增：PC 模拟器假体（脚本化扫描列表/连接成败），沿用 radio_stub 模式
```

触点改造（改动面收敛）：

- `src/main.cpp`：① setup 里 `app_ui_set_home()` 按凭据仓状态选 home；② NTP 任务从
  `APP_WIFI_CREDS[0]` 改 `wifiStoreGet(0)`，启动条件 `APP_WIFI_N>0` 改"始终启动任务、
  周期内凭据仓为空则跳过"（首次配网成功后无需重启即生效）。
- `lib/MainMenu/MainMenu.cpp`：「设置」项由 `app_ui_open_placeholder` 改 `app_ui_go(&settingsPage)`；
  「关于本机」保持占位。
- `lib/NetRadio/NetRadio.cpp`、`lib/Weather/Weather.cpp`：`APP_WIFI_CREDS[s_wifiIdx]` 逐字替换为
  `wifiStoreGet(s_wifiIdx,...)`，轮换上限 `APP_WIFI_N` 改 `wifiStoreCount()`（两处对称小改）。
- `lib/RadioUI/RadioUiHw.h`：`uiWifiCredsStored()` 改 `wifiStoreCount()>0`。
- `include/lv_conf.h`：加 `LV_USE_QRCODE 1`、`LV_USE_CANVAS 1`。
- `tools/gen_fonts.sh`：CHARS 追加新字符（清单见 §10）后重新生成字体。
- `tools/build_sim.py` / `build_sim_win.py`：源清单加 WifiProvUI/SettingsUI/WifiCreds 改造后的编译单元
  + `sim/wifi_prov_stub.cpp`（真机侧 WifiProv.cpp 不进 sim，由 stub 顶替——与 radio_stub/weather_stub 同法）。

## 5. 凭据仓（WifiCreds 改造）

> ⚠️ 本节"最多 3 组 / ssid0..2 / wifiStoreSkipSet"为设计期口径，**已过时**：现行权威=WifiCreds.h +
> WifiStoreLogic.h（容量 WSTORE_CAP=5 / ssid0..4 / wifiStoreSetSkip；设备端管理 UI 见 docs/WiFi设置与已存网络方案.md）。

NVS 命名空间 `"wificreds"`：`ver`(u8 布局版本，=1 预留迁移)、`n`(u8 数量)、`ssid0..2`/`pass0..2`(string)、
`skip`(u8 跳过标志)。RAM 持镜像，启动一次读入，写操作同步落盘（Preferences 提交即原子，掉电最多丢
最后一次写，不损旧数据）。

**凭据写入时机（复审修正）：只在 STA 实际连接成功（WL_CONNECTED + 拿到 IP）后写 NVS**，
提交（/api/save）时绝不落盘——错误密码不污染凭据仓；掉电安全由 Preferences commit 原子性保证。

```c
/* WifiCreds.h 新增 API（保留 g_wifiOwner 归属仲裁，枚举加 WIFI_OWNER_PROV） */
void   wifiStoreInit(void);                       /* setup 调一次：NVS → RAM 镜像 */
uint8_t wifiStoreCount(void);                     /* 0..3 */
bool   wifiStoreGet(uint8_t idx, char *ssid, size_t ssidCap,
                    char *pass, size_t passCap);  /* idx 从 0（最近优先） */
void   wifiStorePut(const char *ssid, const char *pass); /* 同名去重+置顶+落盘 */
void   wifiStoreClear(void);                      /* 清空含 skip 标志+落盘（回到首次引导态） */
bool   wifiStoreSkipGet(void);
void   wifiStoreSkipSet(bool skip);
```

语义与现状对齐：NetRadio/Weather 的 `s_wifiIdx` 轮换、各模块 NVS 记忆上次成功序号等机制全部不动，
只是数据源从编译期数组换成运行时仓。上限 3 组：家庭/单位/手机热点场景足够，QR/NVS 占用可控。

纯逻辑（同 SSID 去重置顶、满 3 组淘汰末位）抽 `WifiStoreLogic.h`（header-only 纯函数，参照
`RadioUI/RadioLogic.h` 先例），native 单测覆盖。

## 6. 配网任务与状态机（lib/WifiProv）

FreeRTOS 任务 `"wprov"`（栈 8KB、优先级 2）。**主循环节奏 25ms**：每圈执行
`dnsServer.processNextRequest()` + `server.handleClient()` + 状态机判定（超时用时间戳比较，
不绑圈数）；命令队列收 `START/STOP`。UI 经 `wifiProvPoll(&快照)` 读，不跨线程调 LVGL/网络。

### 6.1 状态机

```
IDLE --START(取 owner)--> AP_UP --收到合法save--> CONN(15s 超时) --WL_CONNECTED+IP--> OK_CLOSING --> IDLE
                              ▲  ▲                    │失败                                     (result=OK)
                              │  │                    └─回 AP_UP（result=FAIL，屏+手机双端显示原因）
                              │  └─ STOP / AP 等待累计 5min 会话超时 ──→ IDLE (result=STOP/TIMEOUT)
                              └─────── 失败后重选重输（状态行常驻显示原因）
```

- **phase ∈ {IDLE, AP_UP, CONN, OK_CLOSING}**；成败语义由独立字段表达，不塞进 phase：
  `result ∈ {NONE, OK, FAIL, TIMEOUT, STOP}` + `err[48]`。CONN 失败回 AP_UP 仅置
  `result=FAIL`，UI 状态行据 phase+result 组合渲染。
- **失败原因来源**：注册 Wi-Fi 事件（`WiFi.onEvent`），STA 断开 reason 映射中文——
  `AUTH_EXPIRE/AUTH_FAIL`(202/203)→密码错误、`NO_AP_FOUND`(201)→找不到该网络、其余→连接超时；
  `wifiProvStop()` 时 `WiFi.removeEvent()` 注销，防止停止后迟到回调踩野指针。
- **会话超时（复审修正）**：AP_UP 阶段（含失败重试等待）**累计 5 分钟**上限；CONN/OK_CLOSING
  各自有 15s 上限不受其影响。超时即自动 STOP——不因手机一直连着而永久开放热点。
- **owner 生命周期（复审修正）**：START 时以原子 CAS（`__atomic_compare_exchange`）做
  NONE→PROV，失败即拒绝启动；STOP 收尾顺序固定三步：**①停服务**（server.stop→dnsServer.stop）
  **→ ②关 Wi-Fi**（softAPdisconnect→mode(WIFI_OFF)）**→ ③释放 owner=NONE**，与既有"迟到断网
  掐他方会话"仲裁约定兼容。
- **快照一致性（复审修正）**：任务写 side buffer，短临界区（`taskENTER_CRITICAL`）内整块
  memcpy 进活动快照（结构 ~160B，微秒级）；`wifiProvPoll` 同样临界区整块拷出，杜绝读半截字符串。
- AP_UP 期间每圈刷 `stationNum = WiFi.softAPgetStationNum()` 供 UI 提示"手机已连上热点"。
- **OK_CLOSING 退出条件（复审修正）**：`/api/status` 返回 `ok` 且**被手机实际取走过一次**
  （服务端置 acked 标志）才主动关流；兜底 15s 强制收尾。原因：STA 连上后 softAP 可能随 STA
  换信道，手机瞬断重连期间取不到最终状态，固定 3s 不可靠。
- 扫描：页面触发 GET `/api/scan` → `scanNetworks(async)`；任务每圈 `scanComplete()` 收割
  转 JSON 缓存。AP+STA 扫描期间软 AP 短暂跳频属 ESP32 已知行为，手机会自动重连。

### 6.2 快照结构（UI 轮询用）

```c
typedef struct {
    uint8_t phase;        /* IDLE / AP_UP / CONN / OK_CLOSING */
    uint8_t result;       /* NONE / OK / FAIL / TIMEOUT / STOP */
    char apSsid[33];      /* My4732Radio-XXXX（v1.1 开放网络无密码） */
    char qrPayload[224];   /* WIFI:T:nopass;S:..;;（上限保留覆盖 WPA 分支） */
    char staSsid[33];     /* CONN/OK 时正在连的目标 */
    char staIp[16];
    char err[48];         /* FAIL 原因中文（事件 reason 映射） */
    uint8_t stationNum;   /* 已连手机数 */
} WifiProvSnap;
```

## 7. 手机端配置页（单文件 HTML，gzip 入 PROGMEM）

- 无外部资源、无框架，原生 fetch + DOM，目标 iOS Safari / Android Chrome。
- 布局：标题 → AP 列表（`/api/scan`，RSSI 降序 + 信号格 + 锁图标）→ 密码框（可切换明文）→
  「连接」；底部折叠的"其他网络"支持**手动输入 SSID**（隐藏 SSID 场景）。
- 状态轮询：连接期间每 2s GET `/api/status`；`ok` → 成功页（显示设备 IP，提示可关闭页面）；
  `fail` → 红字原因 + 回列表重选；fetch 连续失败（设备已退出）→ 提示"设备已退出配网"。
- 服务端接口：

| 方法/路径 | 作用 | 返回 |
|---|---|---|
| GET / | 配置页（gzip HTML） | text/html |
| GET /api/scan | 无进行中扫描且（无结果或结果已陈旧 >10s）才起异步扫描，否则返回缓存；页面轮询同一路径 | `{"phase":"idle/running/ready","age":s,"list":[{"s","r","l"}]}`（复审修正：轮询绝不重启扫描） |
| POST /api/save | 提交 ssid+password（JSON）。**校验**：SSID UTF-8 字节 1..32；密码 0（开放网）或 8..63 字节；请求体 >1KB 直接 413 | 合法 `{"ok":true}` / 非法 400+原因 / 超限 413 |
| GET /api/status | 连接状态轮询；返回 `ok` 时服务端置 acked（驱动 OK_CLOSING 收尾） | `{"st":"wait/conn/ok/fail","s","ip","err"}` |
| 其余全部 | onNotFound → 302 `http://192.168.4.1/` | 强制门户核心 |

- JSON 解析用已 vendor 的 `lib/ArduinoJson`（native 测试已有使用先例）。

## 8. 设备端 UI（WifiProvUI + SettingsUI）

### 8.1 配网页布局（320×170 横屏，沿用暗底琥珀配色）

```
┌────────────────────────────────────────────────────────┐
│ Wi-Fi 配置                                             │  font_cn_24 琥珀（高 ~22px）
│ ┌────────────┐   ᯤ My4732Radio-A1B2                    │  montserrat_14
│ │            │   ① 手机扫码加入热点                    │  font_cn_14
│ │ lv_qrcode  │   ② 自动弹出配置页                      │
│ │  120×120   │   ③ 或访问 192.168.4.1                  │
│ │ （开放热点  │   ④ 或访问 192.168.x.x（已联网才显示）  │  2026-10-31 局域网配置入口
│ │  无密码）   │                                        │
│ └────────────┘                                        │
│ ● 等待手机连接…                     短按退出            │  font_cn_14 状态行
└────────────────────────────────────────────────────────┘
```

- 尺寸（复审修正）：QR **120×120**（sim 出图实测 128 压底部状态行）；
- 状态行按 phase+result 渲染：等待手机连接 → 手机已连，请在手机上操作 → 正在连接 \<ssid\>… →
  ✓ 已连接 IP:192.168.x.x → ✗ 失败：\<原因\>（手机端同显，可重试）。
- QR 用 `WIFI:` 载荷；**热点开放无密码**（v1.1 用户修订：配网会话瞬态、用户主动进入、
  5 分钟上限，开放热点换取扫码零输入；安全代价见附录 B）。
- **④ 局域网配置入口**（2026-10-31 用户需求）：设备已连路由器时，起会话（`beginSession`）
  抓 STA 局域网 IP 入快照（`staIp`，此前仅配网成功后填）→ 配网页追加第 ④ 行「或访问
  \<ip\>」，与 ③ 热点路线对仗——**同一 WiFi 下的手机/电脑免连热点直达门户**（会话为
  AP_STA 双模式 STA 不断，Web 服务绑 0.0.0.0:80；仅会话存活期有效，页面可见即会话在）。
  未联网首配场景 staIp 空=④ 行不显示，页面同旧观感。右列 x 148→140 左移 8px（最长
  15 字符 IP 不出屏，sim 长值压测核验）；字体补 ④ 字形（check_font_chars --fix 并入，
  cn_14 覆盖率 OK）；sim 增 prov_lan 场景。

### 8.2 拨轮交互

- **短按**：退出配网（停 AP，回菜单）。CONN 进行中也允许（提交的连接请求作废）。
- **旋转/长按**：配网页不解释（无列表可转），长按=短按兜底退出；`关于本机` 式防呆。
- 连接成功（OK_CLOSING）屏显 ✓+IP，收尾完成（手机确认或 15s 兜底）**自动回菜单**；
  失败态常驻等待手机重试或短按退出。

### 8.3 设置页（SettingsUI，v1.1 两级结构）

主菜单「设置」进一级页；Wi-Fi 相关操作收进「Wi-Fi 设置」二级目录（用户修订：不占设置一级）。
纵向列表，拨轮语义统一（旋转移动、短按进入、长按直接回菜单）：

```
设置（一级）                      Wi-Fi 设置（二级）
  ▸ Wi-Fi 设置 → 二级页             ▸ Wi-Fi 配置        → app_ui_go(&wifiProvPage)
  ▸ 返回 → 回菜单                   ▸ 清除 Wi-Fi 配置   → 二次短按确认（3s 窗口）
                                                          → wifiStoreClear() → 顶部提示"已清除"
                                    ▸ 返回 → 回一级
```

清除后重启设备会再次进入首次引导配网（这是清除的预期语义，提示文案注明）。

### 8.4 首次引导语义

- `wifiStoreCount()==0 且 !skip` → 动画结束进配网页；**短按跳过记 skip 标志**，此后不再自动弹
  （收音机本体 FM/AM/SSB 不依赖 Wi-Fi，不应每次开机被强制配网；想配随时走设置入口）。
- 配网成功自动清 skip；`wifiStoreClear()` 连 skip 一起清。
- 开发者兜底：串口单字符命令区新增 `C`（清除凭据仓并复位，效果同设置页清除），便于无 UI 回归。

## 9. 与现有 Wi-Fi 归属仲裁的整合

- `WifiOwner` 加 `WIFI_OWNER_PROV`：配网任务 START 时取 owner（仅 NONE→PROV，被占用则页面
  状态行提示"网络被其他功能占用"并不起 AP——运行中进入配网入口前，NetRadio/Weather 均为
  页面级生命周期，离页即释放，实际冲突概率趋零，防御性处理即可）。
- NTP 任务既有仲裁（`g_wifiOwner==NONE` 才自连自断）天然兼容 PROV。
- 配网成功后不保持 STA：停栈回 IDLE 时 `WIFI_OFF`，把连接决定权交还各业务页（与现状一致，
  避免引入第四种 owner 生命周期）。

## 10. 中文字体子集

新增 UI 字符串全集（去重后并入 gen_fonts.sh CHARS；其中多数已在库中）：

> Wi-Fi 配置热点密码扫码加入自动弹出或浏览器访问手动选输等待手机连接已退出正在
> 失败重试成功清除确认再按一次将被清空返回设置网络被其他功能占用请在操作号

实施时先跑字符 diff（参照 collect_weather_chars.py 的做法把新文案归并），再
`bash tools/gen_fonts.sh` 重新生成 `font_cn_14/24`，**漏字显示方块是本项目已知坑**（AGENTS.md 坑 3）。

## 11. 测试与验收

### 11.1 native 单元测试（pio test -e native）

- `test_wifistorelogic`：去重置顶、满 3 淘汰、清空、skip 标志（WifiStoreLogic.h 纯函数）。
- `test_wifiprovlogic`：QR payload 转义（`;` `,` `:` `"` `\` 与中文 SSID）、热点名生成、
  8 位密码生成、save 入参校验（SSID UTF-8 字节 1..32 / 密码 0 或 8..63）。

### 11.2 PC 模拟器验收（先 sim 后真机，项目惯例）

- `build_sim.py` 场景出图：配网页静态布局 QR/文案/状态行出 PNG；
- `build_sim_win.py` 可交互：设置 → Wi-Fi 配置 → stub 假体回放"扫描→提交→连接成功/失败"
  全链路 UI 状态机（wifi_prov_stub 脚本化各 phase）。

### 11.3 真机验收清单（COM3 烧录流程见 AGENTS.md）

1. 清 NVS 出厂态上电 → 动画后自动进配网页，QR/热点名/PIN 正确；
2. iOS 相机扫码 → 提示加入网络 → 加入 → 自动弹配置页；Android 同路径验证；
3. 不扫码手动路径：手机 Wi-Fi 列表找到 `My4732Radio-XXXX` 输 PIN 加入 → 浏览器开 192.168.4.1；
4. 列表按信号排序、密码错 → 手机与设备屏双端显示失败 → 重输成功；
5. 成功后：设备屏 ✓+IP，NTP 顶栏时间在下次任务周期生效，天气/网收可用；
6. 隐藏 SSID 手输可连；中文名 SSID 显示与连接正常；
7. 设置 → Wi-Fi 配置二次进入；清除配置 → 重启回到首次引导；
8. 短按退出/5 分钟等待超时 → AP 确认关闭（手机 Wi-Fi 列表消失）、菜单正常；
9. 配网期间 FM/AM 收音功能不中断（音频与 Wi-Fi 共存冒烟）；
10. 连接成功瞬间的 softAP 换信道：手机短暂掉线重连后仍能看到成功页（acked/兜底收尾生效）；
11. 异常输入：超长 JSON（>1KB）返回 413 且不崩溃；超长/中文 SSID 校验拒绝；重试扫描不重启
    扫描任务；退出配网后串口无迟到 Wi-Fi 事件报错。

## 12. 风险与对策

| 风险 | 对策 |
|---|---|
| iOS/Android 门户弹窗策略差异（部分国产 ROM 不自动弹） | 屏显 URL 兜底 + 手机端"手动加入"路径进验收清单第 3 条 |
| AP+STA 扫描跳频致手机瞬断 | 手机端 fetch 失败自动重试；扫描仅在页面主动触发，不周期扫 |
| WebServer 同步栈较深 | 任务栈 8KB；`server.send_P` 发 gzip 块，避免大 buffer |
| LV_USE_CANVAS 开启的 LVGL 堆占用（QR 144² 低位深 canvas ~数 KB） | 配网页独占生命周期，进页创建离页销毁；mem_timer 已有观测钩子 |
| PIN/QR 显示但手机相机识别小屏困难（屏贴膜反光等） | PIN+手动加入路径兜底；QR 静区≥2 模块 |
| 存量设备升级后硬编码凭据失效（开发者本机需重配一次） | 一次性成本，串口 `C` 命令 + 首次引导引导完成迁移；验收清单覆盖 |

## 13. 实施步骤（复审+确认后执行）

1. lv_conf.h 开 QRCODE/CANVAS + WifiStoreLogic.h + native 两测试（纯逻辑先行，`pio test -e native` 绿）；
2. WifiCreds 改造（NVS 仓 + PROV owner）+ 三个消费端（NetRadio/Weather/main NTP/RadioUiHw）替换；
3. sim：wifi_prov_stub + WifiProvUI + SettingsUI + build_sim 脚本接入，sim 出图/交互验收；
4. WifiProv 任务（AP/DNS/WebServer/状态机）+ HTML 配置页（gzip 工具脚本 tools/gen_prov_page.py）；
5. 真机烧录按 §11.3 清单逐条验收；gen_fonts.sh 字符集更新随步骤 3 UI 定稿执行；
6. 文档收口：本方案补实施状态，AGENTS.md 项目概述同步（配网已接入、凭据 NVS 化）。

## 附录 A：复审修订记录（2026-09-28，opt-review 代理）

| # | 复审意见 | 处置 |
|---|---|---|
| 1 | 6 位 PIN 不满足 WPA2 密码下限（ESP32 softAP 8..63 字节） | 改 8 位随机数字，快照字段 apPin→apPass（§6.2/§8.1） |
| 2 | 320×170 装不下 144² QR + 标题 + 状态行 | QR 降 128²，sim 截图验收定稿（§8.1） |
| 3 | 固定 3s 关 AP 不可靠（STA 换信道手机瞬断错过 ok） | 改"手机确认 acked 或 15s 兜底"收尾（§6.1/§7/§8.2） |
| 4 | /api/scan 轮询不能反复重启扫描 | 明确缓存+陈旧判定（>10s）+idle/running/ready 语义（§7） |
| 5 | 200ms 轮询拖慢门户探测 | 主循环 25ms（handleClient/DNS 每圈），状态机按时间戳（§3/§6） |
| 6 | 状态转换与快照字段不一致 | phase 收敛 4 态，成败语义独立 result 字段（§6.1） |
| 7 | 凭据写入时机与持久化语义 | 仅 STA 连接成功后写 NVS；NVS 加 ver 键；commit 原子性说明（§5） |
| 8 | 入参校验与请求体限制 | SSID UTF-8 字节 1..32 / 密码 0 或 8..63 / >1KB 413（§7） |
| 9 | owner 获取释放原子性与停止顺序 | CAS 取 owner；停止固定"停服务→关 Wi-Fi→释放"三步（§6.1） |
| 10 | 失败原因需事件级细分、防迟到回调 | WiFi.onEvent reason 映射 + removeEvent 注销（§6.1） |
| 11 | 快照跨任务撕裂读 | side buffer + 临界区整块 memcpy 双向（§6.1） |
| 12 | 超时语义歧义 | 定义为 AP 等待阶段累计 5 分钟，CONN/OK 各自 15s（§6.1） |
| 13 | 补充测试项 | 真机清单 +2 条（换信道/异常输入），native 补校验用例（§11） |

## 附录 B：v1.1 实施后用户修订（2026-09-28，真机烧录前）

| # | 修订 | 内容与理由 |
|---|---|---|
| 1 | **取消热点密码**（用户要求） | SoftAP 改开放网络；QR 走 `WIFI:T:nopass;` 分支（`wprovBuildQrPayload` 空密码分支保留 WPA 能力）；屏上去掉密码大字行，右列提示上移；`apPass` 字段从快照删除，`wprovMakePass` 移除。**安全取舍**：配网期间同一 RF 内任何手机可连入热点并打开配置页——可接受的理由：会话仅用户主动进入时存在、AP 等待累计 5 分钟强制关闭、连上即写 NVS 的目标凭据只有本人会提交；典型家庭环境风险趋零。若未来需要收紧，恢复 WPA 分支只需在 `beginSession` 传密码。 |
| 2 | **设置改两级**（用户要求） | 「Wi-Fi 配置」「清除 Wi-Fi 配置」从设置一级收进「Wi-Fi 设置」二级目录（`wifiSettingsPage`，同模块导出）；设置一级= Wi-Fi 设置 / 返回，为后续设置项留位。长按任一页一步回菜单。 |

## 附录 C：v3.x 真机修订（2026-09-28，烧录后用户反馈驱动）

| # | 修订 | 内容与理由 |
|---|---|---|
| 1 | **去配对码**（v3，用户要求） | 二维码界面不再显示配对码（s_lblTok/s_lblTokD 删除）；门户写接口去 token/nonce（apiWriteGuard 仅保留限流+只读判定）。轻防护取舍：热点开放 + 写接口无鉴权，依赖"会话短 + 用户主动发起"边界。 |
| 2 | **成功自动收尾**（v3） | `WPROV_OK_FALLBACK_MS` 15000→3000：连接成功（OK_CLOSING 显示 IP）约 3 秒后自动 endSession 退出配网页，不再停留。 |
| 3 | **配网全程屏幕常亮**（v3.1，真机"配网黑屏"根因修复） | 根因：收音机页亮度设置可配自动熄屏（`RadioUiHw.h` → `brightness_set_autooff`，NVS `disp/autooff` 持久化）；配网时用户在手机操作无拨轮输入，超时熄屏 → 设备黑屏，拨轮一下才唤醒（易误判死机）。修复：`WifiProvUI` 轮询（250ms）打 `brightness_activity_ping()`，配网会话期间屏幕常亮。 |
| 4 | **状态文案**（v3.1） | CONN：`配置中：正在连接 <SSID> …`；OK_CLOSING：`配置成功 IP:<ip>`（绿色，约 3 秒）。 |
| 5 | **成功跳日历**（v3.1，用户要求） | 新增 `wifiProvUI_setOkPage(&weatherPage)` 注入（main.cpp）：配网成功收尾直接进日历天气页（凭据已入库，进页自动连 Wi-Fi/对时/拉天气）；首页仍复位为菜单（长按语义不变）。失败/超时/手动退出照旧回首页。sim 不注入（免拖 WeatherUI 依赖，成功同样回首页）。 |

## 附录 D：凭据持久化与网收崩溃修复（2026-09-28，真机取证）

### D.1 凭据重启丢失（"配网成功但重启又触发配网"）

**根因**（NVS 分区 dump 实证）：`WifiCreds` 全部写路径以 `wifiStoreInit` 的只读探测结果 `s_prefsOk` 为前提，而全新 NVS 上 "wificreds" 命名空间不存在 → 只读 begin 失败（启动日志 82ms `nvs_open failed: NOT_FOUND`）→ 写路径被整体跳过，且只读打开永远不建命名空间（鸡生蛋）。配网只更新 RAM 镜像：当场可用（日历能拉），重启即丢。core3 的 Preferences 每次 put 自带 nvs_commit，提交语义无问题（`radio`/`wx` 等命名空间跨重启存活为证）。

**修复**：写路径去掉 `s_prefsOk` 门槛，各自 `begin("wificreds", false)`（读写方式 nvs_open 自动创建命名空间）。

**真机闭环验证**（PC 开移动热点 2.4GHz 自证，不经手机）：门户 POST /api/save → `[wstore] put`（写盘）→ NVS dump 见 `wificreds`/`ssid0`/`pass0` 落盘 → 复位 → `[wstore] NVS 载入 1 组凭据` → 直接入菜单不再触发配网。

### D.2 网络收音机"播不了/进页死机"（配网后必现）

**根因**（串口 backtrace 实证）：配网会话（SoftAP+DHCP+DNS+WebServer）碎片化内部堆后进网收，Audio 3.4.7 首次 connecttohost 才初始化 InBuff，`xSemaphoreCreateBinary()` 返回 NULL → `xSemaphoreGive(NULL)` → queue.c:936 断言 → PANIC 重启；再进再崩 = "死机"循环。次要因素：ensureAudio 旧门槛"最大连续块 ≥32K"对 3.4.7 是误伤（库只需 ≤1KB 级 DMA 块），碎片化堆被永远挡在门外报"内存不足"。

**修复**（lib/AudioI2S PATCHES.md v2-2/v2-3）：P10 DMA_DESC_NUM 32→8（内部 DMA 64K→16K）；P11 InBuff 提前到 Audio 构造时初始化 + 信号量判空优雅失败；门槛改双指标（总空闲 ≥40K 且最大块 ≥6K）。

**真机回归**：用户流程（配网→不重启进网收）`connecttohost OK heap=11000` 无崩溃（修复前同路径断言重启）；干净堆 audio up 空闲 2860→53248；中国之声 HLS（AAC/176K）读屏确认播放中。
