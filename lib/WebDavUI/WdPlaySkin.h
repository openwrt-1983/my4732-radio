/**
 * @file WdPlaySkin.h
 * @brief 定阅播放页 · 播放覆盖层六皮肤（docs/播放界面六皮肤方案.md）
 *
 * 只负责「建对象树 / 按数据刷新 / 曲名预览」三类动作；业务状态与手势全在 WebDavUI.cpp。
 * 字体纪律（互审 A-5/B-2）：中文仅 cn_14/cn_24（真机 simhei 14/24）；ASCII 时码用
 * montserrat 10/24（等宽观感靠右对齐）；图标用 LV_SYMBOL_*（montserrat 私有区）。
 */
#pragma once

#include <lvgl.h>
#include <stdint.h>

enum WdPlaySkinId : uint8_t
{
    WDPS_SILVER = 0,   /* m1 银白现代 */
    WDPS_NEON_MODERN,  /* m2 霓虹现代 */
    WDPS_NEON_SPECTRUM,/* m3 霓虹频谱 */
    WDPS_VINYL,        /* m4 黑胶现代 */
    WDPS_TAPE,         /* m5 磁带复古 */
    WDPS_MAGAZINE,     /* m6 杂志封面 */
    WDPS_IPOD,         /* m7 iPod Classic 复刻（2026-10-31 用户定稿 C2） */
    WDPS_COUNT
};

/* 播放态（互审 B-1：五态矩阵；0/3/4 各有独立文案） */
enum WdPlayState : uint8_t
{
    WDPST_CONNECTING = 0, /* 连接中 */
    WDPST_PLAYING,        /* 播放中 */
    WDPST_PAUSED,         /* 已暂停 */
    WDPST_RECONNECT,      /* 重连中 */
    WDPST_FAILED          /* 播放失败 */
};

struct WdPlayData
{
    const char *title;    /* 曲名（去扩展名，含前导序号） */
    const char *subA;     /* 副行 A：目录/集名（cn_14 截断） */
    const char *subB;     /* 副行 B：格式/音量（ASCII） */
    const char *codec;    /* 编解码格式（WMA/MP3/…，可空） */
    int cur;              /* 当前项（0 起） */
    int total;            /* 可播项总数 */
    uint32_t playSec;
    uint32_t durSec;      /* 0=未知 → 时码显 --:-- */
    uint16_t bitrateKbps; /* 码率（0=未知） */
    uint8_t vol;          /* 0..31 */
    uint8_t state;        /* WdPlayState */
};

/* 建皮肤对象树（父 ovl，320x170）；皮肤切换=先 destroy 再 build */
void wdps_build(lv_obj_t *parent, uint8_t skin);

/* 按数据刷新（每 tick 调用；内部按需 set_text，避免无谓重绘） */
void wdps_refresh(uint8_t skin, const WdPlayData *d);

/* 频谱/VU 快刷（m3/m5/m6；30ms 独立 timer 调用，只动柱高不刷文本——互审 A-1） */
void wdps_refresh_spectrum(uint8_t state);

/* 播放态旋转预览：把曲名候选写进本皮肤的标题槽（皮肤化后标题对象各不相同） */
void wdps_preview_name(uint8_t skin, const char *name);

/* 覆盖层删除时调用：清静态句柄 + 停动画（互审 C-3：挂 overlay DELETE） */
void wdps_destroy(void);

/* 当前皮肤是否已构建（防重复 build） */
bool wdps_active(uint8_t skin);
