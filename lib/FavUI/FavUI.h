/**
 * @file FavUI.h
 * @brief 收藏列表页（favPage）：跨域收藏统一入口（docs/物理按键与收藏方案.md §9.4）
 *
 * 交互：旋转移焦点（5 行窗+滚动条）/ 短按=跳转收听 / 长按=两段确认删除 /
 * 双击=返回来源页（一级返回栈）。入口：主菜单「收藏」图标项 + 按键 KA_FAV_LIST。
 */
#pragma once
#include <AppUI.h>

extern const AppPage favPage;

/* 收藏动作入口（RadioUI/NetRadioUI 的 FAV_ADD 钩子共用反馈出口；返回 toast 文案） */
typedef enum
{
    FAVA_OK = 0,   /* 已收藏 */
    FAVA_DUP,      /* 已收藏过 */
    FAVA_FULL,     /* 收藏已满 */
    FAVA_BADCTX    /* 上下文不可收藏（无频率/无在播台） */
} FavAddResult;
FavAddResult favUiAddRadio(uint8_t band, uint32_t freqKhz);          /* 收音机页：FM 表名优先 */
FavAddResult favUiAddNet(uint8_t src, uint16_t catId, uint32_t stnId, const char *name); /* 网收页 */

/* 收藏回放公开入口（远程控制方案 §5.3：favPlay 由 static 抽公共——列表短按与
 * RemoteCtl 执行器共用同一跳转路径，防两条实现漂移；互审 P1-2）。
 * 须 LVGL 上下文调用（内部 app_ui_go/radio_cmd/netradio_cmd + 失效 toast）。 */
void favUiPlay(int idx);
