# AirPlay 会话可行性工程（批2 方案 v2，2026-11-06）

> 探针实测（_probe_full.log）：侦听栈 12K 驻留后 accept=24,840/7,668 → RECORD 期
> `Failed to create receiver task`（free=17,060/largest=1,652）+ DACP alloc fail ×3。
> 会话峰值需求 ≈30K（audio_recv 12288 梯起步 4096 + audio buffers + rtsp client 8192
> 梯 + PTP/DACP 9K），accept 后缺口 ~13K。**互审 P0-1 账不平结论实锤。**
> 本方案=「会话成本右尺寸化 + 常驻可回收项收纳」双刀，目标 accept→STREAMING 增量
> ≤16K（批1 后 accept ≈21.7K 可容纳）。

## 1. 双刀清单（按收益排序，每刀独立可回退）

| # | 刀 | 回收 | 风险 | 状态 |
|---|---|---|---|---|
| W1 | audio_recv 栈 12288→6144 梯起步（HWM 实测仅用 ~2K，12K 首档=历史遗留） | ~6K | 低（梯 4096 末档保留逃生） | 数据在案（audio_recv exit hwm=1488~1572，用量 2K/12K=17%） |
| W2 | DACP **搬 PSRAM 栈**？——否（ap_mem.h 禁）。改：DACP worker 4096→3072（hwm 数据回填后定） | ~1K | 低 | 待 hwm |
| W3 | audio_buf sorted buffer 1,416,000B 内部→**已 PSRAM**（boot log：psram=1），不动 | 0 | — | 已在位 |
| W4 | **rtsp client 首档 8192→4096**（exit hwm=2736，4096 档余量 33%）；梯 {8192,6144,5120,4096}→{6144,4096} | ~4K（峰值差） | 低（hwm=2736 实测三档全存） | 数据在案 |
| W5 | event_port task 3072→2048（无 hwm 数据→先插桩） | ~1K | 中 | 待 hwm |
| W6 | WiFi/lwip 基线：不可动（协议栈安全区） | — | — | 禁区 |

预期合计回收 ≈ **12K**（W1 6K + W4 4K + W2/W5 2K）→ accept 后会话期需求 30.5-12 ≈ **18.5K**
vs 批1 后 accept 可用 21.7K → **通过**（余量 3.2K ≥ 互审要求的 ≥4K 差一点，W5 插桩后按 hwm 再挤 1K）。

## 2. 实施顺序（每刀独立验证）

1. W1 audio_recv 首档 6144（一行）→ 烧录 → raop 探针 → 看 RECORD 是否过 + receiver hwm；
2. W4 rtsp client 首档 6144（一行）→ 同上；
3. W2/W5 按 hwm 插桩回填 → 微调；
4. 会话门 `CAST_ADMIT_INT_FREE_MIN` 按「accept→STREAMING 增量实测 + 4K 余量」校准
   （G_free 公式，§0 否决条件在案）。

## 3. 验收

- L-A2 端到端（OPTIONS/ANNOUNCE/SETUP/RECORD 全 200 → STREAMING + `[out]` 35s）；
- L-A13 连续会话 ×10 无泄漏；L-A8 网收共存回归；
- DLNA 回归（30K 门不变）；断供静音闸回归。

## 4. 批1 已在版（本次烧录基线）

- DACP 懒初始化/PTP 懒挂点/事务化回滚/mDNS 幂等/复活点删除（互审 P0 全吸收）；
- 探针门 20K 临时放行（**发布前还原 36K→校准值**，代码已标注）。

## 5. 插桩清单（批2 数据源，已随批1 在版）

- `[AirPlay] client task exit: stack hwm=` / `audio_recv exit: stack hwm=`；
- `initial-ap admit` 三值 / `streaming memory` 快照；
- 批2 补：DACP worker exit hwm、event_port exit hwm、`[ptp] stop reclaimed`（已在）。


---

## 批4 审计终局（2026-11-06/07，本批右尺寸化完成后）

**常驻任务栈右尺寸化已穷尽**：

| 任务 | 原 | 现 | 依据 |
|---|---|---|---|
| netsvc | 16384 | **8192** | HWM 插桩实测仅用 ~1.7K；全链（OTA cycle+HTTPS 台）回归 hwm min=2448（1.4× 余量） |
| rcTask | 12288 | **8192** | rcHttp 裸 socket 非阻塞+PSRAM 缓冲；+空闲 5min 自降级（批3） |
| audio_recv 梯 | 12288→4096 首选 | 不动（刀 B1 在位） | exit HWM 1488~1572 |
| timesync | 8192 | 不动 | 一次性任务自删（平时不占堆） |
| dlna_srv | 静态 8192 BSS | 不动 | BSS 常驻，缩它不减 free |

**批4 探针终局数据（批4 全量固件）**：accept（36K 门拒，`gate[initial-ap] reject:
intFree=28956`）——rcTask 8.2K 回收后 accept free 仍 28,956 < 36,000；且会话期
（audio_output_start 的 I2S DMA+ap_play 4096）将 largest 打到 2,804 → audio_recv
4096 梯建不出 → RECORD 500（事务化回滚干净）。

**终局结论**：AirPlay 会话内部堆峰值 ≈30K vs 批4 后可用 **29~37K（边缘）**——
碎片 largest 维不可过（互审否决条件维持）。**36K 干净拒绝是正确行为**。解锁路径
=「AirPlay 会话式按需开启」或 2.24.x 常驻系统性减负（两者均为独立专项）。
