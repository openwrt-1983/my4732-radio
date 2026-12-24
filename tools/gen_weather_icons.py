#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""天气图标生成：Meteocons SVG（官方 npm 包 @meteocons/svg-static 0.1.0，MIT）
→ 自写极简光栅化器（PIL+numpy，4x 超采样）→ RGBA PNG → LVGLImage.py 转 C 数组

SVG 方言（已对目标图标全集探明，超出方言的元素会报错而非静默画错）：
  - 路径仅绝对命令 M/L/C/H/V/Z；fill-rule 仅 evenodd（缺省按 nonzero 处理）
  - transform 仅 translate(x,y)；clipPath 内仅 rect；mask 为 alpha 型（有绘制=可见）
  - 描边仅线段+圆头（stroke-linecap:round）；circle 支持 fill 或 stroke
源与产物：
  源 SVG  tools/weather_icons_src/pkg/package/{flat,line}/<name>.svg（npm tarball 解包）
  中间 PNG tools/weather_icons_src/png/<style>_<name>_{44,16}.png（模拟器/预览用）
  C 数组  lib/WeatherUI/icons/wx_<style>_<size>_<name>.c（生成物勿手改）
  表头    lib/WeatherUI/weather_icons.h / .c（图标枚举→描述符查表）
重新生成：python tools/gen_weather_icons.py [--style flat|line|both]
"""
import math
import os
import re
import subprocess
import sys

from PIL import Image, ImageChops, ImageDraw

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
SRC = os.path.join(ROOT, "tools", "weather_icons_src", "pkg", "package")
PNG_DIR = os.path.join(ROOT, "tools", "weather_icons_src", "png")
OUT_DIR = os.path.join(ROOT, "lib", "WeatherUI", "icons")
LVGL_IMG = os.path.join(ROOT, ".pio", "libdeps", "lilygo-t-display-s3", "lvgl", "scripts", "LVGLImage.py")
NS = "{http://www.w3.org/2000/svg}"
VB = 128          # Meteocons viewBox
SS = 4            # 超采样倍数（渲染 512 再 LANCZOS 缩小）
SIZES = {"44": 44, "16": 16}
CBEZ = 12         # 三次贝塞尔展平段数

# 图标集（itboy 中文类型 → Meteocons 名；WMO code 映射见 lib/Weather/WeatherParse）
ICONS = [
    "clear-day", "clear-night", "partly-cloudy-day", "partly-cloudy-night",
    "cloudy", "rain", "extreme-rain", "thunderstorms",
    "snow", "extreme-snow", "sleet", "fog",
    "mist", "haze", "dust", "not-available",
]

# C 符号用的简名（去连字符，night/day 保留）
def cname(name):
    return name.replace("-", "_")

# ---------------- SVG 解析与光栅化 ----------------

def parse_path(d):
    """绝对命令 M/L/C/H/V/Z → 子路径列表 [[(x,y),...], ...]"""
    toks = re.findall(r"([MLCHVZmlchvz])|(-?\d*\.?\d+(?:[eE][-+]?\d+)?)", d)
    cmds = []
    cur = None
    for ch, num in toks:
        if ch:
            cmds.append([ch, []])
        else:
            if not cmds:
                raise ValueError("路径数字出现在命令前: " + d[:40])
            cmds[-1][1].append(float(num))
    subs, cur_sub, start = [], [], None
    cx = cy = 0.0
    for ch, nums in cmds:
        if ch == "M":
            if cur_sub:
                subs.append(cur_sub)
            cx, cy = nums[0], nums[1]
            for i in range(2, len(nums), 2):  # 隐式 L
                nx, ny = nums[i], nums[i + 1]
                cur_sub.append((cx, cy))
                cx, cy = nx, ny
            cur_sub = [(cx, cy)]
            start = (cx, cy)
        elif ch == "L":
            it = iter(nums)
            for nx, ny in zip(it, it):
                cur_sub.append((cx, cy))
                cx, cy = nx, ny
            cur_sub.append((cx, cy))
        elif ch == "C":
            for i in range(0, len(nums), 6):
                x1, y1, x2, y2, x3, y3 = nums[i:i + 6]
                for k in range(1, CBEZ + 1):
                    t = k / CBEZ
                    mt = 1 - t
                    bx = mt ** 3 * cx + 3 * mt ** 2 * t * x1 + 3 * mt * t ** 2 * x2 + t ** 3 * x3
                    by = mt ** 3 * cy + 3 * mt ** 2 * t * y1 + 3 * mt * t ** 2 * y2 + t ** 3 * y3
                    cur_sub.append((bx, by))
                cx, cy = x3, y3
        elif ch == "H":
            for nx in nums:
                cur_sub.append((cx, cy))
                cx = nx
            cur_sub.append((cx, cy))
        elif ch == "V":
            for ny in nums:
                cur_sub.append((cx, cy))
                cy = ny
            cur_sub.append((cx, cy))
        elif ch == "Z":
            if cur_sub:
                if start and cur_sub[-1] != start:
                    cur_sub.append(start)
                subs.append(cur_sub)
            cur_sub, start = [], None
        else:
            raise ValueError("不支持的路径命令 " + ch)
    if cur_sub:
        subs.append(cur_sub)
    return [s for s in subs if len(s) >= 2]


def circle_poly(cx, cy, r, n=48):
    return [(cx + r * math.cos(2 * math.pi * i / n), cy + r * math.sin(2 * math.pi * i / n))
            for i in range(n)]


def stroke_shapes(subpaths, w):
    """折线圆头描边 → 多边形集（外接矩形+端点圆），重叠区域必须 OR 合并"""
    out = []
    hw = w / 2
    for sub in subpaths:
        for (x1, y1), (x2, y2) in zip(sub, sub[1:]):
            dx, dy = x2 - x1, y2 - y1
            L = math.hypot(dx, dy)
            if L < 1e-9:
                continue
            nx, ny = -dy / L * hw, dx / L * hw
            out.append([(x1 + nx, y1 + ny), (x2 + nx, y2 + ny), (x2 - nx, y2 - ny), (x1 - nx, y1 - ny)])
            out.append(circle_poly(x1, y1, hw))
            out.append(circle_poly(x2, y2, hw))
    return out


def paint(polys, evenodd, size):
    """多边形集 → '1' 位图。evenodd 用 XOR（奇偶穿越恰为可见），nonzero/描边用 OR"""
    im = Image.new("1", (size, size), 0)
    if evenodd:
        for p in polys:
            tmp = Image.new("1", (size, size), 0)
            ImageDraw.Draw(tmp).polygon(p, fill=1)
            im = ImageChops.logical_xor(im, tmp)
    else:
        d = ImageDraw.Draw(im)
        for p in polys:
            d.polygon(p, fill=1)
    return im


def hex_rgb(c):
    c = c.strip()
    if c.startswith("#") and len(c) == 7:
        return tuple(int(c[i:i + 2], 16) for i in (1, 3, 5))
    raise ValueError("不支持的色值 " + c)


class Raster:
    """把 SVG 元素树渲染为 RGBA 图（size×size，坐标基于 128 viewBox 等比放大）"""

    def __init__(self, size):
        self.k = size / VB
        self.size = size

    def tp(self, pts, off):
        k = self.k
        return [(round((x + off[0]) * k), round((y + off[1]) * k)) for x, y in pts]

    def shape_img(self, polys, evenodd, color, opacity, off):
        mask = paint([self.tp(p, off) for p in polys], evenodd, self.size).convert("L")
        if opacity < 1:
            mask = mask.point(lambda v: int(v * opacity))
        img = Image.new("RGBA", (self.size, self.size), color + (0,))
        img.putalpha(mask)
        return img

    def render_node(self, node, defs, off):
        tag = node.tag.replace(NS, "")
        if tag in ("defs", "clipPath", "mask"):
            return None
        out = Image.new("RGBA", (self.size, self.size), (0, 0, 0, 0))
        if tag == "svg":
            for ch in node:
                im = self.render_node(ch, defs, off)
                if im:
                    out = Image.alpha_composite(out, im)
            return out
        if tag == "g":
            tr = node.get("transform", "")
            m = re.match(r"translate\(\s*([-0-9.]+)[ ,]+([-0-9.]+)\s*\)", tr)
            goff = (off[0] + float(m.group(1)), off[1] + float(m.group(2))) if m else off
            for ch in node:
                im = self.render_node(ch, defs, goff)
                if im:
                    out = Image.alpha_composite(out, im)
            mk = node.get("mask")
            if mk:
                out = self.apply_mask(out, defs[mk.strip("url(#)")], off)
            cp = node.get("clip-path")
            if cp:
                out = self.apply_clip(out, defs[cp.strip("url(#)")], off)
            return out
        fill = node.get("fill")
        opacity = float(node.get("fill-opacity", 1))
        stroke = node.get("stroke")
        sw = float(node.get("stroke-width", 4))
        if tag == "path":
            subs = parse_path(node.get("d"))
            evenodd = node.get("fill-rule") == "evenodd"
            if fill and fill != "none":
                out = Image.alpha_composite(out, self.shape_img(subs, evenodd, hex_rgb(fill), opacity, off))
            if stroke and stroke != "none":
                sp = stroke_shapes(subs, sw)
                out = Image.alpha_composite(out, self.shape_img(sp, False, hex_rgb(stroke), opacity, off))
            return out
        if tag == "circle":
            cx, cy, r = (float(node.get(a)) for a in ("cx", "cy", "r"))
            if fill and fill != "none":
                out = Image.alpha_composite(out, self.shape_img([circle_poly(cx, cy, r)], False, hex_rgb(fill), opacity, off))
            if stroke and stroke != "none":
                ann = [circle_poly(cx, cy, r + sw / 2), circle_poly(cx, cy, r - sw / 2)]
                out = Image.alpha_composite(out, self.shape_img(ann, True, hex_rgb(stroke), opacity, off))
            return out
        raise ValueError("不支持的元素 " + tag)

    def apply_mask(self, img, mask_node, off):
        """alpha 型遮罩：有绘制=可见。把 mask 子树当纯几何处理（颜色无关）"""
        polys = []
        stack = [(mask_node, off)]
        while stack:
            n, o = stack.pop()
            tr = n.get("transform", "")
            m = re.match(r"translate\(\s*([-0-9.]+)[ ,]+([-0-9.]+)\s*\)", tr)
            if m:
                o = (o[0] + float(m.group(1)), o[1] + float(m.group(2)))
            tag = n.tag.replace(NS, "")
            if tag == "path":
                evenodd = n.get("fill-rule") == "evenodd"
                polys.append((parse_path(n.get("d")), evenodd, o))
            elif tag == "circle":
                cx, cy, r = (float(n.get(a)) for a in ("cx", "cy", "r"))
                polys.append(([circle_poly(cx, cy, r)], False, o))
            for ch in n:
                stack.append((ch, o))
        m = Image.new("1", (self.size, self.size), 0)
        for ps, ee, o in polys:
            m = ImageChops.logical_or(m, paint(self.offset_polys(ps, o), ee, self.size))
        a = img.getchannel("A")
        a = ImageChops.multiply(a, m.convert("L"))
        img = img.copy()
        img.putalpha(a)
        return img

    def offset_polys(self, polys, off):
        """子路径列表整体平移缩放（遮罩/裁剪几何用）"""
        k = self.k
        return [[(round((x + off[0]) * k), round((y + off[1]) * k)) for x, y in p] for p in polys]

    def apply_clip(self, img, clip_node, off):
        rects = clip_node.findall(NS + "rect")
        if not rects or len(rects) != 1:
            raise ValueError("clipPath 仅支持单 rect")
        r = rects[0]
        x, y = float(r.get("x", 0)) + off[0], float(r.get("y", 0)) + off[1]
        w, h = float(r.get("width")), float(r.get("height"))
        box = (round(x * self.k), round(y * self.k), round((x + w) * self.k), round((y + h) * self.k))
        if (x, y, w, h) == (0, 0, VB, VB):
            return img  # 全画布裁剪=无操作（源文件常见）
        region = img.crop(box)
        out = Image.new("RGBA", img.size, (0, 0, 0, 0))
        out.paste(region, box[:2])
        return out


def collect_defs(root):
    defs = {}
    for el in root.iter():
        i = el.get("id")
        if i and el.tag.replace(NS, "") in ("clipPath", "mask"):
            defs[i] = el
    return defs


def render_svg(path, style):
    import xml.etree.ElementTree as ET
    tree = ET.parse(path)
    root = tree.getroot()
    r = Raster(VB * SS)
    img = r.render_node(root, collect_defs(root), (0, 0))
    bg = Image.new("RGBA", img.size, (0, 0, 0, 0))
    final = Image.alpha_composite(bg, img)
    return final


# ---------------- 主流程 ----------------

def main():
    styles = ["flat", "line"]
    if "--style" in sys.argv:
        arg = sys.argv[sys.argv.index("--style") + 1]
        styles = [arg]
    os.makedirs(PNG_DIR, exist_ok=True)
    os.makedirs(OUT_DIR, exist_ok=True)
    made = []
    for style in styles:
        for name in ICONS:
            svg = os.path.join(SRC, style, name + ".svg")
            if not os.path.isfile(svg):
                print("[WARN] 缺源", svg)
                continue
            big = render_svg(svg, style)
            for tag, px in SIZES.items():
                im = big.resize((px, px), Image.LANCZOS)
                png = os.path.join(PNG_DIR, "%s_%s_%s.png" % (style, cname(name), tag))
                im.save(png)
                if style == "flat":  # 固件先只装 flat（line 留作模拟器对比素材）
                    sym = "wx_%s_%s" % (tag, cname(name))
                    r = subprocess.run(
                        [sys.executable, LVGL_IMG, "--ofmt", "C", "--cf", "RGB565A8",
                         "--name", sym, "-o", OUT_DIR, png],
                        capture_output=True, text=True)
                    if r.returncode != 0:
                        print("[ERR]", name, r.stdout[-200:], r.stderr[-200:])
                        sys.exit(1)
                    made.append(sym)
    print("[OK] 生成 C 图标 %d 个 → %s" % (len(made), OUT_DIR))
    print("[OK] 预览 PNG → %s（flat 与 line 两风格均含）" % PNG_DIR)


if __name__ == "__main__":
    main()
