#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""VHF 官方 vs 自研 autoscan 对比 v3（'g' 钩子直调 API，零 UI 导航）"""
import os, time, serial

PORT = "COM38"
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "algo_cmp")
os.makedirs(OUT, exist_ok=True)

ser = serial.Serial(PORT, 115200, timeout=1)
log = bytearray()

def drain(t=0.6):
    time.sleep(t)
    d = ser.read(65536)
    if d:
        log.extend(d)

def g(code, wait=2.0):
    ser.write(("g" + code).encode())
    drain(wait)

def seg_text(since):
    return bytes(log[since:]).decode("utf-8", "ignore")

def wait_end(since, timeout=200):
    t0 = time.time()
    while time.time() - t0 < timeout:
        drain(0.8)
        t = seg_text(since)
        if "seek end(round)" in t or "seek end(stop)" in t:
            return True
    return False

print("== 归位进收音机页 ==")
time.sleep(8)
ser.write(b"H"); drain(1.5)
ser.write(b"A1"); drain(3.0)

print("== Round1: 官方算法 autoscan ==")
m1 = len(log)
g("1", 2.5)
ok1 = wait_end(m1)
drain(2)
print("  完成=%s" % ok1)

print("== Round2: 自研算法 autoscan ==")
m2 = len(log)
g("0", 2.5)
ok2 = wait_end(m2)
drain(2)
print("  完成=%s" % ok2)

ser.close()
txt = bytes(log).decode("utf-8", "ignore")
with open(os.path.join(OUT, "serial_g.log"), "w", encoding="utf-8") as f:
    f.write(txt)

seg1 = txt[m1:] if m1 < len(txt) else ""
seg2 = txt[m2:] if m2 < len(txt) else ""

def parse(tag, seg):
    algo = "?"
    stores = []
    for l in seg.splitlines():
        if "lib seek algo" in l:
            algo = "官方(芯片SEEK)"
        if "autoscan from band head" in l and algo == "?":
            algo = "自研(逐点)"
        if "autoscan store" in l:
            stores.append(l.split("autoscan store ")[1].strip())
    print("== %s == 算法=%s 存台=%d" % (tag, algo, len(stores)))
    for s in stores:
        print("    ", s)
    return algo, stores

a1, l1 = parse("Round1 官方", seg1)
a2, l2 = parse("Round2 自研", seg2)

def freqs(lst):
    out = []
    for s in lst:
        try:
            out.append(int(s.split("=")[1].replace("kHz", "").strip()))
        except Exception:
            pass
    return sorted(out)

f1, f2 = freqs(l1), freqs(l2)
print("\n===== 对比 =====")
print("官方: %d 台 %s" % (len(f1), f1))
print("自研: %d 台 %s" % (len(f2), f2))
print("共有:", sorted(set(f1) & set(f2)))
print("仅官方:", sorted(set(f1) - set(f2)))
print("仅自研:", sorted(set(f2) - set(f1)))
