# RADIO_EN(IO15) 硬下电方案 v2

> **【2026-10-26 已实施+真机验收通过】** 固件编译 SUCCESS、已烧录 COM38 真机、核心链路全过：
> 开机证活断轨 / FM 进页冷启复电 / FM→网收 PP_LEAVE 硬切（extMute 34ms 窗）+ 网收全_session powered=0 /
> 网收→FM 轨复电重调谐 / 连续 4+ 次切页循环零 panic / 天气 / 门户 / 屏幕全程存活（IO15 不控屏实证）。
> 未真机项：深睡进出（需物理按键唤醒）、OTA 停服契约（代码零改动未live跑）、bg=开 语义（无串口钩子）、
> 闹钟铃音量门（alarm en=0）。测试工具沉淀：tools/_radio_en_test.py（真机串口自动化）。
> 已知非本改动问题：'P' 抓屏阻塞 LVGL 9.4s 触发 WDT 自愈复位（v2.23.204 预存交互，抓屏后 ~5s 重启）。

> 2026-10-26 立项，同日互审修订（互审记录见 §7）。用户定案：三电源域对称——RADIO_EN=IO15（收音机）、PCM5102_EN=IO14（网收 DAC）、AMP_EN=IO10（功放）；**FM 关闭时必须硬切 IO15 断电**，不是 I2C 软下电、更不是静音。
> 本方案是 2026-10-26 双 BUG 修复（立体声图标 / FM→网收串音=互斥重发 isRunning 洞）之上的电源域升级。**该两修复须先行独立提交（回退边界隔离，互审 P2-4）。**

## 1. 现状全景（IO15 与三电源域全部触点）

| 触点 | 位置 | 现状 |
|---|---|---|
| 开机拉高 | src/main.cpp:1307-1309 | `pinMode+HIGH`，注释写「屏幕电源先上电」（遗留措辞）+delay(100) |
| 深睡唤醒释放 | src/main.cpp:1239-1261 | RTC pad hold_dis+deinit（IO15/IO14/IO10/IO3 同批），唤醒=全机重启 |
| 深睡断电 | lib/SleepTimer/SleepTimer.cpp:117-151 | rtc_gpio_init→LOW→hold_en（IO15/IO14/IO10 同批）；失败回退路径恢复 HIGH（:191，**不经 Radio 模块**） |
| 供电稳定裕量 | lib/Radio/Radio.cpp:3099 | probeAndSetup 头 Wire.begin 后 200ms |
| **I2C 软下电点①** | lib/Radio/Radio.cpp:2475-2484（cmd_power 消费） | extMuteHold→`s_rx.powerDown()`→release；s_poweredDown=true；chipMarkReset |
| **I2C 软下电点②** | lib/Radio/Radio.cpp:3078-3086（PP_LEAVE 非 bg） | 同上包裹 |
| 软复电 | lib/Radio/Radio.cpp:1030-1057（ensurePowered） | `if(s_poweredDown)` setPowerUp+radioPowerUp+清旗+chipMarkReset |
| 冷复电骨架 | lib/Radio/Radio.cpp:2978-2999（ENTER） | coldRepup 判定→550ms 稳定窗→SSB patch 重载→applyBandConfig→tuneLibrary→tuneVerify(2) |
| 全冷启路径 | lib/Radio/Radio.cpp:3096-3141（probeAndSetup） | Wire.begin→200ms→探址(RST 脉冲内建,3×500 重试)→rx.setup→300ms→blend 读→applyBandConfig→tuneLibrary→s_ready；**:3094 模块不变量「探址失败不调任何后续 I2C（waitToSend 死等 CTS）」** |
| OTA 停服契约 | lib/OtaAgent/OtaAgent.cpp:907 | 等待 `!radio_powered()`，触发走消费点①；零改动 |
| 网收/推送互斥 | NetRadio.cpp:1091/2049 + CastSvc:250 | radio_cmd_power(false) 请求槽→消费点①；500ms 重发已修 isRunning 洞（随树） |
| 页外命令源（互审 P0-1 实证） | WifiProv.cpp:566/1137、SleepTimer.cpp:98、AlarmClock.cpp:181/190/242 | 门户台表重载/FM 重载/定时休眠静音/闹钟响铃音量四类命令**在收音机页不活跃时到达** |

## 2. P0 硬件确认项（已解决）

**IO15 是否仍与 LCD 共轨？** —— **2026-10-26 用户明确：IO15 只控制收音机，不控制屏幕。** 库内三处旧登记（硬件资源.md:66、Pins.h、main.cpp:1305）已按此口径修订（宏更名 `PIN_RADIO_EN`）。屏幕存活风险解除；残压/电流/上拉归属实测项并入 T1 验收（万用表侧，非阻塞门）。

## 3. 方案设计（Design B 修订版：任务骨架不动；复电头带探址门；不做命令整门）

选型：不采用「s_readyFlag=false 走降级重试」（任务环顶部就绪门 :3154 会把 PP_ENTER/跨模块请求全部挡死，轨关死锁）；保持 s_readyFlag 恒 true（全仓仅 :3138 置 true，无清零点——互审核实）。

### 3.1 新原语（lib/Radio/Radio.cpp）

```cpp
static std::atomic<bool> s_hardDown{false}; /* RADIO_EN 轨已拉低（与 s_poweredDown 同置同清，
    仅复电瞬态两者可不同；独立成旗是为了区分「轨低」与「芯片软下电」两类守卫语义） */

static void radioHardPowerCut(void)
{
    /* 先芯片软关断（此刻芯片仍活着，保留今天已验证无暴音的关断时序——互审 P1-1），
       再断轨：轨塌陷的数 ms 输出摆动发生在芯片已静默之后 */
    extMuteHold("hardcut");
    s_rx.powerDown();
    vTaskDelay(pdMS_TO_TICKS(30));      /* 模拟输出彻底静默裕量 */
    digitalWrite(PIN_SI4732_RST, LOW);  /* RST 钉低防幻影供电（互审 P2-3） */
    digitalWrite(PIN_RADIO_EN, LOW);    /* IO15 断轨 */
    s_hardDown = true;
    s_poweredDown = true;               /* 复用全部既有掉电守卫 */
    chipMarkReset();                    /* 断电=patch 丢（P0-1 同语义） */
    extMuteRelease("hardcut");
}
```

### 3.2 下电点替换（两处，点位与守卫不变）

- cmd_power 消费点（:2478）与 PP_LEAVE 非 bg 分支（:3081）：`s_rx.powerDown()` → `radioHardPowerCut()`
- 其余零改动：s_poweredDown=true 使 updateSnapshot/UI 判据、OTA 契约、网收互斥重发 `!s_poweredDown` 幂等门原样生效（互审核实：重发反复置位只造成原子写，无反复断电、无 IO3 反复拉窗）

### 3.3 复电点（ensurePowered 头，带探址门——互审 P0-2 修订）

```cpp
static bool railUpAndProbe(void)  /* 复电头公用小函数（probeAndSetup 头亦用，互审 P1-3） */
{
    if (s_hardDown)
    {
        pinMode(PIN_RADIO_EN, OUTPUT);
        digitalWrite(PIN_RADIO_EN, HIGH);
        vTaskDelay(pdMS_TO_TICKS(200));          /* 轨稳定（probeAndSetup:3099 同款裕量） */
        s_hardDown = false;
    }
    if (s_rx.getDeviceI2CAddress(PIN_SI4732_RST) == 0)  /* 内建 RST 脉冲+探址证活 */
        return true;
    Serial.println("[radio] railUp probe FAIL —— keep poweredDown");
    return false;                                 /* 失败：不清 s_poweredDown（不宣称上电），
                                                     不清 s_readyFlag（防就绪门死锁），不碰后续 I2C */
}
```

- ensurePowered 改造：`if (s_poweredDown) { if (!railUpAndProbe()) return false; setPowerUp/radioPowerUp/清旗/chipMarkReset; } ...`，签名加返回值；
- **冷复电一律过探址门（不限硬断电）**——互审 P1-2 廉价兜底：SleepTimer 回退等「轨被外力动过」的场景，下次冷复电无条件补 RST 证活，消掉「轨状态未知」类 bug（电源轨单一 owner 重构列为后续项，本期不做跨任务调用）；
- 调用方处置：ENTER（:2979）拿 false→保持静音+功放关（屏障 ：2950-2955 已备）→打日志返回（用户离/回页即重试）；bandSwitch（:2140）拿 false→保持掉电态返回；
- probeAndSetup 头（互审 P1-3）：补 `railUpAndProbe()` 调用（其 200ms 稳定窗与探址逻辑共用），模块自此自拥「轨已上电」不变量，不再默认 main.cpp 兜底。

### 3.4 断电期 I2C 防护（互审 P0-1 修订：删整门，改点对点）

~~~~原 §3.4 processCommand 入口整门废止~~——四类页外合法命令（门户台表重载/FM 重载/休眠静音/闹钟铃音量）状态真值写在处理器内部，整门=静默功能回归。改为仅给两处死总线芯片写加点对点门：

- `RCMD_VOLUME`（:2664 `s_rx.setVolume`）、`RCMD_RING_VOL`（:2675 同）：芯片写包 `if (!s_poweredDown)`；镜像状态与 volmap_notify 照常执行（复电后 applyBandConfig:1104 全量重放）。
- seek 防御补强（互审 P2-1）：seekStart/seekStep 入口补 `if (s_poweredDown) return;`（今天靠结构性安全，加 belt 同项目防御哲学）。

### 3.5 开机/待机断电（互审 P1-4 采纳：「从未进 FM 页」=关闭态）

probeAndSetup 成功尾（:3137 前）：`if (!s_pageActive && !s_bgPlay) radioHardPowerCut();`——开机探测证活后立即断轨，用户语义「FM 关闭即断电」对开机待机同样成立；首次进 FM 页付一次冷启（与 R2 同额）。**此条为语义扩展，用户可否决**（否决则开机待机保持常供电，其余不变）。

### 3.6 场景×时序对照（互审逐行判定已并入）

| 场景 | 行为 | 章程自检 |
|---|---|---|
| FM 前台播放 | 上电 | ✓ |
| 离页 bg=开 | IO15 保持高（:3078 `!bg` 门不变） | ✓ v2.16 语义保留 |
| 离页 bg=关 | 软关断→30ms→断轨 | ✓ 先静音后断电 |
| FM→网收/推送接管 | 硬断电（重发自愈幂等不变） | ✓ 互审：机制成立；暴音防护由 §3.1 先关断序保证 |
| OTA 停服 | 同一旗，契约零改动 | ✓ |
| 深睡 | SleepTimer 三轨同批拉低不变；rtc_gpio_init 幂等 | ✓ |
| 深睡回退拉高 | 下次冷复电无条件 RST 探址自愈（§3.3） | ✓ 互审 P1-2 兜底 |
| 网收→回 FM | 冷启 ≈0.85-1.05s（+轨稳定 200ms+RST ~30ms+探址；互审实测口径修正） | ✓ 静音窗罩住；冷启期 UI 无提示=T2 观察点 |
| 开机/主菜单待机 | 探测证活后断轨（§3.5） | ✓ 语义扩展待用户确认 |

## 4. 改动清单

1. include/Pins.h：`PIN_POWER_ON` 更名 `PIN_RADIO_EN`（全仓 5 引用点：Pins.h/SleepTimer×2/main.cpp×3——互审 P2-2，diff 小不留双名）+ 注释 RADIO_EN 口径（待 T8-pre 确认后落）
2. lib/Radio/Radio.cpp：§3.1 原语 + §3.2 两处替换 + §3.3 railUpAndProbe/ensurePowered 签名/probeAndSetup 头 + §3.4 两处点对点门+seek belt + §3.5 开机断轨（净增 ~25 行）
3. docs/硬件资源.md:66 同步 RADIO_EN 口径
4. sim 零改动（Radio.cpp 不入 sim）；固件 pio run 编译验证

## 5. 风险清单（互审后修订）

- R1（P0）IO15 共轨 LCD → 黑屏。T8-pre 编码前静态验证门；命中则整体搁置
- R1b（P2-3）轨断后上拉/ESD 倒灌幻影供电 → RST 钉低+T8-pre 量残压/电流/上拉归属
- R2 回 FM 冷启 +0.25s（总量 0.85-1.05s，互审修正口径）
- R3 断电期 I2C 残访 → §3.4 点对点门+既有 s_poweredDown 门+seek belt；库 waitToSend 死等由「探址门不过即不碰后续 I2C」消除（与 probeAndSetup:3094 不变量对齐）
- R4 电源轨双 owner（SleepTimer 回退）→ 本期冷复电无条件探址兜底；单一 owner 重构列后续
- R5 SSB patch：chipMarkReset 同语义，进 SSB 域 ensurePatchLoaded 既有
- R6 探址失败 → 中止保持掉电态（§3.3），下次 ENTER 重试，无新状态机、无死锁

## 6. 验收清单（真机）

- T8-pre（编码前）：IO15 拉低 2s 静态验证（屏存活/VDD 残压/电流差/上拉归属）
- T1 FM 在播→轮盘切网收：无串音；IO15 实测拉低
- T2 网收→回 FM：出声正常；记录冷启时长（预期 ~1s）与冷启期 UI 表现
- T3 bg=开 离页/回页：后台不断电、回页无缝
- T4 推送接管/释放：IO15 跟随断/复
- T5 OTA 升级：teardown fmDown 达成
- T6 深睡进出：唤醒后 FM 正常
- T7 SSB 进出：patch 重载正常
- T9 FM↔网收快速来回 10 次；硬断电期间开门户改台表（测 P0-1 面）；硬断电期间闹钟响铃（测 RING_VOL 门）；硬切瞬间 IO3 取样（测 P1-1）
- T10 开机不进 FM 页：1 分钟后量 IO15=低（§3.5；若用户否决此条则删除）

## 7. 互审记录

- 2026-10-26 opt-review-sol 调度失败（额度），按预案转 opt-review-ds4pro。
- 结论：PASS-WITH-NITS（2 P0 + 4 P1 + 4 P2）。P0-1（整门→点对点门）、P0-2（探址门中止）、P1-1（先软关断再断轨）、P1-2（冷复电无条件探址）、P1-3（probeAndSetup 拥轨）、P1-4（开机待机断轨）、P2-1（seek belt+数字修正）、P2-2（宏更名）、P2-3（RST 钉低+T8-pre 扩项）、P2-4（先提交两修复+验收补项）——全部吸收进 v2。
