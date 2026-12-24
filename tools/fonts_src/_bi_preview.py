# -*- coding: utf-8 -*-
"""Bootstrap Icons wifi 族预览：白字暗底 16/32px 放大，确认描边弧线形态。"""
from PIL import Image, ImageFont, ImageDraw

f16 = ImageFont.truetype("bootstrap-icons.ttf", 16)
f32 = ImageFont.truetype("bootstrap-icons.ttf", 32)
CHARS = [(0xF619, "wifi-1"), (0xF61A, "wifi-2"), (0xF61C, "wifi"), (0xF603, "wifi-off")]

img = Image.new("RGB", (4 * 80 + 10, 130), (16, 16, 24))
d = ImageDraw.Draw(img)
for i, (cp, name) in enumerate(CHARS):
    x = 10 + i * 80
    d.text((x, 8), chr(cp), font=f16, fill=(255, 255, 255))
    d.text((x, 30), chr(cp), font=f32, fill=(120, 220, 160))
    d.text((x, 76), name, fill=(180, 180, 180))
    # 16px 原尺寸 4x 放大（模拟 LVGL 光栅）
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
img.save("bi_wifi_preview.png")
print("saved bi_wifi_preview.png")
