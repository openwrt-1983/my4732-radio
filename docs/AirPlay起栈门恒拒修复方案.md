# AirPlay 起栈重门恒拒修复方案（2026-11-05）

> 用户报障「AirPlay 完全不可用」（DLNA 未知）。真机取证定性：**DLNA 正常**
> （切档 0.3s 内 `dl=listen`+SSDP alive），**AirPlay 起栈被重门结构性永拒**。
> 本文为修复方案稿，互审通过后实施。

## 1. 现象与取证（COM44，2026-11-05）

1. `~1` 切 AirPlay：`push proto req -> 1` 受理，随后 **25s 内零进展**——无
   `[AirPlay] start memory baseline`、无 `state -> ADVERTISING`、无 `push start ok`，
   health 停在 `ap=DEAD push=1/0/2`；
2. `gate[tick] reject: intFree=31236~33744 intLargest=14324 psram=8207208`（5s 限频，
   重复出现）——对照重门阈值：
   - `CAST_ADMIT_INT_FREE_MIN = 36000`：**intFree 31236~33744 < 36000，唯一失败维**；
   - `CAST_ADMIT_INT_LARGEST_MIN = 9216`：14324 过；
   - psram ≥512K：8.2M 过；
3. 对照组：`~2` 切 DLNA——`push drain done old=1` → `dlna start ok` → **`push start ok
   proto=2` 全程 0.3s**，`dl=listen` + SSDP alive（DLNA 可用，用户报「未知」→ 已定性可用）；
4. 关键反证：此轮 **netradio 不在播**（health `net_up=0 net_pcm=0`）——即**待机态也一样被拒**，
   与网收是否在播无关；本机待机 intFree 稳定在 31.2~33.7K。

## 2. 根因

`CastService.cpp` tick 起栈路径（`cast_try_start_ap` 前置）对 **AirPlay 侦听栈**用的是
**重门** `cast_mem_admit`（36K/9.2K），而固件稳态内部堆余量已随版本演进降到 **31~34K**
（RemoteCtl/源类弹层/调试浮窗/功放控制等 11-03~05 新增常驻 + WiFi/lwip 基线）——
**重门阈值高于稳态余量 → 3s 重试恒拒 → AirPlay 侦听栈永不可见（手机永远搜不到）**。

历史对照：=251 时代（C6）**DLNA 起栈已做过完全相同的解耦**——可见门（20K/8.2K）与
会话重门分离，注释原话即「重门把服务拦死=控制点永不可见=结构性死锁」。当时 AirPlay
listen 栈实测 30~45K 大块（C8 维持重门有理），但 **2.24.x 实测侦听栈驻留已缩到 ~22K**
（今日 stop memory：int 11636→33680）——重门的历史依据已消失，阈值却没有随版更新。

会话准入（`castAdmitAp` 的 `initial-ap` 重门 + 低水位 `castPreemptFor` 抢占）**不在本
方案范围**：会话缓冲是真内存需求，且已有抢占兜底；本方案只动「侦听栈可见性」。

## 3. 方案

**把 AirPlay tick 起栈门从重门降到可见门（与 DLNA 完全对称）**：

```c
/* 链11 §19：AirPlay 侦听栈起栈门 = 可见门（20K/8.2K），与 DLNA C6 对称。
 * 2026-11-05 真机取证：稳态 intFree 31~34K < 重门 36K → 结构性永拒（ap=DEAD）；
 * 侦听栈驻留实测 ~22K（stop memory 11636→33680），可见门下驻留后余量 ~11.7K
 * 与既有共存地板（11.6K 存活实录）一致。会话准入仍走重门+抢占（缓冲是真需求）。 */
if (cast_mem_admit_visible("tick"))
{
    cast_try_start_ap();
    startedApTry = true;
}
else
    blockedApTry = true;
```

- 失败无害化：`AirPlay::start` 各阶段失败回 `false`+`startErr/startStage`（IDLE 不变），
  既有 3s 重试节流继续；`s_blockedAp` UI 反馈（「资源不足，无法启用」）只在真压力时出现；
- 会话准入不动：`castAdmitAp` 重门 + `castPreemptFor`（低水位时拆网收让会话进来）原样；
- DLNA 不动。

## 4. 效果与边界

| 场景 | 修复前 | 修复后 |
|---|---|---|
| 待机切 AirPlay 档 | 永拒（36K>33.7K）ap=DEAD | free 31~34K 过可见门 → `ap=listen`，手机可搜到 |
| 网收播放中切 AirPlay 档 | 永拒 | free 12~18K 时仍拒（<20K）——**如实反映资源**；网收停/堆回升即自动起（3s 重试守着） |
| 开机即 AirPlay 档 | 开机新鲜堆可起（旧路径） | 同样可起（可见门更宽） |
| AirPlay 侦听 + 网收共存 | 共存地板 11.6K 存活实录 | 不变（闸只管「起」，不管「驻留」） |
| AirPlay 会话准入 | 重门+抢占 | 不变（重门+抢占） |

网收在播的深碎片态（free<20K）AirPlay 仍不可见——这是内存物理边界，不是门的问题；
根治=网收常驻碎片回收（B 档 HWM 插桩 10-14K，既有挂账）。方案如实标注此边界，不掩盖。

## 5. 风险与互审关注点

1. 可见门下起栈后驻留 22K → 剩 ~11.7K：与 11.6K 存活地板贴线——**请审「侦听栈驻留
   后剩余 ~11.7K」是否可接受**（既有实录证明活，但贴线）；
2. `AirPlay::start` 3s 重试在 free 20~25K 边界带的反复尝试：失败阶段是否完全回滚
   （C8 说「start 失败不回滚」是 DLNA 侧旧语；AirPlay 侧 startErr/stage 遥测在，需确认
   失败不残留半初始化内存）；
3. 重门→可见门后，会话准入重门不变：手机推流时若 free<36K 仍走 `castPreemptFor` 拆
   网收——预期行为（抢播=章程），确认无双重打断；
4. `blockedAp` UI 文案（「资源不足，无法启用」）在 free 12~20K 区间的呈现频率；
5. 是否需要顺带把 `castAdmitAp` 的 `initial-ap` 重门也降级——**本方案明确不动**
   （会话缓冲是真需求+有抢占兜底），除非互审给出相反结论。

## 6. 测试计划（修复后）

1. T-A1 待机切档：`~1` → `state -> ADVERTISING` + `push start ok proto=1` ≤6s；
2. T-A2 端到端：raop_send 推流 → `mute-off who=3/4 reason=pcm` + `[out]` 帧流 + 播放 35s；
3. T-A3 网收共存：AirPlay 侦听中起网收（`U0 5`）→ 双活（tele 增长 + ap=listen/ADVERTISING）；
4. T-A4 抢播边：网收播 → 手机推流（raop_send）→ `local takeover`/`mute-off` + 网收收尾；
5. T-A5 回归：DLNA 切换往返（=252 链）+ 网收稳播 35s×3 + 断供静音闸不误动；
6. T-A6 大字档/九肤下设置页「推送协议」行 UI 正常（资源不足文案仅真压力出现）。

## 7. 涉及文件

```
lib/CastSvc/CastService.cpp     tick 起栈门：AP 分支 cast_mem_admit → cast_mem_admit_ap_visible
docs/AirPlay起栈门恒拒修复方案.md   本文档
（可选）AirPlay::start 失败 baseline 打印限频——待互审定
```

## 8. 互审结论与修订实施（2026-11-05/06）

**互审结论：FAIL（方向正确、范围不足）→ 全部吸收，实施范围扩大。**

互审抓出三个原方案漏洞：
1. **P0-1 只修可见性不够**：会话准入门 36K 在待机堆 31~34K 下必然拒绝——修完变成
   「看得到、连不上」（现网 v2.23.237 日志已有 `ap=listen`+`gate[initial-ap] reject:
   intFree=34164` 实录，campaign_r1.log:1408/1447）；
2. **P0-2 20K 门低于侦听栈成本**：实测驻留 22,044B → 20~24K 区间是半启动/贴零区；
3. **P0-3 「失败无害化」不成立**：start 各阶段失败不回滚（stop 只在非 IDLE 态清理）、
   `mdns_init` 的 `ESP_ERROR_CHECK` 在 NO_MEM 时直接 abort、service_add 重试重复注册。

**修订实施（本批已上机）**：
1. **AP 专用侦听门 26K/8.2K/512K**（`cast_mem_admit_calc_ap_visible`，独立常量与函数，
   不复用 DLNA 可见门——预算口径不同+独立限频静态；26K=实测 22,044B+4K 余量）；
2. **AirPlay::start 事务化**：失败路径幂等回收 `apStartCleanupPartial()`（仅 IDLE 态；
   ptp/hap/receiver/dacp/mdns/rtsp 全链收口）；`mdns_airplay_init` 改返回 `esp_err_t`
   （去 NO_MEM abort；INVALID_STATE 放行）、service_add 前判重先删（重试幂等）、失败
   上抛 stage="mdns"；
3. **DLNA 会话门校准 36K→30K**（`CAST_DL_SESSION_INT_FREE_MIN`）：=248 后 Audio 对象
   预热常驻+adopt，ext 会话边际成本下降；实测拒绝点 intFree=33704/intLargest=14836，
   30K 过门后实测会话中 free=35500（余量充足）；
4. **会话插桩（段二数据源）**：`initial-ap admit`/`initial-dl admit` accept 三值打印 +
   `streaming memory` 起播快照；
5. native：test_castlogic 新增 AP 门 pass/boundary 两例（25999/26000、8191/8192、
   psram±1、真机取证值）；native 443 例 442 过 1 跳过全绿。

**真机验证（COM44）**：
- T-A1 起栈：切 AirPlay 档 0.01s 内 `gate[tick-ap] pass`（34332）→ `[AirPlay] start
  memory baseline` → `push start ok proto=1`；**开机亦自动起栈**（修复前 boot 为
  `ap=DEAD`）——**AirPlay 可见性修复确认**；
- T-A2 会话：raop 推流 → `gate[initial-ap] reject: intFree=13668 intLargest=2420`
  + `rtsp_server: admit reject: low mem`——**会话受内存限界，数据已回填**（干净拒绝
  无崩溃；侦听栈驻留 22K 后仅剩 13.7K，会话真实成本 15-23K，物理放不下）；
- T-A14 DLNA 端到端：`initial-dl admit: intFree=33592` → `Play accepted` → ext 会话
  播放（92 行 playing 证据）→ `Stop accepted` 干净收尾，零 panic——**DLNA 推送
  从「未知」定性为可用**；
- 断供静音闸（链11 A4）：真实断供中 `hwMute on stall` 正确触发并贯穿 5 次重连+停播
  收尾全程静音（噪声根修验证）。

**诚实边界（交付说明）**：
- AirPlay：手机**能搜到设备**；**推流被拒**（会话需 15-23K 内部堆，侦听栈驻留 22K 后
  仅剩 13.7K）——二期轻量化（PTP/DACP 延迟到首会话，可省 ~8K）+ 内存审计后另行
  校准会话门；UI 在拒推沿显示「资源不足，无法播放」（真实原因）；
- 网收在播的深碎片态（free<26K）AirPlay 侦听也不可见——同上边界；
- DLNA：侦听+会话+推流全链可用（30K 校准门）。

## 9. 待决事项（需拍板）

1. **二期轻量化**（PTP/DACP 延迟化 ~8K + 内存审计含 RemoteCtl 12K 常驻任务）——
   AirPlay 端到端的前提；中风险独立改动（AirPlay2 时序需真机回归）；
2. **网收 B 档 HWM 插桩回收 10-14K**（既有挂账）——顺带解决 AirPlay 会话与侦听的
   双重内存约束；
3. 本批修复提交 + 2.24.3 发版（含 2.24.2 功放 AB/D + 断供静音闸 + 本批；发版前 curl
   beta manifest 防撞号）。
