# WiFi 择优连接方案（扫描先行，在场过滤+优先序）v1.1

日期：2026-11-08
状态：互审 FAIL（3P0+6P1+6P2）→ 意见全吸收修订；用户拍板「在场过滤+优先序」（2026-11-08）
诉求：连已记录 WiFi 前先扫描环境，**踢掉不在场的 SSID**，避免按优先序盲试不存在的网络白等。

## 0. 互审关键修订（v1.0→v1.1）

- **P0-1 收益倒挂**：盲试一次失败 ≈ 一次全信道扫描（NO_AP_FOUND=驱动扫完 13 信道才返回）——扫描前置在最高频场景（lastGood 在场/单凭据）净回归 +2.5s。→ **时序反转：首试 lastGood 快路径不动，首个终态失败后才扫描**；n≤1 跳过扫描。
- **用户裁决**：扫描=**在场过滤**，连接序=用户优先序（仓序）——尊重「设为优先」，不按 RSSI 重排（±8dB 粘性一并删除，P2-1）。
- **P0-2 扫描生命周期**：库超时恒 60s 且 scanComplete 期前恒 -1；STA 自连循环会打断扫描；SCANNING 位在时 scanNetworks 直接 RUNNING不自起扫。→ 自建 **6s 扫描看门狗**；超时/异常 `scanDelete()` 清位回落盲轮；扫描窗 `setAutoReconnect(false)`；发起前判非 connecting。
- **P0-3 pick 语义**：择优结果**一次性**用于本会话首个 begin；失败进既有 rotate（在场集合内轮换）；「负缓存」只在**本方完成且确实无匹配**时写（P1-5 门户互踩防误写）。
- **P1-1** 开机 lite 锚点修正：setup 同步段无 tick → 改纳入 **netSvcConnect**（任务上下文，OTA/对时主受益面）。
- **P1-2** 全局扫描单点 `g_wifiScanBusy`（他方 begin 前可等 ≤1.5s，任务上下文）；扫描窗信道参数收窄 100ms/信道（13ch ≈1.3s）。
- **P1-4** ver 快照：扫描发起时记录仓版本，harvest 比对不等则丢弃。
- **P1-5** 扫描单 owner：poll 只在「本方发起且 DONE」时收割。
- **P1-6** 纯函数下沉 `WifiStoreLogic.h`（扫描结果×凭据仓→在场优先序 idx 列表）+ native 用例；sim 桩同步。
- **P2** 采纳：API 独立枚举（-1 不可扫/-2 进行中/-3 本方完成无匹配/-4 非本方完成）；同名多记录死代码删除（仓 5 槽同名去重）；内存口径 3-6KB（量测）；验收矩阵修。

## 1. 现状（锚点核实后）

| 发起者 | 场景 | 现行选路 | v1.1 处置 |
|---|---|---|---|
| castWifiEnsure（CastService tick） | 服务级自动连 | lastGood 起步+终态轮换 | **接入**（首个终态失败后扫描在场过滤） |
| netSvcConnect（main.cpp:1402） | OTA/对时/心跳（boot+17s lite） | lastGood 单发 | **接入**（同上；任务上下文可同步等待） |
| main.cpp:2083 setup 内 | 开机直连 | lastGood 单发 | 不动（维持现状；netSvc 已覆盖后续） |
| NetRadio/Weather wifiMachine | 页面自管重试 | s_wifiIdx 轮换 | 不动（后批观察） |
| WebDavUI ext | 定阅拉网 | BeginAt 轮换 | 不动 |
| 设置页/WifiConn | 手动换网 | 明确意图 | 不适用 |

## 2. 设计

### 2.1 纯函数（WifiStoreLogic.h，native 可测）

```c
/* 扫描结果×凭据仓 → 在场过滤后的优先序下标表。
 * scanSsid[i]/scanCount：扫描结果；kept[] 出参（仓序排列，剔除不在场）；
 * 返回 kept 数量。SSID 精确匹配（区分大小写）。ver 由调用方快照比对。 */
uint8_t wstoreFilterPresent(const char (*scanSsid)[33], uint8_t scanCount,
                            const char *known[][2] /* ssid,pass 占位 */, uint8_t knownCount,
                            uint8_t *kept, uint8_t keptCap);
```
（签名实现时按既有仓遍历接口微调；核心=纯逻辑可 native 组合用例：空扫描/全部在场/部分在场/无匹配/仓序保持。）

### 2.2 状态机扩展（castWifiEnsure）

```
现有：lastGood 起步 →（终态失败）rotate idx+1 → begin …
新增：首个终态失败（且 n≥2 且未在负缓存期）→ SCAN_REQ → SCANNING（async）
      → harvest（6s 看门狗；ver 快照比对；本方 DONE 才收+scanDelete）
      → 在场列表空 → 负缓存 60s → 回落既有 rotate（全仓盲轮）
      → 在场列表非空 → 按**仓序**取第一个在场 idx 直连（一次性）
         失败 → rotate 在场列表内下一条（不回不在场项）→ 列表耗尽 → 负缓存 60s
定时器优先级（最高→低）：6s 扫描看门狗 > 终态 rotate（5s 节流豁免不变）> 5s 重试节流 > 15s 扫描发起节流 > 60s 负缓存
扫描窗：g_wifiScanBusy=true + setAutoReconnect(false)；harvest/看门狗超时恢复 true+scanDelete
```

### 2.3 netSvcConnect 接入

任务上下文：首个终态失败后可**同步**等待扫描（带 6s 看门狗+同 global busy 位）；其余逻辑同 2.2。

## 3. 影响面

| 触点 | 变化 | 回归项 |
|---|---|---|
| WifiCreds/WifiStoreLogic.h | 纯函数新增 | native 用例；既有仓 API 零改动 |
| castWifiEnsure | 状态机扩展 | owner 五门/终态轮换/lastGood 写回/5s 节流全保留 |
| netSvcConnect | 择优接入 | OTA/对时/心跳回归 |
| 门户 softAP | g_wifiScanBusy 单点互斥 | 配网扫描回归（WifiProv 收割不受踩） |
| OTA/深睡 | 无触碰（owner 门/无 ensure 路径） | ——（影响面表显式记录） |
| RemoteCtl WIFI_HOLD_RC | 无影响（hold 位不进扫描窗） | 复核锚 |

内存：扫描结果 30-50 AP≈3-6KB（internal calloc，scanDelete 释放）；紧随 begin 的 25K 门撞门风险=扫描后 `[MEM]` 量测。

## 4. 真机验收矩阵

- W1 单记录在场：首试 lastGood 直连（**零扫描**，日志无 wifi scan 行）
- W2 lastGood 不在场+第二记录在场：首试失败（~2s）→ 扫描 → 直连第二条在场（日志 `wifi scan: N aps, present: idx1`）
- W3 全部不在场：扫描 → 负缓存 → 回落轮换；60s 内日志只扫一次
- W4 环境变化（换房间）：负缓存 60s 后新扫描生效（择优延迟 ≤60s，连通不受阻）
- W5 仓变更打断：SCANNING 中删 AP → ver 比对丢弃重扫
- W6 门户扫描互斥：配网门户扫描时 cast 侧不并发（busy 位）
- W7 netSvcConnect 择优：OTA/心跳拉网在第二网络环境正常
- W8 扫描窗内 AirPlay 首连延迟（health ap 上线时刻对比）
- W9 网收/天气页面自管回归（未接入路径零变化）
- 串口钩子：'~w' 清负缓存+强扫（验收 W3/W4 免重启）
