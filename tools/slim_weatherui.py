# -*- coding: utf-8 -*-
"""WeatherUI 瘦身（v1.4）：剥离两个时间视图（迁往 lib/ClockUI），回归纯日历+天气页。
断言式编辑：任一定位失败即报错退出且不写盘。一次性脚本，跑完可删。"""
import io
import re

P = r"lib\WeatherUI\WeatherUI.cpp"
s = io.open(P, encoding="utf-8").read()
s = s.replace("\r\n", "\n")  # 并行编辑可能引入 CRLF：归一后再匹配（写回 LF）


def rx_del(pat, must=True):
    global s
    s2, n = re.subn(pat, "", s)
    if must and n == 0:
        raise SystemExit("[FAIL] 未命中: " + pat[:70])
    s = s2


def cut(start_key, end_key):
    global s
    i = s.find(start_key)
    assert i >= 0, "start 未命中: " + start_key[:40]
    j = s.find(end_key, i)
    assert j >= 0, "end 未命中: " + end_key[:40]
    s = s[:i] + s[j:]


# 1) 头注释
i = s.find("/**")
j = s.find("*/") + 3
s = s[:i] + """/**
 * @file WeatherUI.cpp
 * @brief 天气日历页面（docs/日历天气方案.md v1.4：时钟已拆出为独立一级入口 lib/ClockUI）
 *
 * 布局（320×170）：顶行三段（年月 x4 | 农历 x78 DOTS | 地区 x162 DOTS）
 *   左区：星期行(y21) / 月历网格(y40,6×18) / 状态行(y152)
 *   右区 x228..320：时钟 cn_24(y1) / 图标44(y30) / 温度 / 类型 / 湿度 / 分隔 / 3日
 * 手势（§13.1 定稿）：旋转=翻月 短按=手动刷新(60s节流) 双击=预留 长按=回主菜单
 * 未对时守卫：月历占位，绝不渲染 1970；地区名守卫：缺字整段隐藏。
 * （时间三视图（段码/粗体/翻页）已迁 lib/ClockUI——时钟独立入口，上/下拨轮切换）
 */""" + s[j:]

# 2) 字体声明
rx_del(r"LV_FONT_DECLARE\(font_dseg72\);[^\n]*\n")
rx_del(r"LV_FONT_DECLARE\(font_tbold76\);[^\n]*\n")

# 3) 时间视图几何宏与专属注释
rx_del(r"#define TSEG_Y 45\n")
rx_del(r"#define TBDIG_W 42\n")
rx_del(r"#define TBDIG_Y 46\n")
rx_del(r"#define TBOT_Y 128[^\n]*\n")
rx_del(r"[^\n]*时间视图·段码 D（DSEG 60px：整串居中）[^\n]*\n", must=False)
rx_del(r"[^\n]*时间视图·粗体 B（Arial Bold 76px：字高[^\n]*\n", must=False)
rx_del(r"[^\n]*时间视图底行：日期星期[^\n]*\n", must=False)

# 4) 控件声明
rx_del(r"static lv_obj_t \*s_timeBoxD;[^\n]*\n")
rx_del(r"static lv_obj_t \*s_timeBoxB;[^\n]*\n")
rx_del(r"/\* 时间视图·段码 \*/\n", must=False)
rx_del(r"static lv_obj_t \*s_tsegLbl;[^\n]*\n")
rx_del(r"static lv_obj_t \*s_tsegGhost;[^\n]*\n")
rx_del(r"/\* 时间视图·粗体 \*/\n", must=False)
rx_del(r"static lv_obj_t \*s_tdig\[6\];[^\n]*\n")
rx_del(r"static lv_obj_t \*s_tcolon\[2\];[^\n]*\n")
rx_del(r"/\* 时间视图底行（两时间视图各自一套） \*/\n", must=False)
rx_del(r"static lv_obj_t \*s_tdateLblD, \*s_tbotIconD, \*s_tbotLblD;\n")
rx_del(r"static lv_obj_t \*s_tdateLblB, \*s_tbotIconB, \*s_tbotLblB;\n")

# 5) 视图状态与缓存
rx_del(r"/\* 视图状态：0=日历 1=时间·段码 2=时间·粗体[^\n]*\n")
rx_del(r"static uint8_t s_view = 0;\n")
rx_del(r"static char s_segBuf\[12\];[^\n]*\n")
rx_del(r"static char s_tdBuf\[6\]\[4\];[^\n]*\n")
rx_del(r"static char s_tdateBufD\[40\], s_tbotBufD\[40\];\n")
rx_del(r"static char s_tdateBufB\[40\], s_tbotBufB\[40\];\n")

# 6) 三段函数整删
cut("/* ===== 视图切换（短按三态循环", "/* ===== 右区天气面板 ===== */")

# 7) panelRefresh 底行（不含 ° 的宽匹配：用 s_tbot 调用定位，snprintf 行按 char b[40] 锚定后整段删）
rx_del(r"[^\n]*lv_image_set_src\(s_tbotIconD, weather_icon_16[^\n]*\n")
rx_del(r"[^\n]*lv_image_set_src\(s_tbotIconB, weather_icon_16[^\n]*\n")
rx_del(r"[^\n]*时间视图底行天气摘要[^\n]*\n")
rx_del(r"[^\n]*set_text_if\(s_tbotLblD[^\n]*\n")
rx_del(r"[^\n]*set_text_if\(s_tbotLblB[^\n]*\n")
rx_del(r"[^\n]*lv_obj_clear_flag\(s_tbotIconD[^\n]*\n", must=False)
rx_del(r"[^\n]*lv_obj_clear_flag\(s_tbotIconB[^\n]*\n", must=False)
rx_del(r"[^\n]*lv_obj_add_flag\(s_tbotIconD[^\n]*\n", must=False)
rx_del(r"[^\n]*lv_obj_add_flag\(s_tbotIconB[^\n]*\n", must=False)
# 摘要 snprintf 两行（含 ° 符号，用宽松模式）
rx_del(r"[^\n]*snprintf\(b, sizeof\(b\), \"[^\n]*湿[^\n]*\n")
rx_del(r"[^\n]*snprintf\(b, sizeof\(b\), \"[^\n]*textNow[^\n]*\n")
rx_del(r"[^\n]*char b\[40\];[^\n]*\n", must=False)

# 8) refreshTimerCb
rx_del(r"[^\n]*timeViewsRefresh\(st\.timeValid\);[^\n]*\n")
rx_del(r"[^\n]*互审 P1-7：禁[^\n]*\n", must=False)

# 9) wxCreate
rx_del(r"[^\n]*s_view = 0;[^\n]*\n")
rx_del(r"[^\n]*memset\(s_tdBuf[^\n]*\n")
rx_del(r"[^\n]*s_segBuf\[0\] = 0;[^\n]*\n")
rx_del(r"[^\n]*s_tdateBufD\[0\] = 0;[^\n]*\n")
rx_del(r"[^\n]*s_tbotBufD\[0\] = 0;[^\n]*\n")
rx_del(r"[^\n]*s_tdateBufB\[0\] = 0;[^\n]*\n")
rx_del(r"[^\n]*s_tbotBufB\[0\] = 0;[^\n]*\n")
rx_del(r"[^\n]*三视图容器（默认日历视图，顶行布局由 viewApply 统一设置）[^\n]*\n")
rx_del(r"[^\n]*s_timeBoxD = mk_viewbox\(s\);[^\n]*\n")
rx_del(r"[^\n]*s_timeBoxB = mk_viewbox\(s\);[^\n]*\n")
rx_del(r"[^\n]*viewApply\(\);[^\n]*\n")
cut("=== 时间视图·段码 D（DSEG7 + 底影） ===", "s_timer = lv_timer_create")

# 10) wxOnEvent 整体替换
i = s.find("/* ===== 拨轮事件")
assert i >= 0, "拨轮事件段未命中"
j = s.find("const AppPage weatherPage")
assert j > i
s = s[:i] + """/* ===== 拨轮事件（§13.1 定稿：时钟拆出，短按恢复手动刷新） ===== */
static void wxOnEvent(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
        monthFlip(steps > 0 ? steps : 1);
        break;
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        monthFlip(steps < 0 ? steps : -1);
        break;
    case DIAL_CLICK:
        weather_cmd_refresh(); /* 手动刷新（60s 节流在任务侧，v1.2 语义恢复） */
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

""" + s[j:]

# 终检（用带边界的独特串，防 s_viewY/注释误报）
ok = True
for bad in ("s_timeBoxD", "s_timeBoxB", "s_tseg", "s_tdig[6]", "s_tcolon[2]", "s_tdateLbl",
            "s_tbotIcon", "s_tbotLbl", "s_tdateBuf", "s_tbotBuf",
            "viewApply", "viewNext", "timeViewsRefresh", "uint8_t s_view ", "s_segBuf", "s_tdBuf[6]",
            "font_dseg72", "font_tbold76", "PASTEL", "三视图容器", "=== 时间视图"):
    i = s.find(bad)
    if i >= 0:
        ok = False
        print("[残留]", bad, "@", repr(s[max(0, i - 70):i + 50]))
assert ok, "存在残留（见上）"

io.open(P, "w", encoding="utf-8", newline="\n").write(s)
print("WeatherUI 瘦身完成，行数:", s.count("\n") + 1)
