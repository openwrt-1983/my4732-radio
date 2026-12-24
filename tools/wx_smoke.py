# -*- coding: utf-8 -*-
"""真机冒烟脚本：开 COM3 → 抓启动日志 → 发 'W' 进天气页 → 抓全链路日志"""
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM3"
BAUD = 115200

ser = serial.Serial(PORT, BAUD, timeout=1)
log = []


def drain(sec, tag):
    t0 = time.time()
    while time.time() - t0 < sec:
        line = ser.readline().decode("utf-8", "replace").rstrip()
        if line:
            log.append(line)
            print("[%s] %s" % (tag, line))


print("=== 启动日志（8s）===")
drain(8, "boot")
print("=== 发送 'W'（进天气页）===")
ser.write(b"W")
drain(25, "wea")
print("=== 再发 'W'（节流验证，应无第二次拉取）===")
ser.write(b"W")
drain(5, "wea2")
ser.close()

with open("sim/wx_smoke.log", "w", encoding="utf-8") as f:
    f.write("\n".join(log))
print("日志已存 sim/wx_smoke.log，共 %d 行" % len(log))
