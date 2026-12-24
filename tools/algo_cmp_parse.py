#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 serial_g.log 按 trigger 'g' 分界解析两轮 autoscan 清单（离线，无需重跑）"""
import io

txt = io.open("tools/algo_cmp/serial_g.log", encoding="utf-8", errors="ignore").read()
lines = txt.splitlines()

# 找两次 g 触发（g1 官方 / g0 自研）
cut = []
for i, l in enumerate(lines):
    if "trigger 'g': 1" in l:
        cut.append(("g1", i))
    elif "trigger 'g': 0" in l:
        cut.append(("g0", i))
print("分界:", cut)

segs = []
for k, (tag, i) in enumerate(cut):
    j = cut[k + 1][1] if k + 1 < len(cut) else len(lines)
    segs.append((tag, lines[i:j]))

for tag, seg in segs:
    algo = "?"
    stores = []
    for l in seg:
        if "lib seek algo" in l:
            algo = "官方(芯片SEEK)"
        if "autoscan from band head" in l and algo == "?":
            algo = "自研(逐点)"
        if "autoscan store" in l:
            stores.append(l.split("autoscan store ")[1].strip())
    freqs = []
    for s in stores:
        try:
            freqs.append(int(s.split("=")[1].replace("kHz", "").strip()))
        except Exception:
            pass
    print("\n== %s == 算法=%s 存台=%d" % (tag, algo, len(freqs)))
    for f in sorted(freqs):
        print("    %d kHz" % f)
    if tag == "g1":
        a1, f1 = algo, sorted(freqs)
    else:
        a2, f2 = algo, sorted(freqs)

print("\n===== 对比 =====")
print("官方(%s): %d 台 %s" % (a1, len(f1), f1))
print("自研(%s): %d 台 %s" % (a2, len(f2), f2))
print("共有:", sorted(set(f1) & set(f2)))
print("仅官方:", sorted(set(f1) - set(f2)))
print("仅自研:", sorted(set(f2) - set(f1)))
