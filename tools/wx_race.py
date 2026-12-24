# -*- coding: utf-8 -*-
"""复位抓 PSRAM 打点 + W/N 快速切换竞态验证（owner 仲裁观察）"""
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM3"
ser = serial.Serial()
ser.port = PORT
ser.baudrate = 115200
ser.timeout = 1
ser.dtr = False
ser.rts = True  # 复位（esptool 同款 RTS 复位）
ser.open()
time.sleep(0.2)
ser.rts = False

print("=== 复位后启动日志（6s，找 [INIT] psram）===")
t0 = time.time()
while time.time() - t0 < 6:
    line = ser.readline().decode("utf-8", "replace").rstrip()
    if line:
        print(line)

print("=== 竞态：W(天气) → 立即 N(网络收音机) → 立即 W ===")
ser.write(b"W")
time.sleep(1.2)
ser.write(b"N")
time.sleep(1.2)
ser.write(b"W")
t0 = time.time()
while time.time() - t0 < 12:
    line = ser.readline().decode("utf-8", "replace").rstrip()
    if line and ("weather" in line or "netradio" in line or "SELFTEST" in line):
        print(line)
ser.close()
