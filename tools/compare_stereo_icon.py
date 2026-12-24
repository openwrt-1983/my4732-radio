#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""立体声图标 vs 参考 同尺度对照（6x）"""
from PIL import Image

ref = Image.open('tools/r2_stereo2.png').convert('RGB')
# 参考裁片 5x of 80x80 photo；图标弧组在原照片约 y88-112(24px) → 屏幕 ≈19px 高
# 裁出参考图标区（5x 裁片内 y10-140, x25-255）
ref_icon = ref.crop((25, 10, 255, 140))
ref_icon = ref_icon.resize((38 * 6, 22 * 6), Image.LANCZOS)

ours = Image.open('tools/icons/stereo_icon.png').convert('RGBA')
bg = Image.new('RGB', ours.size, (0, 0, 0))
bg.paste(ours, (0, 0), ours)
ours_big = bg.resize((ours.width * 6, ours.height * 6), Image.NEAREST)

W = 8 + ref_icon.width + 16 + ours_big.width + 8
H = max(ref_icon.height, ours_big.height) + 16
sheet = Image.new('RGB', (W, H), (10, 20, 26))
sheet.paste(ref_icon, (8, 8))
sheet.paste(ours_big, (8 + ref_icon.width + 16, 8))
sheet.save('tools/icons/stereo_compare.png')
print('saved tools/icons/stereo_compare.png（左参考 右 ours 6x）')
