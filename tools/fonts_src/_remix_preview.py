# -*- coding: utf-8 -*-
"""Remix Icon signal-wifi 族预览：确认四态描边风格统一。"""
from PIL import Image, ImageFont, ImageDraw

f16 = ImageFont.truetype("remixicon.ttf", 16)
f32 = ImageFont.truetype("remixicon.ttf", 32)
CHARS = [
    (0xF12C, "sw-1-line"),   # 点+1弧
    (0xF12E, "sw-2-line"),   # 点+2弧
    (0xF130, "sw-3-line"),   # 点+3弧
    (0xF134, "sw-line"),     # 满格（点+4弧）
    (0xF136, "sw-off-line"), # 关
]

img = Image.new("RGB", (5 * 84 + 10, 150), (16, 16, 24))
d = ImageDraw.Draw(img)
for i, (cp, name) in enumerate(CHARS):
    x = 10 + i * 84
    d.text((x, 8), chr(cp), font=f16, fill=(255, 255, 255))
    d.text((x, 30), chr(cp), font=f32, fill=(120, 220, 160))
    d.text((x, 76), name, fill=(180, 180, 180))
    m = f16.getmask(chr(cp))
    if m.size[0]:
        tile = Image.frombytes("L", m.size, bytes(m))
        big = tile.resize((tile.width * 4, tile.height * 4), Image.NEAREST)
        rgb = Image.new("RGB", big.size, (16, 16, 24))
        px = rgb.load(); bp = big.load()
        for yy in range(big.height):
            for xx in range(big.width):
                v = bp[xx, yy]
                px[xx, yy] = (v, v, v)
        img.paste(rgb, (x, 90))
img.save("remix_wifi_preview.png")
print("saved remix_wifi_preview.png")
