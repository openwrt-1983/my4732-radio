# -*- coding: utf-8 -*-
"""MainMenu 六项改造 v2（v1.4 时钟独立入口；基于 HEAD 干净单份基线 4778ab2；断言式一次性脚本）"""
import io

P = r"lib\MainMenu\MainMenu.cpp"
s = io.open(P, encoding="utf-8").read().replace("\r\n", "\n")


def rep(old, new):
    global s
    assert old in s, "未命中: " + old[:70]
    assert s.count(old) == 1, "命中多处: " + old[:70]
    s = s.replace(old, new)


# 1) include ClockUI（路由要用 clockPage）
rep('#include "NetRadioUI.h"', '#include "NetRadioUI.h"\n#include "ClockUI.h" /* v1.4 时钟独立入口 */')

# 2) ITEM_N 5→6 + 数据表插时钟
rep("#define ITEM_N 5 /* 卡片对象数组上限（运行期 s_itemN=5/4：网收开关关=剔卡，六项优化方案 §B） */",
    "#define ITEM_N 6 /* 卡片对象数组上限（运行期 s_itemN=6/5：网收开关关=剔卡；v1.4 时钟独立入口） */")
rep('static const char *ITEM_TITLES[ITEM_N] = {"日历天气", "收音机", "网络收音机", "设置", "关于本机"};',
    'static const char *ITEM_TITLES[ITEM_N] = {"日历天气", "时钟", "收音机", "网络收音机", "设置", "关于本机"};')

# 3) 字体符号档 fallback（LVGL 无 clock 符号；彩色套件为主用）
i = s.find("static const char *ITEM_ICONS[ITEM_N] = {")
j = s.find("};", i)
assert i >= 0 and j > i
s = s[:i] + """static const char *ITEM_ICONS[ITEM_N] = {
    LV_SYMBOL_TINT,
    LV_SYMBOL_BELL, /* 时钟（LVGL 无 clock 符号；彩色套件为主用，此为字体档 fallback） */
    LV_SYMBOL_AUDIO,
    LV_SYMBOL_WIFI,
    LV_SYMBOL_SETTINGS,
    LV_SYMBOL_LIST,
""" + s[j:]

# 4) 槽位表 5→6（r 序：中心/右翼/右外/屏外右/左外/左翼；缝=r4↔r3，wrap 走 ±170/490 出屏动画）
rep("static const int SLOT_CX[5] = {160, 247, 301, 19, 73};",
    "static const int SLOT_CX[6] = {160, 247, 301, 380, 19, 73}; /* v1.4 六项：r3=屏外右停放（缝=r4↔r3） */")

# 5) slot_of 注释更新（N=5/6 直接映射通用）
rep("    return r; /* 5 项：1/2/3/4 即槽位 */",
    "    return r; /* 5/6 项：1..N-1 即槽位（SLOT_CX[6] 含屏外停放） */")

# 6) 剔卡：6/5；关态跳过数据行 3（网收新位置）
rep('''    /* 网收开关剔卡（六项优化方案 §B）：关=4 张（数据行 2 跳过）；开=5 张 */
    s_itemN = uiNetRadioEnabled() ? 5 : 4;
    for (int i = 0; i < s_itemN; i++)
        s_map[i] = (uint8_t)(i < 2 ? i : i + 1); /* 逻辑位 2.. → 数据行 3..（关态） */
    if (s_itemN == 5)
        for (int i = 0; i < ITEM_N; i++) s_map[i] = (uint8_t)i;''',
'''    /* 网收开关剔卡（六项优化方案 §B）：关=5 张（数据行 3 跳过）；开=6 张（v1.4 六项） */
    s_itemN = uiNetRadioEnabled() ? 6 : 5;
    for (int i = 0; i < s_itemN; i++)
        s_map[i] = (uint8_t)(i < 3 ? i : i + 1); /* 逻辑位 3.. → 数据行 4..（关态，网收行=3） */
    if (s_itemN == 6)
        for (int i = 0; i < ITEM_N; i++) s_map[i] = (uint8_t)i;''')

# 7) 路由：d==1 时钟，其余顺延
rep('''        int d = s_map[s_focus]; /* 逻辑位 → 数据行（关态 4 项自动跳过网收） */
        if (d == 0) /* 日历天气：进真实页面（docs/日历天气方案.md） */
            app_ui_go(&weatherPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 1) /* 收音机：进真实页面 */
            app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 2) /* 网络收音机：进真实页面（docs/网络收音机方案.md） */
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 3) /* 设置：真实设置页（Wi-Fi 配置/清除/返回） */
            app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else /* 关于本机：真实页（SettingsUI v3 已实现；原占位页系 aboutPage 未接时的遗留） */
            app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);''',
'''        int d = s_map[s_focus]; /* 逻辑位 → 数据行（关态 5 项自动跳过网收；v1.4 六项） */
        if (d == 0) /* 日历天气：进真实页面（docs/日历天气方案.md） */
            app_ui_go(&weatherPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 1) /* 时钟：独立一级入口（段码/粗体/翻页三样式，旋转切换） */
            app_ui_go(&clockPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 2) /* 收音机：进真实页面 */
            app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 3) /* 网络收音机：进真实页面（docs/网络收音机方案.md） */
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 4) /* 设置：真实设置页（Wi-Fi 配置/清除/返回） */
            app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else /* 关于本机：真实页（SettingsUI v3 已实现） */
            app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);''')

io.open(P, "w", encoding="utf-8", newline="\n").write(s)

# MainMenu.h 签名 5→6
P2 = r"lib\MainMenu\MainMenu.h"
s = io.open(P2, encoding="utf-8").read().replace("\r\n", "\n")
rep("void menu_set_icons(const lv_image_dsc_t *const set[5]);",
    "void menu_set_icons(const lv_image_dsc_t *const set[6]);")
io.open(P2, "w", encoding="utf-8", newline="\n").write(s)

# MainMenu.cpp 定义体 5→6（v2 漏项补）
P = r"lib\MainMenu\MainMenu.cpp"
s = io.open(P, encoding="utf-8").read().replace("\r\n", "\n")
rep("void menu_set_icons(const lv_image_dsc_t *const set[5]) { s_icons = set; }",
    "void menu_set_icons(const lv_image_dsc_t *const set[6]) { s_icons = set; }")
io.open(P, "w", encoding="utf-8", newline="\n").write(s)

# 终检：定义唯一（按定义形态匹配，不数注释）
P = r"lib\MainMenu\MainMenu.cpp"
s = io.open(P, encoding="utf-8").read()
ok = True
for pat in (r"static const int SLOT_CX\[6\]", r"void menu_set_icons\(const lv_image_dsc_t \*const set\[6\]\)",
            r"static void menu_create", r"static void menu_on_event", r"const AppPage menuPage",
            r"app_ui_go\(&clockPage"):
    n = len(re.findall(pat, s))
    if n != (1 if pat != r"app_ui_go\(&clockPage" else 1):
        ok = False
        print("[异常]", pat, "x", n)
for need in ("LV_SYMBOL_BELL", '"时钟"', "SLOT_CX[6]"):
    if need not in s:
        ok = False
        print("[缺]", need)
assert ok, "终检未过（见上）"
print("MainMenu 六项改造 v2 完成，行数:", s.count("\n") + 1)
