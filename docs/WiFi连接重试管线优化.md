# WiFi 连接重试管线优化（2026-11-02）

> 起因：2026-11-02 WiFi 重试链路调研（多 SSID 场景）发现四处可改进：单条凭据固定等满
> 12s/15s 才换、netSvc 恒从 `[0]` 硬试、推送服务永不换网、配网成功后不触发联网。
> 本文记录改动、互审修复与真机验证证据。**只改连接策略，不涉及音频/UI 功能。**

## 1. 改动清单（含互审 P1/P2 收口）

| # | 改动 | 位置 | 参数/行为 |
|---|---|---|---|
| 1 | **终态事件快速失败**：AP 不在/密码错时不再等满超时，事件后 0.3s 换下一条；带 1s 沉降窗吸收切网瞬间上一轮扫描迟到事件 | 新增 `lib/WifiCreds/WifiRetryLogic.h`；`WifiCreds.cpp` 全局 `WiFi.onEvent` | 单条死凭据 **12~15s → 约 2.0~2.3s** |
| 2 | **原因分档**（互审 P1-4）：201/202 硬失败首次即认；203/15/204 软失败（弱信号下可能只是首次握手超时）需 5s 内连续 2 次才认 | `WifiRetryLogic.h` + 事件层计数 | 不误伤「信号弱但能连」的网络 |
| 3 | **共享「上次成功」下标**：`wificreds/last` 持久化；任何凭据仓变更（增/删/置顶/清空）清零；**写入时校验当前 SSID==该条凭据**（互审 P2-1） | `WifiCreds.h/.cpp` | 防他方管线连上后本地 idx 盲写把共享记忆写坏 |
| 4 | **换网统一入口** `wifiCredsBeginAt(idx)`（任务上下文）：断开 → 120ms → STA/sleep(false) → begin；**校验 begin 返回值 + 最多 10 次重试** | `WifiCreds.cpp` | 修「驱动 connecting 期 begin 被拒、整轮空等」 |
| 5 | **非阻塞入口** `wifiCredsBeginTry(idx)`（LVGL 上下文，互审 P1-3）：单次 begin、不等待不重试 | `WifiCreds.cpp`；`CastService.cpp` 使用 | 推送 tick 不再冻结渲染 120ms+ |
| 6 | netSvc：从 lastGood 环形遍历 + 快速失败 + 统一入口 | `src/main.cpp` `netSvcConnect()` | 开机不再恒从 `[0]` 试 |
| 7 | 网收/天气：快速失败 + 连上写 lastGood + **give-up 真正停摆**（`s_wifiGaveUp`）；begin 失败直接置 FAILED（不再空等 15s） | `NetRadio.cpp` / `Weather.cpp` | give-up 不再因计数回绕复活；天气 give-up **释放 owner**（互审 P1-1，防推送首连被饿死） |
| 8 | **give-up 与后台播放**（互审 P2-2）：保留 `pendingPlay`（网恢复可续播），装载门看门狗用 `!s_wifiGaveUp` 排除受控重启；清退避重播锚 | `NetRadio.cpp` | 无网不再触发 60s 受控重启，也不丢自动恢复 |
| 8a | **二轮互审收口**：网收 `wifiBegin` 一进来就清 `s_wifiGaveUp`（否则 give-up 后 begin 失败会把状态机锁死且 owner 悬挂）；连上分支也清旗；天气 give-up 加一次性锁存（防 100ms 循环刷日志）；软失败连击在 STA_CONNECTED/GOT_IP 时清零 | `NetRadio.cpp` / `Weather.cpp` / `WifiCreds.cpp` | 状态机与 owner 不再悬挂 |
| 9 | 推送服务（AirPlay/DLNA）**凭据轮换**：终态事件即切下一条；连上后写 lastGood；他方（网收/天气）持网连接期间不并发 begin；单凭据保持 5s 节奏（互审 P2-3） | `CastService.cpp` `castWifiEnsure()` | 原来恒用 `[0]`，`[0]` 关掉后推送永远起不来 |
| 10 | WebDAV ext worker 自行轮换：先给 EXT_ENTER 的首连 3s/一次终态事件的机会再接管（互审 P2-4） | `WebDavUI.cpp` 起播前 WiFi 等待块 | 30s 预算内轮遍全部凭据，避免双 begin |
| 11 | 设置「设为优先」接入统一入口 + 快速失败；删旧 150ms 冗余等待 | `WifiConn.cpp` | 12s → 约 2.2s 出结果 |
| 12 | 配网成功收尾踢醒 netSvc：独立 `s_provConnected` 标志，**覆盖 RES_OK 与 OK_CLOSING 手动退出（RES_STOP）两条路径**（互审 P1-2） | `WifiProv.cpp/.h` + `main.cpp` 注册 `wifiProvSetDoneHook(netsvcKick)` | 配网后立即对时/心跳，不再等 6h 周期 |

### 关键参数

| 参数 | 值 | 说明 |
|---|---|---|
| `WR_FAILFAST_HOLD_MS` | 300ms | 终态事件后确认窗（吸收同拍重复事件） |
| `WR_FAILFAST_SETTLE_MS` | 1000ms | 尝试起点后的沉降窗（真机实测上一轮扫描迟到事件落在 0.4~0.85s） |
| 终态原因（硬） | 201 / 202 | NO_AP_FOUND / AUTH_FAIL，首次即认 |
| 终态原因（软） | 203 / 15 / 204 | ASSOC_FAIL / 4WAY / HANDSHAKE 超时，5s 内连续 2 次才认 |
| begin 重试（阻塞版） | 10 × 120ms | 驱动 `sta is connecting` 期拒绝 `set_config` 的自愈 |

## 2. 真机测试（本机实际枚举 COM38；AGENTS 记录的常规烧录口为 COM3，以实际枚举为准）

凭据构造：`[0]=ZZ_FAKE_1`（不存在的 SSID，模拟关掉的路由器）+ `[1]=Tenda_22DB10`（真实网络）。
注入手段为临时编译口 `-D WIFI_TEST_HOOKS`（`'@a/@d/@l'`，最终构建已移除、运行期已验证无该钩子）。
"构建"列区分：**中间件**=带测试钩子/旧文案的迭代构建，**最终 release**=当前 `firmware.bin`（无任何诊断宏）。

| 用例 | 场景 | 构建 | 结果 | 证据 |
|---|---|---|---|---|
| T2/R1a | 开机 netSvc：假 `[0]`、真 `[1]` | 中间件 / 最终前复测 | **PASS** | `try cred[0]` → **2.31s** `fast-fail (reason=201)` → `try cred[1]` → 1.6s 连上（原 12.5s） |
| T3a | 网收页起播：假 `[0]` | 中间件 | **PASS** | `wifi fast-fail` 1.88s → 换 `[1]` → `connecttohost OK` 出声 |
| T4a | WebDAV 冷启动：WiFi 断开态进 A9 | 中间件 | **PASS** | `[wdav] waiting for WiFi` → 2.0s fast-fail → 换 `[1]` → 1.2s `WiFi ready` → `propfind rc=2` → 起播+自动换集 |
| T5/R1b | 推送(DLNA)冷启动：假 `[0]`、lastGood=0 | 中间件 / 最终前复测 | **PASS** | `wifiBegin ZZ_FAKE_1 (cred[0])` → **2.05s** `rotate -> cred[1]` → 1.5s 连上，`last-good=1` |
| T6b/R1c | 无可用 WiFi：仓内只有假 SSID，网收页起播 | 中间件 / 最终前复测 | **PASS** | 5 次尝试各 ~2.1s + 2s 间隔 → `wifi give up (5 attempts)` @23.1~27.3s；之后静默；**0 断言 0 重启**（120s 观察） |
| T7 | 恢复原凭据后的最终 release 回归 | **最终 release** | **PASS 4/4** | 开机联网（`netsvc ip=192.168.68.211`）、网收起播、WebDAV 起播；`@` 钩子不在固件；0 断言（二轮修复后复跑同样 4/4） |

单元测试：`test/test_wifiretry`（7 例：无终态/hold 窗/沉降窗/millis 回绕/原因硬软分档/生产常量/软失败连击）；
全量 `pio test -e native` = **413 例 / 412 过 / 1 跳过**（已知 WMA golden 缺失）。

> 注：旧实现 `retryCount`（uint8）在 give-up 后仍按循环递增，255 回绕后 `rc<=4` 重新成立 →
> 周期性复活重试（周期取决于任务循环速度），并非真正的「放弃」。本次以 `s_wifiGaveUp` 停摆修复。

### 关键日志样本（T5/R1b，最终前复测）

```
[   1.96] [cast] wifiBegin: ZZ_FAKE_1 (cred[0])
[   4.01] [cast] wifi rotate -> cred[1] (reason=201 age=403ms)
[   4.01] [cast] wifiBegin: Tenda_22DB10 (cred[1])
[   5.51] [wstore] last-good=1
```

## 3. 行为对比

| 场景 | 优化前 | 优化后 |
|---|---|---|
| 单条死凭据（AP 不在） | 12s（netSvc）/ 15s（网收/天气/ext） | **约 2.0~2.3s** |
| 三凭据全不可用（netSvc 一轮） | 36s | 约 7s |
| 网收 5 次尝试后 give-up | 约 83s，且计数回绕后周期性复活 | 约 20~27s 后**真正停摆** |
| 推送服务遇到 `[0]` 不可用 | 永不换网（推送起不来） | 约 2~5s 轮换到可用网络并记住 |
| 开机 netSvc 起步 | 恒 `[0]`，每条死凭据 +12s | 从上次成功网络起步 |
| 配网成功后的联网 | 等下一轮（曾对时则 6h） | 收尾即踢醒 netSvc（含手动退出） |
| 无网 + 网收页 | pendingPlay 挂起，堆碎片时 60s 受控重启 | give-up 停摆 + 看门狗排除，不再受控重启；pendingPlay 保留待网恢复 |

## 4. 未覆盖 / 挂账

- **配网踢醒（改动 12）未做真机端到端**：门户 `/api/save` 需真实 WiFi 密码，本轮无法构造；
  已覆盖手动退出路径的代码逻辑，但未跑「重新配网→拨轮退出→秒级联网」用例。
- **天气页死网**、**设置「设为优先」死网** 两个用例未做真机（逻辑同网收，已单测/代码审查）。
- **推送服务无网时仍每 5s 重试**（推送常驻语义所需；单凭据场景保持 5s 节奏）；
  本轮验证了稳定不重启（R1c 推送关闭态 5 次 give-up；T6 推送开启态 120s 0 断言 0 重启）。
- **空闲期「路由器恢复即连」仍不成立**：无推送/无页面时 WiFi 关闭，netSvc 周期仍是 6h
  （本次未改省电/心跳策略）。
- **同一 SSID 多 AP（mesh）** 仍由驱动自行选 BSSID，应用层不按 RSSI 选网。

## 5. 涉及文件

```
lib/WifiCreds/WifiRetryLogic.h        新增（纯逻辑判据：hold/settle/硬软原因分档）
lib/WifiCreds/WifiCreds.h/.cpp        lastGood 持久化+SSID 校验、终态事件记录、BeginAt/BeginTry
src/main.cpp                          netSvcConnect 起步/快速失败；配网完成钩子注册；测试钩子（宏关）
lib/NetRadio/NetRadio.cpp             快速失败；lastGood；give-up 停摆；看门狗排除
lib/Weather/Weather.cpp               快速失败；lastGood；give-up 释放 owner
lib/CastSvc/CastService.cpp           推送凭据轮换（非阻塞 begin）；他方持网避让；lastGood
lib/WebDavUI/WebDavUI.cpp             ext worker 自行轮换（给 EXT_ENTER 3s 宽限）
lib/WifiConn/WifiConn.cpp             快速失败 + 统一入口
lib/WifiProv/WifiProv.h/.cpp          配网成功收尾回调（RES_OK/RES_STOP 双路径）
test/test_wifiretry/                  新增单测（6 例）
platformio.ini                        临时测试宏加入后移除（最终无 WIFI_TEST_HOOKS/WDAV_*）
```
