# -*- coding: utf-8 -*-
"""MainMenu 双副本修复（v1.4）：文件被并行会话整份复制拼接（A 截断+ B 完整）。
保留 B 副本（带 menuPage 定义），修头注释，路由插时钟（s_map 映射式 d0..d5）。断言式。"""
import io

P = r"lib\MainMenu\MainMenu.cpp"
s = io.open(P, encoding="utf-8").read()
s = s.replace("\r\n", "\n")

# 1) 去 A 副本：从文件头删到 B 副本拼接点（"break;* @file MainMenu.cpp"），重接文件头
splice = "break;* @file MainMenu.cpp"
i = s.find(splice)
assert i >= 0, "拼接点未命中（可能已修复）"
brief = s.find(" * @brief", i)  # B 副本头注释第二行
assert brief > i, "B 副本 brief 未命中"
s = "/**\n * @file MainMenu.cpp" + s[brief:]

# 2) 路由插时钟（B 副本 s_map 映射式，d0..d5）
old_routing = """        int d = s_map[s_focus]; /* 逻辑位 → 数据行（关态 4 项自动跳过网收） */
        if (d == 0) /* 日历天气：进真实页面（docs/日历天气方案.md） */
            app_ui_go(&weatherPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 1) /* 收音机：进真实页面 */
            app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 2) /* 网络收音机：进真实页面（docs/网络收音机方案.md） */
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 3) /* 设置：真实设置页（Wi-Fi 配置/清除/返回） */
            app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else /* 关于本机：真实页（SettingsUI v3 已实现；原占位页系 aboutPage 未接时的遗留） */
            app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);"""
new_routing = """        int d = s_map[s_focus]; /* 逻辑位 → 数据行（关态 5 项自动跳过网收；v1.4 六项） */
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
            app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);"""
assert old_routing in s, "B 副本路由未命中"
s = s.replace(old_routing, new_routing)

# 3) 终检：唯一性
for sym in ("static const int SLOT_CX[", "void menu_set_icons", "static void menu_create",
            "static void menu_on_event", "const AppPage menuPage", "static void slot_of"):
    assert s.count(sym) == 1, "重复定义仍存在: " + sym
for need in ("clockPage", "SLOT_CX[6]", "mmi_set_f3d", "LV_SYMBOL_BELL"):
    assert need in s, "缺: " + need

io.open(P, "w", encoding="utf-8", newline="\n").write(s)
print("MainMenu 去重+路由完成，行数:", s.count("\n") + 1)
