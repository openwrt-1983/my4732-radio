#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ETM 2.23.217 真机专项（键2/3 移动选台+实时出声 / 键长按清空重扫 / 波形台标倒三角）
T1 扫完列表 / T2 键2上移+实时切台 / T3 键3下移+实时切台 / T4 键1波形台标 / T5 键2长按清空 /
T6 键3长按重扫 / T7 键4长按返回。验证锚：每次移动后日志 freq 行变化=实时选台生效。"""
import os, sys, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
PORT = "COM38"
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "etm_dev217")
os.makedirs(OUT, exist_ok=True)

ser = serial.Serial(PORT, 115200, timeout=1)
log = bytearray()

def drain(t=0.5):
    time.sleep(t)
    d = ser.read(65536)
    if d:
        log.extend(d)

def k(key, g=0, wait=1.2):
    ser.write(("k%d%d\n" % (key, g)).encode())
    drain(wait)

def z(cmd, wait=0.8):
    ser.write(("z" + cmd + "\n").encode())
    drain(wait)

def freqs(since):
    """提取自 since 起的日志中的 freq= 值序列（实时选台验证）"""
    t = bytes(log[since:]).decode("utf-8", "ignore")
    out = []
    for l in t.splitlines():
        if "[radio] band=" in l:
            i = l.find("freq=") + 5
            out.append(l[i:].split()[0])
    return out

def snap(name, settle=1.0):
    time.sleep(settle)
    drain(0.3)
    ser.write(b"P")
    frm = max(0, len(log) - 4096)
    payload = None
    t0 = time.time()
    while time.time() - t0 < 14:
        d = ser.read(65536)
        if d:
            log.extend(d)
        i = log.find(HDR, frm)
        if i >= 0 and len(log) >= i + 8 + N:
            if int.from_bytes(log[i + 4:i + 8], "little") == N:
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
        print("[T] %-20s OK" % name)
        return True
    print("[T] %-20s FAIL" % name)
    return False

steps = []
print("== 等 boot 归位进收音机页 ==")
time.sleep(12)
ser.write(b"H"); drain(1.5)
ser.write(b"A1"); drain(3.0)

print("== 进 ETM（r17c）发起 VHF 扫描 ==")
z("r17c", 0.5)
print("== 等扫完自动进列表（~30s） ==")
time.sleep(34)
drain(1.0)
steps.append(("T1_list", snap("T1_list")))

print("== T2 键2 上移+实时切台 ==")
m2 = len(log)
k(2, 0, 1.5)
steps.append(("T2_k2_up", snap("T2_k2_up")))
f2 = freqs(m2)
print("   移动后频率序列:", f2[-4:] if len(f2) >= 4 else f2)

print("== T3 键3 下移+实时切台 ==")
m3 = len(log)
k(3, 0, 1.5)
steps.append(("T3_k3_down", snap("T3_k3_down")))
f3 = freqs(m3)
print("   移动后频率序列:", f3[-4:] if len(f3) >= 4 else f3)

print("== T4 键1 切波形（台标倒三角） ==")
k(1, 0, 1.5)
steps.append(("T4_wave_marks", snap("T4_wave_marks")))

print("== T5 键2 长按=清空 ==")
k(2, 2, 1.5)
steps.append(("T5_cleared", snap("T5_cleared")))

print("== T6 键3 长按=重扫 ==")
k(3, 2, 1.5)
time.sleep(6)
steps.append(("T6_rescan", snap("T6_rescan", settle=0.5)))

print("== T7 键4 长按返回 ==")
z("l", 1.5)
steps.append(("T7_back", snap("T7_back")))

ser.close()
txt = bytes(log).decode("utf-8", "ignore")
with open(os.path.join(OUT, "serial.log"), "w", encoding="utf-8") as f:
    f.write(txt)
keys = [l for l in txt.splitlines()
        if "[radio] etm" in l or "trigger 'k'" in l or "seek end(etm)" in l]
print("== 串口关键行 ==")
for l in keys[:50]:
    print("  |", l[:110])
ok = sum(1 for _, r in steps if r)
print("== 结果: %d/%d 抓屏成功 ==" % (ok, len(steps)))
sys.exit(0 if ok == len(steps) else 1)
