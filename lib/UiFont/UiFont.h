/**
 * @file UiFont.h
 * @brief UI 字体档位访问器（docs/字体大小切换方案.md §4.1；
 *        16px 标准档见 docs/标准档字号16px方案.md；两档归一见 docs/字体两档归一方案.md）
 *
 * 两档：标准（cn_16 正文）/ 大字（cn_22 正文，长辈模式）。偏好存 NVS "disp"/uifont
 * （属主 lib/Brightness，本模块只读封装）。生效模型：各页面 create 期取值，
 * 切页销毁重建即生效；设置页自身走 settingsRelayoutList() 页内即时重排。
 *
 * 约束：cn_16/cn_22 均不含 LV_SYMBOL 私有区字形——uiFontBody() 返回的字体禁止与
 * LV_SYMBOL_* 混排（会显示空白）。字符集：cn_16 = 4108 字形（含 SYMBOL_CHARS_14
 * 的 ★ 等符号全集），cn_22 = 4064 字形（缺 44 码点，外部文本经降级链回落 cn_16）。
 *
 * uiFontSmall() 恒 cn_16：值列/密排档专用（cn_14 已删）。标准档正文与值列同字号，
 * 层级靠颜色+右对齐；大字档 22/16 仍两级。
 */
#pragma once
#include <lvgl.h>

/* 当前是否大字档 */
bool uiFontBig(void);

/* 正文字体：标准档 &font_cn_16 / 大字档 &font_cn_22（行盒分别须 ≥20 / ≥24） */
const lv_font_t *uiFontBody(void);

/* 值列/密排档（恒 cn_16，两档不变）：禁作正文标题 */
const lv_font_t *uiFontSmall(void);

/* 缺字上报检测（附录 I）：遍历 UTF-8 文本，CJK 扩展A+基本区码点在 font 中无字形时
 * 调 ota_missing_note() 记录（去重/持久化/心跳上报都在 OtaAgent 侧）。ASCII、
 * LV_SYMBOL 私有区、假名谚文等非 CJK 一律不记；坏 UTF-8 序列解出的码点不落 CJK
 * 区，天然安全。挂点=网收台名/节目名/列表名等「外部文本」set 处；内置文案多跑无害。 */
void uiFontNoteMissing(const char *utf8, const lv_font_t *font);

/* 「cn_16 列表族」几何（设置页/WebDav 列表；标准/大字两档定值，见方案 §3.2） */
int uiListRowH(void);  /* 行盒高：26 / 30 */
int uiListStep(void);  /* 行距：28 / 32 */
int uiListVis(void);   /* 渲染窗口行数上界：4 / 4（对象数另用 LIST_MAX_VIS 恒 5） */
