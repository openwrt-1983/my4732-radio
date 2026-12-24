# 网收装载时序与 FM 停播修复方案（v11）

> 2026-11-05。用户报两问题（真机 COM44 实测）：
> ① 网收显示"内存不足"时，FM（VHF 频道）还在响——切到网收后 FM 没停；
> ② 重启进 FM，再切到网收，**必现**"内存不足"。
> 均为 v9.1/v10.1 引入的回归+一个存量时序缺陷，代码可证。

## 1. 根因

### 问题①：FM 不停（双重回归叠加）

```text
切到网收（FM 在播，bg 后台位在挂）：
  收音机页 DELETE → PP_LEAVE → bg 分支（Radio.cpp:3491）不静音不掉电（FM 继续后台播）
  ——依赖网收侧的 radio_cmd_power(false) 终结 FM（cmd_power 消费会清 s_bgPlay 并 hardcut）
但：
  回归 A（v9.1）：doPlay 的 power(false) 挪到状态等待之后；内存不足/URL 失败早退点
        在等待之前 return——命令从未发出
  回归 B（v10.1）：500ms 重发块的 audioActive 门套在整块上（NetRadio.cpp 原 2216），
        audioActive=false 时连块内的 radio_cmd_power(false) 兜底也一起被拦
  ⇒ FM 后台播放永不被终结 = 用户听到 VHF 电台持续响
```

### 问题②：重启 FM→网收必现内存不足（存量时序缺陷，v9.1 放大感知）

```text
doPlay 现序（NetRadio.cpp:964-1020）：T1 停旧流 → URL 现读（悬崖门 largest<2048 早退）
  → ensureAudio()（Audio 对象 ~13K 装载，开 extmem 512 窗）→ …… → 状态等待（v9.1 加）
  → power/dac/amp 命令 → 连接
装载发生在状态等待之前 = 切页窗内（收音机页 250ms 动画后才 DELETE，两页共存+FM 资源
未释放）就做内存敏感装载 → ensureAudio 撞悬崖 → "内存不足"。
第一次开机切不爆的真相：WiFi 未连 → doPlay 在 wifiBegin 等待数秒 → 收音机页早删完
（内存已释放）→ 装载成功——纯时序运气，非机制正确。
```

## 2. 修复

> **互审修订（2026-11-05，FAIL→吸收后实施版）**：下方 R2 伪码为立项稿（整段后移）；
> 互审否决并定案**最小案**——①`radio_cmd_power(false)` 快路径前置到 T1 停旧流后
> （治 bg 自锁死等：bg=1 时 radio_powered 恒真，等待必烧满 1.5s）；②**只挪
> ensureAudio+失败块**到状态等待之后（URL 早读块/身份块原地不动——§7.35 窗前读
> URL 纪律与 v2.21.4 台名快照 600ms 窗均不回归），失败块补
> `netStopIdleMuteHold()+netDacPower(false)` 收尾；③R1 重发拆门原样采纳。
> 另真机 T0 实锤：内存不足实为 **maxblk 碎片维拒绝**（free=33K 够总量、maxblk=4852<6K；
> 首次会话无停车 I2S 通道=严格门）——补**开机预热**（netradio_init 同步构造+
> setPinout+析构一次 Audio，停车通道留驻）→此后一切会话走 adopt 认领门
> (8K,512B)=碎片免疫。实测 maxblk=852 仍正常起播（adopt 生效）。

### R1：重发块拆门（问题①回归 B）

```cpp
if (页门条件 && !s_stopIdle && 周期到) {
    radio_cmd_power(false);                    /* 无条件：FM 终结命令（幂等+hardcut 有
                                                  v10.1 静音序，无声学风险；bg 位终结） */
    if (audioActive) radio_cmd_amp_hold(true); /* 功放维持仅在有活音频时 */
}
```

### R2：doPlay 装载段整体后移到状态等待之后（问题②+回归 A）

```text
新序：T1 停旧流 → 【状态等待（radio_page_active||radio_powered ≤1.5s）+ sessActive 早退
      + doplay-pre release（v9.1 原块，语义不变）】
      → URL 现读（悬崖早退/replay/让位检查——§7.35 的"URL 先于 Audio"相对序保留）
      → ensureAudio（此刻收音机页已删=内存已释放）
      → power(false)（内存不足早退点也在其后=FM 终结命令必达——回归 A 一并修复）
      → netDacPower(true) → amp_hold(true) → 连接循环（sessActive 让位检查保留）
```

ext 分支（不读 URL）的 ensureAudio 同步后移。

### 不动项

- PP_LEAVE bg 分支语义不动（bg=用户显式开的 FM 后台，主菜单/天气页离页继续播是特性；
  切网收的终结由 R1/R2 的 power(false) 负责——cmd_power 消费清 bg+hardcut）
- §7.35 URL/Audio 相对序、悬崖门、replay 退避、让位检查全部保留（只挪位置）
- v7/v8/v9/v10.1 的边沿序全部不动

## 3. 验收（自测+用户）

- T1 复现问题②：复位 → A1 进 FM → A2 切网收 → 日志无"内存不足"、正常起播（内存
  等待已过切页窗）；
- T2 复现问题①：FM 后台开 → 切网收（含内存不足路径）→ 串口出现 cmd_power 消费/
  hardcut 日志 → FM 停（bg 终结）；
- T3 爆音序列①→④回归：无 amp kept / dac power 序序正确 / 无 DEFER 残留 / hwMute 零 LEAK；
- T4 轮盘 v7 回归、暂停静音回归；
- T5 native+pio 编译门。

## 4. 风险

- 状态等待后置的早退点（URL 失败/内存不足）离受理更远（+0.3~1.5s）：换台响应感知
  延迟同量级增加，接受（内存不足本身是失败态）；
- 早退点后移后 sessActive 门仍在其前（v9.1 块内），快速往返僵尸旗防护不回退。
