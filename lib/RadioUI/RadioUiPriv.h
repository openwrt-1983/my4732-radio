/**
 * @file RadioUiPriv.h
 * @brief RadioUI 内部共享头（RadioUI.cpp / RadioUiMenu.cpp / RadioUiWheel.cpp / RadioUiTools.cpp 四文件私有）
 *
 * 拆分背景（交互方案 v2 §6）：v2 交互规模下单文件超 2500 行，按职责拆分；
 * 对外接口仅 RadioUI.h（radioPage + 自测钩子）。
 */
#pragma once
#include <lvgl.h>
#include "UiTheme.h"
#include "DialEncoder.h"
#include "Radio.h"
#include "RadioLogic.h"
#include "RadioUiHw.h"
#include "UiFont.h" /* 字体档位访问器（docs/字体大小切换方案.md；四文件共用） */

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_cn_22);
LV_FONT_DECLARE(font_scale_16);

/* ===== 色板（沿用 v19 第 3~10 轮像素校准结果） ===== */

/* 信息块表条满量程 */
#define SNR_MAX 60
#define RSSI_MAX 70
#define BATT_BLK_W 48

/* ===== UI 状态机（交互方案 v2 §2/§3.2） ===== */
enum RadioUiState
{
    UST_NORMAL,    /* 主界面（旋转=按搜索模式） */
    UST_MENU,      /* 全功能菜单一级 */
    UST_SUB,       /* 菜单二级列表 */
    UST_ADJUST,    /* 数值调整（音量/亮度/拍频，白底居中弹窗） */
    UST_BANDWHEEL, /* 波段横向轮盘弹窗 */
    UST_BANDLIST,  /* §17.22 波段快切列表（轮盘兜底，右缘普通菜单；点选提交制） */
    UST_SIGNAL,    /* 信号页：场强(曲线)/频谱(瀑布)（页内覆盖层，RadioUiTools.cpp） */
    UST_ETM        /* ETM 扫频页：进度/结果（页内覆盖层，RadioUiTools.cpp；恢复方案 §4.2） */
};
extern RadioUiState uiUst;

/* ===== 调整弹窗（白底黑字居中，音量/拍频/自由值共用；3s 自动隐藏） =====
 * kind 分派一律显式 per-kind 分支，禁止 s_adjKind-ADJ_SK_FM_RSSI 类相对偏移
 * （阈值四行 kind 不再连续居尾，自由值方案 §3.4 互审 P2-1） */
enum AdjustKind
{
    ADJ_VOL = 0, ADJ_BFO,
    ADJ_SK_FM_RSSI, ADJ_SK_FM_SNR, ADJ_SK_AM_RSSI, ADJ_SK_AM_SNR, /* 搜台阈值（六项优化方案 §A） */
    ADJ_SK_GAIN, ADJ_SK_DEN, ADJ_SK_SQL, /* 增益/降噪/静噪自由值（自由值方案 §3.4） */
    ADJ_SK_STEP /* 步进档位（ETM 键3 长按，2026-10-29；**必须尾追加**——插进 AM_SNR 后会被
                 * 「>=FM_RSSI && <=AM_SNR」区间判断当成第 4 个阈值静默吞） */
};
extern lv_obj_t *uiAdjPanel;
void uiAdjShow(AdjustKind kind); /* 打开/切换并刷新 */
void uiAdjValue(int dir);        /* 旋转调值（dir=±1×格数） */
void uiAdjConfirm(void);         /* 短按确认：回菜单 */
void uiAdjTick(void);            /* 3s 超时（刷新定时器调用） */
void uiAdjForceDismiss(void);     /* 整层关闭时强制收弹窗+清模态哨兵（审核 P2-9） */

/* ===== 提示浮层（居中深灰底白字，2s 自动消失，后来者覆盖） ===== */
void uiToast(const char *msg);
void uiToastTick(void);          /* 2s 超时（刷新定时器调用） */

/* ===== 全功能菜单（RadioUiMenu.cpp） ===== */
void uiMenuPanelCreate(lv_obj_t *parent); /* 页面创建时构建控件 */
void uiMenuOpen(void);
void uiMenuFocusReset(void);     /* 一级焦点归零（串口 'z' 批量拨轮 'r' 字符用，测试基建） */
void uiMenuCloseAll(void);       /* 整层关闭（任意层级/调整态） */
void uiMenuNavigate(int d);      /* 旋转移动（MENU/SUB 态） */
void uiMenuConfirm(void);        /* 短按确认 */
void uiMenuValueRefresh(void);
bool uiMenuLongPress(void);      /* §25.6：电台列表长按删除确认（返回 true=已消费） */
void uiMenuPresetVerTick(void);  /* §25：预置版本驱动列表重建+「已删除」toast（refreshTimer 调） */   /* 打开/音量变化时刷新值文本 */
void uiMenuSyncAdjustRow(void);  /* 调整态同步刷新当前二级行（ADJ 弹窗旋转期间行须重建，v2.3）；一级直进弹窗=值列即时刷新（弹窗值错位修复 2026-10-12） */
bool uiMenuAdjFromSubTake(void); /* 读后清位：ADJ 弹窗来源=二级列表（确认回二级，弹窗值错位修复 §4） */
void uiMenuAdjFromSubClear(void);
void uiMenuIdleTick(void);       /* 菜单闲置 5s 自动关闭（200ms 刷新定时器调用，v2.8） */
uint8_t uiScaleGetFx(void);      /* 刻度尺动画效果（0/1，v2.12） */
void uiScaleSetFx(uint8_t fx);   /* 设置效果：NVS+窗口重置+重绘 */
void uiSimpleToggle(void);       /* §31 简约播放页开关（NVS+面板显隐） */
void uiSimpleApply(void);        /* §31 按 NVS 偏好应用显隐 */

/* ===== 波段横向轮盘（RadioUiWheel.cpp；复刻主菜单轮盘动画） ===== */
void uiWheelLayerCreate(lv_obj_t *parent);
void uiWheelOpen(void);
/* §17.21/§17.22 共享：创建期外置优先窗（轮盘与兜底列表两写者，探针协作归还——
 * RadioUiWheel.cpp 实现处有写者三方对账注释）+ 双失败门拦提示 */
void uiHeapWinOpen(void);
void uiHeapWinClose(void);
void uiGateToast(void);
void uiWheelClose(bool apply);   /* apply=true 立即落地焦点并关闭（§16 跟随制）；false=仅关闭 */
bool uiWheelIsOpen(void);        /* 轮盘层存活判定（uiMenuCloseAll 长按连带关闭用，§14 丝滑化） */
void uiWheelTick(void);          /* 停稳落地（400ms）+3s 自动关闭（200ms 刷新定时器调用，§16） */
void uiWheelMove(int d);         /* d=±1 格；旋转/HOLD 连发逐格调 */
void uiWheelSettleTick(void);    /* §17.18：停稳快检（20ms 粒度，keyTimerCb 调；仅停稳块） */
bool uiWheelBusyAnim(void);      /* 连转判定（WHEEL_TWEEN_MS 内） */

/* ===== 模式图标三态（RadioUI.cpp 实现，菜单/轮盘打开时切旗态） ===== */
void uiUpdateModeIcon(void);
extern lv_obj_t *uiModeIconObj;

/* ===== 信号工具（RadioUiTools.cpp；docs/信号曲线与ETM扫频方案.md 附录 G）=====
 * 页内覆盖层（uiWheel* 先例）：动态建层/关闭即销毁，全程不调 radio_cmd_page_leave。
 * 附录 G.1 拆分：菜单「场强」=曲线视图直进、「频谱」=瀑布视图直进（进页即定，无切换）。
 * 场强页：旋转=窗长 60/30/15s、单击=无操作、长按=返回。
 * 频谱页：单击=切档 W0-W3（选频态下=切档并恢复扫描）、旋转=选频（暂停+指针移动出声）、
 * 长按=返回（保持在最后听的频率）。 */
void uiSigOpen(uint8_t view);           /* 0=频谱(瀑布) 1=场强(曲线)；频谱缓冲不可用=toast 拒绝 */
void uiSigClose(void);
void uiSigRotate(int d, int n);         /* 场强=窗长切换；频谱=选频（进入/移动） */
void uiSigClick(void);                  /* 频谱=切档 W0-W3 循环；场强=无操作 */
void uiToolsTick(void);                 /* 200ms（refreshTimer 调）：曲线重绘/进度边沿/熄屏打点 */
void uiToolsOnPageDelete(void);         /* 页面删除兜底清层（radioDeleteCb 调，防悬空指针） */

/* ===== ETM 扫频页（RadioUiTools.cpp；docs/ETM扫频恢复方案.md §4.2）=====
 * 页内覆盖层（uiSig* 同模式）：菜单「ETM」确认进入。进度层=扫频中频率+已搜台数+
 * 进度条+门限；结果页=波段名+N 条+5 行列表（频率+RSSI 微条）+底行操作项
 * （清空/重扫/返回，回绕导航）。UI 只做状态呈现，禁重发 scan 命令（接管式协议）。 */
void uiEtmOpen(void);            /* 入口：ready+powered 双门→BAND_ALL 放行（2026-10-29）→done 有结果直进列表→否则发起 */
void uiEtmClose(void);           /* 退层（进度态先取消扫描） */
void uiEtmRotate(int d, int n);  /* 旋转=结果行移动（空表无操作；进度层无操作） */
void uiEtmClick(void);           /* 按压=结果行直达；进度态=取消 */
void uiEtmLongPress(void);       /* 长按=退层（进度态=取消+退层，互审 P1-9）=「键4长按返回」 */
void uiEtmTick(void);            /* 200ms：进度刷新/es==2 转场/熄屏打点 */
bool uiEtmActive(void);          /* 层存活判定（uiMenuCloseAll 连带关闭用） */
void uiEtmClearAct(void);        /* 键2=清空（结果态；进度态忽略）——2026-10-28 用户定案 */
void uiEtmRescanAct(void);       /* 键3=重扫/键4双击=清空后重扫（新扫描清旧表） */
bool uiEtmKeyTake(uint8_t key, uint8_t gesture); /* AppPage.keyRaw 直通（ETM 手势表：
                                                  * 单击键1切视图/键2图表左移·列表上一个/
                                                  * 键3图表右移·列表下一个/键4选台返回；
                                                  * 双击键2清空/键3键4重扫；长按键2 RSSI 设置/
                                                  * 键3 SNR 设置/键4返回） */
void uiEtmAdjClosed(void);       /* ADJ 弹窗关闭点回调（ETM 来源则回 ETM 层；uiAdjConfirm/Tick 调） */
void uiEtmToggleView(void);      /* 键1：波形/结果列表互切（扫完后；扫描中锁定波形） */
