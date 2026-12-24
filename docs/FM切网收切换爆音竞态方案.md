# FM→网收切换爆音竞态修复方案（v9）

> 2026-11-04。背景：轮盘咔哒已由 v7 序列解决（IO3 边沿被功放关闭期物理隔绝）；网收停播静息静音 v8 落地后，用户报**新场景**：FM→网收**第一次切换无爆音，第二次起每次切换爆音**；内存不足停播第一次无爆、第二次切换后爆。
> 核心原则（用户定案，本轮全程遵守）：**IO3 的任何翻转都必须发生在功放关闭（IO10=LOW）之后**。

## 1. 根因（命令竞速，已代码核实）

FM→网收切换时三个命令投给同一个 radioTask 队列，**投递顺序错误**：

```text
doPlay（netradio 任务，网收页 create 后立即跑）：
  radio_cmd_power(false)    ← 先投（SI4732 掉电=hardcut，IO3 翻转×2）
  radio_cmd_amp_hold(true)  ← 先投
  netDacPower(true)         ← 先投（IO14）
  vTaskDelay(300)           ← 设计意图="等收音机页 DELETE 完成"，但投递在等之前！
  连接 → 首 PCM → 出声

收音机页 DELETE（切页动画 250ms 末）才投：radio_cmd_page_leave
→ PP_LEAVE 消费序（Radio.cpp:3467-3509，本身合规）：
  applyAudioStateLocked(false)（关功放 IO10）→ hardcut（IO3 翻转，被关功放隔绝=无声）
```

由于网收页 create **早于**收音机页 DELETE（差一个切页动画 250ms），doPlay 的投递排进队列时 `page_leave` 还没投——**消费顺序变为 [power(false), amp_hold(true), page_leave]**：

- doPlay 的 `power(false)` 先消费 → `radioHardPowerCut()`（Radio.cpp:1192：`extMuteHold("hardcut")` IO3 HIGH → powerDown → 30ms → `extMuteRelease` IO3 LOW）→ **IO3 翻转×2 发生在功放开着时 = 咔哒×2**；
- `page_leave` 最后消费时 SI4732 已掉电 → `applyAudioStateLocked(false)` 的 IO10 拉低与 hardcut 的 IO3 翻转全被打乱，合规序列被抢跑破坏。

**状态依赖完美解释用户观察**：
- 第一次 FM→网收：SI4732 从未上电（boot idle 断轨，Radio.cpp:3570）→ hardcut 幂等跳过 → 零 IO3 边沿 → 无爆音；
- 第二次起：中间切回过 FM（SI4732 活）→ hardcut 真执行 → 功放开态 IO3 翻转 → 必爆；
- 内存不足场景同理（第一次会话 SI4732 已掉电态；第二次中间活过——爆音发生在"切过去"那一下的 hardcut，而非水位门本身）。

## 2. 附带澄清（实验数据自洽性，不改代码）

- IO10 边沿"6 翻响 3 声"=**只有切断活信号方向的关闭边沿可闻**（关闭时输入有信号=咔；输入已静=无声）。v7 轮盘序列 IO10 关闭发生在芯片静音之后 → 不响；v8 静息序列同理。此结论使"IO10 关闭方向"不再是约束项，**芯片静音先行+功放后关**的次序已天然免疫。
- cast heal（`[cast] heal ap` 日志）不触碰 IO3（mute 窗只在 take/release 序列，accept task 重建不涉）——排除。

## 3. 修复（单变量：命令重排）

doPlay（NetRadio.cpp，受理段）命令重排——**三个跨模块命令整体后移到 300ms 裕量之后**：

```text
改前：power(false) → netDacPower(true) → amp_hold(true) → vTaskDelay(300) → 连接
改后：vTaskDelay(300)（等 PP_LEAVE 先消费：关功放→hardcut 被隔绝）→
      power(false)（幂等兜底）→ netDacPower(true) → amp_hold(true) → 连接
```

- PP_LEAVE 链（收音机页离页）本就按"关功放→掉电（IO3 被隔绝）"执行——让出 300ms 它就是合规序；doPlay 的 power(false) 退化为幂等兜底（SI4732 已掉电则零动作）；
- netDacPower(true)（IO14 拉高=特殊机型音源切源）后移：SI4732 掉电完成后才切源，FM 残声在切页时已断（PP_LEAVE 关功放），无暴露；
- 代价：起播链固定 +300ms（原设计裕量本来就是等它，只是命令没跟着等）；
- 连接成功后的二次 `amp_hold(true)` 重申（2.23.86 纵深防御）保留不动。

## 4. 不做/挂账

- **起播出声侧的过渡释放**（首 PCM 后 IO3 LOW 时功放开=单次边沿）：用户未点名起播爆音，本轮不动（避免范围膨胀）；若后续点名，方案=过渡释放提前到 amp_hold(true) 之前（出声侧对称序）；
- castMute 窗的翻转（手机推送 take/release）发生在功放开态的场景：推送域单独战役；
- 网收页内换台（同域 doPlay 重入）：power(false) 幂等（SI4732 已掉电）无 hardcut，无此竞态。

## 5. 验收

- T1 FM→网收**反复切换 ≥5 次**（每次先回 FM 听一段再切网收）：无咔哒（SI4732 活的 hardcut 被 PP_LEAVE 关功放隔绝）；
- T2 网收内存不足停播→切回 FM→再切网收→再等水位门：全程无咔哒；
- T3 网收起播功能回归：连接正常、出声正常（+300ms 延迟可接受性确认）；
- T4 轮盘回归（v7 不回退）、网收停播静息（v8 不回退）。

## 6. 改动面

| 文件 | 改动 |
|---|---|
| lib/NetRadio/NetRadio.cpp | doPlay 受理段三命令后移至 vTaskDelay(300) 之后（注释含竞态机理） |

其余全部不动。风险自评：单变量重排，PP_LEAVE 合规序已是现存代码；最坏情况=PP_LEAVE 300ms 内未消费（radioTask 卡死场景，现状更糟），无新增暴露面。
