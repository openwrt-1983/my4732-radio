#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""第二轮参考图关键区域裁片放大"""
from PIL import Image

M = r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b'
P101 = M + r'\image-7679cf6cd81fd9546c0d3216bb6af2c3.png'
P1566 = M + r'\image-794ebf147dcb95a56a5efb82d12af92b.png'
P9450 = M + r'\image-0fdc2208f68ad3fe075e0f7035000066.png'

def crop2x(src, box, out, scale=3):
    im = Image.open(src).convert('RGB').crop(box)
    im = im.resize((im.width * scale, im.height * scale), Image.LANCZOS)
    im.save(out)
    print(out, im.size)

# 101.40 顶栏全宽
crop2x(P101, (0, 15, 588, 82), 'tools/r2_top101.png', 2)
# 101.40 右列信息块
crop2x(P101, (395, 80, 588, 250), 'tools/r2_info101.png', 3)
# 94.50 电池块特写（右端）
crop2x(P9450, (320, 18, 410, 60), 'tools/r2_batt9450.png', 5)
# 101.40 电池块特写（右端）
crop2x(P101, (480, 15, 588, 82), 'tools/r2_batt101.png', 4)
# 94.50 立体声图标特写
crop2x(P9450, (290, 85, 370, 165), 'tools/r2_stereo9450.png', 5)
# 101.40 MHZ 单位与频率尾部
crop2x(P101, (330, 90, 480, 175), 'tools/r2_mhz101.png', 4)
# 1566 信息块
crop2x(P1566, (290, 55, 424, 185), 'tools/r2_info1566.png', 4)
# 101.40 刻度尺全宽
crop2x(P101, (0, 240, 588, 317), 'tools/r2_scale101.png', 2)
