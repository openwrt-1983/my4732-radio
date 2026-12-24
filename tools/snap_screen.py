#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""屏幕显存导出接收：复位板子→发 'P'→收灰度字节流→重建 320×170 PNG。
这是设备真实渲染像素（绕过相机失真），用于像素级实物验证。
用法：python tools/snap_screen.py [输出.png]
"""
import sys
import time
import serial
from PIL import Image

W, H = 320, 170
N = W * H * 2  # RGB565 原始字节
HDR = b"\xAA\x55\xAA\x55"

ser = serial.Serial("COM38", 115200, timeout=1)
print("[snap] 串口已打开（不复位，钩子支持重复触发），等待 2s…")
time.sleep(2)
ser.reset_input_buffer()

# 流程：'S'（主菜单→收音机页+自测，烧录后可靠路径）→ 18s（自测完成停在收音机页）→ 'P' 截图
raw = bytearray()
t0 = time.time()
ser.write(b"S")
print("[snap] 已发送 'S'（进收音机页+自测）")
payload = None
payload_start = 0
tail_ok = False
last_p = 0.0
p_count = 0
while time.time() - t0 < 100:
    data = ser.read(4096)
    if data:
        raw.extend(data)
    if time.time() - t0 > 18 and time.time() - last_p > 5:
        ser.write(b"P")
        last_p = time.time()
        p_count += 1
        print("[snap] 发送 'P' #%d（截图）" % p_count)
    if p_count > 0 and payload is None:
        i = raw.find(HDR)
        if i >= 0 and len(raw) >= i + 8 + N:
            ln = int.from_bytes(raw[i + 4:i + 8], "little")
            if ln == N:
                payload_start = i
                payload = bytes(raw[i + 8:i + 8 + N])
                if b"\xEE\xEE" in raw[i + 8 + N:i + 8 + N + 8]:
                    tail_ok = True
                break
    elif payload is not None:
        break

ser.close()
if payload is not None:
    # 成功也回显关键文本（核对 'S' 是否触发/自测是否 PASS/页面对应关系）
    txt = raw[:payload_start].decode("utf-8", "replace") if payload_start else raw[:2000].decode("utf-8", "replace")
    keys = [l for l in txt.splitlines()
            if "trigger" in l or "SELFTEST]" in l or "SNAP" in l or "ENTER done" in l]
    print("[snap] 串口关键文本：")
    for l in keys[:25]:
        print("  |", l[:90])
else:
    print("[snap] 未收到完整帧（超时）。raw 总字节=%d，帧头位置=%d" % (len(raw), raw.find(HDR)))
    tail = raw[-300:].decode("utf-8", "replace")
    for l in tail.splitlines():
        if l.strip():
            print("  |", l[:80])
    sys.exit(1)
print("[snap] 收到 %d 字节灰度数据，帧尾%s" % (len(payload), "OK" if tail_ok else "缺失(仍重建)"))

im = Image.new("RGB", (W, H))
pi = im.load()
for y in range(H):
    for x in range(W):
        i = (y * W + x) * 2
        p = payload[i] | (payload[i + 1] << 8)
        r = ((p >> 11) & 0x1F) << 3
        g = ((p >> 5) & 0x3F) << 2
        b = (p & 0x1F) << 3
        pi[x, y] = (r, g, b)
out = sys.argv[1] if len(sys.argv) > 1 else "tools/screen_real.png"
im.save(out)
print("[snap] 已保存:", out)
