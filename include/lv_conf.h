/**
 * @file lv_conf.h
 * @brief LVGL v9.6.0 配置 —— My4732Radio 点屏测试
 *
 * 使用 -D LV_CONF_INCLUDE_SIMPLE，LVGL 直接 #include "lv_conf.h"（include/ 在搜索路径中）。
 * 字节序：RGB565_SWAPPED（大端）+ Arduino_GFX 的 draw16bitBeRGBBitmap，零交换直上并口总线。
 */
#ifndef LV_CONF_H
#define LV_CONF_H /* v9.6 配置加载器检查此守卫 */

/* ===== 颜色 ===== */
#define LV_COLOR_DEPTH 16
#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_RGB565_SWAPPED /* 大端，配 draw16bitBeRGBBitmap */
#define LV_DRAW_SW_SUPPORT_RGB565 1
#define LV_DRAW_SW_SUPPORT_RGB565_SWAPPED 1

/* ===== 内存（2026-09-28 core3 迁移改判：LVGL 池走 CLIB malloc）=====
 * core3+PSRAM 下大分配（>4K——core3.3.12 sdkconfig 实测 CONFIG_SPIRAM_MALLOC_
 * ALWAYSINTERNAL=4096；2026-10-21 §17.21 纠正，早期 ">16K" 口径有误）优先落
 * PSRAM——128K 池从内部 DRAM 挪出，内部堆回到健康水位（IDF5 静态比 IDF4
 * 涨 ~75K，不改则 WiFi 起不来）。≤4K 小额（lv_obj_t ~60-80B/样式/动画）落
 * 内部堆。对象热路径访 PSRAM 的代价可接受；渲染缓冲（main.cpp 2×12.8K）
 * 已下放 PSRAM（§17.16）。'P' 整帧快照（108.8K）随之可用 */
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
#define LV_MEM_SIZE (128 * 1024U) /* CLIB 模式下仅作默认上限参考，池随用随取 */
#define LV_USE_OS LV_OS_NONE      /* OS=NONE 时绘制单元内部固定为 1 */

/* ===== 刷新与对齐 ===== */
#define LV_DEF_REFR_PERIOD 16 /* FPS 测试期上限约 60FPS；量产可改回 33 */
#define LV_DRAW_BUF_ALIGN 4

/* ===== 字体 ===== */
#define LV_FONT_MONTSERRAT_10 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1 /* 收音机页模式图标 */
#define LV_FONT_MONTSERRAT_24 1
#define LV_FONT_MONTSERRAT_48 1 /* 轮盘聚焦项大图标 */
#define LV_FONT_DEFAULT &lv_font_montserrat_14
#define LV_FONT_FMT_TXT_LARGE 0 /* 必须保持 0：lv_font_conv 1.5.3 生成的字体数据按紧凑
                                     位域布局编码，LARGE=1 的宽字段布局下渲染全空（sim
                                     实证 2026-10-02）。cn_24 GB2312 全量 bitmap 实测
                                     958KB=位域 1MB 上限的 94%，贴线未越——**再往
                                     cn_24 追加整段字符集必溢出**（静默错位，非编译错），
                                     届时须改用 binfont 或分段多字体方案 */

/* ===== 性能监视器（FPS/CPU 角标；调试验证时置 1 打开，量产关闭）===== */
#define LV_USE_SYSMON 0
#define LV_USE_PERF_MONITOR 0
#define LV_USE_PERF_MONITOR_POS LV_ALIGN_BOTTOM_RIGHT
#define LV_USE_SNAPSHOT 1 /* 屏幕显存导出（串口 'P' 命令：实物渲染像素验证） */

/* ===== 裁剪 ===== */
#define LV_BUILD_EXAMPLES 0
#define LV_USE_LOG 0

/* ===== 主题/布局 ===== */
#define LV_USE_THEME_DEFAULT 1
#define LV_USE_FLEX 1
#define LV_USE_GRID 1 /* MainMenu 2×2 卡片网格 */

/* ===== 控件（用到的置 1，其余关闭减体积）===== */
#define LV_USE_LABEL 1
#define LV_USE_ARC 1
#define LV_USE_BAR 1 /* sysmon/perf monitor 引用，保留 */
#define LV_USE_TABLE 0
#define LV_USE_CHART 0
#define LV_USE_METER 0
#define LV_USE_CALENDAR 0
#define LV_USE_TEXTAREA 1 /* v9.6.0 的 spinbox 源码依赖 textarea 符号，关闭会编译失败 */
#define LV_USE_SPINBOX 0  /* 用不到，显式关闭 */
#define LV_USE_KEYBOARD 0
#define LV_USE_SPINNER 0
#define LV_USE_CANVAS 1 /* WiFi 配网二维码（docs/WiFi配网方案.md §3）：lv_qrcode 的 canvas 底座 */
#define LV_USE_QRCODE 1 /* WiFi 配网二维码（扫码加入热点） */
#define LV_USE_TJPGD 1  /* 台标图解码（docs/网络收音机台标图方案.md）：vendor TJpgDec 编译进库，NetLogo 直调 jd_* */

#endif /* LV_CONF_H */
