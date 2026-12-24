/**
 * @file RadioUiBandList.h
 * @brief 波段快切列表（§17.22 轮盘打不开时的右缘普通菜单兜底）
 *
 * 已实施（2026-10-21 用户选型 B 案宽幅信息式）：交互=点选提交制，落地三路径
 * 共享轮盘 hook 槽；码审吸收见 docs/半圆波段轮盘方案.md §17.22.7。效果稿渲染体
 * （SIM_BUILD 包裹）保留为形态回归基线。
 */
#pragma once

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 效果稿：variant 0=紧凑菜单式 / 1=宽幅信息式 / 2=卡片式（右缘覆盖层，收音机页之上） */
void uiBandListMock(int variant);

#ifdef __cplusplus
}
#endif
