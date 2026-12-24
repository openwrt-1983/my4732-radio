# AirPlay 侦听栈轻量化方案（2026-11-06 立项，互审 v2 修订）

> 目标：AirPlay 端到端推流可用。现状=会话 accept 实测 intFree 13,668/intLargest 2,420，
> 会话真实成本 15~23K——侦听栈驻留 22,044B 吃掉了会话空间。
> **互审结论：FAIL（5 P0/8 P1），全部吸收；实施拆两批，门值在数据回填前不动。**
> **定位修正（互审 P0-1）**：延后分配不创造内存——瘦身后 accept ≈21.7~22.7K，会话需求
> ≈30.5K，**仍差 4~8K**；本方案单独不使推流可用，必须叠加「栈右尺寸化」（hwm 数据驱动）
> 才能闭环。门值校准规则：`G_free=实测(accept→STREAMING 增量含 PTP/DACP)+≥4K 余量`，
> `G_largest=全链最大单笔连续分配`；**否决条件：accept_free < G_free 时禁止下调门值**。

## 0. 互审结论归档（2026-11-06，opt-review-ds4pro）

| # | 问题 | 修法（已采纳） |
|---|---|---|
| P0-1 | 内存账不平：瘦身后会话期峰值同步 +8~9K，仍差 4~8K | 定位改「瘦身+碎片改善」；叠加 rtsp client 首档 8192→4096 右尺寸化（`client task exit: stack hwm=` 现成插桩驱动），必要时裁 ctrl_recv 4096/event 3072 |
| P0-2 | `rtsp_server.c:450` DISCONNECTED 后**无条件重启 PTP**——回收 0+每会话 1s 阻塞 | 删除该 init（PTP 生命周期唯一由门面 PLAYING 建/DISCONNECTED 收） |
| P0-3 | `dacp_set_session` 首行 `xSemaphoreTake(s_mutex)`——懒初始化落在 mutex 后=首带 DACP 头请求必崩；`dacp_init` 不判分配失败仍置 initialized | `dacp_ensure_started()` 为 set_session/set_client_ip **第一条语句（mutex 前）**；init 判 mutex/queue/task 返回值，失败回滚保持未初始化 |
| P0-4 | PTP 懂挂点缺 per-connection v1 判据（V2 广播下 v1 客户端 SETUP 会停 PTP 省 socket 槽，我的 PLAYING 挂点会复活它 → 时序崩） | 挂点下沉 C 层：`protocol_version != 1` 才 init（handle_record/setup bplist 分支） |
| P0-5 | `ptp_clock_stop/init` 每会话横跳：select 1s 不醒（§9a）→僵尸任务+fd 复用+双任务共享 state | ptp_task 改 `fcntl(O_NONBLOCK)`+20~50ms 轮询（§11.1 唯一存活模式）；init 见 `task_handle!=NULL` 返回 BUSY **禁止 memset**；stop 预算 200ms 且超时打日志不许静默 |
| P1-1 | iOS 26 无 DACP-ID → `dacp_set_client_ip` 有守卫早退 → DACP **永不初始化**、设备反控整块失效 | `dacp_set_client_ip` 同样懒初始化（或 init 前无条件存 IP 回填）；L-A4 改设备侧按键+覆盖 IP-only 路径 |
| P1-2 | 会话门同时卡 largest（实测 2,420 < 9216） | 门=free+largest 双维；largest 按最终栈梯首档推导（右尺寸化后 floor≈4.5K） |
| P1-3 | `CAST_ADMIT_INT_FREE_MIN` 是共享常量（AP 会话/preempt 轮询共用），直改会放松 DLNA 抢占 | 拆 `CAST_AP_SESSION_INT_FREE_MIN/_LARGEST_MIN`+`cast_mem_admit_calc_ap_session()`，只动 AP 支 |
| P1-4 | DACP 无会话级回收；`dacp_deinit` worker 未退出仍删队列/互斥量=崩 | DISCONNECTED 加 `dacp_deinit()`（audio_output_stop 后）；deinit worker 未退出**不删**对象返回 bool+ERROR |
| P1-5 | PTP 建失败拒会话过重（v2 无 PTP 落 SYNC_MODE_NONE 本地锚可出声）；原拒绝串漏 `rtsp_server_drop_clients()` | init 失败**降级不拒会话**（WARN+该会话无多房同步） |
| P1-6 | `dacp_init` 不重置会话字段（旧 port 脏） | init 内显式清 s_dacp_id/s_active_remote/s_client_ip/s_dacp_port/s_session_valid |
| P1-7 | L-A4/A5/A6/A10 可判定性不足 | 换硬判据（§4 修订版）；test_castlogic 36K 断言同步更新 |
| P1-8 | 漏六场景（abortSession 抢占收口/会话中切 OFF/连续会话×10/WiFi 重连组播重加入/DLNA>AP 抢占/handoff 2s 硬失败） | L-A11~L-A16 补齐 |

**事实勘误（互审 P2）**：PTP=UDP 无 TIME_WAIT（SO_REUSEADDR 已在位）；DACP=设备→手机方向；
§1 拆账为估算口径（单次 stop 差值）；playback_control_set_source 等全项目零调用者=死状态。

## 1. 侦听栈构成实测拆账（22,044B = stop memory 11636→33680；估算口径）

| 组件 | 成本 | 会话期才需要？ | 依据 |
|---|---|---|---|
| rtsp_server（accept task 4K + 监听 socket） | ~4.5K | 否（侦听本体） | rtsp_server.c:35/707 |
| mDNS（init+hostname+2 service） | ~6-10K | 否（广播本体） | mdns_airplay.c |
| **DACP**（worker 4096 栈 + TCB + 队列 4×80 + 互斥量） | ~4.6K | **是**（反控=按下手机播放键才发 HTTP；会话期才需要） | dacp_client.c:262-275 |
| **PTP**（task 4096 + TCB + 2 socket） | ~4.4K | **是**（时钟同步=会话期 NTP/同步协议；侦听期空转） | ptp_clock.c:479-516 |
| settings/compat/杂项 | ~2.5K | 否 | — |

（互审注：`task_create_spiram` 实为 `xTaskCreate` 空壳——`spiram_task.h:29-45`，栈实际落
内部堆；**不做栈入 PSRAM**，ap_mem.h 明令禁止。）

## 2. 改动设计（互审 v2 修订；分两批实施）

### 2.0 批次划分

- **批1（本批，低风险）**：DACP 懒初始化（双入口+失败回滚+字段清零）+ PTP 健壮化
  （非阻塞轮询/BUSY 语义/stop 200ms 预算）+ 删 rtsp_server.c:450 + PTP 挂 PLAYING（C 层
  v1 判据）/收 DISCONNECTED（含 dacp_deinit）+ init 失败降级。**不动门值**——交付物=
  侦听栈瘦身对账（22,044→≤15K）+ 侦听/会话生命周期全场景回归；
- **批2（数据驱动）**：rtsp client 首档右尺寸化（hwm 实测驱动）→ accept→STREAMING 增量
  实测 → AP 会话门 `cast_mem_admit_calc_ap_session` 按公式校准（§0 否决条件生效时不上）。

### 2.1 DACP 懒初始化（互审 P0-3/P1-1/P1-4/P1-6 修法）

- `playback_control_init()`（AirPlay::start 阶段"pb"）拆为两层：
  - `playback_control_init()`：只重置 s_source/s_muted 状态（保留 API 兼容，恒 ESP_OK）；
  - `dacp_ensure_started()`：`dacp_init()` 的真正调用点，幂等（`s_initialized` 已有）；
- 挂点=**`dacp_set_session()`**（rtsp_handlers.c:478，两标识齐时调用）：进入时若
  `!s_initialized` 先 `dacp_init()`——会话标识到达=会话真实开始，worker 此时建；
  worker 建立到首命令有 ~百 ms 余量（发现+HTTP 有 800ms 超时容忍，时序安全）；
- `dacp_set_client_ip()` 等旁路 API 已有 `!s_initialized` 守卫，零改动；
- 回收路径不变：`dacp_deinit()`（AirPlay::stop/清理链已在调）。

### 2.2 PTP 懒初始化（中风险，时序敏感）

- `ptp_clock_init()` 从 AirPlay::start 阶段"ptp"移除；
- 挂点=**PLAYING 事件之前**：`rtsp_server_drop_clients` 后的 SETUP/RECORD 协商期——
  精确挂点=`rtsp_handlers.c` PLAYING handler 入口（1926 行 `ptp_clock_clear()` 同文件，
  音频流水线建立前）；若 PLAYING 处建任务+socket 失败 → 拒绝会话（同 audio_output_start
  失败路径，AirPlay.cpp PLAYING 分支已有现成拒绝模板）；
- 实现形态：`AirPlay.cpp` PLAYING 分支在 `audio_output_start()` 成功后调
  `ptp_clock_init()`，失败 → `audio_output_stop()`+`s_arbitrate(false)`+回 ADVERTISING
  （与 2.23.122「输出级建立失败即拒会话」同款语义）；
- v1 模式（forceV1）：PTP 本就不用（NTP 代替），挂点分支在 v1 跳过——零影响；
- 回收：PTP 生命周期扩为「会话期」，DISCONNECTED 事件里加 `ptp_clock_stop()`（AirPlay.cpp
  RTSP_EVENT_DISCONNECTED 分支，audio_output_stop 之后）——会话结束即还 4.4K。

### 2.3 会话门校准（数据驱动，插桩先行）

- 侦听栈瘦身后重测 `stop memory`（预期 22,044→~14K）；
- raop 推流实测 accept 三值 + `streaming memory` 快照（插桩已在位）；
- 按实测把 `CAST_ADMIT_INT_FREE_MIN`（AirPlay 会话）从 36K 校准到「accept 三值 + 会话
  HWM 余量」；校准值写回 Logic 头注释链（2.23.156 同款流程）。

## 3. 风险（互审 v2 修正）

1. **DACP 反控窗口**：会话头 1.5s（`MDNS_TIMEOUT_MS` 发现窗，非 800ms HTTP）内设备侧
   反控不可用；iOS 26 IP-only 路径靠 `dacp_set_client_ip` 懒初始化兜底（P1-1）；
   DACP=设备→手机方向（勘误）；
2. **PTP 时序（高风险，互审降级判断采纳）**：init 提前到 SETUP/RECORD 前而非 PLAYING 后；
   锁定窗 ~0.5~1s 期间 sync_mode=NONE（本地锚正常出声，只丢多房同步），锁定瞬间模式
   切换跳变 ≤50ms（`compute_early_us`）；**init 失败降级不拒会话**（P1-5）；
3. **PTP 生命周期横跳（已按 P0-5 设计规避）**：UDP 无 TIME_WAIT（勘误），真实风险=
   僵尸任务/fd 复用/组播重加入——非阻塞轮询+BUSY 语义+stop 200ms 预算+结果日志；
4. `INVALID_STATE`（已在跑）=成功放行；`task_handle != NULL`（旧任务未退）=BUSY 禁止
   memset（P0-5）；
5. v1/V2 双模 + **V2 广播下 v1 客户端**（per-connection，P0-4）都要回归。

## 4. 测试计划（互审 P1-7 硬判据修订版）

| # | 用例 | 判据（硬锚） |
|---|---|---|
| L-A1 | 侦听栈瘦身对账 | `stop memory` 差值 22,044→≤15K；切档往返 ×5 每次差值 ±1K 无单调下降 |
| L-A2 | AirPlay 端到端 | OPTIONS/ANNOUNCE/RECORD 全 200 → `state -> 2(STREAMING)` + `streaming memory` 快照 + `[out]` 帧流 35s |
| L-A3 | 会话门校准（批2） | accept 三值 + 快照回填 → 门值按 §0 公式推导；accept_free < G_free 则判不达标**不上门** |
| L-A4 | DACP 反控 | 设备侧 播放/暂停、上/下曲 各一次 → 日志 `DACP: ... -> 200`；**覆盖 iOS 26 无 DACP-ID（IP-only）路径** |
| L-A5 | 起播时序 | 起播 3s 内 `underrun==0 && dropped==0`（AirPlay::streamStats）+ `[out]` 连续 + `Anchor set ... ptp_locked=0`→首次 LOCKED 间隔打印；×10 轮 |
| L-A6 | 会话结束回收 | ①ptp 任务退出打 `[ptp] task exit`（新增）；②`ptp_clock_stop` 前后 free 差 ≥4K 显式 printf；③**不得出现** `PTP task did not exit in time` |
| L-A7 | v1/V2 双模 | NVS force_v1=1 往返 + V2 主路径 + **V2 广播+v1 客户端**（per-connection 判据验证） |
| L-A8 | 网收共存 | AirPlay 侦听 + 网收播放双活（tele 增长 + `[MEM]` 水位） |
| L-A9 | DLNA 回归 | dlna e2e 重跑（33592 过门基线不变） |
| L-A10 | native | test_castlogic 更新（`36000/9216` 断言随批2门值改；批1 仅新增 AP 会话门占位用例）+ 新增 `cast_mem_admit_calc_ap_session` 边界例 |
| L-A11 | 被抢占收口 | AirPlay 会话中 cast_arb_take(NET/RADIO)/长按 → drop_clients 后 PTP+DACP 实收（free 回升） |
| L-A12 | 会话中切 OFF | AirPlay::stop() 与在途 client 任务竞争 → 无 PTP 复活（P0-2 删除项验证）、无删活队列 |
| L-A13 | 连续会话 ×10 | 间隔 <2s → PTP 重绑 + DACP 1.5s 发现窗；无僵尸任务/无 fd 复用 |
| L-A14 | WiFi 重连 | 会话间 WiFi 重连 → PTP 组播 IP_ADD_MEMBERSHIP 重新加入 |
| L-A15 | DLNA>AP 抢占 | AP 会话被 DLNA 抢 → PTP/DACP 收口 |
| L-A16 | handoff 2s 硬失败 | abortSession 后 PTP/DACP 期望态（无泄漏无复活） |

## 5. 涉及文件（互审 P0-2 补正）

```
lib/AirPlay/src/AirPlay.cpp          PLAYING（C 层判据）挂 ptp_clock_init（失败降级）；
                                     DISCONNECTED 加 ptp_clock_stop + dacp_deinit；start 移除 ptp/dacp 两阶段
lib/AirPlay/src/rtsp/rtsp_server.c   【新增】删除 :450 无条件 ptp_clock_init（P0-2）
lib/AirPlay/src/rtsp/rtsp_handlers.c PLAYING 挂点实现位（C 层 protocol_version 判据）
lib/AirPlay/src/playback_control.c   init 只留日志+ESP_OK（dacp_init 移走；死状态不重置）
lib/AirPlay/src/dacp_client.c        dacp_ensure_started（set_session/set_client_ip 第一条语句、
                                     mutex 前）；init 判返回值+字段清零；deinit worker 未退不删对象
lib/AirPlay/src/network/ptp_clock.c  ptp_task 非阻塞轮询；init BUSY 语义；stop 200ms 预算+日志
lib/CastSvc/CastServiceLogic.h       批2：CAST_AP_SESSION_* + cast_mem_admit_calc_ap_session
test/test_castlogic/test_castlogic.cpp  批2：36K 断言更新 + AP 会话门边界例
docs/AirPlay侦听栈轻量化方案.md       本文档
```

## 6. 立项决策记录（2026-11-06 用户拍板）

- 用户立项「轻量化」；互审 FAIL 后按 §0 修订为分批方案；
- **批1（低风险，本批实施）**：侦听态瘦身+健壮化，交付=L-A1/A4/A6/A11-A16 硬判据全绿；
- **批2（数据驱动，批1 验证后）**：右尺寸化+会话门校准，交付=AirPlay 端到端推流（L-A2/A3）；
- 全场景压测（campaign 5 轮）**不阻塞**于轻量化：用当前基线固件（门修复+断供静音闸）
  先跑，轻量化批1 完成后插入验证再回归推送边。

## 7. 批1 实施状态（2026-11-06 编码完成，待 campaign 结束后上机）

| 互审项 | 落点 | 状态 |
|---|---|---|
| P0-3 DACP 懒初始化 mutex 前置+失败回滚 | dacp_client.c `dacp_ensure_started`（set_session/set_client_ip 第一条语句；mutex/queue/task 判返回值失败回滚） | 完成 |
| P1-1 iOS 26 IP-only 入口 | `dacp_set_client_ip` 同样 ensure（原 `!s_initialized` 早退删除） | 完成 |
| P1-4 deinit 不删活对象 | `dacp_deinit` 返回 bool；worker 未退出保留 queue/mutex | 完成 |
| P1-6 init 字段清零 | ensure_started 成功路径清 s_dacp_id/remote/ip/port/session_valid/discovery_failed | 完成 |
| P0-5 PTP 健壮化 | ptp_task select 0 超时+20ms 轮询；init `task_handle!=NULL` 返回 BUSY 禁 memset；stop 预算 200ms+回收字节日志；task exit 日志 | 完成 |
| P0-2 复活点删除 | rtsp_server.c 原 :450 无条件 ptp_clock_init 删除 | 完成 |
| P0-4 挂点 C 层判据 | rtsp_handlers.c SETUP 尾 `protocol_version != 1` 才 init（v1 RECORD 不挂）；事件层不重复 | 完成 |
| P1-5 失败降级 | init 失败 WARN+继续会话（不拒不拆） | 完成 |
| 会话收口 | DISCONNECTED + abortSession（被抢占）均 ptp_clock_stop+dacp_deinit；AirPlay::stop 原有保留 | 完成 |
| start 瘦身 | ptp/playback_control 两阶段移除（失败目录 ptp/pb 废止，注释链更新） | 完成 |

- 编译：firmware SUCCESS（4:03）；native 443 例 442 过 1 跳过全绿；
- sim：AirPlay 协议库本体不进 sim（build_sim 只有门面头+radio_stub 桩），批1 零 sim 影响，
  双 sim 纪律豁免；
- 待办：campaign 结束 → 烧录 → L-A1/A4/A6/A11-16 硬判据 + 瘦身对账（stop memory 差值）。

## 7A. 批3 实施状态（2026-11-06 编码+烧录 COM44，RC 功能冒烟过）

| 刀 | 内容 | 验证 |
|---|---|---|
| rcTask 右尺寸 | 12288→8192（rcHttp 裸 socket 非阻塞+PSRAM 缓冲，会话成本=HTTP 解析+执行器分派；自拆 hwm 打印已在，观察一轮后可再精调） | task start 正常、HTTP 200 |
| 空闲自降级 | 无在途连接+执行器不活跃+**WiFi 断**（WiFi 在=浏览器可达，驻留是职责）持续 5min → 协作式自拆出口回收 8.2K；execTick（LVGL 200ms 常驻）发现 desired 开且任务不在 → 自动重建 | 编译/上机通过 |
| 会话门 36K 维持 | 探针数据回填：批1 瘦身+rcTask 右尺寸后 accept=29.8K 仍 <36K（且 RECORD 期跌至 21.4K/largest 2.8K，receiver task 4096 梯建不出）→ **碎片 largest 维不可过，36K 干净拒绝维持**（互审否决条件纪律） | — |

**AirPlay 端到端推流的诚实结论**：本设备（2.24.x 全特性+RemoteCtl 常驻）内部堆不足以
承载 AirPlay 会话（缺口 ~6-12K 碎片敏感）；36K 门是正确的保护性行为。解锁需后续专项
（会话期分配右尺寸审计 + RemoteCtl/其他常驻的深度回收）。批3 的 8.2K 回收对网收起播/
DLNA 会话同样有利。

## 7B. RC 测试用例现状（矩阵审计结论）

- 已覆盖：链10 S7（开/关+持久化）、P12（日志节流）、§18 链10 行序表；
- **缺失（已列 §18-待办）**：RC 功能 E2E（浏览器 http://设备IP/ 控制收音机开关/切源/
  切台/音量）、RC 与推送并发、RC 空闲自降级/重唤醒、OTA suspend 交互（rc_ota_idle）。

## 8. 批1 上机验证 + 退化链压测（2026-11-06/07）

**L-A1 瘦身对账（3 次起/停往返）**：stop memory 差值恒 **-12,016B**（一次采样），
spread=0——侦听栈驻留 22,044→**12,016B（回收 10K）**，往返零漂移。

**退化链 E-S 压测（60 轮 FM/网收 快速往返无垫 + 12 探针）**：全 PASS，receiver task
零失败零 derate；堆轨迹 largest 最低 **596B**（碎片化持续累积但起播链全健康）。
**用户报障形态（多轮切换后起播不了/无声/噪声）在当前固件未复现**——报障对应
2.23.249~2.24.1 中间版（ap_playback pcm/silence 8.2K 内部堆 + DACP/PTP 侦听驻留
=碎片制造者，批1/批2 已分别移除/延后）；批1 修的「播放中只有噪声」D.3 盲区形态
（buf 稳态+输出垃圾）同属该时代。**结论：报障场景已被轻量化+门修复覆盖。**

**批2 探针遗留数据（诚实记录）**：PSRAM 刀+rcTask 8192 右尺寸后，accept free 从
24,840→28,956（+4.1K），但 RECORD 期 free 仍跌至 21,408/**largest 2,804** → receiver
task 4096 末档建不出 → RECORD 500（事务化回滚干净、无泄漏）。**碎片 largest 维
（<4096）是 AirPlay 会话不可行的最终瓶颈**——解锁需 RemoteCtl 空闲自降级（8K）+
碎片治理，二期另立项；门 36K 干净拒绝语义维持（互审否决条件纪律）。

**附带发现**：dlna_sender `device_ip.txt` 缓存 COM38 旧 IP .211 → 换 COM44 后全轮
SSPD 兜底失败（campaign SKIP 主因之一）；已改写 .122 修正；换设备/换 IP 必改缓存。


