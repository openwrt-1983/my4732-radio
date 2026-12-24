# 推送「停止让位」全局改版 + AirPlay 回网收速度异常根修方案

- 版本 v1.1（2026-11-11；v1.0 互审 FAIL，按清单修订）
- 状态：待用户确认
- 互审记录：v1.0 FAIL（2×P0 + 5×P1 + 6×P2，opt-review-sol 2026-11-11）；本版全部吸收
- 作者：ZCode 主控

## 0. 用户诉求（2026-11-11 定案，最高约束）

> 0、收到 AirPlay/DLNA 推送请求时，直接停掉当前的收音机/网收/WebDAV 播放、释放原播放任务占用的资源，然后再真实接收推送音频流。推送结束后不回原页面、不恢复原播放，直接回主菜单页面。
>
> 1、AirPlay 推送成功后回网收音调/速度不正常（一卡一卡）；DLNA 推送后回网收正常。查全局根因修复。

工作纪律：全局分析、不打补丁、修 A 不坏 B；真实音乐推送真机测试；全场景压力回归（新增 WebDAV 场景）。

### 0.1 明示的产品决策（互审已确认推导成立）

| 退役项 | 现行为 | 新行为 |
|---|---|---|
| 网收恢复账 | 推送结束自动恢复原台 | 不恢复；推送结束→主菜单 |
| FM 恢复账 | 推送结束自动复电（bgRestore） | 不恢复；同上 |
| 回原页 | `s_preTakeoverPage` 回被抢前页面 | 一律主菜单（仅用户仍在推送页时导航；已离开不拽人） |
| DLNA 轻门复用（2.26.0） | 网收在播时 DL 推流复用 ext 管线 | **退役**——DLNA 与 AirPlay 一律全停让位 |

保留：推送页交互、mDNS/SSDP 常驻侦听、DACP/音量、切歌静音窗、抢播互拆全拆、闹铃/OTA/门户拒推。

### 0.2 决策点 D-1（随本方案呈用户拍板）

**推送受理后是否维持现状「自动拽进推送页」**：现状 `castConsumeTakeover` 会 `app_ui_go(&castPage)`（WebDAV 页等被顶页面当场销毁、走 davDeleteCb 幂等收尾）。本方案默认**保持现状**（用户感知推送开始=进入推送页，交互已有成熟契约）；若用户要"不跳页"，需另行设计页面内提示，工作量另计。默认=保持。

## 1. 现状核对（互审 P0-1 修正，以代码为准）

- **网收/WebDAV 被推送抢占时已经是"全停"**：`netradio_park_for_window()` = STOP + collect + 任务退栈三连（`s_taskExitReq`+`vTaskDelete`，2s 上限；NetRadio.cpp:3147-3178），页面门被 `s_parkBypass` 旁路。任务退出日志 `task exit (collected, parked)`。**不存在"task 存活的半停"。**
- WiFi：网收 STOP 消费时 `s_wifiWant` 已清，靠 2min keep 窗 + `WIFI_HOLD_AIRPLAY/DLNA` hold 位（服务开启常驻+tick 维护+admit 补置）维持——**hold 机制已存在，无需新造移交动作**。
- AirPlay 接收面开机常驻（`setListenWanted(true)` 一次建全，2.24.11 章程模型 M）；DLNA 服务面同样常驻。**admit 不停车、PLAYING/playUri take 停车**是现行模型。
- 差异真相：AirPlay 路径现状=全停+无恢复账问题（等本方案退役恢复账）；**DLNA 路径的轻门复用（2.26.0）是唯一"不停车"残留**——这正是诉求 0 要消灭的。

## 2. 方案 A：停止让位改版（增量收敛为三点）

### 2.1 增量一：DLNA 轻门退役（DL 分支补全停链）

- `castAdmitDl` 删除 `cast_mem_admit_light()` 管线复用分支（CastService.cpp:937-941）：DLNA 与 AirPlay 同口径——admit 只做内存门复核，**不停车**。
- 全停挂 **DL take（playUri 时点，`castArbitrateDl(playing=true)` → `castArbTakeSequence(DLNA)`）**，严禁进入 admit/SOAP 同步路径（2.26.1 先例：admit 内同步拆解 → OPTIONS 4.15s > 4s 红线）。DLNA SOAP Play 响应预算 ≥10s（控制点宽松），全停链最坏 ~4.7s（park 等退栈 2s + 释放门 1500+600+600ms）可容纳；实现时插桩实测回填。
- 退役安全性（互审 P1-2 关闭项）：netradio 任务栈已静态化（14336B，无堆凑栈问题）、Audio 装载有 adopt 旁路低门（8K/512B）、warmup 停车通道在场——轻门注释里"ext 14.3K 任务重建失败=受理后无声"的原始前提已拆除。
- 轻门删除后 `cast_mem_admit_light()` 及其逻辑头注一并清理（含 sim 对应注态）。

### 2.2 增量二：恢复账退役

- take 序列删除 `s_netWasUpAtPush`/`s_radioWasUpAtPush` 置位；`castArbReleaseSequence` 删除 FM/网收恢复两段。
- **release 全调用点核对表**（防漏删成死状态，互审 P2-2）：`castArbitrateAp(false)`（AirPlay.cpp:102/131）、`castArbitrateDl` 终结沿（Dlna::tick）、`castPreemptFor` 尾部（CastService.cpp:762）、`s_stopReqDl`（:1974-1987）、WiFi 掉线 10s 拆栈（:2000-2009）、take 超时 2s 兜底（:2147 附近）。
- 互拆守卫②（另一推送在持不消费）随账退役自洽：互拆本就在 take 序列内全拆（take AP 含 `Dlna::stopStream`、take DL 含 AP 全拆）。`s_preempting` 窗保留（页面跳转/账务交还仍需）。
- WebDAV 无恢复语义：WebDAV 在播被推送 → 全停后**不回放**（推送结束回主菜单，WebDAV 需用户重进）。

### 2.3 增量三：推送结束 → 主菜单

- `castConsumeReturnPage`：目标 `s_preTakeoverPage` → **`&menuPage`**（MainMenu.h:13 已核实存在，CTX_HOME）。
- 导航条件增加 `onCastPage`（用户仍在推送页才导航；已离开不拽人）。宽限窗/熄屏挂起/OTA/闹铃例外保留。
- native：`cast_return_decide` 用例组扩展 tgt 语义（CastServiceLogic.h:179-192 既有组）。

### 2.4 顺手真洞修复（互审 P1-3）

`extStopFull` 的「owner=NETRADIO 且未连」分支立即 `WiFi.disconnect(true)+WIFI_OFF` **不查 hold 位**（NetRadio.cpp:840-845）——推送握手期窄窗会硬拆网。对齐 :1531 的 `wifiHoldActive()` 复核模式。

### 2.5 明确不做

- 不重写 AirPlay 既有全停链（已是全停）。
- 不做推送结束恢复（用户定案）。
- 不改推送开始时的跳页语义（D-1 默认保持现状）。

## 3. 方案 B：AirPlay 回网收速度异常（先取证后修）

### 3.1 根因域锁定

DLNA 正常=旧轻门复用管线（同一 Audio 对象，无 park/adopt 循环）；AirPlay 异常=AirPlay 用 ap_output 自己的 I2S 通道（park→adopt 循环）。**问题域=park/adopt 链的档位漂移。**

### 3.2 取证步骤（先行，真机，不动行为）

1. 插桩：`audioI2sChanPark/Adopt` 打印 descs/frames/调用方；`i2s_config()` adopt 分支打印升档评估三值与结果（rebuild/fallback）；tele 已有 dmaDesc。
2. 真实音乐矩阵（pyatv 推真 MP3 / DLNA 推 NAS 真曲目）：
   - AirPlay → 网收 44.1k 台；AirPlay → 网收 48k 台
   - DLNA → 网收 同两台（对照组）
   - **降档前置场景**：FM 长播碎片期（intLargest≈7K）后推 AirPlay → 回网收
   - **交替轮**：AirPlay↔网收交替 ≥5 轮，记录每轮 park/adopt descs/frames 链 + dmaDesc 全程（2.26.1 报告形态=desc=2 深降档）
3. 判据：dmaDesc 全程、adopt 日志、tele loopGap/pcmDrops、听感。

### 3.3 根因假设（取证数据裁决）

| # | 假设 | 验证特征 | 修法方向 |
|---|---|---|---|
| H1 | **ap_output adopt 侧无升档评估**（与 Audio.cpp:6311-6328 不对称）——AirPlay 从 Audio 停车链认领低档后固化 | AirPlay 期 dmaDesc 低于设定档；Audio 侧 adopt 日志显示低档 | 修法①：ap_output.audio_output_start 补 2.24.12 同款升档评估（descs<设定 且 DMA 堆够 → del+new） |
| H5 | **Audio 侧升档评估盲区（2.26.1 已挂账未闭环）**：降档梯选中低档**成功**的会话，下一次 adopt 升档评估未覆盖"降档梯成功恢复路径" | 降档前置场景后 desc=2/4 固化多轮 | 修法②：i2s_config() 升档评估扩展覆盖降档梯成功路径（记账档与生效档对账） |
| H2（降级为排除项，互审 P2-6） | 停车元数据缺 clock/slot | 两侧 adopt 均全量重配（Audio.cpp:6340-6366 / ap_output.c:241-250），停车形态不泄漏 | 无需修；取证仍记录 clock 作证据链 |
| H3 | 会话终结时泵在写、通道带在途 DMA 被停车 | 杂音伴生 | audio_output_stop 先 flush 再 park（顺序收口，防御性） |
| H4 | reconfigI2S 基线被 2.26 改动破坏 | sr 切换日志缺失 | 对账同名接口逐行 diff |
| 排除 | ap_hw_latency_us 按 44100 写死（ap_output.c:216-218） | 影响 AirPlay 期延迟模型，不影响回网收 | 列排除项 |

修法定则：**契约级修复**（升档评估对称化/盲区闭环/DMA 预留块备选三选一，由取证定），禁止网收侧特判补丁。DMA 预留块（会话期预留 24K 连续 DMA，认领/重建保证窗）作为 ①② 都不成立的兜底方案。

## 4. 测试计划

### 4.1 真实音乐资产（不用假数据）

- AirPlay：pyatv `stream_file` 推真 MP3（从 NAS `音乐` 目录经 WebDAV 下载真实曲目到 PC）。
- DLNA：既有 DLNA 控制点脚本推 **NAS 真实音乐 URL**。
- 网收对照台：44.1k 与 48k 各一台（既有订阅）。

### 4.2 功能验收矩阵（真机）

| # | 场景 | 判据 |
|---|---|---|
| F1 | FM 在播→AirPlay 推真音乐 | FM 全停、推流出声、零爆音 |
| F2 | FM 在播→DLNA 推真音乐 | 同上 |
| F3 | 网收在播→AirPlay | 全停链日志（collected/退栈）、内存抬升、推流成功、**WiFi 全程不断**（hold 位） |
| F4 | 网收在播→DLNA | 同上（轻门退役后走全停）；SOAP Play 响应 <10s 实测 |
| F5 | WebDAV 在播→AirPlay/DLNA | WebDAV 停、推流成功、页面拽进推送页（D-1 现状） |
| F6 | 推送结束 | 页面=主菜单（`app_ui_current_page()==&menuPage` 断言）、无自动恢复播放 |
| F7 | 推送结束（用户已在他页） | 不拽人 |
| F8 | 推送结束→手动回网收 | 音调/速度正常（44.1k+48k 双台，H1/H5 修复验证） |
| F9 | 二次推送 | 无 500/无重启（2.26.7 保持） |
| F10 | 推送中退推送页 | 手机端停止（2.26.7 保持） |
| F11 | 推送播放中本地接管（拨轮进 FM/网收） | 5s 保护窗行为回归（互审 P2-3①） |
| F12 | AP 播放中 DL 推送抢播（BOTH） | 互拆全拆正常（互审 P2-3②） |
| F13 | 闹铃期推送 | 拒绝（互审 P2-3③） |

### 4.3 全场景压力回归（v7）

- 基于 `_full_stress_v6.py` 扩展：
  - S-WD1：WebDAV 播放→AirPlay 抢→结束回主菜单→WebDAV 重进续播
  - S-WD2：WebDAV 播放→DLNA 抢→结束回主菜单
  - 既有 FM/网收/推送/OTA/门户场景全跑；判据增加「推送结束页面=menuPage」「无恢复播放」。
- 通过线：零崩溃/零复位、页面断言全过、F8 听感+日志双确认。

## 5. 风险与回滚

| 风险 | 缓解 |
|---|---|
| DLNA 全停链耗时 > SOAP 预算 | 挂 playUri take（非 admit 同步路径）；插桩实测；预算红线写进代码注释 |
| WiFi 窄窗断网（extStopFull 无 hold 复核） | §2.4 顺手修 + F3/F4 断网专项 |
| 升档评估改动影响 DLNA/ext/热升级路径 | F2/F4 对照；park/Adopt 元数据与升档评估纯函数化补 native 用例（新建 test 组） |
| 退役恢复账漏删消费点 | §2.2 调用点核对表逐点过 + 全局 grep 复核 |
| 退役恢复账影响老用户习惯 | 用户已定案（§0.1）；AGENTS/文档同步 |

## 6. 实施顺序

1. 用户确认（含 D-1 默认保持现状）→
2. C 取证插桩 + 真实音乐复现（不动行为）→
3. A/B 实现（轻门退役 + 恢复账退役 + 主菜单 + extStopFull hold 复核）→ 真机 F1-F7/F9-F13 →
4. C 根修（①/②/兜底三选一，取证裁决）→ F8 双台验证 →
5. v7 全场景回归 → 交付。

## 附：v1.0 → v1.1 修订记录（互审吸收）

- P0-1：§1/§2 重写——网收 park 链现状已是全停；增量收敛为三点（轻门退役/恢复账退役/主菜单）。
- P0-2：§3.3 H1 修法重写（ap_output adopt 升档评估对称化）+ 新增 H5（Audio 降档梯成功路径盲区，2.26.1 挂账）+ DMA 预留块兜底；废弃"停车前恢复规范形"（descs 运行期不可改）。
- P1-1：删除"推送栈冷启"表述（常驻架构），改为门复核后进会话建立。
- P1-2：DLNA 全停挂 playUri take，严禁 admit 同步路径；SOAP 预算红线入案。
- P1-3：WiFi hold 已常驻=现状确认；新增 extStopFull hold 复核顺手修（§2.4）。
- P1-4：跳页语义列为决策点 D-1，默认保持现状。
- P1-5：取证矩阵补降档前置场景+5 轮交替；新增排除项（ap_hw_latency_us 写死 44100）。
- P2-1/2/3/4/5/6：menuPage 核实、release 调用点核对表、F11-F13 新用例、门现值 16K/30K 更正、native 用例新建计划、H2 降级排除。
