#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""裁剪放大参考效果图，便于逐区域像素对比"""
from PIL import Image

REF = r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b\image-0fdc2208f68ad3fe075e0f7035000066.png'
ref = Image.open(REF).convert('RGB')
w, h = ref.size
print('ref size:', w, h)

# 顶栏
top = ref.crop((0, 0, w, int(h * 0.32)))
top = top.resize((w * 2, top.size[1] * 2), Image.LANCZOS)
top.save('tools/ref_top.png')

# 右侧信息块
right = ref.crop((int(w * 0.66), int(h * 0.22), w, int(h * 0.92)))
right = right.resize((right.size[0] * 3, right.size[1] * 3), Image.LANCZOS)
right.save('tools/ref_right.png')

# 刻度尺
bot = ref.crop((0, int(h * 0.70), w, h))
bot = bot.resize((w * 2, bot.size[1] * 2), Image.LANCZOS)
bot.save('tools/ref_bottom.png')

# 频率主区
mid = ref.crop((0, int(h * 0.22), int(w * 0.70), int(h * 0.85)))
mid = mid.resize((mid.size[0] * 2, mid.size[1] * 2), Image.LANCZOS)
mid.save('tools/ref_mid.png')
print('done')
