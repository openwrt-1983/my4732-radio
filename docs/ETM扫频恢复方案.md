# ETM 扫频恢复方案（菜单「ETM」，频谱之后）

> 状态：**v2 互审修订版（2026-10-28）**。v1 经互审（opt-review-ds4pro）4 P0 / 12 P1 / 15 P2 **全量采纳**后修订，互审意见原文见附录 A。随即进入实施。
> 需求来源：用户 2026-10-28 指示「增加收音机的 ETM 搜台功能，全网调查 ETM 实现逻辑与用途，菜单放到频谱之后，菜单名就叫 ETM。形成解决方案，互审后，自行编码实现，自行真机测试，专项测试成功后，再做回归压力测试，通过后，直接发测试 OTA 通道」——**用户拍板授权全流程自主推进（含 sim 图随报告发出、真机并行、发 beta 通道）**，本项目「sim 出图点头才烧录」红线在本轮按用户明示授权豁免（SOP 用户输入纪律，D7）。
> 前史：本功能曾于 2026-10-01 完整实施（v1.0~v1.3，四轮互审全采纳），2026-10-02 用户决策整体移除（docs/信号曲线与ETM扫频方案.md 附录 H）。本文档=恢复+适配，全部历史设计决策与实施坑可直接复用。

## 0. 一句话定位

菜单「ETM」一键对**当前波段**静默快扫一圈（从波段头到波段尾），产出「有信号频点列表」（频率+RSSI+SNR），旋转浏览、按压直达收听。**独立临时列表**：不占 60 槽预置台位、不持久化、换波段/重启即失效——快照语义。

## 1. ETM 语义全网调查结论（2026-10-28）

1. **SI473x 芯片层无 ETM**：AN332 编程指南（rev 1.0）FM/AM 命令集（FM_TUNE_FREQ 0x20/AM_TUNE_FREQ 0x40 系）无任何 ETM 命令；PU2CLR SI4735 库 master 最新版源码 grep 实证无 ETM API（本地 v2.1.8 同）。
2. **ETM 是整机厂应用层功能**：德生 PL-330（官方手册 [tecsunradios.com.au](https://www.tecsunradios.com.au/store/wp-content/uploads/2021/02/PL-330-USER-MANUAL.pdf)）称 **Easy Tuning Mode（易调谐模式）**——按 [ETM] 键选择波段后扫描，把检测到的电台存入**独立的 ETM 记忆页**（与用户预设 ATS 完全隔离），之后用 ETM 键+TUNING 旋钮浏览这些扫描结果；PL-330 的 ETM+ 还能按短波米波段广播时间表分段扫描。XHDATA D-808（Si4735 DSP 方案）同款：ETM 扫描当前波段载入记忆页快速调取，作为 ATS（覆盖预设存储）之外的**无损浏览工具**（[ManualsLib D-808 手册](https://www.manualslib.com/manual/3018577/Xhdata-D-808.html)、[jvfields 评测](http://jvfields.blogspot.com)）。
3. **本项目语境**（沿旧方案 §0 定案）：「ETM」=软件顺序扫频（网格步进+RSSI/SNR 判定+段合并），不调用芯片 SEEK 硬件指令、与芯片手册 ETM 语义无关。**判定链=恒自研逐点判定**（radioSeekStopOk+两段式复测+段合并——历史 G.2「哪个准」定案的那条链）；**注意：现役 autoscan 出厂默认走官方芯片 SEEK 算法**（§42 定案 RADIO_SEEK_ALGO_LIB，芯片 VALID+同一组阈值属性，无两段式复测），与 ETM 判定**路径不同**，交叉对照验收须先把菜单「算法」切到「自研」（互审 P1-7，进 §7 DoD）。
4. ATS Mini（SI4732+ESP32-S3 同硬件竞品）的 ETM scanner 是同语义功能（peterneufeld.wordpress.com，旧方案调研在案）。

## 2. 历史：v1.3 实施与附录 H 移除

- **v1.0（2026-10-01）**：互审 3 P0/12 P1/8 P2 全采纳后实施。关键定案：启动协议三步（reqGen 递增+arg1 守卫+pageGen 令牌）、s_etmActive 专用分支门、seekFinish 唯一收尾、点判决级 radioEtmPoint、段合并、BAND_ALL 拦截（2026-10-29 解除，见《ETM全频段支持方案.md》）、熄屏打点。
- **v1.1~v1.2**：信号页瀑布化迭代（与 ETM 无关部分保留至今=场强/频谱两菜单）。
- **v1.3（附录 G）**：判定口径与 autoscan 统一（当时 autoscan 尚走自研）；G.0 等待闭环（radio 侧延后启动 etmWaitTryStart）；进度层（当前频率+已搜 N 台+门限）+结果页 4 行列表+操作行（清空/重扫/返回）。
- **附录 H（2026-10-02 用户决策）**：真机验收后确认「扫频」与「电台→自动搜索存台」功能重叠，整体移除。移除较净：现行代码 grep 无 ETM 逻辑残留，仅存注释与**三个死宏**（RadioUiTools.cpp:26-28 `ETM_ROW_H 24/ETM_ROW_STEP 25/ETM_ROWS 5`——本次恢复直接复用，正是当年验证过的结果页几何）+ Radio.h:159/170、RadioUI.cpp:1442 注释。
- **git 考古**：v1.3 代码**从未进 git 历史**（10-01 实施一直在工作区，10-02 移除后才以 c8f510a 首次提交）——恢复以本文档+历史附录 A~H 设计决策为准，无代码可 cherry-pick。

## 3. 恢复边界（当年移除理由的重新评估）

| | autoscan（自动搜索存台，现役） | ETM（本方案恢复） |
|---|---|---|
| 判定路径 | **出厂默认=官方芯片 SEEK**（§42；可切自研） | **恒自研逐点**（radioSeekStopOk+两段式复测+段合并） |
| 结果去向 | 写入 60 槽预置台位（永久，覆盖式） | 独立临时列表（≤256 条，不碰台位） |
| 起点终点 | 波段头→尾，到尾即停 | 波段头→尾（同款 fromLo） |
| 结果消费 | 换台列表/预置搜索模式 | 浏览+按压直达（即听即验） |
| 生命周期 | 持久化 | 换波段/切模式/重启失效 |

当年移除=「结果用途相同」；本次用户主动恢复的差异化价值=**「不想动 60 槽台位时，看看这个波段现在有什么」的无损全景浏览**（autoscan 会覆盖用户维护的台位强存台；ETM 只读不动）。ETM 恒走自研逐点判定=历史 G.2 认定「更准」的那条链（两段式复测+段合并压误报），官方 SEEK 无法逐点取样，二者不可互相替代。

## 4. 设计

### 4.1 Radio 层（lib/Radio/RadioLogic.h + Radio.h/.cpp）

**纯函数与状态机（RadioLogic.h，native 可测；段状态由调用方持有，无文件级隐藏状态——互审 P2-7）**：

```cpp
#define RADIO_ETM_MAX_N 256
struct RadioEtmHit { uint32_t freqKhz; uint8_t rssi; uint8_t snr; };  /* 8B 对齐 */
/* 段合并状态机（调用方持有；fromLo 单向扫描 idx 严格递增，相邻=lastIdx+1==idx，无环绕跨段） */
struct RadioEtmSeg { bool open; uint32_t lastIdx; uint32_t bestIdx; uint8_t bestRssi; uint8_t bestSnr; uint16_t len; };
inline void   radioEtmSegReset(RadioEtmSeg *s);
/* 段合并阈值（互审 P1-6）：FM 网格步进 ≤100k 时 200k 带宽跨 2-4 格 → 2 点成段压邻频泄漏；
 * FM@200k 步进单格即一台；AM/SSB=1（9k 栅格单点成台，两段式复测已防瞬态——G.8 P0-1） */
inline uint8_t radioEtmMinSeg(uint8_t mod, uint16_t stepKhz);
/* 点判决级：每候选点恰一次调用。首测不达标/复测失败 qualified=false（transient 仅诊断，
 * 不参与段逻辑——P2-8）；qualified=true 时值取复测拍。段闭合输出一条返回 true */
bool radioEtmPoint(RadioEtmSeg *seg, bool qualified, uint32_t idx, uint32_t freqKhz,
                   uint8_t rssi, uint8_t snr, uint8_t mod, uint16_t stepKhz, RadioEtmHit *out);
bool radioEtmFlush(RadioEtmSeg *seg, RadioEtmHit *out); /* 收尾未闭合段 flush（同 minSeg 规则） */
/* 结果表追加（cap 判满，互审 P2-7：native 可测 256 上限） */
inline bool radioEtmAppend(RadioEtmHit *tab, uint16_t *count, uint16_t cap, const RadioEtmHit *h);
```

**结果表（Radio.cpp）**：`RadioEtmHit s_etmHits[RADIO_ETM_MAX_N]`（2048B .bss，≤16KB 合规——坑 9 只拦 >16KB）；`uint16_t s_etmCount`（互审 P2-6：uint8_t 到 256 回绕）；`s_etmBand`（0xFF=无）；`std::atomic<uint8_t> s_etmState`（0=IDLE/1=SCAN/2=DONE/3=FAILED，互审 P1-5）；`bool s_etmActive`（radioTask 内专用分支门）；`RadioEtmSeg s_etmSeg`。**锁纪律**：`s_etmHits/s_etmCount/s_etmBand` 读写一律 `s_statusMutex` 内；state 走 atomic（互审 P1-5）。

**命令与协议（对齐 RCMD_AUTOSCAN 模板 Radio.cpp:2626）**：

1. `radio_cmd_etm_scan()` 提交侧：`g = s_seekReqGen + 1; s_seekReqGen.store(g);` 命令 `RCMD_ETM, arg0=1, arg1=g, pageGen` 入队（互审 P2-1：RadioCmd 结构实际在 :147）。
2. processCommand RCMD_ETM 分支（**接管式，v2 定案替代 v1.3 wait 链**——互审 P1-1 a 案，P0-3/P1-8/P1-12 的等待态坑整体消除）：
   ```cpp
   case RCMD_ETM:
       if (!s_pageActive.load()) break;
       if (c.arg1 <= (int32_t)s_seekCancelGen.load()) break; /* 滞留过滤 */
       if (s_etmGuardFail(c.pageGen)) { setEtmState(ETM_FAILED); break; } /* P0-4 入口守卫 */
       if (s_seeking) { s_tuneMuted = true; seekFinish(s_freqKhz, "cancel-etm"); } /* 接管：静音罩住收尾，出声由新扫描 finish 恢复 */
       etmStart(c.pageGen);
       break;
   ```
   同拍内连续执行（radioTask 单任务），静音罩住后无出声窗；旧扫描（瀑布/seek/autoscan）被 ETM 请求显式收编，语义=「发起 ETM 即抢占扫描通道」，与 bandSwitch 直接收尾的既有先例同级。**wait/2s 超时/UI 重发链全部不存在**。
3. `etmStart(pageGen)`（互审 P0-4 三重防线）：
   - 入口守卫：`s_poweredDown || !s_pageActive || pageGen != s_pageGen` → `setEtmState(ETM_FAILED)` 且**不置任何 ETM 标志**直接返回（2026-10-29 支持ALL：band==BAND_ALL 拦截解除，《ETM全频段支持方案.md》）；
   - `s_etmActive=true` → `seekStart()`（改签名为 `bool`，`s_poweredDown` 分支 return false）→ 调用后 `if (!s_seeking) { s_etmActive=false; setEtmState(ETM_FAILED); }` 兜底；
   - 成功路径：`radioEtmSegReset(&s_etmSeg)`、`s_etmBand=s_band`、`s_etmCount=0`、`s_etmState=ETM_SCAN`；
   - seekStart 内两处 ETM 感知：① fromLo 分支扩 `(s_autoscan || s_etmActive) && !s_wfActive`（波段头→尾，结果天然升序免排序，v1.3「旋转升序+插入排序」废弃=D3）；② `s_seekLibAlgo` 行加 `&& !s_etmActive`（ETM 恒自研）；③ fromLo 日志按 `s_autoscan/etm` 分流打印（互审 P2-11）；④ §24 AM 增益/带宽覆盖、§39 dwell 对 ETM 照常生效（判定质量与自研 autoscan 全量对齐）。
4. `radio_cmd_etm_clear()`：RCMD_ETM_CLEAR 在 radioTask 锁内清表（UI 留结果页空态）。

**seekStep ETM 分流（现行骨架 :1873 起，五个分流点——互审 P1-2/P1-3 补全，其余公共段全复用）**：

1. 取消判定后、复评拍前：`s_etmActive` 时跳过 §38 复评/peakHunt/reval 专属机制（ETM 分支自闭环）；§39 AM dwell 在公共段（peakHunt==0 条件）自然生效**保留**；
2. 圈尾判定（:1925/:1929）双处扩：
   ```cpp
   uint32_t roundSteps = ((s_autoscan || s_etmActive) && !s_wfActive) ? s_seekCount - 1 : s_seekCount;
   if (s_seekSteps >= roundSteps && s_peakHunt == 0 &&
       (!(s_autoscan || s_etmActive) || !s_seekConfirm)) /* P1-2：顶格台复测放行后下一拍自然命中 */
   ```
   ETM 圈尾动作：`radioEtmFlush()`→`etmHitAdd` → `seekFinish(s_seekStartFreq, "etm")`（回起始频率出声）；
3. 复测段（:1957 s_seekConfirm 分支）双向落点判决（互审 P1-3）：
   ```cpp
   if (radioSeekStopOk(...)) {
       if (s_etmActive) { RadioEtmHit h;
           if (radioEtmPoint(&s_etmSeg, true, s_seekIdx, s_freqKhz, rssi, snr, s_mod, s_stepKhz, &h)) etmHitAdd(&h);
           return false; } /* 不 peakHunt、不 autoscanStore */
       s_peakHunt = 2; ...
   } else {
       if (s_etmActive) { RadioEtmHit h;
           if (radioEtmPoint(&s_etmSeg, false, s_seekIdx, s_freqKhz, rssi, snr, s_mod, s_stepKhz, &h)) etmHitAdd(&h); }
   }
   ```
   复测窗 25ms（FM/AM :1962）照常生效；
4. 首测判定（:2107）false 分支：`s_etmActive` 时 `radioEtmPoint(..., false, ..., transient=true)`（首测不达标点，无闭合输出也照调——段可能在此闭合，互审 P1-4）；reval 喂点条件（:2071）加 `&& !s_etmActive`；
5. `etmHitAdd`（唯一落表入口，互审 P1-4）：锁内 `radioEtmAppend(s_etmHits, &s_etmCount, RADIO_ETM_MAX_N, h)`——**每一次** radioEtmPoint/Flush 返回 true 都必须经它落表（含复测失败分支、圈尾、seekFinish 兜底）。

**seekFinish（:1606 唯一收尾出口，互审 P0-2 加门）**：
```cpp
if (s_etmActive) /* 只有 ETM 会话才动 ETM 态——任何普通扫描收尾不得触碰（P0-2） */
{
    s_etmActive = false;
    RadioEtmHit h;
    if (radioEtmFlush(&s_etmSeg, &h)) etmHitAdd(&h); /* 取消/离页/切波段路径的未闭合段兜底 */
    setEtmState(ETM_DONE); /* why="etm" 使 seekCompleted=false（现行口径）；ETM 完成判定只认 es==2，
                            * 不认 seekCompleted（互审 P2-10 注记） */
}
```
四条收尾路径（扫完/取消/bandSwitch/离页）经此门天然全覆盖（v1.0 P0-2 定案不变式）。

**bandSwitch / regionApplyNow 清表（互审 P1-10 顺序定案）**：清表放 **seekFinish 之后的既有临界区**（与瀑布清帧同段，:2146-2149 区）——`s_etmCount=0; s_etmBand=0xFF; setEtmState(ETM_IDLE);`；regionApplyNow（:2260 区）同理（地区变更改波段 lo/hi，旧结果可能越界）；RCMD_MOD 切模式走 bandSwitch 自然清——**换波段/切模式/换地区均失效**。

**API 导出（Radio.h；互审 P2-6 收紧）**：

```cpp
void    radio_cmd_etm_scan(void);
void    radio_cmd_etm_clear(void);
uint8_t radio_etm_state(void);      /* 0=idle 1=scanning 2=done 3=failed（atomic 读） */
int     radio_etm_count(void);      /* 锁内读（进度层台数与结果页条数同源——etmStart 清表后恒等，run_count 不再单设） */
uint8_t radio_etm_band(void);       /* 结果所属波段；无结果 0xFF（UI 判空） */
int     radio_etm_get(RadioEtmHit *out, int cap); /* 锁内 memcpy，min(cap,count)；out=NULL 返回 0 */
```

RadioStatus **不加字段**（快照 ABI 零牵连）；进度复用既有 seekDone/seekTotal 发布链。UI 直达调谐走既有 `radio_cmd_tune`；RCMD_TUNE 分支补 `s_presetIdx=0`（互审 P2-14：直接调谐=非预置，防陈旧台名徽章——先例 RCMD_BAND :2632）。

**拦截与时长**：BAND_ALL 拦截已解除（2026-10-29 支持ALL，入口 toast 提示「全频段扫描约 9 分钟，按压可取消」）。每点耗时=FM ~38ms/AM ~45ms+STC 门+达标点复测窗 25ms+AM 可疑点 dwell +50ms（互审 P2-9；实测均摊 ~177ms/点）：

| 波段 | 范围@步进 | 点数 | 时长（估，验收实测回填） |
|---|---|---|---|
| VHF@100k | 64000~108000 | 441 | 17~26s |
| VHF@50k（最坏用例） | 64000~108000 | 881 | 33~50s（取消路径必须可靠） |
| MW2@9k | 531~1701 | 131 | 6~10s（夜间 dwell 拉长） |
| SW4@10k | 9000~11000 | 201 | 9~14s |
| 40M | 6500~7300 | 81 | 4~6s |
| LW | 148~519 | ~41 | 2~3s |
| ALL@10k（2026-10-29 新增） | 150~30000 | 2986 | ≈530s（实测；曲线上限 RADIO_ETM_GRID_MAX=6000 同步放宽） |
| ALL@9k | 150~30000 | 3317 | ≈9.5min |
| ALL@5k（新「最坏用例」，取代 VHF@50k） | 150~30000 | 5971 | ≈17min |

进度条显示按 seekDone+1 夹紧 100%（roundSteps=count−1 永到不了满值，互审 P2-9）。

### 4.2 UI 层（lib/RadioUI/RadioUiTools.cpp ETM 区 + RadioUiPriv.h + RadioUI.cpp）

- **架构**：RadioUI 页内覆盖层（uiSig* 先例，**不调 page_leave**）；`UST_ETM` 态（RadioUiPriv.h:29 枚举追加，UST_SIGNAL 之后）。**层只认拨轮**：旋转/按压/长按进 ETM 分派；KA_MENU/KA_PREV/NEXT 等物理键同 UST_SIGNAL 口径吞掉（互审 P2-13）。
- **UI 状态机（互审 P1-8 单一权威，v2 简化）**：`EP_CLOSED → (菜单确认发起) → EP_PROGRESS → (es==2) → EP_LIST`；失败=`es==3` → toast「扫描启动失败，请稍后再试」+退层。**UI 禁止重发 scan 命令**（接管式协议下无等待态：命令发出后 radioTask 下一拍即消费——同拍 seekFinish+etmStart，es 变 1 最多延迟一拍队列）；`es==0` 短暂显示「启动中…」。**"pend"仅保留层关闭/页面删除清本地标志**，无重发语义。
- **进度层（EP_PROGRESS）**：顶行左「扫频中 97.40」（探头频率跳动）+顶行右「已搜 N 台」（radio_etm_count 锁内口径）；中行 lv_bar（seekDone/seekTotal，显示 +1 夹紧）+ 门限行（「门限 10 静噪关」防"扫不出台"误报）；**按压=取消**（radio_cmd_seek_cancel）后转「正在结束…」，**等 es==2 再转结果页**（互审 P1-11：取消的 flush 在 radioTask 下一拍，立即转页会缺尾段）；**长按=取消+退层**（互审 P1-9：防"看不见的后台扫描"）；完成转场=es==2 直判（附录 C 修正 1，EP_PROGRESS 幂等防重入）。
- **结果页（EP_LIST）**：顶行=扫描波段名（radio_etm_band，0xFF 判空）+「N 条」；列表区 5 行（**复用死宏 ETM_ROW_H 24/ETM_ROW_STEP 25/ETM_ROWS 5**，RadioUiTools.cpp:26-28——顶 22 + 5×25=147 + 底行 150~166 恰好 TOOL_H=170，P2-3 几何账成立）：每行「频率 + 8 段 RSSI 微条 + RSSI 数值」；底行=操作项「清空 / 重扫 / 返回」（互审 P2-4 可达性定案：选中域 [0, N+3) **回绕式**导航——moveFocus 回绕禁钳位纪律，任何位置双向 ≤2 格可达底行；N=0 可导航）；空态「本波段未检出信号」+调低门限/天线提示；256 上限披露「已达 256 条上限」。
- **交互**：按压列表行=`radio_cmd_tune(radio_etm_band(), freq)` 直达出声+退层回主界面；操作项=执行（清空=RCMD_ETM_CLEAR 留页空态；重扫=`etmBeginScanUi()` 公共助手绕开 D4 捷径——v1.2 长按重扫死路径教训；返回=退层）；长按=退层。
- **入口**（菜单确认）：`radio_ready() && radio_powered()` 双门（互审 P0-4：ready≠powered，冷复电窗 toast「正在上电，请稍后」）；BAND_ALL 放行（toast「全频段扫描约 9 分钟，按压可取消」）；`es==2 && count>0` 直接进结果页；否则 etmBeginScanUi() 进进度层。
- **熄屏打点**：两形态 200ms tick `brightness_activity_ping()`（P1-11）。
- UI 读侧缓冲文件级 static（`s_etmUiTab[256]` 2048B，互审 P2-2/P1-5）；`uiToolsOnPageDelete` 清 ETM 层指针+本地标志（互审 P2-12）。

### 4.3 菜单（lib/RadioUI/RadioUiMenu.cpp，四处必改+格数审计 v2 修正表）

- 枚举 :28 在 MI_SPEC 后插 `MI_ETM`：`..., MI_FIELD, MI_SPEC, MI_ETM, MI_BGPLAY, MI_FAV, MI_HOME, MI_N`——仅 **MI_BGPLAY 17→18、MI_FAV 18→19、MI_HOME 19→20、MI_N 20→21**（插入点之前的枚举值**全部不变**——互审 P0-1 方向性纠正）；
- `MI_ICONS[]` :61 同位次插 `LV_SYMBOL_EYE_OPEN`（0xF06E 在 9.6 内置集 lv_symbol_def.h:143、montserrat_24 有字形、全仓无占用——互审核证）；`menuText()` `case MI_ETM: return "ETM";`（纯 ASCII 零字体新增）；`menuValue()` 值列=结果条数（「12 台」/无「—」；**「扫中」死态不设**——ETM 层打开期间菜单不可达，互审 P2-5）；`menuConfirmL1()` `case MI_ETM: uiMenuCloseAll(); uiEtmOpen(); break;`。
- **格数导航回归资产 v2 修正表（唯一正确口径，互审 P0-1）**：

| 资产 | 现行 | 插入后 |
|---|---|---|
| `menun` 注释 sim/main.cpp:423 | N=0..19 | **N=0..20** |
| `bgmenu:910`、`bgopen:1046` | 17=MI_BGPLAY | **18** |
| `favmenu_on:1395` | 18=MI_FAV | **19** |
| `menu7:509` | 19=MI_HOME | **20** |
| `simple* :967/:977/:987/:1001` | 13=MI_VIEW | **不变** |
| `menutoggle:1066` | 12=MI_FONT | **不变** |
| `sigfall` 族 :1051/:1077/:1084/:1090/:1096 | 16=MI_SPEC | **不变** |
| `sigfield/sigplot/sigplot30 :1105/:1112/:1119` | 15=MI_FIELD | **不变** |
| `seekalgo:925` / `setseek_ok:553` | 11 / 10 | **不变** |
| 新增 ETM 场景 | — | **17=MI_ETM** |
| tools/gen_manual_shots.py:37 | menun19 | **menun20** |
| tools/p0a_pixel_guard.py:22 | menu7 场景 19 | **场景改 20+基线重出** |
| RadioUI.cpp:2581 自测注释 | 16 项 | **21 项**（两次 DOWN 回绕行为不变） |
| RadioUiMenu.cpp:3 头注释 | 一级 18 项 | **21 项** |

- 防线（互审 P0-1 建议）：菜单自测断言 `menuText(17)=="ETM"`（sim menuetm 场景承载）。

### 4.4 sim 配套（radio_stub.cpp + sim/main.cpp；无新源文件，两 builder 清单不改）

- **stub ETM 镜像（协议保真铁律，禁即时假实现）**：reqGen 递增+arg1 滞留守卫+**接管镜像**（stub radio_cmd_etm_scan 内 g_seeking 时同步 stubSeekFinish 再启动）+10 拍异步推进（每拍频率步进+假台表按波段 RSSI 呈现+段合并镜像）+cancel 代际+cancel 清 ETM pend（互审 P1-12：历史 G.9 教训）+clear 命令+换波段清表（:694 注释现成）+ETM_FAILED 态镜像（P0-4）。
- **场景**：`etmscan`（进度态）/`etmlist`（结果 8 条）/`etmclear`（空态）/`etmcancel`（半程取消→结果页）/`etmwait→etmentrybusy`（旧扫描运行中进 ETM=接管，G.0 主场景回归）/`etmwaitcancel`（等待期取消不起扫——a 案下=同拍接管+取消代际滞留过滤验证）/`etmfail`（失败态 toast）/`menuetm`（菜单第 17 行=="ETM"+图标非空白+断言防线）；全部格数场景按 §4.3 v2 修正表回归、p0a 基线重出。

### 4.5 native（test/test_radio_logic/）

用例组（v1.3 清单复刻+互审增补，每用例前 radioEtmSegReset）：全噪声 0 条 / FM@100k 孤立单点丢弃 / FM@100k 连续 2 点成段取峰值代表 / **FM@200k 单网格点真台必须产出（P1-6）** / MW2@9k 单网格点真台必须产出（G.8 P0-1）/ 复测失败切割段（transient=false 语义）/ 尾段未闭合跨结束 flush 兜底 / **radioEtmAppend 256 上限达限停记（P2-7）** / radioEtmMinSeg 步进参数化双向 / radioSeekStopOk 与 ETM 无新门（判定单源不引入第二判定函数）。

### 4.6 字体

菜单名 "ETM" 纯 ASCII；子页文案「扫频中/正在结束/已搜台/清空重扫返回/本波段未检出信号/门限/条/启动失败/正在上电」等——`python tools/check_font_chars.py` 核对（**进 DoD**，互审 P2-15），缺字再补 `bash tools/gen_fonts.sh` 重生成（cn_14/cn_24 红线：优先 GB2312 COMMON_CHARS 已有字，互审核证新增文案用字全部已在内）。

## 5. 内存与性能记账

| 项 | 量 | 归宿 |
|---|---|---|
| ETM 结果表 8B×256 | **2048B** | Radio.cpp .bss（≤16KB 合规；坑 9 不触发） |
| 段状态 RadioEtmSeg | ~24B | Radio.cpp（调用方持有，无文件级隐藏状态） |
| UI 读侧缓冲 8B×256 | 2048B | RadioUiTools.cpp 文件级 static（禁局部，lvgl 栈 8190B） |
| 进度层 lv_bar+标签 | 数百 B | LVGL 池，进退层随建随销 |
| CPU | radioTask 既有节拍增量分支；UI 200ms 一拍 | 音频核（核1）零触碰 |

**章程对照**：ETM=收音机页内纯本地功能，不新增声源、不触碰推送/网收服务生命周期与内存策略，符合 AGENTS.md 三声源终极目标（互审 P2-15）。

## 6. 风险与规避（历史 P0 清单全量继承+互审增补）

| 风险 | 规避 |
|---|---|
| 启动漏请求代际协议 → 首拍自取消 | §4.1 协议逐字对齐 radio_cmd_autoscan；stub 镜像使缺陷 sim 可见 |
| ETM 请求抬升 reqGen 作废旧扫描在途 cancel 判定（互审 P1-1） | **接管式定案**：RCMD_ETM 见 s_seeking 静音罩住直接 seekFinish+etmStart，无等待窗 |
| seekFinish 无门 → 普通扫描收尾误置 ETM DONE（互审 P0-2） | `if (s_etmActive)` 门（§4.1 原文）；sim 断言普通 seek 收尾 es 不变 |
| 延后启动缺复核（互审 P0-3） | **wait 链整体删除**（接管式下不存在） |
| etmStart 遇 seekStart 早退 → s_etmActive 永卡劫持 autoscan（互审 P0-4） | 入口守卫+seekStart 返 bool+调用后 !s_seeking 兜底+leaveFinalizeOnce 兜底+UI radio_powered 双门 |
| s_etmState 残留劫持 seek/autoscan | 分支门=s_etmActive；清零唯一出口=seekFinish（带门）+bandSwitch/region/leaveFinalize；native 互斥用例 |
| 覆盖层误走独立页面 → page_leave → 掉电 | 页内 layer+UST_ETM |
| 顶格台复测被圈尾吞（互审 P1-2） | 圈尾守卫 `(!(s_autoscan||s_etmActive) || !s_seekConfirm)`；真机 108.0 专项 |
| 复测失败段不闭合 → 两台并一台（互审 P1-3） | 失败分支补 radioEtmPoint(false, transient=true) |
| 点判决返回值漏接 → 结果丢失（互审 P1-4） | etmHitAdd 唯一落表入口铁律 |
| 表跨任务撕裂（互审 P1-5） | s_statusMutex 全覆盖+state atomic |
| FM@200k 步进全扫零结果（互审 P1-6） | radioEtmMinSeg(mod, stepKhz)；native+真机 200k 专项 |
| 扫描中改 STEP 破坏网格 | RCMD_STEP 既有 `if (s_seeking) break`（:2747，互审 P2-1 行号订正；勿删） |
| 取消立即转页缺尾段（互审 P1-11） | 进度层「正在结束…」等 es==2 再转 |
| 清表早于 seekFinish 被 flush 回写（互审 P1-10） | 清表在 seekFinish 之后既有临界区 |
| 进度层长按退层留后台扫描+二次扫描（互审 P1-9） | 长按=取消+退层 |
| 换波段按压直达静默失效 | s_etmBand 导出+清表+结果页用扫描波段 |
| 长扫中途熄屏 | 200ms tick brightness_activity_ping |
| seekStep ETM 分支伤及 seek/autoscan/瀑布 | s_etmActive 前置门+五分流点外零改动；真机回归三模式+瀑布+autoscan |
| 图标字形空白 | EYE_OPEN 已核证（9.6 内置+有字形+无占用）；sim 图复核 |

## 7. 验收（DoD）

1. native：radioEtm 用例组全绿（`pio test -e native` 全量）。
2. sim：`python tools/build_sim.py` + `build_sim_win.py` **双刷新**；etmscan/etmlist/etmclear/etmcancel/etmentrybusy/etmwaitcancel/etmfail/menuetm + 全部格数场景按 v2 修正表回归 + p0a 基线重出 + `check_font_chars.py`；出图随报告交用户过目（D7 授权）。
3. 真机专项：菜单 21 项导航；ETM 入口双门/BAND_ALL 放行（全频段全程+取消保留，2026-10-29 已验）；VHF 全扫对照已知强台（**交叉对照先切「自研」算法**，互审 P1-7）；MW2/SW4/40M/LW 实测计时回填 §4.1 表；**顶格台（108.0）收录**；扫描中频率+台数跳动；按压直达出声；半程取消保留闭合结果；清空→空态→重扫闭环；瀑布运行中进 ETM 接管不挂起（G.0 回归）；等待期取消不起扫；冷复电窗进入不卡死不劫持（之后 autoscan 正常）；VHF@50k 881 点全扫计时+取消可靠；LSB/USB 可用且频率 kHz；结果严格升序；N 条计数一致；换波段失效+顶行波段名；页面离开/睡眠定时无残留；FM@200k 步进专项。
4. 回归压力测试（campaign 模式）：三搜索模式/autoscan 存台/瀑布 W0-W3/场强/选频/后台播放/波段轮盘/预置列表全量回归；串口自动压测四链零 panic。
5. 发版：`FwVersion.h` bump → `pio run`（看尾部 RAM%）→ 真机冒烟 → `tools/release_fw.py` 生成发布包 → **OTA-Manager 平台 beta（测试）通道上传/发布** → 核 manifest sha 与 tag 指向（并行会话纪律）。

## 8. 决策点（用户本轮指令自主定案，随报告可否决）

| # | 问题 | 定案 |
|---|---|---|
| D1 | 菜单名 | **「ETM」**（用户原话定案；纯 ASCII） |
| D2 | 菜单位次 | MI_SPEC（16）后=17（用户定案「频谱之后」） |
| D3 | 扫描起点 | 波段头→尾（fromLo）：结果天然升序免排序；v1.3 旋转升序+插入排序废弃 |
| D4 | 判定口径 | 恒自研 radioSeekStopOk+两段式复测+段合并 FM≤100k≥2 点/其余 1 点（G.2/G.8+互审 P1-6） |
| D5 | 结果生命周期 | 不持久化、换波段/切模式/换地区失效、重扫覆盖、清空命令（G.3 继承） |
| D6 | 图标 | LV_SYMBOL_EYE_OPEN（互审核证可用） |
| D7 | 流程 | 用户原话授权全流程（sim 图随报告+真机并行+发 beta），豁免「sim 点头才烧录」红线一轮 |
| D8 | 等待语义（互审 P1-1） | **接管式**：ETM 请求显式收编在途扫描（静音罩住收尾），wait 链删除 |

## 附录 A2：实施记录（2026-10-28，v1.0）

**改动面**：`RadioLogic.h`（RadioEtmHit/RadioEtmSeg/radioEtmSegReset/radioEtmMinSeg(mod,step)/radioEtmFlushSeg/radioEtmPoint/radioEtmAppend 纯函数层，RADIO_ETM_MAX_N=256）；`Radio.h/.cpp`（RCMD_ETM/ETM_CLEAR+状态区 2048B .bss+etmHitAdd 唯一落表入口+etmStart 三重防线+seekStart 返 bool/fromLo 扩 s_etmActive/闩锁排除/日志分流+seekStep 五分流（圈尾双扩+顶格台放行+复测双向点判决+首测 false+reval 不喂）+seekFinish ETM 收尾门+bandSwitch/regionApplyNow 清表（seekFinish 后既有临界区）+leaveFinalizeOnce 兜底+consumeTuneSlot 补 s_presetIdx=0+提交侧 radio_cmd_etm_*/radio_etm_* 全套 API）；`RadioUiPriv.h`（UST_ETM+uiEtm* 七声明）；`RadioUiTools.cpp`（ETM 区：进度层 bar/门限/当前频率+结果页 5 行列表复用 ETM_ROW 死宏+操作项回绕导航+es==2 直判转场+取消等转场+uiToolsTick 分支+页面删除兜底）；`RadioUiMenu.cpp`（21 项：MI_ETM=17+图标 EYE_OPEN+menuText "ETM"+值列条数+确认 uiEtmOpen）；`RadioUI.cpp`（旋转/单击/长按三分派+模态注释+自测注释 21 项）；`sim/radio_stub.cpp`（ETM 镜像：状态区前置+接管+延迟拍+1 拍 3 格推进+假台偏移表+cancel 清 pending+bandSwitch 清表+radio_powered stub）；`sim/main.cpp`（场景 menuetm/etmscan/etmlist/etmclear/etmcancel/etmentrybusy/etmfail+帧注入 etmcancel f12/etmclear f60+格数 v2 修正表：menun 上界 20/menu7 20/bgmenu+bgopen 18/favmenu_on 19）；`tools/etm_shots.py`（验收出图脚本）+gen_manual_shots.py menun20+p0a_pixel_guard.py menu7 注释；`include/FwVersion.h` 2.23.215。

**实施期修正**：
1. native 用例两处语义错（etmFeed 辅助强制 qualified=true 被误当失格点喂入；FM 单点段断言产出）——编译器/断言裁决修正，radioEtmPoint 接口语义未变。
2. stub ETM 镜像区定义位置在 uiSimTickRadio 使用点之后（编译错）——状态区前置到文件头。
3. sim 链接缺 radio_powered()（uiEtmOpen 双门新增消费）——stub 补 `return g.ready`。
4. etmclear 场景注入时机 f40 落在扫描中段（MW 131 点≈44 拍未完成）——CLICK 被进度层解释为取消；修正 f60（转场后结果页内），etmcancel 顺带实锤「取消保留已闭合结果」（f12 取消时 seekIdx=33，810kHz 已入表）。

**验证（2026-10-28）**：native **381/381 全绿**（含 ETM 用例组 8）；固件 pio run **SUCCESS**（RAM 37.3%/Flash 80.0%）；双模拟器刷新（sim.exe+sim_ui_v2.exe）；sim **22 场景出图全过**（out_etm/：menuetm 菜单 ETM 行+图标、etmscan 进度层「扫频中 71.10+已搜4台+门限10 静噪关」、etmlist 结果页「MW 2 台+频率升序+微条」、etmclear 空态+[清空]焦点高亮、etmcancel 取消保 1 台、etmentrybusy 瀑布中接管不挂起（已搜 5 台跳动）、etmfail 双门 toast、menun17=ETM 行、menun20/menu7=主页底部、bgmenu/bgopen 18 格落后台、favmenu_on 19 格、menutoggle/simplefm/sigfall/sigfield/sigplot/seekalgo/seekauto/stdel/station2 全部格数回归无损）；字体 check_font_chars **1043 字全过**（零新增字）；p0a 基线 **57/57 重出**。

## 附录 A3：真机专项测试记录（2026-10-28，串口自动化）

**固件**：2.23.215 烧录 COM38（VID 303A:1001）成功；驱动=tools/etm_dev_test.py（串口 'z' 批量拨轮钩子+'P' 抓屏）。

**测试基建两坑与根治**（后续真机 UI 自动化通用）：
1. **'J' 双字节 CDC 分包竞态**：`"J4"` 两字节被 USB-CDC 分包时，'J' 处理的 fallback '3' 把 J4/J1 全部污染成 CLICK（v1/v2 轮空转根因）→ 根治=固件新增 **'z' 批量拨轮钩子**（src/main.cpp：`z<序列>`——数字=开菜单+旋 N 格/u/d/c/l/事件+T 休止，单命令原子执行）。
2. **菜单焦点恢复语义**：s_l1Sel 持久保存（uiMenuOpen 恢复上次值），盲转 17 格在二次导航时漂移 → 根治=**'r' 字符**（uiMenuFocusReset 一级焦点归零，RadioUI.h 公开接口）。
3. **'P' 抓屏串口传输 ~10s > 菜单 5s 闲置自动关闭**——菜单行画面断言无法跨抓屏存活 → 菜单序列原子执行，抓屏只对长驻态（进度层/结果页/主界面）；菜单画面断言由 sim 场景承载。

**测试矩阵与结果（10/10 抓屏+3 轮扫描日志实锤）**：

| 项 | 结果 | 证据 |
|---|---|---|
| 进度层（扫频中+当前频率跳动+进度条+门限） | **PASS** | T1 实拍「扫频中 864 kHz」+「门限10 静噪关」+「按压取消」 |
| 结果页（波段名+N 台+空态+操作行） | **PASS** | T2/T8 实拍「MW 0 台」+「本波段未检出信号」+「[清空] 重扫 返回」 |
| 操作项回绕导航 | **PASS** | T3 实拍「清空 [重扫] 返回」焦点高亮 |
| fromLo 波段头起扫+日志分流 | **PASS** | `[radio] etm from band head @531 (trigger 1314)` |
| 收尾回起始频率（why="etm"） | **PASS** | `[radio] seek end(etm) -> @261 (start=261)` |
| 多次发起/重扫 | **PASS** | 3 轮 `etm scan begin` |
| 换波段失效+重扫 | **PASS** | `bandSwitch -> 3` 后 `etm scan begin band=3 step=10 @1700` |
| 长按取消退层（P1-9） | **PASS** | T6 主界面（432kHz）回切 |
| G.0 瀑布接管 | **PASS** | 瀑布运行中 17dlc→退→17c 进 ETM 正常扫描（T8 结果页） |
| FM 基础链（回归锚） | **PASS** | `ENTER done: amp=1 tuneMuted=0`（H→A1 手动链） |

**已知边界**：真机当夜 LW/MW 无检出台=空态（正确行为）；台表产出与升序在 sim 假台验证（etmlist 810/1674 kHz 升序+RSSI 微条）。「双击开轮盘」自测 FAIL=psLargest 轮盘门既有挂账（v2.23.190 起，非本批回归）；campaign smoke 的 smoke_fm FAIL=同页复入节流环境问题（H 归位后手动链 PASS）。

## 附录 A5：v2（2.23.216）用户多轮定案改造（2026-10-28）

### A5.1 长按手势表（2026-10-29 键位重排终版，v2.23.227 落地）

| 键/手势 | 行为 | 备注 |
|---|---|---|
| 键1 长按 | RSSI 调整弹窗（FM/AM 频段自适应） | 复用菜单 ADJ；确认/3s 超时回 ETM 层 |
| 键2 长按 | SNR 调整弹窗（FM/AM 自适应） | 同上 |
| 键3 长按 | **步进调整弹窗**（新增） | 档位型：拨轮/±=档位步进（当前波段 steps 表自适应），即时生效；扫描中 toast「扫描中不能改步进」（命令被丢弃非延迟）；单档位波段（LW）toast「本波段步进固定」 |
| 键4 长按 | 返回主界面 | 不变 |

> 风险注记：① 扫描中改步进=命令被任务侧丢弃（RCMD_STEP drop+日志），UI 就地 toast；② 结果态改步进只影响**下一轮扫描**——ETM 读侧映射（台标/探头/刻度）一律用扫描时快照 `radio_etm_step()`，旧网格不错位；顶栏 STEP 显示当前 st.stepKhz（下一轮参数）。


用户验收后连续多轮定案，全部实施并真机验证（专项 7/7+campaign 一轮零崩溃，beta id=213）：

1. **操作不再列表化**：结果列表只留结果行；功能改物理键固定绑定——**键2=清空、键3=重扫、
   键4长按=返回、键4双击=清空后重扫、键1=波形/列表互切**。实现=AppPage 新增 `keyRaw`
   原始键直通钩子（矩阵解析前；覆盖层固定语义不占用户 12 槽改绑配置，键1 其他页面不受影响）。
2. **进度条→扫频波形图**（用户：「每个频率的 rssi 强度，整体形成一个波形图」）：canvas 直写，
   横轴=波段全范围，纵轴=RSSI；扫描中从左向右实时生长+白色探头竖线；**已确认台亮黄全高竖线**；
   扫完默认进列表，键1 切回看全景。数据源=Radio 层新增曲线缓冲（PSRAM 1KB 常驻，
   `radio_etm_curve` 整拷；seekStep 三处写入：首测达标/首测不达标/复测达标覆盖）。
3. **横向移动规则（用户定案）**：格数 ≤320 → 多列代表一个步进（柱状展宽，全景一屏）；
   格数 >320 → **每列严格 1 格（1:1 零压缩）**，屏幕=320 格宽窗口横向移动：扫描中探头居中
   自动跟随、扫完后旋转拨轮平移（10 格/格），台标只在窗内绘制。
4. **标题栏固定三段（全页面统一）**：左=波段名+当前频率 / 中=`RSSI:x SNR:x STEP:xk` 居中
   （去「扫频中」字样、带冒号）/ 右=台数**恒显（0台也显示）**。mem 浮层（layer_top 左下常显）
   遮挡底行问题随之规避（参数不再放底行左）。
5. **同步修复**：右行「N台」挂 montserrat_14 纯 ASCII 致中文全方块（改 cn_14）；探头列
   es==0 时 seekTotal=0→total=1→列号×320 越界写崩（sim 0xC0000005 实锤，夹紧）。
6. **测试基建**：`'k'<键号><手势>` 物理键注入钩子（真机键绑定专项）；sim 场景
   etmwave（MW 展宽模式）/etmwavevhf（VHF 1:1 窗口+台标）。

## 附录 A4：压测与发版记录（2026-10-28）

**回归压测**（tools/auto_harness/campaign.py full --rounds 5，四链×5 轮）：**pass=70 / fail=20 / skip=20，全程零 panic 零 reboot**（r5 bootcnt=0；r1~r3 设备日志 grep panic/Guru/LoadProhibited 零命中）。全部 FAIL/SKIP 逐条归因均为环境性、无一与 ETM 相关：raop 发流器不可用 SKIP×16（本机 AirPlay 发流环境）；DLNA 推送环境未起 FAIL×9（push not up 及连带 takeover）；**网收轮盘样式断言 FAIL×9=psLargest 轮盘门恒拦既有挂账**（v2.23.190 起，见 docs/半圆波段轮盘方案.md 与挂账清单，非本批回归）；r1 TUNE_FAIL×1 单发（后续轮同链全 PASS）。内存低水位（free min=37KB/largest min=6KB）与历史战役常态一致。

**发版**：commit 8b3ccb0 + tag v2.23.215 → release_fw.py 产物（sha256=3a0aa6c2c3fdb45e…5d7c46）→ ota_publish.py **--channel beta --base 公网**（内网 192.168.30.100 不可达，预案切换）→ **上传 OK id=212，beta 通道 active=2.23.215，公网 manifest 验证一致**——设备下次心跳自动升级。发版坑实录：①notes「≤」字不在设备字库被平台缺字校验 400 拒绝（改「最多」）；②系统 python 无 requests（用 C:/.platformio/penv/Scripts/python.exe）。

**挂账移交**：真机人工验收面（模拟器无法覆盖的）：FM/SW 强台时段 ETM 台表产出与已知台对照、VHF@50k 881 点全扫计时、顶格台（108.0）收录、交叉对照先切「自研」算法；VHF@200k 步进专项（sim/native 已验 minSeg=1 路径）。

## 附录 A：互审记录（opt-review-ds4pro，2026-10-28）

结论「**修订后通过**」：4 P0 / 12 P1 / 15 P2 **全量采纳**进 v2。要点：

- **P0-1** 菜单格数审计表方向性错误（插入点之前的项也被 +1，照抄改错 9 处场景）→ §4.3 v2 修正表重写+补 menu7/favmenu_on/两脚本+menuText(17)=="ETM" 断言防线。
- **P0-2** seekFinish ETM 收尾缺 `if (s_etmActive)` 门（任何普通扫描收尾都会置 DONE，打穿 G.0 回归：瀑布 cancel→进 ETM→旧收尾置 DONE→空结果页+后台幽灵扫描）→ §4.1 带门收尾块。
- **P0-3** 延后启动缺 arg1/pageGen/pageActive/band 复核（取消被无视/离页带旧令牌起扫）→ **D8 接管式**定案，wait 链整体删除（比补复核更彻底）。
- **P0-4** etmStart 遇 seekStart 早退（s_poweredDown 冷复电窗 ~550ms）→ s_etmActive 永卡且劫持后续 autoscan（历史 P0-2 同类）→ 三重防线+UI 双门。
- **P1-1** ETM 请求抬升 reqGen 作废旧扫描在途 cancel（同拍竞态窗口：瀑布拍 2ms/AM 拍 45ms）→ 接管式（a 案）；sim stub cancel 同步假实现会掩盖此缺陷的警示在案。
- **P1-2** 圈尾守卫后半句漏扩 → 顶格台复测被吞 → `(!(s_autoscan||s_etmActive) || !s_seekConfirm)`。
- **P1-3** 复测失败分支漏点判决 → 段不闭合两台并一台 → 双向落 radioEtmPoint。
- **P1-4** 点判决/flush 返回值处理未写 → etmHitAdd 唯一入口铁律。
- **P1-5** 表跨任务锁纪律缺 → s_statusMutex 全覆盖+state atomic+radio_etm_get 锁内 memcpy。
- **P1-6** FM 段合并阈值不随步进参数化 → VHF@200k 全扫零结果 → radioEtmMinSeg(mod, stepKhz)。
- **P1-7** 「与 autoscan 同源同参」表述过时（默认=官方芯片 SEEK）→ §1.3/§3 改写+DoD 交叉对照须切自研。
- **P1-8** 「无轮询无强发」与「2s 超时强发」自相矛盾+缺失败态 → UI 状态机单一权威+EP FAILED+禁重发。
- **P1-9** 进度层长按语义未定义 → 长按=取消+退层。
- **P1-10** bandSwitch 清表顺序（早于 seekFinish 会被 flush 回写）→ 既有临界区+regionApplyNow 同清。
- **P1-11** 取消立即转页缺尾段 → 「正在结束…」等 es==2。
- **P1-12** 回归资产漏两脚本+stub cancel 清 pending → 补 gen_manual_shots/p0a_pixel_guard/stub。
- **P2 采纳 15 条**：行号订正（RCMD_STEP :2747/RadioCmd :147/RadioStatus :21/roundSteps :1925/menuText :254）；死宏复用（ETM_ROW_H 24/STEP 25/ROWS 5+注释清理）；结果页几何定死 25px+回绕公式；操作项可达性=回绕导航；menuValue「扫中」死态删除；API 收紧（run_count 并入 count/s_etmCount uint16_t/band 0xFF）；radioEtmPoint 措辞「无锁状态机」+每用例 reset+256 上限抽 radioEtmAppend；transient 仅诊断注记；时长表补 AM dwell/VHF@50k/LW+进度条 +1 夹紧；seekCompleted 不作 ETM 完成判据注记；fromLo 日志分流；uiToolsOnPageDelete 清理；只认拨轮+ctx 抑制；ETM 直达补 s_presetIdx=0；文档三件（交互方案 §43+历史文档附录 I+AGENTS.md 菜单数）+check_font 进 DoD+发版步骤修正（release_fw.py 生成包→平台 beta 通道）+用户授权入档 D7+章程对照。

互审证据源：Radio.cpp/Radio.h/RadioLogic.h/RadioBands.cpp/RadioUiMenu.cpp/RadioUiTools.cpp/RadioUiPriv.h/RadioUI.cpp/sim/main.cpp/sim/radio_stub.cpp/tools/gen_manual_shots.py/tools/p0a_pixel_guard.py/lvgl lv_symbol_def.h/tools/gen_fonts.sh（行号全部逐一核对）。