#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""弹窗可见性快抓：进 ETM 列表→键2 长按→0.2s 内快抓（3s 超时窗口内）"""
import os, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "etm_dev218")
ser = serial.Serial("COM38", 115200, timeout=1)
log = bytearray()

def drain(t):
    time.sleep(t)
    d = ser.read(65536)
    if d:
        log.extend(d)

time.sleep(6)
ser.write(b"A1"); drain(3.0)
z = b"r17c"
ser.write(b"z" + z + b"\n"); drain(1.0)
time.sleep(36)   # 等 VHF 扫完进列表
ser.write(b"k22\n")  # 键2 长按=RSSI 弹窗
drain(0.4)
ser.write(b"P")      # 0.4s 内快抓（弹窗 3s 超时窗口内）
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
    im.save(os.path.join(OUT, "T10_adj_fast.png"))
    print("snap OK T10_adj_fast")
else:
    print("snap FAIL")
ser.close()
