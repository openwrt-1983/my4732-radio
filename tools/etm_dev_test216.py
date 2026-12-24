#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ETM 2.23.216 真机专项（波形图/键绑定/标题栏；串口 'z' 批量拨轮 + 'k' 物理键注入 + 'P' 抓屏）
T1 波形生长中 / T2 扫完列表 / T3 键1切波形全景+台标 / T4 旋转平移窗口 / T5 键2清空空态
T6 键3重扫 / T7 键4长按返回"""
import os, sys, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
PORT = "COM38"
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "etm_dev216")
os.makedirs(OUT, exist_ok=True)

ser = serial.Serial(PORT, 115200, timeout=1)
log = bytearray()

def drain(t=0.5):
    time.sleep(t)
    d = ser.read(16384)
    if d:
        log.extend(d)
    return d

def z(cmd, wait=0.8):
    ser.write(("z" + cmd + "\n").encode())
    drain(wait)

def k(key, g=0, wait=1.0):
    ser.write(("k%d%d\n" % (key, g)).encode())
    drain(wait)

def snap(name, settle=1.0):
    time.sleep(settle)
    drain(0.3)
    ser.write(b"P")
    search_from = max(0, len(log) - 4096)
    payload = None
    t0 = time.time()
    while time.time() - t0 < 14:
        d = ser.read(16384)
        if d:
            log.extend(d)
        i = log.find(HDR, search_from)
        if i >= 0 and len(log) >= i + 8 + N:
            ln = int.from_bytes(log[i + 4:i + 8], "little")
            if ln == N:
                payload = bytes(log[i + 8:i + 8 + N])
                break
    path = os.path.join(OUT, name + ".png")
    if payload:
        im = Image.new("RGB", (W, H))
        px = im.load()
        for y in range(H):
            for x in range(W):
                i = (y * W + x) * 2
                p = payload[i] | (payload[i + 1] << 8)
                px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
        im.save(path)
        print("[T] %-22s OK" % name)
        return True
    print("[T] %-22s FAIL(无帧)" % name)
    return False

steps = []
print("== 等待开机落位 ==")
time.sleep(12)
ser.write(b"H")
drain(1.5)
ser.write(b"A1")
drain(2.5)

print("== T1 进 ETM（r17c）→ 波形生长中 ==")
z("r17c", 0.5)
steps.append(("T1_wave_grow", snap("T1_wave_grow", settle=2.0)))

print("== T2 等 VHF 扫完（~26s）自动进列表 ==")
time.sleep(30)
drain(1.0)
steps.append(("T2_list", snap("T2_list")))

print("== T3 键1 切波形（全景+台标） ==")
k(1, 0, 1.5)
steps.append(("T3_wave_full", snap("T3_wave_full")))

print("== T4 旋转平移窗口（DOWN×3=30 格） ==")
z("ddd", 1.0)
steps.append(("T4_wave_pan", snap("T4_wave_pan")))

print("== T5 键2 清空 → 空态 0台 ==")
k(1, 0, 1.0)   # 先切回列表（清空在列表/波形都可，但列表空态直观）
k(2, 0, 1.5)
steps.append(("T5_cleared", snap("T5_cleared")))

print("== T6 键3 重扫 → 波形态再生长 ==")
k(3, 0, 1.0)
steps.append(("T6_rescan", snap("T6_rescan", settle=2.0)))

print("== T7 键4 长按返回（'z' 的 l=DIAL_LONG_PRESS） ==")
z("l", 1.5)
steps.append(("T7_back", snap("T7_back")))

ser.close()
txt = bytes(log).decode("utf-8", "replace")
with open(os.path.join(OUT, "serial.log"), "w", encoding="utf-8") as f:
    f.write(txt)
keys = [l for l in txt.splitlines()
        if "[radio] etm" in l or "trigger 'k'" in l or "seek end(etm)" in l]
print("== 串口关键行 ==")
for l in keys[:60]:
    print("  |", l[:110])
ok = sum(1 for _, r in steps if r)
print("== 结果: %d/%d 抓屏成功 ==" % (ok, len(steps)))
sys.exit(0 if ok == len(steps) else 1)
