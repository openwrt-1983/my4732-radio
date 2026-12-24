#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""参照图频率区亮度分层：分离亮段（数字笔画）与暗段/辉光，
验证"残余密度差主体是暗段设计差"论断，并给出应达到的亮段密度。"""
import sys
from PIL import Image

ref = Image.open(sys.argv[1]).convert("RGB").resize((320, 170))
ours = Image.open("tools/screen_final.png").convert("RGB")

# 频率区（避开右侧信息块 x<230、避开单位区外）
BOX = (0, 30, 230, 100)


def layers(im, box):
    px = im.load()
    bright = mid = dim = 0
    for y in range(box[1], box[3]):
        for x in range(box[0], box[2]):
            r, g, b = px[x, y]
            v = max(r, g, b)
            if v > 120:
                bright += 1
            elif v > 60:
                mid += 1
            elif v > 25:
                dim += 1
    return bright, mid, dim


rb, rm, rd = layers(ref, BOX)
ob, om, od = layers(ours, BOX)
print("参照图频率区: 亮段(>120)=%d 中间(60-120)=%d 暗(25-60)=%d 合计=%d" % (rb, rm, rd, rb + rm + rd))
print("我方真实渲染: 亮段=%d 中间=%d 暗=%d 合计=%d" % (ob, om, od, ob + om + od))
print("亮段比: 参照 %d vs 我方 %d (%.0f%%)" % (rb, ob, ob * 100.0 / rb if rb else 0))
print("论断验证: %s" % (
    "成立——参照亮段≈我方（差距主体是暗段/辉光层）" if ob * 100.0 / rb > 60
    else "不成立——参照亮段仍显著更高，笔画还需加重（目标≈%d）" % rb))
