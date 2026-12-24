# AirPlay 会话式按需开启方案

> 版本 v1.3（2026-11-06）。前置：docs/AirPlay会话可行性工程批2.md（批4 审计终局）、
> docs/AirPlay起栈门恒拒修复方案.md（门校准+轻量化战役）。用户 2026-11-06 拍板立项。
>
> v1.3 = 吸收三审：**第五槽按协议版本二选一**（v1=NTP 3.4K / v2=event 3.4K，池仍
> 23.1K、余量 +3.4K 不变——三审核实 v1 的 NTP 失败是真 SETUP 500 不是降级，
> rtsp_handlers.c:1414-1417）+ 软位显式策略（windowPoolMode，不用 OOM 当功能开关）
> + 断线重连提示 + 披露措辞修正（mDNS 常驻下=「可见但需开窗才能连」）+ SESSION
> 不设墙钟。功能取舍仍需用户确认后实施。

## 0. 结论速览（v1.2）

AirPlay 推送从「常驻侦听+36K 会话门结构性永拒」改为「用户按需开启的可发现窗口」：

- **窗口开启**（用户意图明确）→ 预约式腾堆（停网收+强制停 RC 抑制 re-arm；
  DLNA 侦听已停=协议单选）→ 起 RTSP listener（mDNS 常驻不动）→ 等 iPhone 推送。
- **accept**（凭证门=窗口态+I2S 停车前置）→ **切必要池 23.1K**（client/receiver/
  ctrl/ap_play+**通用 3.4K 第五槽**，全静态创建=免碎片；第五槽在 SETUP 时按会话
  版本分配给 event（v2）或 NTP（v1）——accept 时还不知道版本）→ 正常推流；
  DACP/PTP 软位按 windowPoolMode 显式跳过（§3.3 披露项）。
- **会话结束=窗口关闭**（一次会话一窗口）→ 拆侦听+回收池（等 eDeleted）→
  可自动恢复网收。
- 窗口外无 accept（listener 不在），手机侧表现为连接被拒（配合 mDNS 可见性披露，
  §5）。

## 1. 问题重述与数据依据（批4 终局）

| 时点 | intFree | intLargest | 事件 |
|---|---|---|---|
| 清场态（rcTask 自拆后） | 41,500 | ~10,228 | 侦听未起 |
| 侦听驻留后 | 24,800~29,800 | 7,668 | mDNS+RTSP+DACP/PTP 常驻 12K |
| accept 门（36K）前 | 28,956 | 7,668 | **门拒（现有行为）** |
| RECORD 期 | 21,408 | **2,804** | audio_recv 4096 梯全败 → 500 |
| TEARDOWN 回滚后 | 41,236 | 10,228 | 零泄漏（三推三回滚实证） |

**关键推理：只做「会话化侦听」不够。** 清场态 41.5K − 侦听 12K = 29.5K，仍低于 36K 门；
且会话中期分配（I2S DMA desc、SO_RCVBUF 簇、ap_play 环）会把 largest 打碎到 2.8K，
碎片维结构性不可过。**必须把会话期大头分配前置到窗口开启时刻**（彼时 free 最大、
largest 最完整），RECORD 期只消费预分配块。

## 2. 窗口生命周期

```
[任意态] --设置选 AirPlay（或推送页「窗口」行）--> [窗口开启序列]
窗口开启序列（事务化，失败逐级回滚）：
  0. 前置检查：audioI2sChanAvailable() 为假 → 直接报「资源不足」（§3.3）
  1. 静音窗（IO3 拉低，防暴音——章程第 2 条）
  2. 停网收（若在播，记 pendingRestore）/停 FM（若在播）/拒新 DLNA（dlna tick 门）
  3. 强制停 RemoteCtl + rcSuppress(true)（抑制 re-arm，收回 8.2K；关窗恢复）
  4. 起 RTSP listener（mDNS 已常驻不动——P1-10；等退净三道门复用
     castArbTakeSequence 既有预算，互审 P1-4 采纳）
  5. 解静音窗
[窗口等待态]（倒计时 WIN_TIMEOUT=5min，无会话自动关）
  --iPhone 推送--> [会话态]（accept 切必要池 23.1K 含通用 3.4K 第五槽→凭证门过
      →SETUP 按版本分配第五槽→正常推流；DACP/PTP 软位=windowPoolMode 跳过，
      降级语义既有）
[会话结束=窗口关闭]（v1.2 定案：一次会话一窗口——不做「回等待态重置倒计时」，
  规避同窗口多会话静态池复用 UAF，互审二轮 P0-4；连续推送=同一会话不断流，
  不受影响；再推一次需重开窗口=设置行再按/推送页窗口行）
[窗口关闭序列]（超时/会话结束/用户关/切到 FM/网收/DLNA/OTA）：
  1. 拆会话（若在播：TEARDOWN+静音窗）
  2. 拆侦听+回收必要池——回收前等全部池内任务 eDeleted（eTaskGetState 判据，
     不依赖「先清 handle 再 vTaskDelete」的既有退出模式；rcSuppress(false)+
     pendingRestore 恢复网收走「静音保持→首 PCM→解静音」门（互审 P1-6c 采纳，
     复用 s_handoffPcmBase 语义）
```

- 窗口期 UI 顶栏显示 AirPlay（单协议约束不变）；倒计时在推送页显示。
- 窗口期「推送协议」单选语义不变：窗口中切到 DLNA/关闭 = 走关闭序列再切。
- **起栈入口全收口**（互审 P0-3）：窗口外 `AirPlay::enabled()` 只表示「协议已选」，
  现存 5 条自动起栈入口（tick 起栈:1639/开机 NVS:castPushInit/IDLE 栈丢失重启:1464/
  listener heal:1132/OTA·切协议 DRAIN）全部加 `windowActive()` 判据；开机恢复落
  「已选未开窗」态（窗口易失）。
- **预约锁**（互审 P0-5）：WAITING/SESSION 期间本地源起播（网收/FM/订阅播放）=
  立即取消窗口（走关闭序列、不自动恢复）+UI 提示「推送窗口已让位」——预约不可被
  静默击穿。
- **mDNS 不动**（互审 P1-10）：窗口开启/关闭**只启停 RTSP listener+池**，mDNS
  广播保持常驻（协议已选期）——规避 AirPlay.cpp:201 严禁 stop/start 的 mDNS
  重播=iPhone 抢播风暴灾难机制。代价：mDNS 侦听不可省（窗口省不到 12K 全额，
  账见 §3.3 池前置口径）。

## 3. 会话期内存账（v1.2 定案版，替代 v1.1 估算）

### 3.0 v1.1 账目勘误（互审二轮 P0-1/P0-2 全盘采纳）

v1.1 §3.3 两处算错作废：①窗口等待态写成 10.9K（漏减 12K 侦听，41.5−27.6−12=1.9K）；
②「v2 余量 +5.6K」用的是 v1 任务集（漏 PTP 4.4+event 3.3），v2 全功能真实=−2.1K。
池清单漏 event_port 3072（v2 SETUP 建，rtsp_handlers.c:1215-1218）与 NTP 3072
（v1 会建，rtsp_handlers.c:153-169,1251——**v7b 探针未建是口径错误**：raop_send.py
timing_port=0 早退；真机 iPhone 会给 timing port）。DACP 池 3.4K 偏低（v7b 实测
4096 档总耗 5.2K，3072 档≈4.2K 含 queue/mutex/TCB）。I2S 停车通道=条件项
（NetRadio 预热失败时新建通道 7.8K 连续块，任何路径都放不下）→ 开窗序列必须前置
检查 `audioI2sChanAvailable()`。

### 3.1 v7b 单次闭环实测（COM44，`~g18` 降门+client 池化单块）——口径澄清

实测序列与数据不变（accept 30,844/7,668 → client 池化零切 → DACP 5.2K 切碎
largest 到 3,444 → receiver 建不出 500 → 回滚干净），但两条口径修正（互审 P0-3）：

1. **探针池是 boot-early 常驻**（main.cpp setup 早期分配、单次不归还）——它证明的
   是「静态池使 accept 零大块切」的机制有效性，**不是**窗口期 27.6K 链的可行性
   （后者 M2 探针回填，R5）。v7b teardown 后 free 30,432 正是池未归还态。
2. **「11K 最小会话」作废**：那是失败点前增量（client 6.5+receiver 没建成）；完整
   v1 会话还要 ctrl 4.4+ap_play 4.4+NTP 3.4+DACP 4.2 ≈ **27.3K**（互审计算采纳）。

实测维持的结论：死因唯一=largest 碎片维（free 维全程够）；池化机制有效；
dacp_wk hwm=1,668（4096 档用 2,428B → 3072 档成立）；rcvbuf 零堆成本。

### 3.2 会话任务全清单（源码逐项对账，互审口径）

| 任务 | 栈 | 块含 TCB | 创建点 | 时机 |
|---|---|---|---|---|
| rtsp_client | 6144 | 6.5K | rtsp_server.c | accept |
| audio_recv | 4096 | 4.4K | audio_stream_realtime.c:668 | RECORD |
| ctrl_recv | 4096 | 4.4K | audio_stream_realtime.c:701 | RECORD |
| ap_play | 4096 | 4.4K | ap_output.c:281 | PLAYING |
| **第五槽（版本二选一，v1.3 三审）** | | | | |
| ├ v2: event_port | 3072 | 3.4K | rtsp_handlers.c:293 | v2 SETUP |
| └ v1: ntp | 3072 | 3.4K | ntp_clock.c:36 | v1 timing port≠0 |
| **必要池小计** | | **23.1K** | | |
| dacp_wk(+queue/mutex) | 3072 | 4.2K | dacp_client.c:273-278 | 首个 RTSP 请求 |
| ptp | 4096 | 4.4K | ptp_clock.c:517 | v2 非 v1 |
| **软位** | | **4.2~4.4K** | | |

> **第五槽二选一依据（三审核实）**：v1 的 NTP 失败**不是降级**——
> `start_ntp_timing_or_fail` 失败发 500 并 `audio_receiver_stop()`（rtsp_handlers.c:
> 1414-1417），会话被拒；固定第五槽给 event 会让 v1 账为负（−1.2K）。v1/v2 在
> SETUP 时已可判（timing port≠0 / is_v1_transport_setup），池槽按会话版本切。
> NTP/PTP 失败分支本身无半初始化（ntp_clock.c:284-290 / ptp_clock.c:520-527
> 只关 socket 置 running=false，三审已验）。
>
> **时序（三审 N1）**：accept 时切的是**通用 3.4K 槽**（不知道版本）；SETUP 时按
> `is_v1_transport_setup`/timing port 把该槽分配给 event 或 NTP——凭证门仍按
> 23.1K 切池成功判定，且不会出现「第五槽 SETUP 失败=500」的半会话。

### 3.3 v1.2 窗口账（唯一能平的账）

**清场基线**：窗口开启序列=停网收（+X）+**强制停 RemoteCtl 并抑制 re-arm**
（新增 `rcSuppress` API——不抑制则 rcExecTick 200ms 内重建，互审二轮 P0-1 采纳）
+DLNA 侦听已停（协议单选）→ free ≈ **41.5K**（批4 rcTask 自拆后实测口径；
mDNS 常驻差异 M1 重测回填）。**前置检查**：`audioI2sChanAvailable()` 为假
→ 开窗直接报「资源不足」（不切池，防 +7.8K 任何路径都死）。

| 阶段 | 变化 | free |
|---|---|---|
| 清场 | 停网收+停 RC | 41.5K* |
| 等待态 | 起 RTSP listener（mDNS 已常驻） | **29.5K**（健康，UI/心跳正常） |
| accept | **必要池 23.1K 逐块切**（6.5/4.4/4.4/4.4/第五槽 3.4，全 xTaskCreateStatic） | 6.4K |
| 会话期池外 | socket TCB/队列/杂项 ≈3K | **≈+3.4K 余量** |
| 软位 | **windowPoolMode 显式策略跳过**（v1.3 三审：不用 OOM 当功能开关——DACP 4.2/PTP 4.4 均>3.4K 余量必败，NTP 已入 v1 第五槽不再是软位） | — |

> *清场 41.5K 为 mDNS 关态实测口径；mDNS 常驻后基线应减 mDNS、窗口只加 RTSP，
> 最终等待态 29.5K 不变（总需求不变）——中间行按 M1 重测重列（三审 P2-3）。

**功能降级定案（披露项，需用户确认）**：
- **DACP 反向控制不可用**（windowPoolMode 跳过 → 静默降级=既有语义，v7b 实证）：
  iPhone 不能遥控设备播放/暂停/音量，**单向推流出声完整**；
- **PTP 多房同步不可用**（同，WARN 降级=批1 既有语义）：单设备接收场景 PTP 本就
  闲置，无感；
- 若 M2 右尺寸回填（ctrl/ap_play hwm 实测）再省 2K+，windowPoolMode 按
  **路径化优先级**（v2=DACP>PTP；v1=DACP，NTP 已在池——三审 N4）**显式择一**
  挂回（增强路径，非承诺）——策略固定，行为不随堆波动。

### 3.4 accept 门=预约凭证（维持 P0-2 采纳；v1.3 措辞精化）

窗口态门=`window==WAITING && pool_intact`，其中 **pool_intact=accept 时切池成功
的结果**（切池动作发生在 accept 时刻，不是窗口等待期——等待期切池会把等待态
free 压到 6.4K，三审 P2-2）；**不设 heap 阈值**。窗口外维持 36K 干净拒绝（语义=
未开窗口）。切池失败=本次连接拒绝+关窗报「资源不足」（事务化回滚，既有骨架）。

## 4. 与既有机制的关系（v1.2 同步）

- **三声源抢播**：窗口开启=用户明确抢播意图，「先停正在播的服务」与章程一致；
  关窗自动恢复=新增的「回归」路径，仅恢复网收（FM 不自动恢复，避免误开芯片）。
- **DLNA 不动**：保持常驻侦听+30K 会话门（已可用）；推送协议单选互斥逻辑不变。
- **RemoteCtl（批3）**：窗口期**强制停+rcSuppress(true)**（互审二轮 P0-1：不抑制
  则 rcExecTick 200ms 内重建自拆任务，8.2K 收不回）；关窗 rcSuppress(false)。
- **OTA 停服改造**：窗口/会话态收到升级 → 先置窗口 CLOSED（不自动恢复网收，
  升级后重启由用户重新开窗）→ 走既有「直接停服腾资源」链（互审 P1-9 采纳）。
- **事务化回滚**：窗口开启/关闭序列是**窗口级新事务函数**（含池回收/eDeleted
  等待/静音门/网收恢复），不直接复用 apStartCleanupPartial（互审 P1-7 采纳——
  它只收 AirPlay 内部链且限 IDLE 态，覆盖不了窗口语义）。

## 5. 终极目标五要素自检（v1.2 如实版）

| 要素 | 自检 |
|---|---|
| 1. 三声源互抢+先停后播释放内存 | ✓ 窗口序列停网收/停 RC；**注意=预约抢占（开窗时无新源在播），非章程原义「抢播时先停」的逐字实现——用户拍板的偏离** |
| 2. 停播硬件静音防暴音 | ✓ 序列头尾 IO3 静音窗包络 |
| 3. 推送协议单选（拒绝双开） | ✓ 单选语义不变，切协议走关闭序列 |
| 4. UI 单协议显示 | ✓ 按窗口态显示（M4 三处改造） |
| 5. 稳定不卡死不死机 | ✓ 静态池免碎片+事务化回滚+窗口超时自动回收+非阻塞 socket 纪律（§11.1） |
| **偏离披露** | **AirPlay 非常驻（章程原文「推送是常驻后台侦听」的偏离，用户 2026-11-06 拍板接受）；mDNS 常驻下 iPhone 侧设备恒可见，但**不开窗连接被拒**（披露措辞=「可见但需开窗才能连」，防用户误判设备坏，三审 P1）；DACP 反向控制/PTP 多房同步降级不可用（§3.3 披露项）。DLNA 仍常驻不受影响** |

## 6. 实施拆解（v1.2 契约，与 §2/§3 严格同步——互审二轮 P0-5）

1. **M1 窗口状态机**：CastSvc 增 AP 窗口态（CLOSED/OPENING/WAITING/SESSION/CLOSING，
   SESSION 结束=CLOSING）；5 条起栈入口加 `windowActive()` 判据+开机落「已选未开窗」；
   串口钩子 `~2`=开窗/`~3`=关窗（真机自动化）；mDNS 常驻不动；**窗口基线三值重测**
   （41.5K 口径含 mDNS 差异）。
2. **M2 必要池**：AirPlay 增 `ap_pool_cut()/release()`——**五块**（client 6.5+receiver
   4.4+ctrl 4.4+ap_play 4.4+**第五槽按会话版本二选一** v1=NTP/v2=event 各 3.4=23.1K
   （v1.3 三审；SETUP 时已可判 is_v1_transport_setup/timing port），全
   xTaskCreateStatic、TCB 内部 RAM、16B 对齐），accept 时逐块切、失败事务化回滚；
   右尺寸回填（ctrl/ap_play/receiver exit hwm 实测）后按实测精裁池尺寸；
   **windowPoolMode 显式策略**（v1.3：默认跳过 DACP/PTP 软位，右尺寸回填后按
   路径化优先级 v2=DACP>PTP / v1=DACP 显式择一，不用 OOM 当功能开关）；
   **代码落点（三审 N2）**：策略早退=dacp_client.c:267/393+ptp_clock.c:487（或
   SETUP 调用点跳过）；静态创建 plumbing=ntp_clock.c:282/rtsp_handlers.c:293/
   audio_stream_realtime.c:668,701/ap_output.c:281；窗口态 largest 逐块切链探针
   回填（R5）。
3. **M3 凭证门**：窗口态 admit=`window==WAITING && pool_intact`（切池成功的结果，
   无 heap 阈值）；preempt 链在窗口态禁用（开窗已腾堆，互审 P1-2 采纳）；窗口外
   36K 不动。
4. **M4 UI+RC**：设置「推送协议」选 AirPlay=开窗（文案注明 5 分钟窗口）；已选再按=
   开窗/续期（SettingsUI 四档循环同值早退修正）；推送页独立「窗口」行+倒计时+
   三态文案+**断线重连提示条**（三审 P1）；关窗恢复网收的静音门；
   `rcSuppress(bool)` API+窗口期 RC 页提示。
5. **M5 验证**：sim 状态机场景+真机探针链（开窗→raop v1 端到端→TEARDOWN→关窗→
   网收恢复→再开窗二次会话）+退化链 E-S 回归+OTA 暂挂交互；**功能降级披露随
   2.24.4 release notes**。

## 7. 风险（v1.3 更新）

- R1 会话期池占用（池 accept 才切，等待期不占——三审 N5）——接受（窗口短且
  用户主动；关窗即归还）。
- R2 iPhone 体验变化：推送前须先到设备开窗（用户拍板接受此模型）。
- R3 窗口期网收被停：关窗自动恢复网收须走「静音保持→首 PCM→解静音」门
  （互审 P1-6c 采纳，复用 s_handoffPcmBase 语义）。
- R4 client 任务退出后池归还要防 UAF（互审 P0-4）：v1.3 定案=一次会话一窗口，
  池生命周期=单会话，关窗统一回收且**等全部池内任务 eDeleted**（§2 关闭序列）
  ——规避跨任务判死竞态与同窗口复用两类 UAF。
- R5 实测数据缺口：窗口等待态（侦听 12K 驻留后 free≈29.5K/largest 未知）的
  accept 逐块切链（6.5/4.4/4.4/4.4/3.4）待 M2 实施时探针回填；若切不出=
  本次连接拒绝+关窗报「资源不足」（事务化回滚兜底，不崩不半会话）。

## 8. 窗口时长与入口（v1.2 定案）

- **窗口默认 5 分钟**（开窗即停用户在听的内容，惩罚须轻）；会话期不倒计时（判据
  `clientConnected() || streaming()`，覆盖 accept→RECORD 握手窗，互审 P1-8 采纳）；
  **会话结束=窗口关闭**（v1.2：不做「回等待态重置倒计时」——一次会话一窗口，规避
  同窗口静态池复用 UAF，互审二轮 P0-4；连续听歌=同一会话不断流不受影响）；
  **15 分钟硬上限只兜底 WAITING**（SESSION 不设墙钟——长电影/长专辑不被切断，
  三审 P2 采纳；暂停态另设 30min 兜底）；无「常开」档。
- **断线重连路径**（三审 P1 采纳）：DISCONNECTED（WiFi 抖动/来电/切后台）→ 窗口
  CLOSING → iPhone 自动重连被拒 → **推送页与顶栏出提示条「会话断开，窗口已关闭，
  请到设置重新开启」**（M4）；不做重连宽限（宽限=同窗复用重新引入，否决）。
- **入口 A+B**：设置行选 AirPlay 即开窗；AirPlay 已选中再按=开窗/续期（四档循环
  同值早退修正 SettingsUI.cpp:1225）；推送页独立「窗口」行（开/延长/关）——
  **不复用长按**（已绑定断开当前会话 CastUI.cpp:951）。
- 三态文案：「AirPlay（窗口关闭）」/「AirPlay（窗口 04:32）」/「AirPlay（会话中）」；
  关窗后 MainMenu 顶栏 chip 与 CastUI idle 视图按窗口态显示（互审 P1-12 三处=
  MainMenu.cpp:224/CastUI.cpp:454/CastUI.cpp:87）。

## 9. 互审落实状态（v1.0→v1.3 三轮）

| 互审条目 | 处置 |
|---|---|
| P0-1 内存账漏算 | **实测推翻重立**：v6/v7b 单次闭环证明死因=碎片维非总量（§3.1/3.2）；31.7K 对账的「碎片受害者」与「总量需求」已分离 |
| P0-2 门自相矛盾 | 采纳：窗口态门改「预约凭证」（window==WAITING && pool_intact），不设 heap 阈值 |
| P0-3 起栈入口未收口 | 采纳：5 条入口+开机「已选未开窗」态（§2） |
| P0-4 静态栈/UAF/I2S 双重计数 | 采纳：xTaskCreateStatic 全任务池化+TCB 内部 RAM 断言实测（v7 首跑实锤）；池生命周期=窗口规避 UAF（R4）；I2S 停车通道零新增入账 |
| P0-5 预约可被击穿 | 采纳：预约锁（§2，本地起播=取消窗口） |
| P1-10 mDNS 禁令 | 采纳：mDNS 常驻、窗口只启停 RTSP+池（§2） |
| P1-14 数据非同次闭环 | **已闭环**：v6/v7b 同次运行账闭合（§3.1） |
| P1-15 resident 或可转正 | **实测否定**：池化后 v2 会话 free 余量 5.6K 仅在窗口腾堆后成立；resident 态池 27.6K 不可常驻（日常 free 34K 必死）→ 窗口模型维持 |
| **二轮 P0-1 预算表算错 12K** | 采纳：v1.1 表作废，v1.2 §3.3 重立（等待态 29.5K/会话余量 +3.4K） |
| **二轮 P0-2 池漏 event+NTP、DACP 偏低** | 采纳：§3.2 全清单 8 任务逐项对账（23.1K 必要+12.0K 软位）；软位不进池走降级 |
| **二轮 P0-3 探针口径** | 采纳：§3.1 口径澄清（boot-early 池证机制、11K 作废→v1 完整 27.3K） |
| **二轮 P0-4 多会话复用 UAF** | 采纳：一次会话一窗口（§2/§8），回收等 eDeleted（§2 关闭序列） |
| **二轮 P0-5 §6 契约未同步** | 采纳：§6 全部重写（M2 五块池/M3 凭证门/M4 5 分钟） |
| 二轮 rcTask re-arm | 采纳：窗口序列强制停 RC+rcSuppress(true)（§2/§3.3/M4） |
| 二轮 I2S 停车条件项 | 采纳：开窗前置 audioI2sChanAvailable() 检查（§2 步 0/§3.3） |
| **三轮：第五槽固定 event 使 v1 NTP=SETUP 500** | 采纳：第五槽按会话版本二选一（§3.2/§6-M2），池 23.1K 与 +3.4K 余量不变 |
| **三轮：软位靠 OOM 当功能开关不可控** | 采纳：windowPoolMode 显式策略（§3.3/§6-M2），行为不随堆波动 |
| **三轮：断线重连不闭环** | 采纳：断线提示条+不做宽限（§8/M4） |
| **三轮：mDNS 披露措辞** | 采纳：「可见但需开窗才能连」（§5 偏离披露行） |
| **三轮：15min 上限语义不清** | 采纳：只兜底 WAITING，SESSION 不设墙钟+暂停态 30min（§8） |
| **三轮：凭证门措辞** | 采纳：pool_intact=切池成功的结果（§3.4） |
| **三轮：mDNS 口径中间行不自洽** | 采纳：表加*注（§3.3），M1 重测重列 |

## 10. 实现状态

**已实施（M1-M5，2026-11-06/07）**：2.24.4 beta（id=256）上线窗口模型；2.24.5
（M4 设置行回归三修）随后发版。落地口径：
- M1 窗口状态机+AirPlay mDNS-only 拆分+heal 收口+切协议先关窗（CastService/AirPlay）；
- M2 ap_pool v5 逐槽 best-fit（`lib/AirPlay/src/ap_pool.c`，槽级池化旗+硬槽整池回滚）；
- M3 凭证门 `ap_pool_intact()`+池 cut 前置 openListener；
- M4 UI（设置行 async 开窗/推送页倒计时/断线提示/`castWinTask` 独立任务）；
- M5 共存回归（钩子归并、协议前置、等退净、WDT 纪律、两级回滚）。
探针资产在树：`compat/ap_memprobe.h`、`'~g<n>'` 门覆盖钩子、
`tools/auto_harness/c44_win_probe.py`（两轮会话 e2e）、`c44_m4_nav.py`（设置行
'Q' 读屏精确导航回归）。

**已知边界**：网收刚停场景洞结构性缺 2 槽（parked 常驻设计）——开窗自动重试
一次后终局回滚恢复网收+toast「请重启后重试」；清场态（重启后）开窗稳定成功。

## 11. M4 设置行精确导航回归（2026-11-07 真机，2.24.5 修复）

盲导航（菜单转格）不可靠（DOWN=-1 回绕+注入丢失），改用 'Q' 读屏逐级确认：
`A5` 设置一级 → 4×DOWN（0-4 mod 11=设备参数行）→ CLICK → 4×UP（PAR_ROW_PUSH=4）
→ CLICK → 设置行 async 开窗链。回归揪出并修复四缺陷：

| 缺陷 | 实证 | 修复 |
|---|---|---|
| **ap_pool slot_alloc 对齐 slack 缺失（M2 潜伏）** | 会话结束自动关窗 `CORRUPT HEAP: Bad tail 0xbaad5678 got 0x200` → `multi_heap_free head!=NULL` assert 重启（两次）；heap 只保证 8B 对齐，raw 落 8-mod-16 时 TCB 尾写越块尾 | malloc 尺寸 +15B 对齐 slack（TCB 恒在块内） |
| **heal 竞态（CLOSING 期 rebuild）** | 关窗 `closeListener` 后 heal（旧判 `s_apWin!=0`）立刻 rebuild → 池 slot5 被占 → `ap_pool_release BUSY` → 池 23K 泄漏 + `s_apWin=0` 但侦听仍活 | heal 只允许 WAITING/SESSION（2/3）；关窗池回收失败重试一次；`winOpenRollback` 事务化回收（起栈失败路径不漏池） |
| **自动关窗跑 lv_timer 上下文** | timeout/session-end 直调 `cast_ap_window_close`（池等待最长 3s+重试）= UI 冻结+TWDT 风险（M5 只移了显式开/关窗） | 自动关窗先烙 CLOSING 再投 `castWinTask` 队列 |
| **CastUI 倒计时残留** | CLOSING 期 `left==0` 先写「窗口 00:00」，旧恢复判据 `s_lastLeft!=0` 永不命中 → 关窗后残留 | `s_winShown` 标志判恢复 |

真机回归结果：池 cut 6/6、全任务 from pool、倒计时 04:27→03:45 递减、关窗
`pool released`（free 66K/largest 31732）、引导文案恢复、raop 两轮会话 e2e PASS、
二次开窗跨会话复用 PASS、零 panic。

## 附：架构翻转终局——窗口模型退役→章程模型 M（2.24.11，2026-11-07）

**用户拍板「回归章程：常驻侦听+停车让位」**。本方案（会话式按需开启，2.24.4-2.24.10
六连发 id=256-262）整体退役归档：按需抠内存的边界问题五版修不完（页钩子/倒计时语义/
哨兵守错端口/「连接半天」=accept 阻塞超 OPTIONS 4s）——根因=交互模型类需求（常驻语义/
生命周期绑定）未在方案期纳入状态机，靠补按击入口与哨兵打补丁。

**M 模型落地（commit 81af07b，beta id=263）**：
1. 常驻侦听：cast_try_start_ap 置 setListenWanted(true)，完整栈一次建全（会话面
   output/receiver init+RTSP 7000+mDNS）。窗口遗产 mDNS-only 分流=receiver 面 NULL
   → RECORD 恒 500（「假活」取证：OPTIONS 200 是 heal 重建 accept 的假象）。
2. admit=纯拒因门+水位门不停车（accept 即停车两缺陷：阻塞 OPTIONS 4s 超时；探针
   误停网收）。停车让位统一挂 PLAYING 事件 take 序列（静音→DAC→功放→park 有序链）。
3. heal 门 cast_airplay_session_live→cast_airplay_owning（owner 置位早于
   CLIENT_CONNECTED——park→heal 复活竞态封口，取证=网收响一声又停+释放门超时）。
4. 恢复账三守卫：preempt 尾 release 加 s_preempting 守卫（防提前消费）；恢复分支
   独立于 mine（owner=NONE 悬挂形态也恢复）；arbitrate(false) 无条件走 release。

**真机验证（COM44）**：7000 OPTIONS→200 OK+mDNS 双服务；网收在播→raop 推全 200→
停车→出声（mute-off reason=pcm ap_decoded=92）→teardown→网收自动恢复（free 60.7K/
largest 25.6K）。遗留=iPhone 真推待用户。批4 硬数据（池化资产）见 memory
airplay-window-pool-plan 历史版本归档。
