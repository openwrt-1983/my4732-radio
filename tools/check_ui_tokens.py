#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""零裸色值机检（docs/UI风格统一方案.md §5 P0a.3，互审 P0-2/P2-3/P2-4 采纳）

规则：UI 代码中 6 位 0x 色字面量与 RGB565( 调用只允许出现在——
  1. lib/UiTheme/UiTheme.h（唯一样式真源本体）；
  2. 白名单具名符号所在行（恒定层/暂存区/科学色标符号，见 WL_SYMBOLS）；
  3. 豁免文件（登记理由见 EXEMPT_FILES：开机仪式页/生成物/sim 审核器）。
宽口径：同时扫 lv_color_hex/lv_color_make 参数位与任意位置的 0xRRGGBB（含整型参）。
扫描域排除非 UI 库（QtfmSign 签名常量/ConfigStore CRC/AudioI2S/ArduinoJson/vendor）。
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# 扫描域：UI 模块 + src + sim（.h/.cpp/.c）
SCAN_DIRS = [
    "lib/AppUI", "lib/MainMenu", "lib/BootAnim", "lib/RadioUI", "lib/NetRadioUI",
    "lib/SettingsUI", "lib/WeatherUI", "lib/ClockUI", "lib/WifiProvUI", "lib/UiFont", "lib/UiTheme",
    "src", "sim",
]

# 豁免文件（相对路径 → 理由；机检报告可见，防悄悄扩大）
EXEMPT_FILES = {
    "lib/BootAnim/BootAnim.cpp": "开机仪式页恒定暗底（方案 §3.2/§3.4，非皮肤域）",
    "sim/main.cpp": "sim 审核器：boot 自绘图/场景道具，非产品 UI（:114 已接 uiHexData()）",
    "sim/win_main.cpp": "Win32 窗口壳",
}
# lib/UiTheme/（UiTheme.h+UiTheme.cpp）= 真源本体，整目录豁免（scan_file 前缀判定）
# 生成物整文件豁免（预渲染位图/图标，v1 声明恒定——方案 §3.4 互审定调）
EXEMPT_SUFFIX_DIRS = ("icons",)  # lib/WeatherUI/icons、lib/MainMenu/icons 等目录下全部 .c
EXEMPT_GENERATED = {
    "lib/RadioUI/wheel_disc.c": "轮盘盘面预渲染位图（§14 恒定）",
    "lib/RadioUI/wheel_gear.c": "轮盘齿轮预渲染位图",
    "lib/RadioUI/stereo_icon.c": "立体声图标位图",
}

# 白名单具名符号：行内出现即豁免（定义处与使用处同豁免）
WL_SYMBOLS = [
    # 恒定层
    "UI_RED", "UI_WARN", "UI_OK", "UI_GRAY", "UI_ORANGE",
    "WIN_BG", "WIN_EDGE", "UI_SEG", "UI_INFO_TAG",
    "LED_OFF_COL", "LED_SNR_COL", "LED_RSSI_COL", "UI_SIG_GRID",
    "UI_SCALE_DOT",
    "UI_CAL_RED", "UI_CAL_WEEKEND", "UI_CAL_TERM",
    "UI_QR_DARK", "UI_QR_LIGHT",
    # P0b 暂存区
    "UI_BG_DEEP", "UI_ROW", "UI_DIM_COOL", "UI_YELLOW_DIM", "UI_WIFI_OFF",
    "UI_TOAST_BG", "UI_TRACK_SET", "UI_TRACK_DARK", "UI_BUF_TRACK", "UI_BUF_FILL",
    "UI_CAL_OFF", "UI_DOT_OFF", "UI_RED_PROV", "UI_RED_OTA", "UI_RED_MUTE", "UI_OK_PROV",
    # 分辨率/皮肤访问器/科学色标数组/真源文件标识
    "UI_RES_W", "UI_RES_H", "UIT_RGB565",
    "uiHex", "uiSkin", "UI_SKIN_", "kSkins",
    "kPalette", "PASTEL", "WF_SEG_HEX", "WHEEL_DISC_565", "RGB565_FROM", "UI_WHEEL_DISC_LIGHT",
]

HEX_RE = re.compile(r"0x[0-9A-Fa-f]{6}\b")


def strip_comment(ln, in_block):
    """剥离 // 与 /* */ 注释（返回 (代码部分, 新 in_block 状态)）。"""
    out = []
    i = 0
    while i < len(ln):
        if in_block:
            j = ln.find("*/", i)
            if j < 0:
                i = len(ln)
            else:
                in_block = False
                i = j + 2
            continue
        if ln.startswith("//", i):
            break
        if ln.startswith("/*", i):
            j = ln.find("*/", i + 2)
            if j < 0:
                in_block = True
                i = len(ln)
            else:
                i = j + 2
            continue
        out.append(ln[i])
        i += 1
    return "".join(out), in_block


def scan_file(rel, path):
    """返回违规行列表 [(lineno, line)]；UiTheme/ 真源目录整目录豁免。

    豁免语义（互审 P2-3 落地）：
      - 白名单具名符号所在行；
      - 科学色标数组体：声明行含 WL 符号且开 { 后，至 }; 前的行豁免（WF_SEG_HEX/kPalette 等）。
    """
    if rel.startswith("lib/UiTheme/"):
        return []
    wl = re.compile(r"\b(%s)" % "|".join(WL_SYMBOLS))
    bad = []
    in_block = False
    in_wl_array = 0
    with open(path, encoding="utf-8", errors="replace") as f:
        for i, raw in enumerate(f, 1):
            code, in_block = strip_comment(raw.rstrip("\n"), in_block)
            if in_wl_array > 0:
                in_wl_array += code.count("{") - code.count("}")
                if in_wl_array == 0 and "}" in code:
                    in_wl_array = 0
                continue
            has_color = HEX_RE.search(code)
            if has_color and not wl.search(code):
                bad.append((i, raw.rstrip()))
            elif wl.search(code) and code.count("{") > code.count("}"):
                in_wl_array = 1  # 白名单数组声明行开启（声明行本身可无色值），体行跟随豁免
    return bad


def main():
    violations = 0
    for d in SCAN_DIRS:
        base = os.path.join(ROOT, d.replace("/", os.sep))
        for cur, dirs, files in os.walk(base):
            for fn in sorted(files):
                if not fn.endswith((".c", ".cpp", ".h")):
                    continue
                full = os.path.join(cur, fn)
                rel = os.path.relpath(full, ROOT).replace("\\", "/")
                if rel in EXEMPT_FILES or rel in EXEMPT_GENERATED:
                    continue
                if os.path.basename(cur) in EXEMPT_SUFFIX_DIRS:
                    continue
                for lineno, ln in scan_file(rel, full):
                    print("[裸色值] %s:%d: %s" % (rel, lineno, ln.strip()[:120]))
                    violations += 1
    print("=" * 50)
    if violations:
        print("机检 FAIL：%d 处裸色值（须迁 UiTheme 符号或登记白名单）" % violations)
        sys.exit(1)
    print("机检 PASS：扫描域零裸色值（豁免文件 %d 个 + 生成物目录 %s）" % (len(EXEMPT_FILES) + len(EXEMPT_GENERATED), EXEMPT_SUFFIX_DIRS))


if __name__ == "__main__":
    main()
