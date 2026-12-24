# 远程控制 WebDAV 页签真形化方案（网盘浏览 + 点播 + 自动续播）

- 立项：2026-11-14（用户需求：远程控制页 WebDav 页签当前挂载的是播客，改为真实 WebDAV 网盘浏览点播）
- 状态：**v1.1（互审 FAIL→全吸收修订版）**——P0×3/P1×4/P2×11 逐条落点见 §8/§14；互审准语「修订后无需再审架构，仅复核条款落点即可进入实现」
- 关联：docs/WebDAV订阅播放方案.md（设备端定阅播放页，本方案完全复用其引擎）、docs/远程控制三屏重构方案.md（三屏框架与执行器）、docs/远程控制配置页二期方案.md（31 端点契约与 WebDAV 配置卡）

---

## 1. 用户需求原文（不可裁剪）

> 当前项目的远程控制功能中。webdav 页签现在其实是挂载的播客功能，并不是真实的 webdav 网盘播放文件的选择功能，你根据固件中的 webdav 配置，加载远程文件目录，选择文件进行播放，左侧是目录，右侧是文件列表（既播放列表）播放完成，支持自动续播下一集，同时设备也应跳转到 webdav 播放器页面。先设计方案，互审。然后编码，实现，真机测试。

## 2. 全局影响分析（项目最高指示工作法）

**本改动触碰哪些模块**：

| 模块 | 触碰面 | 风险 |
|---|---|---|
| lib/WebDavUI | 新增 RC 桥（互斥+gen+入口函数+davCreate 待播消费+worker 统一空闲自灭） | 设备端拨轮用户行为必须零变化（覆盖式导航语义保留）；互斥不得引入死锁/长持锁 |
| lib/RemoteCtl | +3 端点 +2 意图 +status wd 块 +rcJudgeSrc 暂停态路由 | 既有 31 端点契约、执行器两段式、限流纪律不得破坏 |
| lib/NetRadio | **零改动**（play_ext_ex/ext_owner/ext_set_auth 全部既有） | 无 |
| lib/WebDav | **零改动**（纯逻辑层原样复用） | 无 |
| tools/rc_page/rc_app.js | pod（WebDav）Tab 重写；net/fm/cfg Tab 不动 | 左列分组折叠/右列渲染等既有机制复用 |
| OTA-Manager | app.js 单源同步拷贝（/rc/ 白名单路由不变） | 无 |
| 推送仲裁（CastSvc） | **零改动**——play_from 既有 cast_arb_take 路径原样复用 | 无 |
| 配置门户 | **零改动** | 无 |
| OTA/心跳 | 仅版本号 bump 2.26.17 | 无 |

**历史同类形态对账**：
1. **RC 大响应饿死 lwip pbuf**（2026-11-03 实锤，RcCmdLogic.h:31-32「24 条 ~2KB 实测稳」）→ ls 页宽 **24 条**（对齐先例，互审 P0-1）+ 组装循环写前余量守卫；
2. **手写 JSON 拼接行错位/挤收引号**（三度应验）→ status 新增 wd 块后必须 curl+JSON.parse 闭环验证；
3. **跨任务共享状态撕裂**（WebDavUI worker↔LVGL volatile 快照成规）→ RC 是第三个并发方，volatile 单写者模型不够用，升级为互斥协议（§8）；
4. **离页即停播契约**（davDeleteCb 无条件 stop）→ RC 点播必须让设备**跳转到定阅播放页**（用户需求本身与契约同向：页面活着=连播活着）；
5. **Dlna::tick 抢终态消费**（§2.4 tag 化已根治）→ RC 不新开终态消费者，连播终态仍由 WebDavUI worker 独占消费（NetRadio.h:140、WebDavUI.cpp:1092 唯一消费点）。

## 3. 资产盘点（复用面——不新建引擎）

**设备端 WebDAV 全链已在产**（docs/WebDAV订阅播放方案.md，真机验收过）：
- lib/WebDav：PROPFIND Depth:1 非阻塞客户端（§9a 短轮询 + https 短命任务分支 + chunked 去壳 + 401/超时错误码表）；
- lib/WebDavUI：定阅播放页（webdavPage）。**核心可复用件**：
  - 浏览：`s_wcmd=WCMD_LOAD_DIR`+`s_pendingPath` → worker 加载 → `s_entries/s_entryN/s_curDir`（PSRAM 条目 256 上限，mp3/wma/flac 过滤）；
  - 点播：`play_from(idx)`（LVGL 上下文：cast_arb_take(NET)+radio_cmd_power(false)+URL 构造+play_ext_ex(TAG_WEBDAV)）；
  - **自动续播：worker 终态驱动三态机（IDLE/PENDING/PLAYING；EOF/近尾 decode-fail 续播、失败连跳、SUPERSEDED 停队）——本需求「播放完成自动续播下一集」设备端已经存在，RC 点播只要走进同一条 `play_from` 通道即免费获得**；
  - 配置：NVS webdav/{url,user,pwd,dir}（门户/RC 配置卡同源）；
- lib/RemoteCtl：31 端点契约 + 意图执行器（两段式/确认/本地优先/忙门）+ /api/rc/webdav GET+POST 配置端点；
- RC 页（rc_app.js）：「📁 WebDav」Tab 当前=播客主题挂载（netsrcs src=1）；**播客浏览在「🌐 网收」Tab 三源树中仍然完整可用，pod Tab 改造零功能损失**。

## 4. 总体架构

```
RC 页（rc_app.js）「📁 WebDav」Tab
   │ 左列=目录（上级/根/下级目录行）      右列=文件列表=播放队列
   │ status 1s 轮询 wd 块（gen/busy/fail/cur…）——gen 变化才拉 ls
   │ GET /api/rc/wd/ls?off=N              POST /api/rc/wd/nav {idx|act}
   │                                      POST /api/rc/wd/play {idx,gen}
   ▼
RemoteCtl rcTask（HTTP）——校验→入意图队列（不直碰 WebDavUI 状态）
   ▼
RC 执行器（LVGL 200ms）RC_I_WD_NAV / RC_I_WD_PLAY
   │ NAV：webdavui_rc_nav_apply（=enter_dir/go_parent 设备同款路径，不跳页）
   │ PLAY：webdavui_rc_dispatch_play（gen 校验）
   │        ├─ 页已开 → play_from(idx)（设备同款：仲裁+play_ext）
   │        └─ 页未开 → 挂待播+app_ui_go(&webdavPage)（设备跳定阅播放页）
   ▼
WebDavUI 既有引擎（原样复用）
   ├─ worker PROPFIND（浏览；互斥协议 §8 保护共享态）
   ├─ play_from → netradio_cmd_play_ext_ex(TAG_WEBDAV)（唯一 Audio 实例）
   └─ 三态机自动续播（EOF→cur++→start_next）
   ▼
status 「wd」块（gen/busy/fail/cur/st/name/dir）——页面刷新状态机的唯一数据载体
```

**关键定案 D1——浏览状态机在设备侧**：页面只发「进入第 idx 项/上级/根/重载」，路径字符串不过网线（中文/percent-encoding/512B 上限问题整体消失）。左侧目录、右侧文件由页面把同一份列表按 `d` 标志拆两栏。

**关键定案 D2——自动续播=设备引擎**：右列文件列表即 WebDavUI 连播队列（与设备端「点文件=从选中项顺序播到底」同语义）；设备自动前进时 `wd.cur` 随 status 秒级上报，页面高亮跟随。

**关键定案 D3（互审 P0-3）——首载触发链**：RC 页检测 `cfg && gen==0 && !busy && !fail && total==0` → 自动 `POST nav {"act":"reload"}`；设备侧 nav_apply 对 reload 语义对齐 davCreate 状态门：`s_curDir` 为空且 cfgDir 非空 → 载入 cfgDir（RC 首载与设备进页同构），否则重载当前目录。

## 5. 契约变更（RC_ENDPOINT_N 31→34）

### 5.1 GET /api/rc/wd/ls?off=N（GET only）

浏览态快照 + 条目分页。**页宽 8（v1.2 真机修复⑤：播放态 lwip pbuf 饿死窗口 ~2.3KB 响应即挂死、9 条 ~1.3KB 实测稳——长曲名页比 netstations 台名页重，8 条 ~1.1KB 留余量；57 集=8 页，见 §13 轮 4）**；off 缺省 0，`off<0→0、off>total→total`（对齐 buildNetStations 先例）；`eof=本页条数<页宽`。

```json
{"ok":true,"cfg":true,"gen":7,"busy":false,"fail":0,"dirName":"三体一",
 "total":57,"off":0,"eof":false,"list":[{"i":0,"n":"003三体-….wma","d":0,"s":5836820},
 {"i":1,"n":"下一季","d":1,"s":0}]}
```

- `cfg:false`=设备未配置 WebDAV（页面引导去配置卡），其余字段省略为空态；
- `busy:true`=PROPFIND 在途（WiFi 等待/连接/读取最长 ~40s），list 不给（条目数组正被 worker 重建）；
- `fail`≠0=上次加载失败码（-401 密码错/-105 域名解析/-107 连接超时/-116 WiFi 超时/-115 内存不足（https 播放中双 TLS 门）…；页面文案表自行含 -115，互审 P2-2）；
- `dirName`=当前目录末段**显示名**。`s_curDir` 存储态已是 percent-decoded 裸 UTF-8（enter_dir 存 href 解码体、cfgDir 存用户原文，worker 请求时才重编码——build_full_url 注释 WebDavUI.cpp:899-901），**直接取末段不再 decode**（互审 P2-11）；根=空串；
- `d`:0=文件 1=目录；`s`=字节（目录恒 0）；
- `gen`：浏览代数，worker 每次加载完成（成功或失败）+1（uint32，意图 b 字段 int32 承载，实际不可达 2^31，互审 P2-5）；
- **组装守卫（互审 P0-1）**：条目循环写前判余量 `RC_RESP_MAX - s_respN < 384` 即 break，`eof:false` 如实返回本页实际条数（respApp 超限静默丢段=残破 JSON，必须写前拦截）。

### 5.2 POST /api/rc/wd/nav（写限流内；执行器单发不跳页）

`{"idx":N}`=进入当前列表第 N 项（须是目录）；或 `{"act":"up"|"root"|"reload"}`=上级/根/重载。
受理即 202；执行器落 `webdavui_rc_nav_apply`（LVGL 上下文，**不拽设备屏幕**）。边界预检（400/422）在 HTTP 层；执行期 stale（idx 越界/目标已变文件）=静默拒+页面 gen 轮询自愈。**busy 期不拒绝**（与设备覆盖式导航同语义：命令槽 latest-wins 排队，互审 P0-2 修正后错位脏态已根除，见 §8）。

### 5.3 POST /api/rc/wd/play（写限流内；执行器两段式跳页）

`{"idx":N,"gen":G}`=从当前列表第 N 个**文件**起队列连播（gen=页面最近已知代数，执行期严格校验，stale=拒并回 lastErr）。422 not_configured=未配置。
执行：页已开→`play_from(idx)`（页内直接切曲）；页未开→挂待播槽+`app_ui_go(&webdavPage)`→davCreate 以 RC 已浏览目录为初始目录→列表就绪自动起播→**设备屏落在定阅播放页**。导航超时（3 拍未达）=清待播槽+lastErr，不回滚音频（未起播）。

### 5.4 status 扩展「wd」块（互审 P1-2：页面刷新状态机唯一载体）

**配置了 WebDAV（webdavui_cfg_ready）即恒输出**（不播放也输出——否则页面感知不到 gen/busy/fail）：

```json
"wd":{"gen":7,"busy":false,"fail":0,"cur":3,"st":2,"name":"004三体-….wma","dir":"三体一"}
```

- `gen/busy/fail`：与 ls 同源同账（status 1s 携带，gen 变化才拉 ls）；
- `st`：0=空闲 1=起播中(PENDING) 2=播放中（worker 三态机快照，互审 P2-9 口径）；
- `cur`：连播当前项 idx（-1=队未激活）；
- `name`：**与 hero 同源=netradio stationName**（EXT_REQ_TITLE_CAP=48B 截断口径一致，互审 P2-3——超长文件名两端显示一致地短，不以 WebDavUI 全长名造成两处不一致）；`cur=-1`（队未激活）时 name 为空串（完成度审查补账口径）；
- `dir`：目录显示名（同 §5.1 dirName）；
- 未配置 → `"wd":null`。
- 手写 JSON 拼接纪律：**新增块后 curl+JSON.parse 闭环当场验证**（三度应验的坑）。

### 5.5 kKnown 表与意图

- kKnown +`/api/rc/wd/ls`、`/api/rc/wd/nav`、`/api/rc/wd/play`；`RC_ENDPOINT_N` 31→34（static_assert 护栏同步）；
- 意图枚举 +`RC_I_WD_NAV`（a=-1 up / -2 root / -3 reload / ≥0 idx）、`RC_I_WD_PLAY`（a=idx，b=gen）；
- `execTargetReached(RC_I_WD_PLAY)`=`app_ui_current_page()==&webdavPage`；重踢路径补 `app_ui_go(&webdavPage,…)`；`execFail` 对 WD_PLAY 补清待播槽（互审 P1-1 关联）。

## 6. 设备端改动清单

### 6.1 lib/WebDavUI 新增「RC 桥」（webdavui_rc_* 公开 API）

```c
/* rcTask 侧（HTTP 上下文）*/
void  webdavui_rc_init(void);                            /* 静态互斥创建（幂等；见 §6.5） */
void  webdavui_rc_snapshot(WdRcSnap *out);               /* gen/busy/fail/dirName/total/wws */
int   webdavui_rc_entries_copy(int off, int max, WdRcEntry *out); /* 批量拷贝（互斥内），返回条数 */
/* LVGL 侧（执行器上下文）*/
bool  webdavui_rc_nav_apply(int a);                      /* -1 up/-2 root/-3 reload/≥0 idx */
bool  webdavui_rc_dispatch_play(int idx, uint32_t gen);  /* gen 校验→页内 play_from 或挂待播 */
void  webdavui_rc_clear_autoplay(void);                  /* execFail 回滚 */
```

- `WdRcEntry{char name[WDAV_NAME_CAP]; uint32_t size; uint8_t isDir}`=136B；批量出参由 RemoteCtl 在 PSRAM 分配（24×136B≈3.3KB 请求期，buildNetStnPage 先例）；
- gen（uint32）+待播槽（int idx+uint32 gen）为模块新增静态，其余全部复用既有状态。

### 6.2 davCreate 待播消费（RC 点播跳页落点；互审 P1-1/P0-2 落点）

- 状态门加分支：`s_rcAutoPlay>=0` 时初始目录取 `s_curDir`（RC 已浏览目录，**不改写 cfgDir 语义**——无待播时行为与今日完全一致）；
- **davCreate 不再清 `s_entryN`（互审 P0-2 单写者规则）**：旧列表保留到新目录加载完成（worker 完成写回后 refreshReq 重建），加载视觉由 busy 既有分支呈现；
- tickTimerCb 消费：列表就绪（refreshReq 且 fail==0）且待播 idx 有效 → `play_from(idx)` 并清槽；加载失败→清槽（页面经 fail 呈现错误）；
- **davDeleteCb 补清 `s_rcAutoPlay=-1`（互审 P1-1）**：离页=RC 播放意图作废——防「挂待播→PROPFIND 在途→用户离页→日后手动进页幽灵自动起播」。

### 6.3 worker 统一空闲自灭（互审 P1-3：同时补既有「QUIT 被打断后永生」缺口）

- 自灭序列提取公共函数（QUIT 分支与空闲路径共用：`s_worker=NULL→free(stack)→vTaskDelete`）；
- 新判定：`cmd==NONE && s_wws==WWS_IDLE && s_scr==NULL` 持续 30s → 自灭。**覆盖两条路径**：①RC/设备浏览后页未开（新场景）②QUIT 等待 30s 内被新命令打断后重回空闲（既有永生缺口顺带根治）；
- `worker_kick` 与自灭同锁收口（§8 保护集补 `s_worker/s_workerStack`）——kick 恰逢自灭瞬间的 TOCTOU 关闭；
- **页活跃或 PENDING/PLAYING 永不自灭**（设备行为零变化）。

### 6.4 lib/RemoteCtl

- §5 全部端点/意图/执行器接线；ls 处理器：PSRAM 名册批量拷贝→resp 组装（对齐 buildNetStnPage 形态）；
- 预检口径（互审 P2-1）：HTTP 层 `rcGateBusy()`（OTA/闹钟/配网/开机页 →503）；**订阅刷新窗口由执行器 `execDispatch` 首判 `subSyncForceActive()` 复检**（既有机制，NAV/PLAY 均被覆盖，lastErr=「设备刷新中」）；
- **rcJudgeSrc 一行修**：`ns.playState==NP_PLAYING` → `(NP_PLAYING||NP_PAUSED)`——修「WebDAV/网收暂停态音量被路由到收音机记忆槽」同类缺陷（播放中标志仍按 NP_PLAYING）；影响面=net/dlna/ext 暂停态的 vol 路由与 SRC 判定，属纠错非扩权；
- status wd 块（§5.4）；转义缓冲：rcAllocCtlBufs 增配 `s_escWd`（**768B** PSRAM，128B 名含 <0x20 最坏 128×6，互审 P2-8）专供 ls/wd 块。

### 6.5 并发与竞态设计（§8 互斥协议的落点）

- 互斥 `s_rcMu`：**xSemaphoreCreateMutexStatic（静态 BSS ~88B，零堆）+ portMUX 守卫懒创建**（互审 P2-7：双创建不可能，胜者发布指针、败者弃用自有静态区）；
- 持锁段全部为纯内存操作（µs 级）；**锁内禁令**：无 vTaskDelay、无 socket、无 LVGL 调用、无 cast_arb_take（防嵌套锁）；
- worker PROPFIND 网络全程**不持锁**，由 `busy=true` 挡 RC 读（busy 由命令签发方持锁预置+worker 取令牌时持锁维持，互审 P1-4）；
- play_from 在锁外执行（先锁内校验 gen+边界+isDir，解锁后再走既有播放入口）——锁序唯一，无死锁面；
- **跳页分支的 ext_enter 预热前提（互审 P2-10）**：play_ext_ex 冷态槽等待最长 2s——页未开路径经 davCreate:2080 `netradio_cmd_ext_enter()` 天然预热，页已开路径会话已在——实现时不得绕过 davCreate 直呼 play_from 的跳页形态。

## 7. 页面改动清单（rc_app.js）

- `g_wd = {cfg,gen:-1,busy,fail,dirName,total,dirs:[],files:[],loaded}`；
- **刷新状态机（互审 P0-3/P1-2）**：status 1s 轮询的 `wd` 块为唯一载体——`gen` 变化→重拉全量 ls（`off=0` 起逐页 eof 前**每页 24 条**自动续拉，最多 256）；`busy`→左右列呈现「设备正在读取目录…」；`fail`→呈现原因+重试钮（nav reload）；`cfg:false`→配置引导文案；**首载自愈**：`cfg && gen==0 && !busy && !fail && total==0` → 自动 `POST nav {"act":"reload"}`（§4 D3）；仅 WebDav Tab 活跃时发 ls 请求；
- 左列（复用 .lsec/.lrow/applyFolds）：`⬆ 上级`（非根）、`⌂ 服务器根`（非根）、下级目录行（点击→nav {idx}）；
- 右列（复用 .strow/.rhead/.strow.play）：rHead=`📁 <dirName> · N 首`+播放中追加 `· ▶ <name>`；文件行点击→`wd/play {idx,gen}`；高亮=状态 wd.cur 命中行（金色，自动续播可见）；行副行=体积 MB；
- hero：src=net 且 wd 块在→主文案维持 net.station（=wd.name 同源），sub 前缀 `📁 <dir> · `；⏸ 按钮既有 net/dlna 可暂停逻辑天然覆盖 WebDAV（playpause 对 ext 生效）；
- cfg Tab 的 WebDAV 配置卡**原样保留**（配置入口不变）；
- 纪律：大段 markup/分支重构后 `node --check`+全元素存在性断言；页面变量在 IIFE 闭包内，验证走真实链路（playwright fetch 断言）。

## 8. 互斥协议 v1.1（三方收口；互审 P0-2 全吸收）

```
s_rcMu 保护集：s_gen、s_wcmd/s_pendingPath、s_busyReq、s_loadFailRc、
             s_entryN/s_entries（计数与交换）、s_curDir、s_rcAutoPlay(+gen)、
             s_worker/s_workerStack（kick↔自灭 TOCTOU，互审 P1-3）
写者规则（互审 P0-2 核心）：
  R1  s_entries/s_entryN 的唯一写者=worker（加载期锁外逐条写由 busy=true 挡读）；
      LVGL/执行器导航路径一律不清 s_entryN（旧列表保留到新目录完成，视觉由
      refreshReq 重建+busy 分支呈现）——清除「LVGL 清零 vs worker 写入」双写者洞；
  R2  worker 取令牌持锁快照 s_pendingPath 入私有缓冲：剥目录自身首项
      （WebDavUI.cpp:848/452 两处）与完成写回 s_curDir（:1034）一律用快照，
      禁读全局——根除「busy 期 pendingPath 被改→条目 A/目录 B 错位脏态」；
  R3  命令签发方（enter_dir/go_parent/davCreate/retry/执行器 apply）持锁写
      s_wcmd+s_pendingPath 并同置 s_busyReq=true（互审 P1-4：封掉签发→worker
      取令牌 100ms 窗的 busy 空窗）；worker 取令牌时持锁维持 busy；
  R4  完成写回（快照 s_curDir、gen++、busy=false、loadFailRc、refreshReq）持锁；
持锁纪律：全部纯内存操作 µs 级；锁内禁 vTaskDelay/socket/LVGL/cast_arb_take；
  PROPFIND 网络期不持锁；play_from 锁外（先锁内校验后解锁执行）——锁序唯一。
明确否决：nav busy 拒绝门——覆盖式导航是设备既有语义（命令槽 latest-wins），
  R1/R2/R3 已根除其危害，加门反而改变设备行为（互审建议采纳其病因而非其药方）。
放松原子：s_cur/s_wws（单字对齐，显示性数据，快照读容忍短暂陈旧）。
自愈兜底：一切 stale（gen 不匹配/idx 越界/目标变文件）=静默拒+页面 gen 轮询重拉；
         互斥只保「不撕裂」，保「不后悔」靠 gen 单向代数。
```

## 9. 预算表（互审 P0-1 后重算）

| 项 | 量 | 口径 |
|---|---|---|
| ls 响应 | **8 条/页（v1.2 真机修复⑤，§13 轮 4）**；典型 ~1.1KB；组装循环写前余量守卫（§5.1）双保险 | 播放态 lwip pbuf 饿死窗口实测：9 条 ~1.3KB 稳 / 16 条 ~2.3KB 挂死——8 条留余量 |
| ls 名册 PSRAM | 8×136B≈1.1KB 请求期即释放 | buildNetStnPage 先例 |
| s_escWd | 768B PSRAM 常驻（RC 开启期） | rcAllocCtlBufs 随任务生命周期；单名最坏转义 768B 不截断 |
| 互斥 | 静态 BSS ~88B（CreateMutexStatic） | 零堆 |
| WebDavUI 静态新增 | gen u32+待播槽 8B+worker 私有路径快照 2KB（并入 worker 既有静态大数组区） | 可忽略 |
| worker | 12KB 栈不变；页外空闲 30s 统一自灭 | §6.3 |
| 意图队列 | 4 深 ×2B 新枚举，不变 | — |
| flash | ~+4KB | — |

## 10. 已知边界（如实声明，非缺陷）

1. **https NAS 播放中浏览**受既有双-TLS OOM 门限制（`netradio_ext_active()` 时 PROPFIND 拒，设备端同款）——http NAS 无此限；
2. RC 页不提供「停止队列」端点：暂停走既有 playpause；换源/设备端双击停。首批从简；
3. 条目上限 256（WebDav 既有，s_truncated）；ls 分页最大 11 页；
4. 极小概率「校验后解锁、播放前目录被换」窗口（µs 级）：后果=按新列表同 idx 播放一次，页面 gen 轮询即刻重渲染，不产生悬挂状态；
5. hero/`wd.name` 对 >48B 文件名按 ext 通道 48B 口径截断（EXT_REQ_TITLE_CAP，两端同源一致，互审 P2-3）；
6. `wdav_rc_txt` 设备端无 -115 独立文案（落「网络异常」default），页面 JS 映射表补 -115 独立文案（互审 P2-2）。

## 11. 影响面（交付自查清单）

- [ ] 设备端拨轮 WebDAV 页全流程回归（无 RC 介入行为零变化；覆盖式导航保留）；
- [ ] RC 既有 31 端点抽测（status/vol/source/net/station/fm/band 一组）+ 34 端点 kKnown smoke；
- [ ] 网收 Tab 播客三源树点播不受 pod Tab 改造影响；
- [ ] 推送抢播（AirPlay/DLNA）→ WebDAV 会话让位（SUPERSEDED 停队）→ wd 块 cur=-1/st=0；
- [ ] 全局日志门默认关无新增刷屏（新日志走 LOG_*）；
- [ ] 双模拟器重编（lib/WebDavUI 入 sim）+ sim 场景出图（wdav 场景回归）；
- [ ] native test_remote_ctl 新增 wd 解析用例全绿；
- [ ] rc_app.js 单源同步 OTA-Manager/app/web/rc/。

## 12. 真机验收清单（R 编号）

| # | 场景 | 判据 |
|---|---|---|
| R1 | 未配置→ls 提示；配置后首次进 Tab | cfg:false→配置引导；**首载自愈**（gen==0 自动 reload）→条目与 NAS 实况一致 |
| R2 | nav 下钻/上级/根/重载 | 左列目录跟随，busy→done，gen 递增 |
| R3 | 点播文件 | 202→设备屏跳定阅播放页→出声→设备页显示曲名 |
| R4 | 播完自动续播下一集 | 设备页前进+web 高亮同步前进（status wd.cur） |
| R5 | web ⏸ 暂停/继续 | 播放态切换；**暂停态音量可调且落网收槽**（rcJudgeSrc 修） |
| R6 | 音量 0-31 | 即时生效（net 槽） |
| R7 | **RC 点播跳页后**重进 RC 页浏览 | 设备页与 RC 页显示同目录（共享浏览态；纯浏览不跳页不拽屏） |
| R8 | 播放中 RC 浏览其它目录（http） | 会话不断；https 呈现已知边界文案 |
| R9 | 忙窗（起播+首载）ls | busy 呈现不挂死，6s 超时兜底可重试 |
| R10 | RC 关→开 / 空闲自拆→重唤醒 / kick 悬挂 | 关=拒连；开/唤醒=端点恢复；**6s 重试自愈**（互审 P1-3） |
| R11 | 推送抢播 | 设备让位；wd 块 cur=-1/st=0；断推后不自动复活 |
| R12 | status JSON.parse 闭环 + 34 端点 smoke | 手写拼接零错位 |
| R13 | 设备端拨轮回归：浏览中旋转/连播中换集/离页停播 | 与 2.26.16 行为一致（覆盖式导航保留） |

## 13. 实现状态（2.26.17，2026-11-14 真机四轮迭代收官）

- [x] 设计稿 v1.0 → v1.1（互审全吸收）→ **v1.2（真机修复批回填）**
- [x] 实现：lib/WebDavUI（RC 桥+互斥+gen+待播槽+kick 诚实化）、lib/RemoteCtl（3 端点+2 意图+wd 块+rcJudgeSrc+RcHttp 发送期兜底）、rc_app.js（pod Tab 真形化+busy 重试拉取）
- [x] native test_remote_ctl 23/23 绿（+rcParseWdNav/rcParseWdPlay）；node --check 绿；双模拟器重编绿；RAM 44.4%
- [x] **真机验收（COM43，B388，四轮烧录）**：

| 轮 | 内容 | 抓出的真问题→修复 |
|---|---|---|
| 1 | v1.1 首烧 + curl 链 | ①nav idx 把 isDir 判成拒绝（play 语义误植）→nav/play 判据互补；②status 首拍 wd=null（cfg_ready 不触发 NVS 懒加载）→cfg_ready 内 cfgLoad |
| 2 | 点播链 | ③待播槽 gen 复核必败（davCreate 自身重载必推进 gen 一拍）→改挂槽时**目录快照**判据（同封 arm→消费窗并发 NAV） |
| 3 | RC 页首载（FM 在播） | ④worker 12KB 内部栈 malloc 在碎片堆（largest=3KB）必败且静默=命令槽永 busy→**先 kick 后落状态**+wd_kick_fail_ui 诚实失败态+play_from 前置 kick |
| 4 | RC 页浏览（播放态） | ⑤ls 24 条 ~3.5KB 在播放态 lwip pbuf 饿死窗口挂死（2026-11-03 已知坑复跑，阈值比历史 ~2KB 更紧）→**页宽 24→8（~1.1KB）**+**RcHttp 发送期 5s stall 兜底**（EAGAIN 永续→弃连接重试自愈，全端点受益）；⑥页面 busy 窗空响应照单全收=列表清空不重取→wdFetchPages busy 重试+失败 gen=-1 自愈 |

- [x] 验收结论（R 编号对照 §12）：**R1✓**（cfg:false 引导+首载自愈实测）；**R2✓**（nav 下钻/上级/根/重载+分页 8 页全绿 0.05~0.14s）；**R3✓**（页面点播→202→设备屏跳定阅播放页→出声，**设备屏 PNG 铁证**：001三体·全集1·第 2 集·WMA·0:09/-14:41·VOL 17）；**R4✓**（守望者铁证 t+40s cur 0→1 自动续播+单文件 EOF 队尾收队）；**R5✓**（暂停/恢复+暂停态音量落网收槽=rcJudgeSrc 修复实证）；**R6✓**（v=17 生效保持）；**R7✓**（设备屏与 RC 页同目录同队列）；**R9✓**（播放态 8 页全绿 WORST=0.14s）；**R11✓**（换源 FM→让位收队 wd.cur=-1/st=0）；**R12✓**（34 端点 kKnown 编译护栏+status/ls/nav/play JSON.parse 闭环+UTF-8 字节级 strict 核查）；**R13 部分✓**（互斥下 davCreate/browse/autoplay/连播/离页让位全链零崩溃；物理拨轮手感留用户复测）；R8/R10 不适用或顺带（配置为 http；RC 开关为设置项）
- [x] 页面视觉：390×844 移动视口 + 1060 桌面视口出图 PASS（左目录/右 57 文件/播放高亮金色/面包屑）
- [x] rc_app.js 单源同步 OTA-Manager/app/web/rc/app.js + tools/rc_page/rc/app.js 快照
- 备注：设备存量 cfgDir 曾为 percent-encoded 形态（双重编码 404）——已改 "/"（数据修复非代码）；真机测试中 IAB 面板轮询停摆为测试环境已知坑（坑 12 形态），真浏览器/PWA 前台不受影响

## 14. 互审记录

**轮次 1（2026-11-14，opt-review-sol）：FAIL——3×P0 + 4×P1 + 11×P2，全部吸收如下：**

| 编号 | 摘要 | 落点 |
|---|---|---|
| P0-1 | ls 页宽 40 超 8KB 池风险（最坏 24 条口径 7.2KB；respApp 超限静默丢段=残破 JSON） | §5.1 页宽 24+写前余量守卫；§9 重算 |
| P0-2 | §8 双写者洞（LVGL 清 entryN vs worker 锁外逐条写；worker 剥首项/写回读全局 pendingPath→A/B 错位脏态） | §8 R1/R2 单写者+快照规则；§6.2 davCreate 不清 entryN；**否决 nav busy 门**（采纳病因不采纳药方，保覆盖式导航语义） |
| P0-3 | 首次进 Tab 无加载触发链（rcTask 不 kick worker→空目录假象） | §4 D3 首载自愈（页面自动 reload+设备侧 cfgDir 对齐 davCreate 状态门） |
| P1-1 | davDeleteCb 不清待播槽=幽灵自动播放窗口 | §6.2 离页清槽 |
| P1-2 | wd 块缺 gen/busy/fail=页面刷新状态机无载体 | §5.4 wd 块配置即恒输出 |
| P1-3 | worker kick↔自灭 TOCTOU+QUIT 打断后永生（既有缺口） | §6.3 统一空闲自灭+同锁收口；R10 补判据 |
| P1-4 | 签发→取令牌 100ms 窗 busy 空窗 | §8 R3 签发方持锁预置 busy |
| P2-1~11 | rcGateBusy 口径/-115 文案/48B 截断同源/off 边界/gen int32/R7 判据/锁静态创建/escWd 768/三态口径/ext_enter 预热/dirName 免 decode | §6.4/§5.1/§10.5/§10.6/§5.1/§12 R7/§6.5/§9/§5.4/§6.5/§5.1 对应吸收 |

事实核对表 33 项：30 ✓、3 半 ✗（#30/#31/#32 口径修正已入文）。互审准语：修订后无需再审架构，复核条款落点即可进入实现。
