/**
 * @file CastUI.h
 * @brief 音频推送统一播放页（castPage）：AirPlay/DLNA 合并页（音频推送终极形态方案.md §4.3/§5）
 *
 * 版式骨架=DLNA 页 152~154 定稿资产（黑胶盘+高光弧+曲名/进度），按 cast_arb_owner()
 * 分流协议内容。待连接态（方案 v1.2 §5.2A）=按 NVS 开关过滤的侦听视图（关掉的协议
 * 零痕迹、全关=整页提示引导去设备参数）+单击=全开/全关总开关；会话态=播放视图。
 * 交互：待连接单击=总开关（会话活跃两段确认+6s 解除）/ 会话态单击=暂停续播（DLNA）/
 * 长按=返回接入前页 / 双击=诊断覆盖层 / 待连接旋转无操作、会话旋转=音量（DLNA）。
 */
#pragma once
#include <AppUI.h>

extern const AppPage castPage;
