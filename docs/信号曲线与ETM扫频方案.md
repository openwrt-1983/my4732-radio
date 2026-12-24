# 信号曲线与 ETM 扫频方案

> 状态：**v2 互审修订版（2026-10-01）；同日实施完成（v1.0），见附录 B/C**。v1 经互审（opt-review-ds4pro）3 P0 / 12 P1 / 8 P2 **全部采纳**后修订；互审意见原文见附录 A。
> 需求来源：用户对「RSSI 时间曲线（与搜台防噪呼应）」与「ETM 全波段扫频表（ATS Mini 同款）」两项感兴趣，指示出方案并互审。
> 参考竞品：ATS Mini（SI4732+ESP32-S3，signal plotter / ETM scanner，peterneufeld.wordpress.com）。

## 0. 一句话定位

- **功能 A 信号曲线**：全屏覆盖层，滚动显示当前频点最近约 60 秒 RSSI/SNR 历史（绿=RSSI、黄=SNR 双曲线），用于调天线指向、观察短波衰落、SSB 微调参照。
- **功能 B ETM 扫频表**：菜单一键对**当前波段**静默快扫一圈，产出「有信号频点列表」（频率+RSSI），旋转浏览、按压直达。区别于现有 AUTO 搜台（停在第一个台）与自动搜索存台（达静噪门限即存入 20 台位）——ETM 用**低门限+段合并**捕捉更多弱信号，结果独立列表、不占台位、不持久化。
- **命名边界**：本方案「ETM」= **软件顺序扫频**（网格步进+RSSI 判定+段合并），**不调用** SI473x 芯片的 ETM/SEEK 硬件指令；与芯片手册 ETM 语义无关。

## 1. 用户价值与边界

| 场景 | 用哪个 | 现有功能为何不够 |
|---|---|---|
| 天线转动时看信号涨跌 | A 曲线 | LED 条只有瞬时值，转天线时看不出趋势 |
| 短波衰落（fading）规律 | A 曲线 | 同上；衰落周期数十秒，肉眼记不住瞬时条 |
| 「现在哪个频点有节目」 | B 扫频表 | AUTO 只找到下一个强台；autoscan 门限高只存强台且占台位 |
| 波段陌生、不知从哪听起 | B 扫频表 | 扫完给全景列表，弱台也能看见 |

**明确不做**：频谱瀑布图（SI4732 模拟输出无回采链路）、扫描结果持久化/NVS（快照语义，重扫即得）、跨波段连续扫描（见 §4.4 拦截规则）。

## 2. 现状与可复用资产（行号 2026-10-01 核实，互审逐条对过）

| 资产 | 位置 | 复用方式 |
|---|---|---|
| 100ms 周期信号查询 querySignal | `lib/Radio/Radio.cpp:510`（主循环 `:1297`，100ms 节拍 `:1318`） | 曲线采样点：querySignal 临界区内顺手 push 环形缓冲 |
| 两段式扫描状态机 seekStep（30ms/步，首测+复测） | `Radio.cpp:672`（主循环调度 `:1256-1262`） | ETM 扫描复用骨架，新增记录分支（§4.1） |
| 扫描启动/收尾/静音/代际/取消 | seekStart `:627`、seekFinish `:655`、tuneReleaseEnd `:728`；v2.8 全程静音；radio_cmd_seek_cancel `:1455`；**请求代际协议=提交侧 s_seekReqGen+1、命令携带 arg1、processCommand `if (c.arg1<=s_seekCancelGen) break`（:888）** | ETM 启动**逐字对齐**该协议（§4.1，互审 P0-1） |
| 扫描进度字段 | RadioStatus.seekDone/seekTotal（`Radio.h:47-48`）——**已填充但 UI 侧零消费**（RadioUI 无任何读取；扫描中仅刻度尺蓝色提示带 `:313-327`） | ETM 进度覆盖层为**从零新增** UI（§4.5，互审 P1-2） |
| 停台判定纯函数 radioSeekStopOk | `lib/Radio/RadioLogic.h:243`（静噪档门限 14~40 dBμV && SNR≥6） | **仅继续服务 seek/autoscan**；ETM 专用 radioEtmStopOk 并列新增，两者互不串用（互审 P0-3） |
| 网格工具 | RadioLogic.h radioCandidateCount `:126` 等 | ETM 候选数=radioCandidateCount(当前波段, 当前步进) |
| 页内覆盖层先例 | **波段轮盘 uiWheel\***（RadioUI 页内动态建层，不离会话）——注意 NetRadioPlayUI 是**独立页面**先例（照做会导致 page_leave→采样停止/SI4732 掉电，互审 P1-1） | 曲线页/结果页照 uiWheel* 模式 |
| canvas 先例 | NetRadioPlayUI FFT canvas（`NetRadioPlayUI.cpp:301-313`，**缓冲直写像素**；分配失败 `if (s_fftBuf)` 兜底） | 曲线页同款直写模式；**勿用 draw 回调+invalidate**（v2.11 真机教训：partial 渲染下不可靠，RadioUI.cpp:604-606） |
| 菜单框架（14 项滚动窗口） | `lib/RadioUI/RadioUiMenu.cpp:17-18`（MI_VOL..MI_HOME，MI_N=14）；行高 25/26px | 加 MI_SIGNAL/MI_ETM → 16 项；**格数导航回归资产须同步审计**（§5，互审 P1-12） |
| LED 满度口径 | `lib/RadioUI/RadioUiPriv.h:40-41`（SNR_MAX 60 / RSSI_MAX 70） | 曲线纵轴同口径 |
| UI 刷新节拍 | RadioUI.cpp:1530 refreshTimer 200ms | 曲线页刷新挂同频 timer |
| 熄屏防误伤先例 | 配网页全程 brightness_activity_ping() 打点（WifiProvUI.cpp:140，v3.1 黑屏根因修复） | 曲线页/ETM 扫频中同样打点（互审 P1-11） |
| stub | `sim/radio_stub.cpp`（581 行；seek 模拟**刻意协议保真**：reqGen/arg1/代际全镜像，:268-273 注释） | ETM stub 同样镜像协议（§6，互审 P1-8） |

**内存现状口径**：本项目刚完成 ~49KB 内部 RAM 回收（commit 41dd814），新增静态内存必须显式记账（§7）；`lvgl_task` 栈仅 **8190B**（main.cpp:809，注释"12KB"为旧口径），UI 侧禁止大局部数组。

## 3. 功能 A：信号曲线页

### 3.1 数据链（Radio 层）

- 新增静态环形缓冲：`uint8_t s_sigRssi[SIG_N]; uint8_t s_sigSnr[SIG_N];`，`SIG_N=600`（100ms/点 × 600 = **约 60 秒窗口**；主循环 100ms 是名义节拍，bandSwitch/NVS flush 会拉长实际间隔，UI 文案写「约 60s」）。静态 .bss 合计 1200B。
- 采样点：`querySignal()` 更新快照的**同一 s_statusMutex 临界区**内写入（RSSI/SNR 夹紧 0~127 存 uint8_t，负值记 0）。**无需新定时器、无新任务**。
- **采样门**：仅 `!s_seeking && !s_poweredDown` 时写入（与主循环既有门控 `pageActive || bgPlay` 叠加：离页/后台停采）。
- **跨会话清零规则**（互审 P1-6）：`radio_cmd_page_enter()` 时清零写指针与缓冲——防止「10 分钟前的旧曲线」与本次数据无接缝粘连；**bgPlay 后台期不清**（保持后台衰落连续性），回前台重新进页时清。
- 读取 API（UI 上下文调用，**同 s_statusMutex 锁内 memcpy 并按时间序还原**为「最旧→最新」；锁内只拷贝不绘制）：

```cpp
/* Radio.h 新增 */
uint16_t radio_get_sig_history(uint8_t *rssiOut, uint8_t *snrOut, uint16_t cap);
/* 返回实际拷贝点数 n（≤cap，≤SIG_N）；rssiOut[0] 最旧、rssiOut[n-1] 最新 */
```

- 环形序还原逻辑（wr 指针→线性序）下沉为纯函数 `radioSigUnwrap()` 放 RadioLogic.h，native 可测。
- **UI 读侧缓冲一律文件级 static**（RadioUiTools.cpp 内，禁局部数组——lvgl 栈 8190B，wprov 爆栈先例）。

### 3.2 UI（RadioUI 层，新文件 `lib/RadioUI/RadioUiTools.cpp`）

- **架构（互审 P1-1 定案）**：曲线页=**RadioUI 页内覆盖层**（先例=波段轮盘 uiWheel\*：动态建层、接管拨轮、不离会话）——**全程不调 radio_cmd_page_leave**（pageActive 持续为真是采样继续的设计依赖）。新增 `UST_SIGNAL` uiUst 态接管拨轮语义。**勿照 NetRadioPlayUI 独立页面模式**（那是跨模块切页）。
- **入口**：长按全功能菜单新增「信号曲线」项（§5）→ 建 UST_SIGNAL 覆盖层。
- **布局（320×170）**：
  - 顶行 y4~y22：左侧当前频率（含波段名），右侧当前 RSSI/SNR 数字（如 `RSSI 34  SNR 18`）；
  - 曲线区 y26~y146（高 120px）：绿=RSSI（纵轴 0~RSSI_MAX 70 满度）、黄=SNR（0~SNR_MAX 60 满度），右端=最新，左向滚动；两条水平细刻度线（RSSI 25/50）做参照；
  - 底行 y150~y166：左侧「约 60s」+ 窗口内 RSSI 峰值/谷值，右侧「按压返回」。
- **渲染**：单 `lv_canvas`（CF_TRUE_COLOR 320×120，**FFT canvas 同款缓冲直写像素**；**分配失败兜底**：跳过 canvas 退化为纯数字页，互审 P2-2）；200ms 刷新节拍整幅重绘。600 点 → 320 列：相邻点合列取 max 绘制。禁 draw 回调+invalidate 模式。
- **交互**：拨轮旋转=无操作（观察页，防误触）；按压=返回主界面态。**决策点 D3**：是否把旋转用作窗长切换（60/30/15s），默认不做。
- **熄屏打点**（互审 P1-11）：覆盖层打开期间在 200ms timer 里 `brightness_activity_ping()`（60 秒观察页不能中途黑屏——配网页同类教训）。
- **边界**：SI4732 未就绪（`radio_ready()==false`）→「未就绪」占位；缓冲点数 <600 时曲线从右端向左生长；退层即销毁 canvas 与 timer。

## 4. 功能 B：ETM 扫频表

### 4.1 扫描状态机（Radio 层，复用 seekStep 骨架）

**启动协议（互审 P0-1 定案，逐字对齐 radio_cmd_seek）**：

1. `radio_cmd_etm_scan()` 提交侧：`g = s_seekReqGen + 1; s_seekReqGen.store(g);` 命令携带 `arg1 = g` 入队；
2. processCommand 的 RCMD_ETM 分支：**入口守卫** `if (c.arg1 <= s_seekCancelGen.load()) break;`（过滤滞留请求——离页/后台播放会把 cancelGen 拉平到 reqGen，:1391/:1417）；
3. 通过后 `etmStart()`：与 seekStart 相同的初始化（方向恒向上、全程静音、代际 token、进度归零、rdsClear）+ ETM 专属：结果表清零、`s_etmBand=s_band`、**`s_etmActive=true`（专用分支门）**、`s_etmState=ETM_RUN`。

> 不做这三步，首拍 `s_seekCancelGen >= s_seekReqGen` 恒真 → ETM 秒退列表恒空（v2.6「扫描第一步即取消」同类真机事故，Radio.cpp:890-892 注释在案）。

**分支门与状态清零（互审 P0-2 定案）**：

- seekStep 的 ETM 分支门用 **`s_etmActive`**（专用标志，不用对外导出的 s_etmState 枚举当控制位）；
- **ETM 态清零的唯一出口=seekFinish()**：`s_etmActive=false; s_etmState=ETM_DONE;`——seekFinish 被四条路径共用（扫完/取消/bandSwitch :754/离页 leaveFinalizeOnce :808），天然全覆盖，普通 seek/autoscan 不会被 ETM 分支劫持；
- `radio_etm_state()` 仅做 UI 可见性导出；**「ETM 与 seek/autoscan 互斥」以 seekFinish 不变式的形式成立**。

**seekStep ETM 分支（每候选点恰好一次判决，互审 P1-5 定案）**：

1. 推进候选频点、tune、读 RSQ（同现状）；
2. 首测 `radioEtmStopOk()`（低门限，§4.2）达标 → 置复测拍（两段式同构）；
3. 每个候选点收敛为**恰好一次** `radioEtmPoint()` 调用（点判决级接口，非逐拍喂入）：
   - 首测不达标 → `radioEtmPoint(false, freq, ...)`；
   - 首测达标且复测达标 → `radioEtmPoint(true, freq, 复测值)`（**值取复测拍**）；
   - 首测达标复测失败 → `radioEtmPoint(false, ..., transient=true)`（瞬态，供调试统计）；
4. 段规则：连续 **不同频点**（网格相邻）qualified=true 累积为段；段内维护 max-RSSI 代表点；失达标点触发**段闭合**：段内点数 ≥2 输出一条结果（代表频点），孤立单点丢弃；
5. **段 flush 的三条收尾路径全覆盖**（互审 P1-4）：扫完一圈（seekFinish 前）、用户取消、bandSwitch/离页打断——收尾时对未闭合段做一次 flush（同 ≥2 规则；尾段跨回卷点/起始频点首测达标的边界由 flush 兜住，native 用例覆盖）。

```cpp
/* RadioLogic.h 新增（native 可测） */
struct RadioEtmHit { uint32_t freqKhz; uint8_t rssi; uint8_t snr; };  /* 实占 8B（对齐） */
/* 点判决级：每候选点恰一次调用；返回 true=outClosed 有效（一条结果闭合产生） */
bool radioEtmPoint(bool qualified, uint32_t freqKhz, uint8_t rssi, uint8_t snr,
                   bool transient, RadioEtmHit *outClosed);
void radioEtmReset(void);                        /* etmStart 清零 */
void radioEtmFlush(RadioEtmHit *outClosed);      /* 收尾路径的未闭合段 flush */
```

### 4.2 低门限（决策点 D1；互审 P0-3 定案）

**首测与复测同用 `radioEtmStopOk()`**（radioSeekStopOk 与 radioEtmStopOk 互不串用，native 用例双向覆盖防误留严格门）：

| 模式 | 判定（首测拍与复测拍同门） | 对比：radioSeekStopOk（停台/存台） |
|---|---|---|
| FM/AM | RSSI ≥ **15 dBμV 且 SNR ≥ 3** | RSSI ≥ 静噪档 14~40 且 SNR ≥ 6 |
| SSB | RSSI ≥ **20 dBμV**（SNR 语义不适用，同现状约定） | RSSI ≥ 静噪档门限 |

低门限 + 段合并 = 「看见弱信号但不被单点噪声骗」。表中数值默认值，真机可调（常量集中定义）。

### 4.3 结果存储与 API

- 静态结果表：`RadioEtmHit s_etmHits[ETM_MAX_N]`，`ETM_MAX_N=256`（**8B×256=2048B** .bss，互审 P2-2 修正口径）；`s_etmCount`；`s_etmBand`（扫描波段，互审 P1-10）。
- **顺序**：扫描从当前频点起步单向回卷（:712-715），结果为**旋转升序**（当前频→上缘，回卷下缘→当前频）——DONE 时**插入排序为纯频率升序**（≤256 条，radioTask 内一次性，代价可忽略；互审 P1-4）。
- **换波段失效的代码级落地**（互审 P1-10）：bandSwitch 内 `s_etmCount=0; s_etmState=ETM_IDLE;`；结果页顶行波段名用 `radio_etm_band()` 导出的扫描波段，**不用 st.band**。
- 溢出策略：达上限停止记录（扫描照常走完），结果页披露「已达 256 条上限」。
- **不持久化**（不碰 NVS/FS）：重扫/换波段/重启即失效——快照语义。

```cpp
/* Radio.h 新增 */
void    radio_cmd_etm_scan(void);                     /* 扫当前波段（含 §4.4 拦截门，非阻塞） */
uint8_t radio_etm_state(void);                        /* 0=idle 1=scanning 2=done */
int     radio_etm_count(void);
uint8_t radio_etm_band(void);                         /* 结果所属波段（P1-10） */
int     radio_etm_get(RadioEtmHit *out, int cap);     /* 整表拷贝，返回条数；UI 读侧缓冲文件级 static */
```

RadioStatus **不加字段**（避免快照 ABI 牵连）：ETM 进行态=独立 API 组合判定。

### 4.4 时长、拦截与打断规则

- 每步一拍 30ms（**vTaskDelay 名义值**，不含 tune+RSQ 的 I2C 时间）；达标点额外复测一拍。**最坏逼近 60ms/点**（低门限下 MW 夜间/VHF 强段大面积复测）。**区间全部标注「待实测」**，验收含每波段实测计时（§9，互审 P2-3）：

| 波段 | 范围@步进 | 点数 | 时长（估，待实测） |
|---|---|---|---|
| VHF | 64000~108000@100k | 441 | 15~26s+ |
| MW2 | 531~1701@9k | 131 | 4~8s+ |
| SW4 | 9000~11000@10k | 201 | 6~12s+ |
| 40M | 6500~7300@10k | 81 | 3~5s+ |
| ALL | 150~30000@10k | 2986 | 拦截 |

- **BAND_ALL 拦截双层**（互审 P2-4）：`radio_cmd_etm_scan()` 内部 `band==BAND_ALL → 直接拒绝`（防绕过；UI 层另有 toast「全频段不支持扫频，请切具体波段」）。
- **扫描中打断的准确表述**（互审 P1-3，修正 v1 过度断言）：调谐槽在扫描中被**丢弃**（consumeTuneSlot `if (s_seeking) return`，:1024）；换波段/切模式经 bandSwitch **收尾扫描**（:754）；**其余参数类命令（STEP/SQUELCH/BW/GAIN/DEN/BFO）在扫描中照常生效不打断**——其中 STEP 会改走 s_stepKhz 破坏索引网格。**防御补丁（随本方案实施）**：processCommand 的 STEP/SQUELCH 分支加 `if (s_seeking) break;`（ETM 30 秒长扫面前网格被改的代价高于 seek；UI 现有交互下仅几十毫秒竞态窗口，补丁消除之）。
- **熄屏打点**（互审 P1-11）：ETM 扫频中（进度覆盖层期间）200ms timer 打 `brightness_activity_ping()`。
- 扫描期间 UI：**从零新增**进度覆盖层（§4.5）+ 文案「扫频中」；拨轮按压=取消（保留半程已闭合结果）。

### 4.5 进度覆盖层与结果列表页（RadioUiTools.cpp）

- **架构**：同曲线页=RadioUI **页内覆盖层**（uiWheel* 先例，新增 `UST_ETM` 态，不离会话、不调 page_leave）。
- **状态迁移**（互审 P1-2/P1-9）：
  - 菜单「扫频表」确认 → `radio_ready()==false` 则 toast「芯片未就绪」拒绝；`radio_etm_state()==2 && count>0` 直接进结果页；否则 `radio_cmd_etm_scan()` 进度覆盖层；
  - 进度覆盖层：`radio_etm_state()` + RadioStatus.seeking/seekDone/seekTotal 渲染进度；**取消=按压，无条件退层**（不依赖 radioTask 消费 cancelGen——未就绪等异常态也有出路）；**完成判定用 200ms timer 的边沿检测**（state 1→2 转场）切结果页；
  - 结果页：空结果显示「本波段未检出信号」+ 调低天线/位置提示；256 上限披露。
- **布局**（全屏覆盖层）：顶行=**扫描波段名（radio_etm_band()）**+「N 条」；列表区=滚动窗口 5 行（对齐全功能菜单行高 25/26px 风格）：每行「频率 + 微型 RSSI 条（8 段 LED 缩略）+ RSSI 数值」；底行=操作提示。
- **交互**：旋转=移动选择；**按压=选中行 `radio_cmd_tune(radio_etm_band(), freq)` 直达该频**（band 校验天然通过）并退层回主界面（即听即验）；**长按=重扫**（重新发起，覆盖旧结果——补齐 D4 的重扫手势，互审 P2-4）；返回主界面态经菜单键/返回路径。
- 结果生命周期（决策点 D4）：重扫覆盖；换波段即失效（bandSwitch 清表）。

## 5. 菜单与入口变更

- `RadioUiMenu.cpp` MI 枚举追加 `MI_SIGNAL, MI_ETM`（**插在 MI_EXTRA 之前**，MI_N 14→16）。**四处必改清单**（互审 P1-12）：`MI_ICONS[]`（按 index 直取，插入位置必须与枚举一致）、`menuText`、`menuValue`（扫频表项值列=上次条数，无=「—」）、`menuConfirmL1`（无此 switch 则确认落空）。
- **图标避让**（互审 P2-5）：`LV_SYMBOL_LIST`（MI_STATION 占用）、`LV_SYMBOL_EYE_OPEN`（MI_LIGHT 占用）不可用；从未占用集合选（如 `LV_SYMBOL_CHART` / `LV_SYMBOL_CLOSE` 附近家族），sim 出图时确认字形在挂载的 montserrat 内（0xE000 私有区校验，选错=空白）。
- **格数导航回归资产审计**（互审 P1-12）：菜单项数变更须同步审计——`sim/main.cpp` bgmenu 场景固定 12 格导航（:329-334，插项后第 12 格落点改变，须改格数或改锚定）；RadioUI 串口自测的固定格数断言（:1597+）一并复核修正。
- 菜单文案：「信号曲线」「扫频表」（决策点 D2）。
- **SSB patch 未载入的联动**：两功能不依赖 SSB patch（曲线任何模式可用；ETM 在 LSB/USB 照跑仅 RSSI 判定），无需 ssbReady 门。

## 6. sim / native / 字体（交付配套，一步到位）

- **native（test/test_radio_logic/）**：`radioEtmPoint/radioEtmFlush` 段合并用例——全噪声 0 条 / 孤立单点丢弃 / 连续段取峰值代表 / **复测失败切割段** / **回卷点跨段** / **尾段未闭合跨结束（flush 兜底）** / 256 上限 / radioEtmStopOk 与 radioSeekStopOk 互不串用；`radioSigUnwrap` 用例——空缓冲/半满/回卷/**page_enter 清零语义**。
- **sim 侧三件套**（互审 P1-8）：
  1. **两个 builder 源清单都加** `lib/RadioUI/RadioUiTools.cpp`（tools/build_sim.py:94-116 与 tools/build_sim_win.py:55-69 均为显式清单）；新头文件同步 `-I`；
  2. **场景在 sim/main.cpp inject() 注册**（非 build_sim.py）：`sigplot`（曲线页满缓冲）/`etmlist`（结果页 8 条假数据）/`etmscan`（进度态）/`etmcancel`（半程取消进结果页）；
  3. **stub 侧 ETM 镜像协议**（对齐 radio_stub.cpp:268-273 的协议保真原则）：reqGen 递增+arg1 守卫+状态机若干拍+cancel 覆盖全实现，仅把「拍」压缩到 2~12 拍加速出图——**不做即时假实现**（v1 的「即时产出」会令 P0-1 类协议缺陷在 sim 不可见，违背不留挂账红线）。曲线历史=正弦+伪随机噪声序列自推进。
- **sim 出图给用户过目后才烧录**（项目流程红线）。
- **字体（gen_fonts.sh）**：字符集补：`信号曲线扫频表扫中未检出条峰值谷窗口约按压返回直达波段满芯片就绪已达上限重` 等（与现有集去重）；跑脚本重生成 font_cn_14/24。

## 7. 内存与性能记账（互审 P2-2 修正口径）

| 项 | 量 | 归宿 |
|---|---|---|
| 曲线环形缓冲 RSSI+SNR | 600×2 = 1200B | Radio.cpp .bss |
| ETM 结果表（8B/条对齐） | 256×8 = **2048B** | Radio.cpp .bss |
| 合计新增常驻 | **≈3.2KB** .bss 静态（非堆） | 对 49KB 回收现状可忽略 |
| 曲线页 canvas 缓冲 | 320×120×2 ≈ 75KB | LVGL 池（PSRAM，进页分配/离页释放）；**分配失败兜底=退化纯数字页** |
| UI 读侧缓冲 | 曲线 1200B + ETM 表 2048B | RadioUiTools.cpp 文件级 static（**禁局部**，lvgl 栈 8190B） |
| CPU | 曲线重绘 200ms 一拍（核0 LVGL）；ETM=radioTask 既有 30ms 节拍增量判定分支 | — |

**音频核（核1）零触碰**。

## 8. 风险与规避

| 风险 | 规避 |
|---|---|
| ETM 启动漏请求代际协议 → 首拍自取消 | §4.1 启动协议三步逐字对齐 radio_cmd_seek；stub 镜像协议使该类缺陷 sim 可见 |
| s_etmState 残留 → 普通 seek/autoscan 被 ETM 分支劫持 | 分支门=s_etmActive 专用标志；清零唯一出口=seekFinish（四路径全覆盖）；native 用例覆盖互斥 |
| 覆盖层误走独立页面 → page_leave → 采样停/SI4732 掉电 | §3.2/§4.5 写死「页内 layer+UST 态，不调 page_leave」；uiWheel* 先例 |
| ETM 与用户调谐/换波段竞态 | 调谐槽既有丢弃路径；band/mod 经 bandSwitch 收尾；STEP/SQUELCH 补 `if (s_seeking) break;` 防御（§4.4） |
| 曲线页与 refreshTimer 双 timer 叠加 | 覆盖层独立 200ms timer+页面退层销毁；控件域隔离（波段轮盘同模式） |
| 环形缓冲跨会话旧数据粘连 | page_enter 清零规则（§3.1，bgPlay 例外） |
| 结果表换波段后按压直达静默失效 | s_etmBand 随表导出+bandSwitch 清表+结果页用扫描波段（§4.3） |
| 60s 观察页/长扫中途熄屏 | 两页 200ms 打点 brightness_activity_ping（§3.2/§4.4） |
| seekStep ETM 分支回归伤及 seek/autoscan | s_etmActive 前置门严格隔离；native 段合并用例；真机回归搜台三模式+autoscan |
| 真机 30ms/步含 I2C 是否稳定 | autoscan 现役同链路；验收含每波段实测计时（§9） |

## 9. 验收（DoD）

1. native：段合并/环形还原/门限互斥新用例全绿（`pio test -e native`）。
2. sim：sigplot/etmlist/etmscan/etmcancel 四场景出图交用户过目；sim_ui_v2 可交互走查曲线页进出+ETM 全流程（含取消）。
3. 真机（烧录前须 sim 图获用户点头；**与现存 4 批待烧（v2.15/v2.15b/v2.16/设置菜单）合并回归，本批不新增待验挂账**——互审 P2-7）：
   - 曲线页：FM 强台约 60s 观察（转动天线曲线起伏）；SSB/AM 模式进入正常；未就绪占位；按压返回；60s 不熄屏；
   - ETM：VHF 全扫结果对照 docs/电台可用性实测.md 已知台；按压直达出声；半程取消保留结果；扫频中切波段/STEP 命令无死锁无错乱；**每波段（VHF/MW2/SW4/40M）实测计时**并回填 §4.4 表；
   - 回归：普通搜台/autoscan/后台播放/音量/菜单 16 项导航无回归。
4. 收尾：gen_fonts.sh 已跑、收音机交互方案文档「实现状态」章节更新、本方案归档验收记录与实测时长。

## 10. 决策点（用户已拍板，2026-10-01）

| # | 问题 | 拍板结果 |
|---|---|---|
| D1 | ETM 低门限值 | **按默认**（FM/AM RSSI 15/SNR 3；SSB 20；常量集中真机可调） |
| D2 | 菜单项命名 | **按默认**「信号曲线」「扫频表」 |
| D3 | 曲线页旋转行为 | **窗长切换 60/30/15s 循环**（用户指定；非默认"无操作"） |
| D4 | ETM 结果生命周期 | **按默认**（重扫/换波段失效；再进先看旧结果，长按重扫） |
| D5 | 菜单位置 | **按默认**（两项插在「其他」前，第 12/13 位） |

## 附录 B：用户拍板记录（2026-10-01）

「D3 切换时长，其他同意，开始实施」——D3 改为窗长切换，其余四点按默认案，随即进入实施。

## 附录 C：实施记录（v1.0，2026-10-01）

**改动面**：`RadioLogic.h`（radioEtmStopOk/radioEtmPoint/radioEtmFlush/radioSigUnwrap 纯函数）；`Radio.h/.cpp`（曲线缓冲 600 点采样+page_enter 清零+radio_get_sig_history；ETM 命令 RCMD_ETM（reqGen/arg1 协议逐字对齐 seek）+seekStep 双分支（复测=终判、值取复测）+seekFinish 唯一收尾（flush+插入排序+DONE）+bandSwitch 清表；STEP/SQUELCH 扫描中防御 break）；`RadioUiPriv.h`（UST_SIGNAL/UST_ETM）；新文件 `RadioUiTools.cpp`（曲线页 canvas 直写+DDA 折线+列聚合+窗长切换；进度层 lv_bar；结果页 5 行滚动+RSSI 8 段微条+按压直达/长按重扫；两页 200ms 打点防熄屏；页面删除兜底清层）；`RadioUiMenu.cpp`（14→16 项+图标+值列）；`RadioUI.cpp`（事件分派+uiToolsTick+自测回绕修正）；`sim/radio_stub.cpp`（曲线 100ms 节流采样+预填钩子+ETM 协议镜像（reqGen/滞留守卫/10 拍异步/取消保结果）+换波段清表）；`sim/main.cpp`（sigplot/sigplot30/etmscan/etmlist/etmcancel 五场景+bgmenu 12→14 格审计修正）；两个 builder 源清单；`gen_fonts.sh` 字集补「限」（check_font_chars.py 自动核对 574 字全过）。

**实施期修正（文档未预见的）**：
1. **完成转场条件**：原按互审 P1-2 用「prev==1 且现==2」边沿检测——sim 压缩拍数下扫描 12 帧内完成，首个 200ms tick 直接见 state=2（prev 从 0 跳 2）→ 停在进度层。真机窄波段极快完成同理有盲区。改为 **es==2 直判**（EP_PROGRESS 态幂等防重入），真机/sim 双修。
2. **bgmenu 场景格数**：菜单 16 项后 MI_BGPLAY=14，场景固定 12 格已审计修正为 14。
3. **串口自测**：原「单次 DOWN 回绕到音量」在 14 项时代已落 MI_HOME（互审 P1-12 预判属实），修正为两次 DOWN（0→末项→0）。
4. **菜单图标占位**：CHART/GRID 不在 LVGL 9.6 内置 symbol 集，暂用 LV_SYMBOL_MINUS（信号曲线）/LV_SYMBOL_FILE（扫频表），sim 出图后可换。
5. RadioUiTools 内部数组/微条段均动态小对象+文件级 static 读缓冲（lvgl 栈 8190B 纪律）。

**验证状态（2026-10-01）**：
- native：**116/116 全绿**（含新增 test_etm_stop_ok/test_etm_point_merge/test_sig_unwrap 18 用例组）；
- 固件：pio run **SUCCESS**；
- sim：七场景出图（sigplot/sigplot30/etmscan/etmlist/etmcancel/bgmenu/menu）像素断言 **ALL PASS**（sim/out_sigtool/*.png）；
- **待用户过目 sim 图 → 点头后烧录真机验收**（与 v2.15/v2.15b/v2.16/设置菜单四批待烧合并回归）。

## 附录 D：信号页形态修订——扫频 RSSI 瀑布为主视图（2026-10-01，用户反馈）

用户看过 v1.0 曲线图后指正：「这不应该是一个瀑布图吗」——正确形态应为 **ATS Mini 式波段瀑布**：横轴=当前波段频率、纵轴=时间向下滚动、像素亮度=RSSI。v1 把"瀑布"误解为需音频回采而排除，实为**扫频 RSSI 瀑布**（无需回采，每行=波段一圈快扫）。

**v1.1 实施（同日）**：
- **Radio 层瀑布引擎**：`RCMD_WF` 命令（reqGen/arg1 协议同构）→ seekStep 连续圈模式（每点一拍 tune+RSQ，不复测不停台；圈终 commit 一行进 120 行环 `RADIO_WF_ROWS`、立即下一圈）；行环+当前行缓冲 init 时 `heap_caps_malloc` PSRAM 一次性常驻（~36.5KB，失败=功能降级）；每行 304 列（`RADIO_WF_COLS`，波段点数均匀分桶取 max）；退出=radio_cmd_seek_cancel → seekFinish 唯一出口（瀑布/ETM 共用收尾，恢复出声）；换波段清帧（频率轴变化旧行无意义）；全程静音（v2.8 机制）。
- **时长预期（真机，待实测）**：每行=点数×30ms——40M 波段 81 点≈2.4s/行；SW4≈6s；VHF@100k 441 点≈13s（FM 传播观察可用但行稀，主用例=SW/MW）。120 行环≈5 分钟~26 分钟历史。
- **UI（RadioUiTools 双视图）**：信号页默认**瀑布视图**（经典 SDR 七段调色板 黑→深蓝→蓝→青→绿→黄→白；当前频率白色竖线；顶行波段范围+每行实测耗时）；**按压切换曲线视图**（停扫恢复出声，保留 v1.0 的窗长切换/峰谷统计）；长按返回。菜单项改名「信号瀑布」（图标 LV_SYMBOL_IMAGE）。
- **实施期修正**：① UI 大缓冲（canvas 75KB/瀑布帧 36.5KB）`lv_malloc`→`malloc`——sim 下 lv_malloc 大块恒 NULL（FFT canvas 同因，播放页频谱在 sim 从未渲染的真因），真机 lv_conf=CLIB malloc（>16K 进 PSRAM）语义等价；② 一次正则删调试打印破坏 if 块（[^;]* 跨行吞噬），编译器裁决修复——**裁判=编译器原则再证**。
- **验证**：固件 SUCCESS；native 18/18；sim 九场景像素断言 ALL PASS（sigfall 六色带+白竖线全检出；sigfallplot 切曲线绿/黄曲线 OK；sigplot/sigplot30/etm*/menu/bgmenu 回归全过）。

## 附录 E：瀑布监控窗口可调（2026-10-01，用户反馈"全频谱扫太慢"）

**问题**：v1.1 瀑布固定扫当前波段全段——VHF 441 点≈13s/行，长时间黑屏不动像死机；手台式监控要的是**以当前频率为中心的窄窗快滚**。

**调研**（2026-10-01）：ATS Mini 官方手册有 Zoom Menu（瀑布频率跨度设置）；其 V4B 靠 I/Q 直采才有 192kHz 实时跨度，V1/V3 同款硬件（扫频式）公认瓶颈=频率范围扫描耗时——**缩窗即提速**。SDR 惯例：窄带监控"narrow the span to zoom in"，跨度几 kHz~几 MHz。**硬件边界**：SI4732 接收上限 108MHz，144/400MHz 手台频段物理不可达；"手台式监控"在本设备落地为 FM 盯邻频 / SW 盯米段传播的窄窗体验。

### E.1 档位（按点数定档，行时长跨波段统一）

以**进页/切档时的当前频率为中心**的对称窗口；点数→频率跨度随波段步进自适应；窗口越出波段边界时截断到边界（起点对齐网格）：

| 档 | 点数 | 行时长（≈点数×30ms） | FM@100k 跨度 | MW/SW@9-10k 跨度 |
|---|---|---|---|---|
| W0 | 25 | 0.75s | ±1.25MHz | ±112~125kHz |
| W1（默认） | 50 | 1.5s | ±2.5MHz | ±225~250kHz |
| W2 | 100 | 3s | ±5MHz | ±450~500kHz |
| W3 | 200 | 6s | ±10MHz | ±0.9~1MHz |
| W4 | 全波段 | 依波段（VHF 13s/40M 2.4s） | 64-108 | 波段全宽 |

- 档位按**点数**而非 kHz 定：行为节奏跨波段一致（用户在任何波段都能预期"下一档快/慢多少"），UI 顶行把折算后的实际频率跨度显示出来（如 `±2.5MHz`，截断时显示实际 `lo-hi`）。
- 默认 W1（1.5s/行=有流动感；窄窗语义优先）。
- **窄档下限说明**：25 点已是 I2C 转换开销与信息量的平衡点（更窄分辨率不足且行速率超刷新）。

### E.2 交互变更

- **瀑布视图旋转=切档**（原"旋转=无操作"作废）：W0↔W4 循环；切档=清帧+按新窗口重启扫频（reqGen 协议重发，与 v1.1 同路径）；顶行即时更新跨度+行耗时。
- 曲线视图旋转=窗长切换（不变，D3）；按压=视图切换、长按=返回（不变）。

### E.3 实现要点（最小侵入，复用 seekStep 网格机制）

- RCMD_WF 携带 `arg2=spanIdx`；wfStart 里 seekStart 后**覆盖三个网格变量**：`s_seekIdx=窗口起点 idx`（中心频率±跨度，radioAlignDown 对齐，边界截断）、`s_seekCount=窗口实际点数`、`s_seekStartFreq=中心频率`（退出恢复回中心）。seekStep 现有"步数≥count→wfRowCommit+重置"逻辑零改动自动适配。
- 新增 `radio_wf_window(uint32_t *loKhz, uint32_t *hiKhz)`：导出实际窗口（UI 顶行跨度显示；截断后名义档位≠实际跨度）。
- 列映射同步：瀑布 304 列=窗口网格（不再波段全宽），当前频率竖线=窗口中心列。
- stub：同款窗口逻辑；行节奏维持压缩（每 6 拍一行）。
- 防御：切档重发时若旧扫仍在跑，reqGen+1 使旧请求滞留作废（协议既有语义，无需新路径）。

### E.4 验收

- native：窗口档位→网格区间折算纯函数（radioWfWindow：中心/点数/波段→startIdx/count，含边界截断）下沉 RadioLogic.h 加用例；
- sim：sigfall 出图（W1 窄窗+顶行跨度）+sigfallw0（切 W0 后）场景；win 交互版旋转切档即时重扫；
- 真机：各档行时长实测回填 E.1 表；窄档（W0/W1）观察 I2C 占空比对 RDS/刷新无挤压（radioTask 独占，理论无争用，实测确认）。

### E.5 互审与实施记录（2026-10-01 同日完成）

**互审**（opt-review-ds4pro）：2 P0 / 5 P1 / 6 P2，**全部采纳**，结论"修订后通过"。两个 P0 均为实现路径级：
- **P0-1** 原案"覆盖 s_seekCount=窗口点数复用环绕公式"第一拍即脱窗（绝对索引 vs 全波段环绕公式的空间错配，扫到波段底永不回窗）→ 修：保留绝对索引+窗口基址环绕（radioWfNextIdx 纯函数，W4 与全波段环绕逐值等价）+相对列映射。
- **P0-2** 原案"切档=radio_cmd_waterfall 重发"被 `if (s_seeking) break` 守卫**静默丢弃**（瀑布模式 seeking 恒真）→ 修：radioTask 内**原地换窗**（wfApplyWindowLocked：不取消不重启零音频扰动；中心=会话中心 s_seekStartFreq，勿用扫描中的探头频率）。顺带修掉 uiSigToggle 快速切换的同类既有竞态（UI 侧 s_wfRestartPend 延迟重发兜底）。
- **P1-1** 列桶区间填充（窄档 25 点单点成柱=稀疏竖线阵）→ 已实施；**P1-2** 窗口导出走 s_statusMutex+首拍名义档占位；**P1-3** 竖线=窗口中心列（radio_wf_window 导出换算，弃用会扫动的 st.freqKhz 探头值）；**P1-4** stub 真镜像窗口与原地换窗（假台按绝对频率映射窗口列，窗外丢弃——换窗产生可断言像素差异；实施中实测：旧假台全被 W1 窗排出→画面黑，反向证明窗口生效）；**P1-5** 截断边界/W4 等价/单点窗口 native 用例全覆盖。
- **P2 采纳**：偶数档取整口径（startIdx=center-count/2 左偏）；窄波段档位退化（40M 波段 W2=W3=W4，顶行实际 lo-hi 兜底+注明预期）；seekDone/seekTotal 窗口语义（行内步数/窗口点数）；切档瞬时 UI 本地名义值（W 档号即时显示）；hold 旋转忽略（防连切清帧）；RCMD_SEEK/AUTOSCAN 补 s_seeking 防御；「旋/档/监/控」等字补集（顺带补 SettingsUI 存量缺字「彩」）。

**验证**：native 118/118 全绿（新增 test_wf_window/test_wf_next_idx）；固件 SUCCESS；sim 双构建 OK（含 win 交互版）；场景断言全过（sigfall W1 预填 60 行=1905 彩素 / sigfallw0 W0 自然积累 5-6 行=269 彩素 / sigfallplot 切曲线 / menu 回归）。实施期修正：wfApplyWindowLocked 定义位置（锁声明前编译错）、RADIO_WF_SPANS stub 侧定义（Radio.cpp 不进 sim）、场景帧数需 ≥2 个 refreshTimer 周期（200ms）才能看到自然积累行。

**真机预期**（待烧实测回填 E.1）：W0/W1 行 0.75/1.5s，瀑布肉眼可见滚动；VHF 全段档 W4≈13s/行维持全景语义。

## 附录 F：瀑布页体验迭代（2026-10-01 真机验收反馈四点）

**用户反馈**：①低档还是太慢，频率范围取「数倍于电台频宽」即可；②竖线不再左右移动了（v1.1 全段版有扫描移动效果，E 版按互审 P1-3 改成了固定中心线——用户要移动的）；③要显示当前扫频频率；④交互重构：单击=切档 W0-W3、双击=切换瀑布/曲线、长按=返回（不变）、**旋转=暂停扫频并把指针左右移动选频，选中即出声**（看到某频段有台→移过去听一听）。

### F.1 档位重定义（数倍于频宽，删除全段档）

电台频宽：FM≈200kHz、AM≈9-10kHz——「数倍频宽」跨波段统一落到**点数定档**（跨度=点数×步进，随波段自适应）：

| 档 | 点数 | 行时长（≈点数×30ms） | FM@100k 跨度 | MW/SW@9-10k |
|---|---|---|---|---|
| W0 | 10 | ~0.3s | ±0.5MHz（≈2.5×频宽） | ±45-50kHz |
| W1（默认） | 20 | ~0.6s | ±1.0MHz | ±90-100kHz |
| W2 | 50 | ~1.5s | ±2.5MHz | ±225-250kHz |
| W3 | 100 | ~3.0s | ±5MHz | ±450-500kHz |

- **W4 全段档删除**（全段快照职责归 ETM 扫频表；瀑布专职窄窗监控）。`RADIO_WF_SPANS={10,20,50,100}`，单击 W0↔W3 循环。
- 扫描节拍维持 30ms/点（不引入快速节拍新风险；W0 已 0.3s/行）。

### F.2 指针线与当前频率显示

- **指针线=当前扫频探头频率**（实时列跳动，恢复 v1.1 的移动效果；固定中心线删除——选频模式的指针取代其「位置参照」职责）。
- **顶行右侧显示当前扫频频率**（如 `97.42`，随扫描跳动；选频模式=选中频率）。顶行左侧=窗口范围 lo-hi；档位+跨度+行耗时挪**底行左**（`W1 ±1.0M 0.6s`）。

### F.3 交互重构（瀑布态；曲线态交互不变）

| 手势 | 瀑布态行为 |
|---|---|
| 单击 | 切档 W0→W3 循环（重启扫描=原地换窗；选频态下单击同样=切档并恢复扫描） |
| 双击 | 切换到曲线视图（曲线态单击=切回瀑布，原行为；曲线态双击=无操作） |
| 长按 | 返回主界面（不变） |
| 旋转 | **选频模式**：进入即暂停扫频、从窗口中心频率出声；每格=指针移动一个网格点并 tune 出声；移动到窗口边缘可继续越出（跟随扩展窗口？**否——边界即停**，窗口中心不变，简单可预期） |

**选频模式实现（Radio 层）**：
- 新命令 `RCMD_WF_SEL`（arg0=0 进入选频/±1 移动一格）：radioTask 内置 `s_wfPause` 标志——
  - **进入**：s_wfPause=true；tune 到窗口中心频率；`s_tuneMuted=false` 恢复出声；**同步 s_seekStartFreq=选中频率**（退出/取消的恢复点=最后选中，不跳回进页中心）；
  - **移动**：tune 选中频率±步进（窗口网格内夹紧）；s_seekStartFreq 跟随；
  - 主循环第 5 步改 `if (s_seeking && !s_wfPause)`——暂停期走出扫描分支，正常 100ms 节拍跑 querySignal/RDS（选频听 FM 台时 RDS 照常）；s_seeking 保持 true（窗口状态/代际原样保留，恢复零重建）；
  - **恢复**（单击切档=原地换窗路径）：wfApplyWindowLocked 头部清 s_wfPause + s_tuneMuted=true（回到扫描静音）；
  - **退出**（长按/双击/离页）：走既有 cancel→seekFinish——finalFreq=s_seekStartFreq=最后选中频率，出声保留（听音无缝）；
  - 旋转的 HOLD 忽略（防连移）。
- 选频期间帧数据冻结（无 commit）自然成立（暂停不扫）。

### F.4 UI/文案/字体

- radioOnEvent 的 UST_SIGNAL 分派重写：CLICK=uiSigSpan()（切档）、DOUBLE_CLICK=uiSigToggle()（切曲线）、LONG=uiSigClose()、旋转（非 hold）=uiSigSelect(dir)（进入/移动选频）。
- 底行提示随态：扫描中=`单击切档 双击曲线`；选频中=`旋转选频 单击切档`；新增字：`选、频、听`等走 check_font_chars 补集。
- 曲线视图交互全部不变（旋转=窗长 60/30/15s、单击=切回瀑布）。

### F.5 验收

- native：窗口纯函数随档位表更新用例（10/20/50/100；W4 删除）；
- sim：sigfall（W1 新档出图：顶行当前频率+底行档位）、sigselfsel（旋转进入选频：指针停在中心+顶行频率=中心+出声路径）、sigselmove（选频移动两格）、sigfallw0（单击切 W0）场景；win 交互版全手势走查；
- 真机：W0 行速≈0.3s 体感；指针移动流畅；选频出声/返回保持听音；各档行时长回填 F.1。

### F.7 实施记录（2026-10-01 v1.2）

**改动面**：Radio.h/.cpp（档位表 4 档 {10,20,50,100}；seekCancelled() 共用；主循环暂停分支（取消评估+100ms 节拍）；RCMD_WF_SEL（协议三步+状态门+窗口夹紧+伴生状态 rdsClear/presetIdx/lastUserTuneMs）；wfApplyWindowLocked 恢复静音顺序+同窗保帧；seekFinish 清 pause；采样门含暂停；RCMD_ETM 防御）；RadioUiTools（uiSigClick/uiSigRotate(dir,n) 重构；指针线=探头频率分桶列；顶行当前扫频频率（radioFreqToDisplay 单源）；底行 W 档+跨度+实测行耗时；hint 文件级随态；restartPend 2s 超时；sigRedraw 因切片误删重写复原）；RadioUI 分派（单击/双击/长按/旋转新语义）；stub（g_wfLoIdx 环绕推进 g.freqKhz=指针可见、SEL 镜像、pause 语义、4 档表）；场景 sigfallw0（单击切档）/sigselfsel/sigselmove（SEL 帧延迟注入）/sigfallcancel（P0-1 回归）。

**验证**：native 118/118；固件 SUCCESS；sim 断言全过（W1 色带 2600 像素、单击切 W2 色带 327、选频白线 160=理论中心列、移动 2 格右移 30 列=每格 15 列与 304/20 数学吻合、选频态长按退出不死锁 4568 白像素回主界面）。**stub 实施期修正**：环绕推进 loIdx 参数误传探头自身（越窗后指针消失）——真机不受影响（Radio.cpp 用 s_wfLoIdx 正确），sim 侧修正。

### F.6 互审修订（opt-review-ds4pro，1P0/4P1/8P2 全采纳，2026-10-01）

- **P0-1（实施前必修）**：暂停态下 seekStep 不跑→cancelGen 判定无人评估→长按/双击退出死锁（s_seeking 永真、调谐全丢）。修：抽 `seekCancelled()` 共用；主循环暂停分支 `if (seekCancelled()) seekFinish(s_seekStartFreq)` 且**不 continue**（100ms 节拍跑 querySignal/RDS）。F.3"退出走既有 cancel"对长按/双击的原断言作废。
- **P1-1** 音频翻转锁纪律：进入/移动选频的出声=复用 `tuneReleaseEnd()`（代际校验+amp 屏障分支，顺序=tune(静音)→RSQ→锁内解静音）；恢复扫描=wfApplyWindowLocked 头部锁内先静音再清 pause；seekFinish 补 `s_wfPause=false`。
- **P1-2** RCMD_WF_SEL 三步协议+状态门（进入需扫描中未暂停、移动需已暂停）；移动=绝对索引夹紧窗口+多格一次到位；首格仅进入不移动。
- **P1-3** stub 逐字镜像：SEL/暂停取消语义/扫描拍进推进 g.freqKhz（指针线 sim 可见）。
- **P1-4** 采样门采纳 a：`(!s_seeking || s_wfPause) && !s_poweredDown`（暂停=频率固定，采样有意义）。
- **P2 全采纳**：W4 删除连带清单；指针列与列桶同分桶式（偏差≈1 桶内）；单击 250ms 确认延迟与三连击权衡注明；hint 文件级 static 随态；UI 选频态走 `radio_wf_paused()` 单源（本地标志删）；restartPend 加 2s 超时；**单击恢复=recenter（以最后选中为新窗心，写明防"画面跳走"误报 bug）**；同窗恢复保帧；SEL tune 补 rdsClear/presetIdx/lastUserTuneMs；RCMD_ETM 补 s_seeking 防御；顶行频率走 radioFreqToDisplay 格式；窄档指针跳动属节拍固有（200ms UI vs 30ms/点）真机验收注明。

## 附录 G：菜单拆分与扫频重构（2026-10-01 用户验收反馈）

**用户反馈四点**：①「信号瀑布」拆成两个独立菜单——「场强」（单频点曲线，含 RSSI/SNR 数字）与「频谱」（瀑布）；②「扫频表」改名「扫频」；③扫频算法要跟「电台→自动搜索存台」一致（哪个准用哪个）；④扫频交互重做：扫描时实时显示当前扫描频率+已搜台数；「清空/重扫/返回」与结果列表同级。

**随案修复（G.0，真机已复现）**：v1.2 真机「扫频表进不去」根因=瀑布永续扫频下 RCMD_ETM 的「s_seeking 即拒」静默吞请求——瀑布退出（长按）发出的 cancel 需 radioTask 下一拍 seekStep 才消费，菜单操作快于此拍时 ETM 请求撞上 s_seeking=true 被丢，进度层永挂 0%。修法（并入 G 实施）：radio_cmd_etm_scan() 遇 s_seeking 不再一弃了之——UI 侧先发 cancel，进度层显示「等待扫描退出」，uiToolsTick 观察 !st.seeking 后自动补发 scan（2s 超时强发）；与瀑布 restartPend 同款纪律。

### G.1 菜单重排（17 项）

- MI_SIGNAL「信号瀑布」拆两行：MI_FIELD「场强」（原曲线视图直进，UST_SIGNAL+曲线态）+ MI_SPEC「频谱」（瀑布视图直进，UST_SIGNAL+瀑布态）。
- MI_ETM 改名「扫频」；图标：场强/频谱/扫频三枚在 LVGL 9.6 内置集内核验后定。
- 场强页交互（不变）：旋转=窗长 60/30/15s、长按=返回；单击不再切回瀑布（两功能独立）。
- 频谱页交互（不变）：单击=切档、旋转=选频、长按=返回；双击不再切曲线（曲线归场强页）。双视图切换机制删除（拆分后无意义），进页即定视图。

### G.2 扫频算法与 autoscan 统一（用户问"哪个准"）

**结论：autoscan 的停台判定更准，扫频改用其口径；同时 autoscan 思路受益于扫频的段合并**。对比：

- autoscan（v2.15 现役）：radioSeekStopOk=RSSI≥静噪档门限（默认 OFF=14dBuV）且 SNR≥6；达标停留一拍复测（两段式防邻台残留）。
- ETM（v1.2 现役）：radioEtmStopOk=RSSI≥15 且 SNR≥3；同款两段式；另有连续 ≥2 网格点段合并。

"准"=误报低：SNR≥6 对真台判定显著更严（纯噪声 SNR 约为 0），RSSI15+SNR3 会把邻频泄漏/脉冲噪声算进来。**统一口径=radioSeekStopOk（静噪档门限+SNR≥6）+ 保留段合并（相邻 ≥2 网格点独立确认才算一台，进一步压误报）**；radioEtmStopOk 删除、判定单源化；门限随静噪档走（调静噪=调扫频灵敏度，与搜台心智一致）。段语义从「信号段」变「确认台」，代表频点=段内 RSSI 最高点。

### G.3 扫频交互重做

- 进度层：顶部「扫频中 97.40」（当前扫描频率实时跳动）+「已搜 N 台」+ 进度条；完成自动进结果页。
- 结果页：顶行=波段范围+N 台；列表区缩为 4 行（底行让位操作行）；**底行=同级操作项：清空 / 重扫 / 返回**（与列表同一旋转序列滚动：列表行→清空→重扫→返回→回绕）。单击：列表行=直达该频出声；操作项=执行（清空=清表回 IDLE、重扫=原地重扫、返回=退层）。长按=退层（=返回）。「清空」不碰预置台。
- 进度层挂起防护（G.0）：扫频发起前若 s_seeking=true（瀑布残留），进度层显示「等待扫描退出」，tick 观察 !seeking 自动补发（2s 超时强发）。

### G.4 验收

- native：统一判定用例改写（radioSeekStopOk 口径+段合并；radioEtmStopOk 用例删除）。
- sim：菜单 17 项出图（场强/频谱/扫频）；扫频进度层（当前频率+台数）；结果页操作行；清空后重进=重新扫。
- 真机：瀑布退出→立即进扫频不再 0% 挂起（G.0 回归）；扫频结果与 autoscan 存台清单交叉对照；交互全走查。

### G.9 实施记录（2026-10-01 v1.3）

**改动面**：RadioLogic.h（radioEtmStopOk 删除判定单源；radioEtmPoint/Flush 增 minSegLen；radioEtmMinSeg：FM=2/AM·SSB=1）；Radio.cpp（etmStartLocked 抽公共+延后启动 etmWaitTryStart【RCMD_ETM 忙时不丢，主循环扫描退出后原地启动，2s 超时放弃】+RCMD_ETM_CLEAR+radio_etm_run_count+etmHitAdd 计数入锁+seekStep 判定统一 radioSeekStopOk+临时诊断日志转正式日志）；RadioUiMenu（17 项：MI_FIELD=11 场强/MI_SPEC=12 频谱/MI_ETM=13 扫频；图标 BATTERY_2/IMAGE/SHUFFLE）；RadioUiTools（uiSigOpen(view) 参数化+频谱缓冲不可用 toast 拒绝+uiSigToggle 删+ETM 全重做：进度层【当前频率/已搜N台/门限/等待扫描退出】+结果页 4 行列表+操作行【清空/重扫/返回】选中域 [0,N+3)+etmBeginScanUi 绕开 D4 捷径+完成拍复核）；RadioUI（双击分派删）；stub（ETM 忙碌守卫+延后镜像+run_count 线性递增+clear+取消清 pending）；场景（bgmenu 15/etm 族 13/瀑布族 12/sigfallplot→sigfield/sigplot 族改场强直进/新增 etmclear+etmwait）；字体补「窗谱」597 字全过。

**实施期修正**：RadioUiTools 多轮补丁致函数误删（编译器裁决）——uiSigOpen/uiSigRotate/uiSigClick/uiSigClose 整块重写复原；stub 取消清在途 ETM pending（etmcancel 场景语义随 G.3 变化：取消后无旧结果→重进=重新扫）。

**验证**：native 117/117（test_etm_stop_ok 删、point_merge 按新签名含 MW2 单点防护用例）；固件 SUCCESS；sim 九场景断言全过（menu17 白底/sigfield 曲线/sigfall 色带/etmscan 进度/etmlist 结果/etmclear 空态/etmcancel 重进重扫/etmwait 延后/回归）。

### G.8 互审修订（opt-review-ds4pro，2P0/8P1/6P2 全采纳，2026-10-01）

- **P0-1（段合并扫空中短波，必修）**：MW2 网格=国内 9k 频道栅格、AM 通带 ±3k（6k 带宽）——相邻网格点上 SNR 归零，**每个 AM 真台的段=1 个网格点**；「≥2 点合并」会把 MW/SW/SSB 真台全丢光（只剩 FM 有结果），与「与 autoscan 对照」DoD 矛盾。修：**合并阈值按模式参数化**——FM ≥2 点（200k 带宽跨 2-4 点）、AM/SSB ≥1 点（两段式复测已防瞬态）；radioEtmPoint 增 minSegLen 形参；native 用例含「MW2@9k 单网格点真台必须产出」。
- **P0-2（等待闭环按原 G.0 文字走不通，必修）**：①等待期 es 恒 0，既有「es==0 回退」首拍就关层（等待文案来不及显示）；②「2s 超时强发」会被 RCMD_ETM 守卫再次静默吞掉（且删守卫不可取——瀑布 wfActive 分支在 seekStep 先行，ETM 永不推进）。修（采纳 a 案）：**radio 侧延后启动**——RCMD_ETM 遇 s_seeking 不丢弃，落 s_etmWaitStart（记录 arg1），主循环在扫描退出后按同一 arg1 复核原地 etmStart（2s 未退出置失败态）；UI 只按「es==0 && st.seeking」显示「等待扫描退出」，无轮询无强发，与 es==0 回退天然兼容。
- **P1 采纳八条**：G.1 补枚举/行号/场景偏移对照表（MI_FIELD=11/MI_SPEC=12/MI_ETM=13，MI_N=17；bgmenu 15、etm 族 13、瀑布族 12、sigfallplot 删）；uiSigToggle 与双击分派删除；uiSigOpen(view) 参数化（场强不发起扫频、频谱 wf 不可用=toast 拒绝）；「清空」新增 RCMD_ETM_CLEAR 命令（radioTask 锁内清，UI 留结果页空态）；抽 etmBeginScanUi() 公共助手绕开 D4 捷径（修复 v1.2 长按重扫死路径）；新增 radio_etm_run_count()（锁内读，进度层台数唯一数据源）；操作行选中域 [0,N+3) 模型+N=0 可导航+win 公式重推（列表 4 行）；进度层显示当前门限（「门限14 静噪关」）防"扫不出台"误报 bug；stub 补忙碌守卫+etmwait/etmclear 场景；native 用例清单（test_etm_stop_ok 删、minSegLen 用例、静噪档边界）。
- **P2 采纳六条**：完成拍频率跳变复核（es==2 先转场不渲染）；等待态只读 st.seeking；图标定案（场强=LV_SYMBOL_EYE_OPEN? 已占——定 LV_SYMBOL_WARNING 外候选，实施时以 9.6 内置集实测，sim 图见分晓）+两页 hint 定稿（场强「旋转窗长 长按返回」/频谱「单击切档 旋转选频」）；自测注释 17 项+交互方案文档同步；check_font_chars 纳入 DoD（预检 593 字全过）；新 pend 在 close/页面删除清零+顺手修 s_wfRestartPend 悬垂缺口。

## 附录 H：扫频功能整体移除（2026-10-02 用户决策）

**决策**：真机验收后确认「扫频」与「电台→自动搜索存台」功能重叠（判定口径已统一、结果用途相同），整体移除——**场强（曲线）/频谱（瀑布）/选频听台全部保留**（与扫频无关，不受影响）。

**移除面**（v1.4）：RadioLogic.h（RadioEtmHit/Seg/radioEtmPoint/Flush/MinSeg）；Radio.h/.cpp（RCMD_ETM/ETM_CLEAR、ETM 状态区与延后启动、seekStep 双分支、seekFinish 收尾、bandSwitch 清表、全部 ETM API；radioSeekStopOk 保留=autoscan 在用）；RadioUI（MI_ETM→16 项菜单、UST_ETM、RadioUiTools 扫频区整块、双击/长按分派）；sim（stub ETM 全套、六场景、bgmenu 回 14 格）；native（test_etm_* 用例）。实施期误删的 wfRowCommit/radioSigUnwrap/uiSimPrefillSig/stub 瀑布 API 区已复原（编译器裁决）。

**验证**：native 116/116；固件 SUCCESS；sim 双构建 OK；五场景回归断言全过（menu16/sigfield/sigfall/sigselfsel/sigplot——场强/频谱/选频无损）。

## 附录 I：ETM 扫频恢复（2026-10-28，用户指示）

用户指示恢复本功能（菜单名「ETM」、位置频谱之后，授权全流程含发 beta）。恢复方案独立成文
docs/ETM扫频恢复方案.md（互审 opt-review-ds4pro 4 P0/12 P1/15 P2 全量采纳后实施），本文档
其余章节（场强/频谱/选频/瀑布）不受影响。当年附录 H 移除理由「与 autoscan 重叠」的重新评估：
ETM=只读临时列表（不动 60 槽台位）+恒自研逐点判定（官方 SEEK 无法逐点取样），二者不可互替。

## 附录 A：互审记录（opt-review-ds4pro，2026-10-01）

v1 草案互审结论：**修订后通过**。意见 3 P0 / 12 P1 / 8 P2，**全部采纳**并已在 v2 正文对应小节落定。要点：

- **P0-1** ETM 启动缺 seekReqGen 递增+arg1 守卫 → 首拍自取消（v2.6 同类事故）→ §4.1 启动协议三步。
- **P0-2** s_etmState 无统一清零 → seek/autoscan 被劫持 → §4.1 专用 s_etmActive 门+seekFinish 唯一出口。
- **P0-3** §4.1/§4.2 门限自相矛盾（低门限形同虚设）→ §4.2 定案首测复测同用 radioEtmStopOk。
- **P1-1** 「同播放页模式」=独立页面陷阱 → 改页内 layer+UST 态（uiWheel* 先例）。**P1-2** 进度 UI 实为零消费、从零做+边沿检测。**P1-3** 打断表述修正+STEP/SQUELCH 防御补丁。**P1-4** 旋转升序需排序+三条收尾路径段 flush。**P1-5** feed 接口二义 → 点判决级 radioEtmPoint（值取复测、段长按不同频点计）。**P1-6** 环形缓冲 page_enter 清零。**P1-7** 锁点名 s_statusMutex+UI 读侧 static（lvgl 栈 8190B）。**P1-8** builder×2 源清单+main.cpp 场景注册+stub 镜像协议+etmcancel 场景。**P1-9** ETM 入口 ready 门+取消无条件退层。**P1-10** s_etmBand 导出+bandSwitch 清表。**P1-11** 熄屏打点。**P1-12** 菜单格数导航资产审计+四处必改清单。
- **P2-1~P2-8**：行高 25/26px 与 canvas 先例勘误（FFT 缓冲直写，禁 draw 回调）、内存口径 3.2KB+canvas 兜底、时长待实测+每波段计时、BAND_ALL 拦截下沉+重扫手势、图标避让占用 symbol、「约 60s」文案、与待烧 4 批合并回归声明、§0 软件扫频命名边界。

互审证据源（代理核查声明行号全部对上）：Radio.cpp / Radio.h / RadioLogic.h / RadioUI.cpp / RadioUiMenu.cpp / RadioUiPriv.h / NetRadioPlayUI.cpp / Brightness.cpp / WifiProvUI.cpp / sim/radio_stub.cpp / sim/main.cpp / src/main.cpp / tools/build_sim.py / build_sim_win.py。
