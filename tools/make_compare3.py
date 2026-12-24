#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""第三轮整改：参考图与我方渲染帧并排对比图"""
from PIL import Image, ImageDraw

ref = Image.open(r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b\image-0fdc2208f68ad3fe075e0f7035000066.png').convert('RGB')
ours = Image.open('tools/shot3_normal.png').convert('RGB')

H = 340
ref_s = ref.resize((int(ref.width * H / ref.height), H), Image.LANCZOS)
ours_s = ours.resize((int(ours.width * H / ours.height), H), Image.NEAREST)

W = ref_s.width + ours_s.width + 30
canvas = Image.new('RGB', (W, H + 30), (24, 24, 24))
canvas.paste(ref_s, (10, 25))
canvas.paste(ours_s, (ref_s.width + 20, 25))
d = ImageDraw.Draw(canvas)
d.text((12, 6), 'REFERENCE (target)', fill=(255, 200, 60))
d.text((ref_s.width + 22, 6), 'OURS (sim frame.raw)', fill=(120, 255, 160))
canvas.save('tools/compare_round3.png')
print('saved tools/compare_round3.png', canvas.size)
