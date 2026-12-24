/**
 * @file NetSrcPicker.h
 * @brief 网收双击「源·类弹层」V4 双列同屏（docs/网收双击源类弹层方案.md，
 *        2026-11-05 用户选版 V4 + 互审 PASS-WITH-NITS 全吸收）
 *
 * 预览制（§3.0）：旋转=预览源切换（右列即时刷新，零音频副作用不停流不抢仲裁）；
 * 右列短按=唯一落地动作（切源+切类+投播单次提交，经 onCommit 回调回页面）；
 * 双击/长按/5s 超时取消全层级零副作用。callback 架构（互审 P1-1）：本模块只管
 * 形态/焦点/手势/渲染，落地与页面状态归 NetRadioUI（srcSwitchToCat）。
 * 形态：右缘面板 150×170（左源列 50 + 右分类列 99）；当前源/类标记=文字下方
 * UI_OK 绿色选中条（用户定案，肤感知统调）；当前类标记仅预览源=实际当前源时显示。
 */
#pragma once
#include <stdint.h>

#ifdef SIM_BUILD
/** sim 专用：模拟弹层组合门拦（门拦回归场景；真机无调用点，与 uiSimSetBandListBlocked 同款） */
void uiSimSetSrcPickerBlocked(int on);
#endif

/** 落地回调：src=NSRC_*，viewIdx=该源分类视图 idx（页面负责切源+切类+投播+落位） */
typedef void (*NetSrcPickCommitFn)(uint8_t src, int viewIdx);

/** 打开弹层（V4 形态；列表门拦/创建失败返回 false 零副作用，toast 由调用方编排）。
 *  lastVi[3]=各源上次播放类反查的视图 idx（-1=无记录，页面按 s_srcLastCat 反查传入，
 *  保「切源回上次台」语义）；fromPlay=从播放页呼出（落地乐观预览用，页面回调查询自身态即可，
 *  此参数仅记日志口径）。 */
bool netSrcPicker_open(bool fromPlay, const int8_t lastVi[3], NetSrcPickCommitFn onCommit);

/** 关闭弹层（取消/超时/切页/页删通用；幂等；不触发 onCommit） */
void netSrcPicker_close(void);

/** 弹层存活判定（网收页状态滞留清理/FFT 冻结判据/ctxMode 用） */
bool netSrcPicker_isOpen(void);

/** 事件入口（网收页 netOnEvent NU_PICK 态转发；含旋转/短按/双击/长按全部弹层内语义）。
 *  DialEvent 与 int8_t steps 用 void* 中转避免头依赖 DialEncoder（页面侧 casts）。 */
void netSrcPicker_onEvent(int ev, int steps);
