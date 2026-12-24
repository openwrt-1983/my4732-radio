#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""中文字体字符集核对工具：扫描 src/ 与 lib/ 全部源码中的中文字符，
与 tools/gen_fonts.sh 的 CHARS 字符集比对，列出缺失字符。
用法：python tools/check_font_chars.py
（gen_fonts.sh 生成后自动调用；缺字时退出码 1）
"""
import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCAN_DIRS = [os.path.join(ROOT, "src"), os.path.join(ROOT, "lib")]
FONTS_SH = os.path.join(ROOT, "tools", "gen_fonts.sh")


def charset_from_fonts_sh():
    """返回 (CHARS 精选集, 仅14px宽集, 全字号符号集)。宽集（COMMON∪SYMBOL_14）仅喂
    14px（D.1 分级）；SYMBOL_CHARS 为 14+24 双份（2026-10-19 符号预置）"""
    text = io.open(FONTS_SH, encoding="utf-8").read()
    m = re.search(r'CHARS="([^"]+)"', text)
    if not m:
        print("[check_font] gen_fonts.sh 中未找到 CHARS 定义")
        sys.exit(2)
    wide = set()
    for var in ("COMMON_CHARS", "SYMBOL_CHARS_14"):
        m2 = re.search(r'%s="([^"]*)"' % var, text)
        if m2:
            wide |= set(m2.group(1))
    m3 = re.search(r'SYMBOL_CHARS="([^"]*)"', text)
    return set(m.group(1)), wide, (set(m3.group(1)) if m3 else set())


def strip_comments(text):
    """剥掉 // 行注释与 /* */ 块注释（保留字符串字面量；简化状态机，够用于中文扫描）"""
    out = []
    i, n = 0, len(text)
    state = "code"  # code / line_comment / block_comment / string / char
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if state == "code":
            if c == "/" and nxt == "/":
                state = "line_comment"
                i += 2
                continue
            if c == "/" and nxt == "*":
                state = "block_comment"
                i += 2
                continue
            if c == '"':
                state = "string"
                out.append(c)
                i += 1
                continue
            if c == "'":
                state = "char"
                out.append(c)
                i += 1
                continue
            out.append(c)
            i += 1
        elif state == "line_comment":
            if c == "\n":
                state = "code"
                out.append(c)
            i += 1
        elif state == "block_comment":
            if c == "*" and nxt == "/":
                state = "code"
                i += 2
                continue
            i += 1
        elif state == "string":
            out.append(c)
            if c == "\\":
                out.append(nxt)
                i += 2
                continue
            if c == '"':
                state = "code"
            i += 1
        else:  # char
            out.append(c)
            if c == "\\":
                out.append(nxt)
                i += 2
                continue
            if c == "'":
                state = "code"
            i += 1
    return "".join(out)


def scan_used_chars():
    used = {}  # char -> [file:line]
    for scan_dir in SCAN_DIRS:
        for base, _, files in os.walk(scan_dir):
            if "GFX-Library-for-Arduino" in base:
                continue  # 已弃用的本地备份库，非运行时代码
            if "AudioI2S" in base and os.sep + "src" + os.sep in base + os.sep:
                continue  # vendor 库源（Audio.cpp/Audio.h 上游基线）——注释字符不渲染，勿进字体集
            for name in files:
                if not name.endswith((".cpp", ".h", ".c")):
                    continue
                path = os.path.join(base, name)
                try:
                    text = io.open(path, encoding="utf-8").read()
                except UnicodeDecodeError:
                    continue
                code = strip_comments(text)
                for lineno, line in enumerate(code.splitlines(), 1):
                    for ch in line:
                        if ord(ch) > 0x7F:  # 全部非 ASCII：±（U+00B1）等拉丁符号
                            # 与 CJK 同样必须进字体集（montserrat 无这些字形）——
                            # 曾只扫 CJK 区漏检「±」致真机方块（信号工具 F.7）
                            used.setdefault(ch, []).append("%s:%d" % (name, lineno))
    return used


def verify_generated_coverage(charset_all):
    """生成后覆盖率核对（附录 I 护栏，来自互审 P1-3）：全字符集
    （CHARS∪COMMON∪SYMBOL∪SYMBOL_14）的每个字必须出现在 font_cn_16.c 的字形注释
    （/* U+XXXX）中。背景：lv_font_conv 对 TTF 缺字形（实测 simhei 个别扩展A）
    **静默跳过且 exit 0**——字并进了字表但没进字体，缺字永不消化（设备继续报、
    平台"库外待并"不归零）的死循环，只有本断言能拦。
    2026-11-03 字体归一：cn_14 已删，核对对象改为 cn_16（唯一含 SYMBOL_CHARS_14
    全集的最宽中文集）。"""
    path = os.path.join(ROOT, "src", "font_cn_16.c")
    if not os.path.isfile(path):
        print("[check_font] WARN：src/font_cn_16.c 不存在，跳过生成覆盖率核对（先跑 gen_fonts.sh）")
        return 0
    text = io.open(path, encoding="utf-8", errors="ignore").read()
    have = set(chr(int(h, 16)) for h in re.findall(r"/\* U\+([0-9A-Fa-f]{4,6})", text))
    missing = sorted(ch for ch in charset_all if ch not in have)
    if missing:
        print("[check_font] 生成覆盖率失败：%d 字在字表但不在 font_cn_16.c（TTF 无字形，"
              "lv_font_conv 已静默跳过）：%s" % (len(missing), "".join(missing)))
        print("[check_font] 处置：把这些字从 gen_fonts.sh 字表移除（并溯源 pull_missing_chars 的并入记录），"
              "否则设备将持续上报、闭环永不收敛")
        return 1
    print("[check_font] 生成覆盖率 OK：%d 字（全字符集并集）全部在 font_cn_16.c 字形内" % len(charset_all))
    return 0


def main():
    charset, wide14, sym = charset_from_fonts_sh()
    used = scan_used_chars()
    missing = sorted(ch for ch in used if ch not in charset)
    # 仅宽集覆盖（14px 可用，24/40px 方块）：告警不阻断（D.1 分级）
    common_only = sorted(ch for ch in used if ch in wide14 and ch not in charset)
    if "--fix" in sys.argv and missing:
        # 自动把缺字并入 CHARS（追加在末尾，保持原序）
        text = io.open(FONTS_SH, encoding="utf-8").read()
        m = re.search(r'CHARS="([^"]+)"', text)
        merged = m.group(1) + "".join(missing)
        text = text.replace(m.group(0), 'CHARS="%s"' % merged)
        io.open(FONTS_SH, "w", encoding="utf-8", newline="\n").write(text)
        print("[check_font] --fix：已自动并入 %d 字：%s" % (len(missing), "".join(missing)))
        print("[check_font] 请重新运行 gen_fonts.sh 生成字体")
        sys.exit(1)
    if missing:
        print("[check_font] 缺失 %d 字：%s" % (len(missing), "".join(missing)))
        for ch in missing:
            locs = ", ".join(used[ch][:3])
            print("  '%s'  ←  %s" % (ch, locs))
        print('[check_font] 请把以上字符追加进 tools/gen_fonts.sh 的 CHARS 后重新运行 gen_fonts.sh（或用 --fix 自动并入）')
        sys.exit(1)
    if common_only:
        print("[check_font] WARN：%d 字仅 16px 宽集覆盖（cn_22/cn_40 若用到须并入 CHARS）：%s" % (len(common_only), "".join(common_only)))
    if verify_generated_coverage(charset | wide14 | sym) != 0:
        sys.exit(1)
    print("[check_font] OK：%d 个 UI 用字全部在字体字符集内" % len(used))
    sys.exit(0)


if __name__ == "__main__":
    main()
