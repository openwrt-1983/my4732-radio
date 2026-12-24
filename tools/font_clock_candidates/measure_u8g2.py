# -*- coding: utf-8 -*-
"""u8g2 候选字体度量：BDF 解析原生点阵度量，TTF 用 lv_font_conv 探针。

判据：「00:00:00」总宽 ≤73px（现状极限）；数字 bbox 高越高越好（现状 11px）。
"""
import io
import os
import re
import subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
FONTCONV = os.path.join(HERE, "..", "fontconv", "node_modules", "lv_font_conv", "lv_font_conv.js")

BDFS = ["profont17.bdf", "profont22.bdf", "profont29.bdf",
        "courB14.bdf", "courB18.bdf", "courB24.bdf",
        "freedoomr10r.bdf", "freedoomr25n.bdf", "7Segments_26x42.bdf"]

# TTF 探针字号
TTFS = {
    "Logisoso.ttf": [14, 16, 17, 18],
    "nokiafc22.ttf": [16, 18, 20, 22],
    "NokiaLargeBold.ttf": [14, 16, 18, 20],
    "maniac.ttf": [14, 16, 18, 20],
    "SonicMania.ttf": [14, 16, 18, 20],
    "TenFatGuys.ttf": [12, 14, 16, 18],
    "Dystopia.ttf": [14, 16, 18, 20],
}


def measure_bdf(path):
    """返回 (digits_adv_set, colon_adv, digit_max_h, bounding_h)。"""
    txt = io.open(path, encoding="utf-8", errors="replace").read()
    m = re.search(r"^FONTBOUNDINGBOX (\d+) (\d+)", txt, re.M)
    bb_w, bb_h = int(m.group(1)), int(m.group(2))
    cur = None
    dig_advs, dig_hs, colon_adv = [], [], 0
    for line in txt.splitlines():
        if line.startswith("STARTCHAR"):
            cur = line.split()[1]
        elif line.startswith("DWIDTH") and cur:
            adv = int(line.split()[1])
        elif line.startswith("BBX") and cur:
            p = line.split()
            w, h = int(p[1]), int(p[2])
            if cur in ("digitzero", "zero") or (cur and cur[-1].isdigit() and cur[0] in "dnz" ):
                pass
            # 通用法：ENCODING 决定归属，改用上下文记录
            cur_enc = getattr(measure_bdf, "_enc", None)
            cur = cur
        elif line.startswith("ENCODING"):
            enc = int(line.split()[1])
            measure_bdf._enc = enc
        elif line.startswith("ENDCHAR"):
            measure_bdf._enc = None
    # 上面的行内状态机太绕，重来：直接按块解析
    dig_advs, dig_hs, colon_adv = [], [], 0
    enc = None
    adv = 0
    for block in txt.split("ENDCHAR"):
        m_enc = re.search(r"ENCODING (\d+)", block)
        if not m_enc:
            continue
        enc = int(m_enc.group(1))
        m_adv = re.search(r"DWIDTH (\d+)", block)
        m_bbx = re.search(r"BBX (\d+) (\d+)", block)
        if not (m_adv and m_bbx):
            continue
        a = int(m_adv.group(1))
        h = int(m_bbx.group(2))
        if 48 <= enc <= 57:
            dig_advs.append(a)
            dig_hs.append(h)
        elif enc == 58:
            colon_adv = a
    if not dig_advs:
        return None
    return set(dig_advs), colon_adv, max(dig_hs), bb_h


def measure_ttf(path, sizes):
    out = []
    for sz in sizes:
        probe = os.path.join(HERE, "_probe.c")
        r = subprocess.run(["node", FONTCONV, "--font", os.path.join(HERE, path),
                            "--size", str(sz), "--bpp", "4", "--format", "lvgl",
                            "--no-compress", "--range", "0x30-0x3A", "-o", probe],
                           capture_output=True, text=True)
        if r.returncode != 0:
            out.append((sz, None, None, None))
            continue
        s = io.open(probe, encoding="utf-8").read()
        gt = s.index("lv_font_fmt_txt_glyph_dsc_t")
        advs = [int(m.group(1)) for m in re.finditer(r"\.adv_w = (\d+)", s[gt:])]
        bhs = [int(m.group(1)) for m in re.finditer(r"\.box_h = (\d+)", s[gt:])]
        lh = re.search(r"\.line_height = (\d+)", s).group(1)
        # range 0x30-0x3A：id0 reserved，id1..10 数字，id11 冒号
        out.append((sz, advs[1] / 16.0, advs[11] / 16.0, (max(bhs), int(lh))))
    return out


print("== BDF 点阵（原样尺寸，bpp=1 硬边）==")
for f in BDFS:
    p = os.path.join(HERE, f)
    if not os.path.exists(p) or os.path.getsize(p) < 1000:
        print("  %-22s 下载失败/缺失" % f)
        continue
    r = measure_bdf(p)
    if not r:
        print("  %-22s 解析失败" % f)
        continue
    advs, colon, dh, bh = r
    da = sorted(advs)[-1] if len(advs) == 1 else max(advs)
    eq = "全等宽" if len(advs) == 1 else "不等宽%s" % sorted(advs)
    total = 6 * da + 2 * colon
    ok = "OK " if total <= 73 else "OVER"
    print("  %s %-22s 数字adv=%dpx 冒号=%dpx 总宽=%dpx 数字高=%dpx 行框=%dpx (%s)"
          % (ok, f, da, colon, total, dh, bh, eq))

print("== TTF 探针 ==")
for f, sizes in TTFS.items():
    for sz, dadv, cadv, (dbh, lh) in measure_ttf(f, sizes):
        if dadv is None:
            print("  %-22s size=%d 转换失败" % (f, sz))
            continue
        total = 6 * dadv + 2 * cadv
        ok = "OK " if total <= 73 else "OVER"
        print("  %s %-22s size=%2d 数字adv=%.2f 冒号=%.2f 总宽=%.1fpx 数字高=%d 行高=%d"
              % (ok, f, sz, dadv, cadv, total, dbh, lh))
