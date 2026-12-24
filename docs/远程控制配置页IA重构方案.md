# 远程控制配置页 IA 重构方案 v2.0（分组导航 + 源二选一 + RC 页内大文本编辑）

- 立项：2026-11-15（用户需求：设置界面重排；订阅/播客「订阅地址/本地大文本」二选一；WebDAV 同组；收音机清单/频率名称维护；**门户后期取消、全部配置迁 RC 页**）
- 状态：**v2.1（互审轮 2 全吸收定稿——4×P0 修复+9×P1 落点，审词「修复后可进入编码」）**
- 关联：docs/远程控制主页IA重排方案.md（⚙ 独立配置页宿主）、**docs/三源订阅化方案.md（设备端现状权威）**、lib/RadioSub（电台同步链）、lib/PodSub（播客订阅，本地链既有）、docs/远程控制配置页二期方案.md（前案「批量 TXT 不做」挂账——**本批被用户翻案推翻，见 §1.1**）

---

## 1. 需求与定位变更

### 1.1 用户需求原文（不可裁剪）

> OK，这个设置界面不忍直视啊。保存按钮到处都是，没有章法，我的诉求是，网收中订阅类，可以走订阅，或自定义维护（都改成订阅源一样的文本格式吧，把格式）维一，播客类，也跟订阅类是一样的意思，二选一，要不一个订阅地址，要不就是本地一个大文本框，webdav 是要维护好账号密码，要跟订阅，播客在一块，收音机，要支持节目清单维护，频率名称维护，你全网搜索一下，一个好的设置界面应该是怎么做。先出方案，互审。

> （v2.0 追加）算了，我知道了。后期我可能会取消那个界面（门户），那个界面只做基本的 WiFi 密码配置，其他的配置内容都在这些 RC 网页中来配置。所以我的诉求是，我希望简单的直接通过编辑一个大文本来维护订阅或播客源，跟订阅源的文本格式一样。你再考虑下方案。

### 1.2 定位变更（对前案挂账的正式推翻）

- **门户退化为仅 WiFi 密码配置**；全部配置内容迁 RC 页（用户定案）；
- 前案（配置页二期方案 :17）挂账「目录 TXT 批量导入/导出不做，门户仍是批量编辑工具」——**该挂账的前提（门户承担批量编辑）被用户翻案推翻**，本批正面解决：**RC 页内置大文本编辑器**，大文本经**分块传输协议**过 RC 通道（§5）；
- 互审轮 1 的 P0-2c 推荐（维持前案口径）**作废**，按用户新定位执行 a 方案（分块上传）。

## 2. 调研结论（设置界面范式，四条）

| # | 范式 | 落点 |
|---|---|---|
| 1 | Control Panel 型：设置收拢为「左列目录+右列内容」面板（Synology DSM） | 配置页内部左列=设置目录、右列=组内容 |
| 2 | Per-section save + dirty 门控（Primer/Schoger/Elastic 一致） | 每节一个保存钮、统一位置（节底右）、dirty 才亮 |
| 3 | 分组按用户心智：内容源（订阅/播客/网盘）/ 收音机 / 系统 | 三组 |
| 4 | 模式切换用显式控件（segmented），字段互斥显隐（NN/g） | 订阅/播客各带「订阅地址 / 本地文本」切换 |

## 3. 目标 IA

```
配置页（⚙ 独立屏）
┌──────────────┬──────────────────────────────────┐
│ 设置目录      │  [右列=选中子项的内容]             │
│ ▸ 内容源      │  ┌ 网络收音机源 ───────────────┐   │
│   ├ 网络收音机源 │ │ 数据源：(●订阅地址 ○本地文本)  │   │
│   ├ 播客源     │  │ [订阅 URL] 或 [大文本框+保存] │   │
│   └ WebDAV    │  │ [存为本地副本]（URL→一键转本地）│   │
│ ▸ 收音机      │  └────────────────────────────┘   │
│   ├ 节目清单   │  （播客源同构 / WebDAV / 收音机两节│
│   └ 频率名称   │   / 系统组 同构…）                 │
│ ▸ 系统        │                                   │
└──────────────┴──────────────────────────────────┘
```

三组：内容源（网络收音机源/播客源/WebDAV——用户点名同组）、收音机（节目清单=预置台维护、频率名称=FM 台名）、系统（OTA/天气/设备信息只读）。

## 4. 订阅/播客「二选一」（语义）

| 源 | 模式 A：订阅地址 | 模式 B：本地文本 |
|---|---|---|
| 网络收音机 | RadioSub URL 拉取（现状） | 设备本地 TXT（LittleFS `/radio/subs.txt`，格式=URL 拉取格式逐字一致），同步链读本地走既有 configTxtImport |
| 播客 | PodSub URL 拉取（现状） | 设备本地 TXT（LittleFS `/pod/subs.txt`，**PodSub 本地链已存在**——PodSub.cpp:814-842 podsub_get/set_local + 门户 /api/pod 双通道先例） |

- 模式位持久化（NVS）；**编辑保存成功即自动切本地模式**（用户心智：编辑了本地文本就是在用本地文本）；切回订阅地址=显式切换；
- 本地文本的编辑在 **RC 页大文本框**（§5 分块通道）——**门户不再承担**。

## 5. 大文本分块传输协议 v2（互审轮 2 全吸收修订）

**约束**（互审实锤）：RC_BODY_MAX=512B/请求、RC_RESP_MAX=8192/响应、写限流 500ms、**播放态 lwip pbuf 饿死窗口 ~2.3KB 响应即挂死**——播客 TXT ≤4KB、电台 TXT ~155KB 均超限数十至数百倍。**正面解=分块协议+LittleFS 流式落盘（设备端永不全量驻留 RAM）**。

### 5.1 上行（编辑保存）

```
POST /api/rc/txt/begin  {"kind":"net"|"pod"}                → {sid, mtime}（开 LittleFS 临时文件
                                                                /radio/.tmp_subs、/pod/.tmp_subs——
                                                                **挂载点相对口径**，实落 /cfg/...，目录需 mkdir；
                                                                同 kind 单飞：新 begin 删旧临时+旧 sid 失效；
                                                                返回文件 mtime 供 commit CAS）
POST /api/rc/txt/chunk  {"sid","seq":N,"data":"<base64>"}    → {recv:N}
                                                                ·seq 0 起连续，设备端校验 seq==recv，
                                                                  不符 409 终止会话（防乱序/重复/丢块）
                                                                ·data=base64（设备端解码 12 行——**不使用
                                                                  rcJsonStr**：其对 \n 转义「吞反斜杠」
                                                                  会把换行变字面 n（RcCmdLogic.h:353-367
                                                                  实锤），base64 无转义歧义）
                                                                ·base64 后 ≤412B < 512 ✓（300B 原文→400B
                                                                  b64；解码按字节 append，汉字 3 字节
                                                                  跨块无害——字节流拼接后整体解析）
                                                                ·累计上限：net=256KB（对齐
                                                                  RADIO_SUB_TXT_MAX）/ pod=4KB（对齐
                                                                  PODSUB_LOCAL_MAX），超限 413 终止会话
                                                                ·独立 50ms 节流（豁免 500ms 全局写门：
                                                                  协议化传输非误触防护）
POST /api/rc/txt/commit {"sid","mtime":N}                    → mtime 与 begin 返回不符=409（防盲写：
                                                                  编辑打开期间文件被同步链重写的丢更新保护；
                                                                  单用户低风险，轻量 CAS）
                                                                ·kind=pod：rename 原子替换 /pod/subs.txt
                                                                  （**bak 式**：rename 旧→bak、rename 新→
                                                                  正式、成功删 bak——对齐 ConfigStore 先例，
                                                                  回避 PodSub remove+rename 的丢文件窗口）
                                                                  →podsub_request_refresh() 联动刷新
                                                                  →自动切本地模式
                                                                ·kind=net：rename 正式 /radio/subs.txt
                                                                  →**异步导入**（commit 不内联试解析——
                                                                  configTxtImport 的 CtxParser ~4KB 栈在
                                                                  rctl 8192B 任务上真机 canary 实证
                                                                  main.cpp:1650——**竞技场语义**：置待同步
                                                                  标志→netSvc 30s 窗口→竞技场 14336B 栈
                                                                  跑 radioSubSyncOnce→configTxtImport
                                                                  →失败经状态查询端点回显行号）
                                                                  →自动切本地模式
超时清理：begin 后 5 分钟未 commit，下次 begin/状态查询时删临时文件（惰性）
```

- **内存安全**：每 chunk base64 解码 ≤300B 追加写文件，155KB 全程不驻留 RAM；
- **原子性**：bak 式替换（对齐 ConfigStore 先例），断电可恢复；
- **页面串行发送为协议约束**（HTTP 无顺序保证，串行+seq 双保险）。

### 5.2 下行（编辑打开时取全文）

```
GET /api/rc/txt/export?kind=&off=N   → {total, off, eof, text:"≤2KB base64"}（分块读正式文件）
```

- **块 ≤2KB base64**（≈1.5KB 原文/块——**播放态 pbuf 饿死窗口 ~2.3KB 实锤**，1.5KB 留余量；播放态如仍推不动，RC_SEND_DEADLINE_MS 5s 弃连+页面重试自愈）；
- 正式文件不存在（从未编辑/存副本）→ 返回空文本+eof 标记（非 404，页面初始空 textarea）；
- 155KB≈80-100 块 ≈3-5s；页面按 off 串接（base64 解码后拼接，字节流无跨块字符问题——**按块边界切原文字节**，页面 TextEncoder/Decoder 处理 UTF-8 边界）。

### 5.3 页面传输 UX

- 保存：textarea → TextEncoder 字节流 → 按 300B 切块（**UTF-8 边界回退**：块尾字节是 3 字节汉字中间则回退边界）→ base64 → 逐块串行 POST（**协议约束：串行**）→ 进度提示（「上传中 x/y 块」）——电台 155KB≈520 块≈40-60s（诚实标注）；播客 4KB≈14 块≈2s；
- **已知边界**：①上传会话期间 RC 单客户端状态机被占用，**主页控制（切源/音量）无响应 26-60s**（用户心智=保存中，页面传输期禁用其它入口并提示）；②155KB 级大文本手机端 textarea 编辑体验一般（桌面最佳）——开放项：手机端只读（默认不做限制）。

## 6. 设备端改动清单

| # | 改动 | 位置 | 量级 |
|---|---|---|---|
| D1 | 电台源模式位（NVS radiosub/mode）+ 本地 TXT（/radio/subs.txt）+ radioSubSyncOnce 取数分叉（**mode 感知前置门**：mode=local 时不要求 s_url 非空、WiFi 门仅 mode=url 检查——本地读文件不需要网络）+ **radioSubRequestImportLocal()**（commit 后的本地导入请求入口，绕过 radioSubRequestRefresh 的 URL 门）+ **存为本地副本=强制 URL 拉取一次、原文落盘 subs.txt、切 mode=local**（导入仍走既有转换链——落盘原文与转换分离） | lib/RadioSub | 中 |
| D2 | 播客源模式位（NVS podsub/mode）+ fetchList 分叉（mode=local 读 /pod/subs.txt；mode=url 照旧；WiFi 门同上按模式豁免） | lib/PodSub | 小 |
| D3 | 大文本分块端点组：txt/begin、txt/chunk（seq 校验+累计上限+50ms 节流）、txt/commit（mtime CAS+bak 式替换+异步导入联动）、txt/export（2KB 分块+空文件态）——**RC_ENDPOINT_N 34→38 同步 kKnown 表+static_assert** | lib/RemoteCtl（路由）+ lib/RadioSub（导入复用） | 中 |
| D4 | 页面：内容源组 UI（segmented+URL/大文本框+分块传输+进度+传输期入口禁用）、三组导航、dirty 门控 | rc_app.js | 中 |

## 7. 页面改动清单（配置页内部重排）

| # | 改动 |
|---|---|
| P1 | cfgPane 拆三组；左列配置目录（组/子项，applyFolds 复用）；右列=选中子项 |
| P2 | 内容源组：网络收音机源（segmented+URL 或 textarea+存为本地副本+dirty 保存）、播客源（同构）、WebDAV（既有字段+保存） |
| P3 | 收音机组：节目清单（预置台维护，fm/presets 既有端点）、频率名称（fmnamesop 迁入） |
| P4 | 系统组：OTA/天气/设备信息（迁入） |
| P5 | dirty 门控（每节初值快照+变更检测，保存钮节底右统一样式） |
| P6 | 版本戳 bump；单源三处同步显式清单（tools/rc_page/rc_app.js / tools/rc_page/rc/app.js / OTA-Manager/app/web/rc/app.js，cmp 防漏） |

## 8. 回归清单

- [ ] 三组导航/子项切换；dirty 门控三态（改→亮、存→灭、切组未保存提示）；
- [ ] 大文本全链：打开（export 分块拼全量）→编辑→保存（chunk 分块+commit）→**跨重启持久**→播放链按本地源刷新；
- [ ] 电台 155KB 级全文上传/下载实测（计时）；播客 4KB 级同；
- [ ] commit 校验失败路径（坏文本→422+回滚→旧文件完好）；
- [ ] 模式切换持久化（跨重启）+ 取数分叉（本地模式断网仍正常拉源）；
- [ ] WebDAV 保存/清除回归；收音机组预置台/频率名称回归；系统组 OTA 回归；
- [ ] 390/桌面双视口；node --check + 版本戳 + 三处单源同步。

## 9. 已知边界

1. 155KB 级大文本手机端 textarea 编辑体验一般（桌面最佳）；上传 40-60s 有进度条；
2. 本地模式=快照语义：URL 源更新不会自动进本地副本（需重新「存为本地副本」）——本地模式的意义就是脱离 URL 自主维护；
3. chunk 传输中断：临时文件惰性清理（5 分钟），正式文件不受影响；
4. 大文本编辑不设鉴权（与 RC 整体一致，局域网使用定位）。

## 10. 互审记录

**轮次 1（2026-11-15，opt-review-sol）：FAIL（对 v1.0）——3×P0 全吸收**：

| 编号 | 摘要 | v2.0 落点 |
|---|---|---|
| P0-1 | 播客本地文本**已存在**（PodSub.h:6 优先级 URL>本地 /pod/subs.txt；podsub_get/set_local 既有；门户 /api/pod 双通道先例）——v1.0 误标新增 | §4 表修正（现状列）；D2 改「模式位分叉」小改 |
| P0-2 | srctxt 大文本通道被 RC_BODY_MAX=512 × 前案挂账双重否决——v1.0 的 GET/POST srctxt 不可行 | §1.2 用户翻案推翻前案挂账（门户取消）；§5 分块协议正面解决（LittleFS 流式、内存安全、独立节流） |
| P0-3 | 订阅同步链模块指错（本体=lib/RadioSub 的 radioSubSyncOnce；RbSync 已退役、SubSync 是状态聚合） | §4/D1 位置改 lib/RadioSub |
| P1-1 | 电台订阅 URL 在 RC 无读写端点（缺口） | §7 P2 内容源组含 URL 维护（/api/rc/cfg 扩 radiourl 或独立端点，编码期定） |
| P1-2 | 模式位优先于 s_url 的取数分叉规则 | §4 显式规则 |
| P1-3 | 目录双入口心智锚（数据源模式显示） | §3 图（目录编辑卡显示当前模式，编码期落 UI） |
| P1-4 | 分块限流（500ms×390 块拖垮） | §5.1 chunk 独立 50ms 节流（豁免全局写门，理由在案） |
| P1-5 | srctxt GET 无鉴权暴露面 | §9 边界 4（局域网定位，与 RC 整体一致，如实记录） |
| P2-1/2/3 | 文档引用改三源订阅化方案/存为本地副本设备端零新建/单源清单化 | 已改/§4.2 D1/D2/§6 P6 |

**轮次 2（2026-11-15，opt-review-sol）：对 v2.0 分块协议复核——**判定「架构方向可行，骨架成立」，4×P0+9×P1+6×P2 全部为文档层可修复项，v2.1 已吸收（即本文档 §5 现行文本）**：

| 编号 | 摘要 | v2.1 落点 |
|---|---|---|
| P0-1 | **rcJsonStr 转义缺陷实锤**（\n 吞反斜杠变字面 n——RcCmdLogic.h:353-367）——chunk data 原文 JSON 载体会毁行结构 | §5.1 data 改 **base64**（无转义歧义，设备端解码 12 行） |
| P0-2 | **commit 内联 configTxtImport 跑 rctl 8K 栈=canary 实锤**（main.cpp:1650 CtxParser 前科；对照 wprov 16K 栈才能直跑）——试解析必须离开 rctl 栈 | §5.1 kind=net 改**异步导入**（rename+置标志→netSvc 30s 窗口→竞技场 14336B 栈下拍跑 radioSubSyncOnce→失败经状态回显） |
| P0-3 | **URL 空场景死链**（radioSubRequestRefresh 首行 !s_url[0] 拦截+radioSubSyncOnce 开头清 pending——本地模式核心场景=从未配 URL） | D1 补 **radioSubRequestImportLocal()**（绕 URL 门）+radioSubSyncOnce 前置门 mode 感知；回归清单加「URL 空+本地文本」主场景 |
| P0-4 | **export 6KB 块 vs 播放态 pbuf 饿死窗口**（~2.3KB 即挂，两次实锤） | §5.2 块降至 ≤2KB base64（≈1.5KB 原文）+§9 边界 1（播放态提示+5s 弃连自愈） |
| P1-1 | chunk 无 seq（乱序/重复/丢块不可检测） | §5.1 seq 连续校验，不符 409 终止；页面串行为协议约束 |
| P1-2 | 转义膨胀断言不成立（最坏 600B+外壳>512）+切块算法缺（汉字跨块） | §5.1 base64 选型消歧义；§5.3 切块=TextEncoder 字节切+UTF-8 边界回退 |
| P1-3 | WiFi 前置门未列入 D1/D2（本地模式断网回归项会 FAIL） | D1/D2 补「WiFi 门按模式豁免」（本地读文件不需网络） |
| P1-4 | rename 原子声明与项目先例不符（PodSub remove+rename 有丢文件窗口） | §5.1 改 **bak 式**（对齐 ConfigStore：旧→bak、新→正式、删 bak） |
| P1-5 | pod commit 无刷新联动 | §5.1 pod 分支补 podsub_request_refresh() |
| P1-6 | 「存为本地副本」设备端无条目 | D1 补（强制 URL 拉取→原文落盘→切 local；落盘与转换分离） |
| P1-7 | chunk 累计无上限（写爆 LittleFS 分区） | §5.1 累计上限 net=256KB/pod=4KB，超限 413 终止 |
| P1-8 | 上传会话独占 RC 单客户端 26-60s 影响面未声明 | §9 边界 2 如实记录+页面传输期禁用入口 |
| P1-9 | 大文本无 CAS（盲写丢更新） | §5.1 begin 返 mtime、commit 带回校验 409（轻量 CAS） |
| P2-1~6 | RC_ENDPOINT_N 38 护栏/路径挂载点相对口径+mkdir/export 空文件态/sid 规则（单飞+旧失效+错 sid 409）/命名对照与节流分工/回归补 6 项 | §6 D3/§5.1/§5.2/§5.1/§5.1/§8 已吸收 |

**轮次 2 解除的疑虑（架构背书）**：LittleFS 容量/擦写寿命充足（3.375MB 分区 <10% 写量）、commit PSRAM 无虞（瓶颈在栈不在堆）、export 并发撕裂安全（littlefs rename 语义=打开句柄快照）、50ms 独立节流可行、「commit 置标志→竞技场导入链」插入点真实存在且无周期重导入。**判定原文：「分块协议骨架成立，v2.1 修复 4×P0+吸收 P1 后可进入编码」。**

## 11. 实现状态（2.26.18，2026-11-15 已烧真机）

- [x] 设计稿 v1.0 → v1.1（轮 1 吸收）→ v2.0（门户翻案+分块协议）→ **v2.1（轮 2 全吸收定稿）**
- [x] 互审轮 1+2（记录见 §10）
- [x] **编码+整机验收（2026-11-15 真机 COM43，fw 2.26.18）**：
  - 设备端：D1 RadioSub（模式位 NVS radiosub/mode+本地 TXT 取数分叉+radioSubRequestImportLocal 绕 URL 门+radioSubSaveUrlToLocal 存为本地副本+applySubText 提取共用）/D2 PodSub（模式位+fetchList 分叉+podsub_save_url_local）/D3 RC 六端点（txt/begin·chunk·commit·export·mode·snap，RC_ENDPOINT_N 34→40）+cfg radiourl 键；
  - 页面：三组导航（内容源/收音机/系统）+内容源二选一（数据先取后渲）+大文本编辑器（手机可编辑）+保存统一 dirty 门控；
  - **编码期抓出并修复 4 个新 bug**：①rcTxtHandle 四分支共用 begin 体（commit/mode/snap 全被吞——curl e2e 400 实锤）→分支独立；②export 4.6KB 栈数组在 rctl 8K 任务爆栈（连接 RST）→static 缓冲；③chunk FILE_APPEND 在刚 remove 的路径上不落盘→seq==0 用 "w" 其余 "a"；④**dataBuf 392B 容量截断 400B b64**（数学指纹 391//4*3=293 对上）→容量=MAX*4/3+16；
  - **页面抓出并修复 2 个新 bug**：⑤bindFmMode IIFE 从未闭合吞掉 pollOnce/pollGate/启动区（深度轨迹定位）→闭合；⑥**kind 字符串 vs 数字量纲**（页面传 "pod"，设备 rcQueryInt 只认 0/1→静默读错文件）→全链数字化；
  - 验收：**大文本全链 curl e2e MATCH=True**（610B 中文多行：begin→3 chunk→commit→export 逐字节一致）；native 23/23；双模拟器重编绿；页面 6 子项导航/二选一回显（podMode=1 本地/radioMode=0 url）/textarea 520 字符回显/模式切换持久化全链真机 PASS；RAM 44.4%→未超线；
  - 遗留：播客源首次打开 textarea 需等 export 分块（~1s）；保存期间主页控制接口占用（方案 §9 边界 2 已声明）。
