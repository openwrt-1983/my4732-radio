#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""diag2：'I'（DIAL_LONG_PRESS 专用钩子）vs 'z1' 开菜单对照"""
import os, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "algo_cmp")
ser = serial.Serial("COM38", 115200, timeout=1)
log = bytearray()

def drain(t=0.6):
    time.sleep(t)
    d = ser.read(65536)
    if d:
        log.extend(d)

def snap(name):
    time.sleep(1.0)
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
print("== 'I' 长按 ==")
ser.write(b"I"); drain(2.0)
snap("diag2_I_menu")
print("== 'I' 再长按（关菜单） ==")
ser.write(b"I"); drain(2.0)
snap("diag2_I_close")
print("== 'z1' ==")
ser.write(b"z1\n"); drain(2.5)
snap("diag2_z1_menu")
ser.close()
for l in bytes(log).decode("utf-8", "replace").splitlines():
    if "trigger" in l or "ENTER" in l:
        print("  |", l.strip()[:95])
