# -*- coding: utf-8 -*-
"""真机读屏验证：'W' 进天气页 → 'P' 屏幕截图 → 解析 RGB565 帧 → PNG。
先抓未对时窗口（2s），再等同步后抓成图（对比"满屏 Text"回归）。"""
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM3"
HDR = b"\xaa\x55\xaa\x55"
N = 320 * 170 * 2

ser = serial.Serial(PORT, 115200, timeout=1)


def grab(tag, settle_sec):
    ser.reset_input_buffer()
    ser.write(b"P")
    buf = b""
    t0 = time.time()
    while time.time() - t0 < settle_sec:
        buf += ser.read(8192)
        i = buf.find(HDR)
        if i >= 0 and len(buf) >= i + 8 + N + 2:
            break
    i = buf.find(HDR)
    if i < 0 or len(buf) < i + 8 + N:
        print("[%s] 截图不完整（%dB）" % (tag, len(buf)))
        return False
    data = buf[i + 8:i + 8 + N]
    with open("sim/dev_%s.raw" % tag, "wb") as f:
        f.write(data)
    print("[%s] 帧已存 sim/dev_%s.raw（%dB）" % (tag, tag, N))
    return True


print("=== 进天气页（未对时窗口）===")
ser.write(b"W")
time.sleep(2.0)
grab("pretime", 16)

print("=== 等 WiFi+对时+拉取（20s）===")
t0 = time.time()
while time.time() - t0 < 20:
    line = ser.readline().decode("utf-8", "replace").rstrip()
    if line and "MEM]" not in line and "BAT]" not in line:
        print("  " + line)
grab("synced", 16)
ser.close()
