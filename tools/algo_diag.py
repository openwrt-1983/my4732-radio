#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""z 序列单步诊断：z("1") 应=开菜单+焦点1（MI_STATION），抓屏验证"""
import os, sys, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
PORT = "COM38"
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "algo_cmp")

ser = serial.Serial(PORT, 115200, timeout=1)
log = bytearray()

def drain(t=0.6):
    time.sleep(t)
    d = ser.read(65536)
    if d:
        log.extend(d)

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
            ln = int.from_bytes(log[i + 4:i + 8], "little")
            if ln == N:
                payload = bytes(log[i + 8:i + 8 + N])
                break
    if payload:
        im = Image.new("RGB", (W, H))
        px = im.load()
        for y in range(H):
            for x in range(W):
                i = (y * W + x) * 2
                p = payload[i] | (payload[i + 1] << 8)
                px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
        im.save(os.path.join(OUT, name + ".png"))
        print("snap OK", name)
        return True
    print("snap FAIL", name)
    return False

time.sleep(6)
ser.write(b"H"); drain(1.5)
ser.write(b"A1"); drain(3.0)
print("== z('1') 开菜单+焦点 1 ==")
ser.write(b"z1\n")
drain(2.5)
snap("diag_menu_focus1")
print("== z('c') 确认进二级 ==")
ser.write(b"zc\n")
drain(2.0)
snap("diag_sub")
print("== z('uu') 移两格到全部删除 ==")
ser.write(b"zuu\n")
drain(1.5)
snap("diag_sub_del")
ser.close()
txt = bytes(log).decode("utf-8", "replace")
for l in txt.splitlines():
    if "trigger" in l or "preset" in l or "seek" in l or "sub" in l.lower():
        print("  |", l.strip()[:100])
