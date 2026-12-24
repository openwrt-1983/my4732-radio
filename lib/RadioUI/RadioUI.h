/**
 * @file RadioUI.h
 * @brief 收音机页面（radioPage）：布局/拨轮状态机/刻度尺/菜单/BOOT 键（方案 3/2.1/4.7）
 */
#pragma once
#include <AppUI.h>

extern const AppPage radioPage;
void radioui_run_selftest(void); /* 串口自测（端到端状态机验证，main.cpp 'S' 触发） */
void uiMenuFocusReset(void);     /* 一级菜单焦点归零（串口 'z' 批量拨轮 'r' 字符=测试基建；实现在 RadioUiMenu.cpp） */
/* 波段轮盘跨页接口（网络收音机页呼出/转发用） */
void uiFreqFontApply(void);                /* 频率大字双风格应用（v2.17b：菜单「其他→频率字体」切换后调） */
bool uiWheelOpenAt(int item);              /* 打开轮盘并聚焦指定逻辑项（BAND_COUNT=NET）；false=门拦/创建失败（静默，toast 由 uiBandMenuOpenAt 编排） */
void uiWheelMove(int d);                   /* 轮盘焦点移动 */
void uiWheelClose(bool apply);             /* 关闭；apply=true 立即落地焦点并关闭（§16 跟随制，无 toast） */
bool uiWheelIsOpen(void);
void uiWheelTick(void);                    /* 停稳落地兜底（本页 150/跨页 400ms；主检已提前到 20ms 快检 §17.18）+5s 自动关闭（跨页驱动：网收页 200ms 定时器调用，§16） */
bool uiWheelIsOpen(void);                  /* 轮盘存活判定（网收播放页 FFT 冻结判定用，§14.9） */
/* §17.22 波段快切列表（轮盘打不开时的右缘普通菜单兜底；B 案宽幅信息式） */
bool uiBandListOpenAt(int item);           /* 打开列表并聚焦指定逻辑项（BAND_COUNT=NET）；false=组合门拦/创建失败（静默） */
void uiBandListMove(int d);                /* 焦点移动（一格一行，点选提交制=不落地） */
void uiBandListClose(bool apply);          /* apply=true 落地焦点+关闭；false=仅关闭（取消/超时/收盘） */
bool uiBandListIsOpen(void);               /* 列表存活判定（FFT 冻结/网收状态面/UST 复位用） */
void uiBandMenuOpenAt(int item);           /* §17.23 波段菜单样式分发（轮盘/条带/自动；调用方负责 hook 槽+判活） */
void uiSimSetBandListBlocked(int on);      /* sim 专用：模拟条带组合门拦（真机无定义不链入） */
void uiSimSetWheelBlocked(int on);         /* sim 专用：模拟轮盘门拦（兜底链路演练；真机无定义不链入） */
void uiSimSetBandMenu(uint8_t v);          /* sim 专用：波段菜单样式注入（0=轮盘 1=条带 2=自动；真机无定义不链入） */
/* §17.21 创建窗（对象树临时全落 PSRAM；原 RadioUiPriv 私有，网收源类弹层 V4 复用
 * 经本门面公开——互审 P1-6 选 (b) 路线，实现见 RadioUiWheel.cpp，sim 同体编译） */
void uiHeapWinOpen(void);
void uiHeapWinClose(void);
