#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P0a 一次性迁移脚本：全仓色板/散落字面量 → UiTheme 符号（同值保真，docs/UI风格统一方案.md §5 P0a）

策略（互审 P0-2 采纳）：
  - 各模块 #define 色板行删除（含孤儿宏 COL_VALBG/TCOL_SELBG/COL_MENU_BG）；
  - token 级正则替换（\\b 边界）：皮肤槽→uiHexXxx() 函数（uint32 形态兼容三目）、
    恒定/暂存层→UI_XXX 宏——lv_color_hex(A ? B : C) 三目形态全程合法；
  - line_overrides：0xFFFFFF/0x000000 语义分歧处的行级特例（QR 黑白/白面板底/轮盘层底）。
脚本内置校验：line_override 的 old 串不在该行即报错退出；token 零命中告警。
"""
import re
import sys

ROOT = r"E:\Work\Z-NAS-Drive\1-Develop\D-HardWare\My4732Radio"

# RadioUI 家族共用映射（青系现值）
RADIO_FUNC = {
    "COL_CYAN": "uiHexData()", "COL_CYAN_HI": "uiHexDataHi()", "COL_CYAN_DIM": "uiHexDataDim()",
    "COL_FG": "uiHexFg2()", "COL_PANEL": "uiHexPanel()",
}
RADIO_TOKEN = {
    "COL_BG": "UI_BG_DEEP", "COL_YELLOW": "UI_WARN", "COL_YELLOW_DIM": "UI_YELLOW_DIM",
    "COL_ORANGE": "UI_ORANGE", "COL_SEG": "UI_SEG", "COL_SELBLUE": "UI_SELBLUE",
    "COL_DIM": "UI_DIM_COOL", "COL_INFO_BG": "WIN_EDGE", "COL_INFO_TAG": "UI_INFO_TAG",
}

FILES = {
    "lib/RadioUI/RadioUiPriv.h": {
        "drop": ["COL_BG", "COL_CYAN", "COL_CYAN_HI", "COL_CYAN_DIM", "COL_YELLOW", "COL_YELLOW_DIM",
                 "COL_ORANGE", "COL_SEG", "COL_VALBG", "COL_SELBLUE", "COL_FG", "COL_DIM", "COL_PANEL",
                 "COL_AMBER", "COL_MENU_BG", "COL_AMBER_HI", "COL_INFO_BG", "COL_INFO_TAG"],
        "func": {}, "token": {}, "line": {},
    },
    "lib/RadioUI/RadioUI.cpp": {
        "drop": ["LED_OFF_COL", "LED_SNR_COL", "LED_RSSI_COL"],
        "func": dict(RADIO_FUNC, COL_AMBER="uiHexBrandMute()", COL_AMBER_HI="uiHexBrand()"),
        "token": dict(RADIO_TOKEN, **{
            "0x0080C0": "UI_SCALE_BLUE", "0xF0E040": "UI_SCALE_DOT", "0x0A0C0E": "WIN_BG",
            "0x2A2F34": "WIN_EDGE", "0x105058": "UI_WIFI_OFF", "0x607078": "UI_DIM_COOL",
            "0x000000": "UI_PANEL_TEXT", "0xFFFFFF": "uiHexFg()",
            "0xDDDDDD": "UI_PANEL_TRACK", "0x30343A": "UI_TOAST_BG", "0xD03030": "UI_RED_MUTE"}),
        "line": {1919: ("0xFFFFFF", "UI_PANEL_WHITE")},  # 调整弹窗白底（非文字白）
    },
    "lib/RadioUI/RadioUiMenu.cpp": {
        "drop": [], "func": RADIO_FUNC,
        "token": dict(RADIO_TOKEN, **{
            "0xFFFFFF": "uiHexFg()", "0x000000": "UI_PANEL_TEXT",
            "0xCCCCCC": "UI_PANEL_BORDER", "0xDDDDDD": "UI_PANEL_TRACK"}),
        "line": {727: ("0xFFFFFF", "UI_PANEL_WHITE")},  # 白面板底（非文字白）
    },
    "lib/RadioUI/RadioUiWheel.cpp": {
        "drop": [], "func": dict(RADIO_FUNC, COL_AMBER_HI="uiHexBrand()"),
        "token": dict(RADIO_TOKEN, **{"0x000000": "UI_BG_DEEP"}),  # 层底（§14 短路渲染依赖色）
        "line": {},
    },
    "lib/RadioUI/RadioUiTools.cpp": {
        "drop": ["TCOL_BG", "TCOL_RSSI", "TCOL_SNR", "TCOL_GRID", "TCOL_DIMTX", "TCOL_SELBG"],
        "func": RADIO_FUNC,
        "token": dict(RADIO_TOKEN, **{
            "TCOL_BG": "UI_BG_DEEP", "TCOL_RSSI": "LED_RSSI_COL", "TCOL_SNR": "LED_SNR_COL",
            "TCOL_GRID": "UI_SIG_GRID", "TCOL_DIMTX": "UI_DIM_COOL"}),
        "line": {},
    },
    "lib/NetRadioUI/NetRadioUI.cpp": {
        "drop": ["COL_BG", "COL_CYAN", "COL_CYAN_DIM", "COL_YELLOW", "COL_YELLOW_DIM", "COL_ORANGE",
                 "COL_FG", "COL_DIM", "COL_PANEL", "COL_SELBLUE", "COL_SELBLUE_DIM"],
        "func": RADIO_FUNC,
        "token": dict(RADIO_TOKEN, **{
            "COL_SELBLUE_DIM": "UI_SELBLUE_DIM", "0x000000": "UI_PANEL_TEXT", "0x00C860": "UI_OK",
            "0xCCCCCC": "UI_PANEL_BORDER", "0xDDDDDD": "UI_PANEL_TRACK", "0x8A9AA8": "UI_DOT_OFF",
            "0xFFFFFF": "uiHexFg()"}),
        "line": {},
    },
    "lib/NetRadioUI/NetRadioPlayUI.cpp": {
        "drop": ["PCOL_BG", "PCOL_CYAN", "PCOL_CYAN_DIM", "PCOL_YELLOW", "PCOL_ORANGE", "PCOL_FG",
                 "PCOL_DIM", "PCOL_PANEL", "PCOL_GREEN", "PCOL_GRAY", "PCOL_RED"],
        "func": {"PCOL_CYAN": "uiHexData()", "PCOL_CYAN_DIM": "uiHexDataDim()",
                 "PCOL_FG": "uiHexFg2()", "PCOL_PANEL": "uiHexPanel()"},
        "token": {"PCOL_BG": "UI_BG_DEEP", "PCOL_YELLOW": "UI_WARN", "PCOL_ORANGE": "UI_ORANGE",
                  "PCOL_DIM": "UI_DIM_COOL", "PCOL_GREEN": "UI_OK", "PCOL_GRAY": "UI_GRAY",
                  "PCOL_RED": "UI_RED", "0x2E353B": "UI_BUF_TRACK", "0x8A9298": "UI_BUF_FILL",
                  "0x3A3F45": "LED_OFF_COL", "0xFFFFFF": "uiHexFg()"},
        "line": {},
    },
    "lib/WeatherUI/WeatherUI.cpp": {
        "drop": ["COL_BG", "COL_CYAN", "COL_CYAN_DIM", "COL_YELLOW", "COL_ORANGE", "COL_GREEN",
                 "COL_RED", "COL_FG", "COL_DIM", "COL_PANEL"],
        "func": {"COL_CYAN": "uiHexData()", "COL_CYAN_DIM": "uiHexDataDim()",
                 "COL_FG": "uiHexFg2()", "COL_PANEL": "uiHexPanel()"},
        "token": {"COL_BG": "UI_BG_DEEP", "COL_YELLOW": "UI_WARN", "COL_ORANGE": "UI_ORANGE",
                  "COL_GREEN": "UI_OK", "COL_RED": "UI_CAL_RED", "COL_DIM": "UI_DIM_COOL",
                  "0x000000": "UI_PANEL_TEXT", "0x303840": "UI_CAL_OFF", "0x101418": "UI_TRACK_DARK",
                  "0xB06868": "UI_CAL_WEEKEND", "0x70B8A0": "UI_CAL_TERM"},
        "line": {},
    },
    "lib/MainMenu/MainMenu.cpp": {
        "drop": ["COL_BG", "COL_AMBER", "COL_AMBER_DIM", "COL_FG", "COL_DIM"],
        "func": {"COL_BG": "uiHexBg()", "COL_AMBER": "uiHexBrand()", "COL_AMBER_DIM": "uiHexBrandDim()",
                 "COL_FG": "uiHexFg()", "COL_DIM": "uiHexDim()"},
        "token": {}, "line": {},
    },
    "lib/SettingsUI/SettingsUI.cpp": {
        "drop": ["COL_BG", "COL_AMBER", "COL_AMBER_DIM", "COL_FG", "COL_DIM", "COL_ROW"],
        "func": {"COL_BG": "uiHexBg()", "COL_AMBER": "uiHexBrand()", "COL_AMBER_DIM": "uiHexBrandDim()",
                 "COL_FG": "uiHexFg()", "COL_DIM": "uiHexDim()"},
        "token": {"COL_ROW": "UI_ROW", "0x2A2A38": "UI_TRACK_SET", "0xFF6060": "UI_RED_OTA"},
        "line": {},
    },
    "lib/WifiProvUI/WifiProvUI.cpp": {
        "drop": ["COL_BG", "COL_AMBER", "COL_FG", "COL_DIM", "COL_ERR", "COL_OK"],
        "func": {"COL_BG": "uiHexBg()", "COL_AMBER": "uiHexBrand()", "COL_FG": "uiHexFg()",
                 "COL_DIM": "uiHexDim()"},
        "token": {"COL_ERR": "UI_RED_PROV", "COL_OK": "UI_OK_PROV"},
        "line": {183: ("0x000000", "UI_QR_DARK"), 184: ("0xFFFFFF", "UI_QR_LIGHT")},
    },
    "lib/AppUI/AppUI.cpp": {
        "drop": [], "func": {},
        "token": {"0x101018": "uiHexBg()", "0xFFFFFF": "uiHexFg()", "0xFFB300": "uiHexBrand()",
                  "0x8888a0": "uiHexDim()"},
        "line": {},
    },
    "src/main.cpp": {
        "drop": [], "func": {},
        "token": {},
        "line": {50: ("#define DISP_W 320", "#define DISP_W UI_RES_W /* UiTheme 分辨率真源 */"),
                 51: ("#define DISP_H 170", "#define DISP_H UI_RES_H")},
    },
}


def migrate(rel, cfg):
    path = ROOT + "\\" + rel.replace("/", "\\")
    lines = open(path, encoding="utf-8").read().split("\n")
    n_drop = n_tok = n_line = 0
    out = []
    for i, ln in enumerate(lines, 1):
        # 1) 行级特例优先（精确匹配校验）
        if i in cfg["line"]:
            old, new = cfg["line"][i]
            if old not in ln:
                print("[ERR] %s:%d 行级校验失败：找不到 %r" % (rel, i, old))
                sys.exit(1)
            ln = ln.replace(old, new)
            n_line += 1
            out.append(ln)
            continue
        # 2) 宏定义行删除
        dropped = False
        for name in cfg["drop"]:
            if re.match(r"^#define\s+%s\b" % name, ln.strip()):
                dropped = True
                n_drop += 1
                break
        if dropped:
            continue
        # 3) token 替换（\b 边界）
        for old, new in cfg["token"].items():
            ln2 = re.sub(r"\b%s\b" % re.escape(old), new, ln)
            if ln2 != ln:
                n_tok += len(re.findall(r"\b%s\b" % re.escape(old), ln))
                ln = ln2
        out.append(ln)
    # 4) 插 include（首个 #include 后）
    for i, ln in enumerate(out):
        if ln.startswith("#include"):
            out.insert(i + 1, '#include "UiTheme.h"')
            break
    else:
        print("[ERR] %s 无 include 行可锚定" % rel)
        sys.exit(1)
    open(path, "w", encoding="utf-8", newline="").write("\n".join(out))
    print("%-42s drop=%d token=%d line=%d" % (rel, n_drop, n_tok, n_line))
    # token 零命中告警（映射表笔误探测）
    joined = "\n".join(out)
    for old in cfg["token"]:
        if not re.search(r"\b%s\b" % re.escape(old), joined):
            print("  [WARN] token %r 在 %s 零命中（确认是否笔误）" % (old, rel))


def main():
    for rel, cfg in FILES.items():
        migrate(rel, cfg)
    print("=== 迁移完成 ===")


if __name__ == "__main__":
    main()
