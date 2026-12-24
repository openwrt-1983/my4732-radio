# -*- coding: utf-8 -*-
"""顶栏字体选型会话内对比页生成（v2：u8g2 系新档为主体，上一轮 TTF 档折叠）。"""
import base64
import io
import os
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
SHOTS = os.path.join(HERE, "shots")    # 第一轮（现状对照 + A~F）
SHOTS2 = os.path.join(HERE, "shots2")  # 第二轮（u8g2 系 L/D/S 档）
VISDIR = r"C:\Users\ieomk\.zcode\v2\visualizations\f807e309b45c7105b073aa755206db57b43fffebdfa1ecb63f8d0f97a0afbfdc"
OUT = os.path.join(VISDIR, "clock-font-picker.html")

# (档名, shots目录, 标签, 规格说明, 角标)
NEW_TIERS = [
    ("0_current",       SHOTS,  "0 · 现状对照", "Bahnschrift 16px · 数字高 11px", ""),
    ("L20_logisoso20",  SHOTS2, "L1 · Logisoso 20px", "数字高 15px（+36%）· 总宽 64px", ""),
    ("L22_logisoso22",  SHOTS2, "L2 · Logisoso 22px", "数字高 17px（+55%）· 总宽 71px", "★ 推荐"),
    ("L24_logisoso24",  SHOTS2, "L3 · Logisoso 24px 冒号3px", "数字高 18px（+64%）· 总宽 71px", "极限档"),
    ("D24_dystopia24",  SHOTS2, "D1 · Dystopia 24px", "数字高 16px（+45%）· 总宽 63px", ""),
    ("D28_dystopia28",  SHOTS2, "D2 · Dystopia 28px", "数字高 18px（+64%）· 总宽 72px", "极限档"),
    ("S22_sonicmania22", SHOTS2, "S1 · Sonic Mania 22px 数字拉齐", "数字高 14px（+27%）· 总宽 66px", "像素游戏风"),
]
OLD_TIERS = [
    ("A_mplus18",       "A · M PLUS 1 Code 18px", "数字高 14px · 纯等宽"),
    ("B_mplus20_col",   "B · M PLUS 1 Code 20px", "数字高 15px · 冒号收窄"),
    ("C_ubuntu20_col",  "C · Ubuntu Mono 20px", "数字高 13px · 冒号收窄"),
    ("D_ubuntu18",      "D · Ubuntu Mono 18px", "数字高 12px · 纯等宽"),
    ("E_inconsolata18", "E · Inconsolata 18px", "数字高 12px · 纯等宽"),
    ("F_sharetech17",   "F · Share Tech Mono 17px", "数字高 13px · 冒号收窄"),
]


def b64img(path, crop=None, scale=1):
    im = Image.open(path)
    if crop:
        im = im.crop(crop)
    if scale > 1:
        im = im.resize((im.width * scale, im.height * scale), Image.NEAREST)
    buf = io.BytesIO()
    im.save(buf, "PNG", optimize=True)
    return "data:image/png;base64," + base64.b64encode(buf.getvalue()).decode()


def tier_row(tier, shots_dir, name, spec, star):
    star_html = '<span class="star">%s</span>' % star if star else ""
    return (
        '<section class="tier">'
        '<h3>%s%s<span class="spec">%s</span></h3>'
        '<div class="bars">'
        '<figure><img src="%s" alt="%s FM 顶栏" class="pix"><figcaption>FM 顶栏</figcaption></figure>'
        '<figure><img src="%s" alt="%s 网收顶栏" class="pix"><figcaption>网收顶栏</figcaption></figure>'
        '</div></section>'
        % (name, star_html, spec,
           b64img(os.path.join(shots_dir, "%s_fm.png" % tier), (112, 0, 206, 26), 3), name,
           b64img(os.path.join(shots_dir, "%s_net.png" % tier), (112, 0, 206, 26), 3), name)
    )


rows = [tier_row(*t) for t in NEW_TIERS]
old_rows = [tier_row(t, SHOTS, name, spec, "") for t, name, spec in OLD_TIERS]

fulls = []
for tier, _, name, spec, star in NEW_TIERS:
    if tier == "0_current":
        d = SHOTS
    else:
        d = SHOTS2
    fulls.append(
        '<div class="fullrow"><h4>%s</h4>'
        '<img src="%s" alt="%s FM 整屏" class="pix fullimg">'
        '<img src="%s" alt="%s 网收整屏" class="pix fullimg"></div>'
        % (name, b64img(os.path.join(d, "%s_fm.png" % tier)), name,
           b64img(os.path.join(d, "%s_net.png" % tier)), name)
    )

html = (
    '<div id="clock-font-picker">'
    '<p class="hint">时钟块保持 78×22 原位原大，仅换块内字体。本轮候选取自 u8g2 字体家族的矢量源'
    '（u8g2 点阵时钟字体即从这些 TTF 转出，含单片机圈经典的 logisoso 时钟）；'
    'Logisoso / Dystopia 天生「数字等宽 + 冒号窄」，冒号占位压缩换来数字更大。'
    '全部档位总宽 ≤73px（=现状极限，不挤占右侧 WiFi 块）。</p>'
    + "".join(rows)
    + '<details><summary>上一轮 TrueType 等宽系候选（6 档）</summary>' + "".join(old_rows) + '</details>'
    + '<details><summary>展开查看本轮整屏截图（14 张）</summary>' + "".join(fulls) + '</details>'
    '</div>'
    '<style>'
    '#clock-font-picker{display:flex;flex-direction:column;gap:20px;font-size:var(--font-size-base)}'
    '#clock-font-picker .hint{color:var(--muted-foreground);margin:0}'
    '#clock-font-picker .tier{margin:0}'
    '#clock-font-picker h3{margin:0 0 6px}'
    '#clock-font-picker h3 .spec{font-weight:400;color:var(--muted-foreground);margin-left:10px}'
    '#clock-font-picker h3 .star{color:var(--yellow);margin-left:8px}'
    '#clock-font-picker .bars{display:flex;gap:16px;flex-wrap:wrap}'
    '#clock-font-picker figure{margin:0}'
    '#clock-font-picker figcaption{color:var(--muted-foreground);margin-top:2px}'
    '#clock-font-picker img.pix{image-rendering:pixelated;border:1px solid var(--border);border-radius:4px;display:block;max-width:100%;height:auto}'
    '#clock-font-picker details{margin-top:4px}'
    '#clock-font-picker details summary{cursor:pointer;color:var(--muted-foreground)}'
    '#clock-font-picker .fullrow{margin:14px 0 0}'
    '#clock-font-picker .fullrow h4{margin:0 0 4px;font-weight:500}'
    '#clock-font-picker .fullimg{display:inline-block;vertical-align:top;margin-right:12px}'
    '</style>'
)

os.makedirs(VISDIR, exist_ok=True)
with io.open(OUT, "w", encoding="utf-8") as f:
    f.write(html)
print("written:", OUT, "%.0f KB" % (os.path.getsize(OUT) / 1024))
