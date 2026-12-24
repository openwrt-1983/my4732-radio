/**
 * @file UiFont.cpp
 * @brief UI 字体档位访问器实现（docs/字体大小切换方案.md §4.1）
 */
#include "UiFont.h"
#include "Brightness.h"
#include "OtaAgent.h" /* ota_missing_note（附录 I 缺字记录；纯 C 头） */

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_cn_22);

bool uiFontBig(void)
{
    return disp_uifont() != 0;
}

const lv_font_t *uiFontBody(void)
{
    return uiFontBig() ? &font_cn_22 : &font_cn_16;
}

const lv_font_t *uiFontSmall(void)
{
    /* 值列/密排档：两档恒 16（cn_14 已删，2026-11-03 字体归一方案）。
     * 大字档正文 22 / 值列 16 仍两级；标准档两者同字号，层级靠颜色+右对齐。 */
    return &font_cn_16;
}

int uiListRowH(void) { return uiFontBig() ? 30 : 24; }
int uiListStep(void) { return uiFontBig() ? 32 : 26; }
int uiListVis(void)  { return uiFontBig() ? 4 : 5; } /* 用户定案 2026-11-03：标准档保 5 行（38+4×26+24=166≤170） */

/* ---- 缺字上报检测（附录 I；声明见 UiFont.h） ----
 * 严格 UTF-8 解码（互审 P1-1）：续字节必须 0x80-0xBF 且不越 NUL——台名/流标题由
 * snprintf 按字节截断可在汉字中间劈断，宽松解码会拼出必落 CJK 区的假码点（越界读 +
 * 污染缺字表挤占 10 槽）；坏序列一律只前进 1 字节、绝不记。 */
void uiFontNoteMissing(const char *utf8, const lv_font_t *font)
{
    if (!utf8 || !font)
        return;
    const unsigned char *p = (const unsigned char *)utf8;
    while (*p)
    {
        uint32_t cp;
        int n;
        if (p[0] < 0x80)
        {
            cp = p[0];
            n = 1;
        }
        else if ((p[0] & 0xE0) == 0xC0)
        {
            cp = p[0] & 0x1F;
            n = 2;
        }
        else if ((p[0] & 0xF0) == 0xE0)
        {
            cp = p[0] & 0x0F;
            n = 3;
        }
        else if ((p[0] & 0xF8) == 0xF0)
        {
            cp = p[0] & 0x07;
            n = 4;
        }
        else
        {
            p++; /* 非法首字节（含 0x80-0xBF 裸续字节）：跳 1 */
            continue;
        }
        bool ok = true;
        for (int i = 1; i < n; i++)
        {
            if ((p[i] & 0xC0) != 0x80) /* 含截断（p[i]==0 → while 下一轮退出） */
            {
                ok = false;
                break;
            }
        }
        if (!ok)
        {
            p++;
            continue;
        }
        for (int i = 1; i < n; i++)
            cp = (cp << 6) | (p[i] & 0x3F);
        if (((cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x4E00 && cp <= 0x9FFF)))
        {
            lv_font_glyph_dsc_t d;
            if (!lv_font_get_glyph_dsc(font, &d, cp, 0))
                ota_missing_note(cp);
        }
        p += n;
    }
}
