#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""串口抓取（AirPlay 取证用，抗复位版）：serial_capture.py <COM口> <秒数> <输出文件>
打开端口即复位设备（正常），持续读入追加写 UTF-8 文本。
设备升级/重启会瞬断端口——异常时自动重连，不落日志空洞。"""
import serial
import sys
import time

def main():
    port, secs, out = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    f = open(out, "w", encoding="utf-8", errors="replace")
    t0 = time.time()
    n = 0
    ser = None
    while time.time() - t0 < secs:
        try:
            if ser is None:
                ser = serial.Serial(port, 115200, timeout=1)
            data = ser.read(4096)
            if data:
                f.write(data.decode("utf-8", errors="replace"))
                f.flush()
                n += len(data)
        except Exception as e:  # 断线/复位瞬断：重连续采（最多 5s 间隔）
            f.write("\n[cap] port glitch: %r; reconnecting...\n" % (e,))
            f.flush()
            try:
                if ser is not None:
                    ser.close()
            except Exception:
                pass
            ser = None
            time.sleep(5)
    if ser is not None:
        try:
            ser.close()
        except Exception:
            pass
    f.close()
    print("capture done: %d bytes -> %s" % (n, out))

if __name__ == "__main__":
    main()
