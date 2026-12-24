#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""用户流程复现 v2（事件驱动）：配网会话碎片化堆 → 进网收页 → 截图取证。

时间线：
  t=0    esptool 同款复位 → 设备全新启动（NVS 已被外部擦除）→ 配网页 AP up
  等     shell 侧重试 POST 直到串口出现 "[wstore] put"（最多 150s）
  +22s   （连接+OK_CLOSING 3s+自动跳日历+天气拉取）发 'N' 进网收页
  +35s   发 'Q' 读屏取证
"""
import serial
import sys
import time

PORT = "COM3"
BAUD = 115200

ser = serial.Serial(PORT, BAUD, timeout=0.3)
# esptool USBJTAGSerialReset 同款序列
time.sleep(0.1)
ser.dtr = True; ser.rts = False
time.sleep(0.1)
ser.rts = True; ser.dtr = False
ser.rts = True
time.sleep(0.1)
ser.dtr = False; ser.rts = False
time.sleep(0.05)
ser.rts = False; ser.dtr = False

log = []
t0 = time.time()
put_at = None
n_at = None


def pump():
    global put_at
    while True:
        d = ser.read(4096)
        if not d:
            return
        s = d.decode("utf-8", errors="replace")
        log.append(s)
        sys.stdout.write(s)
        sys.stdout.flush()
        if put_at is None and "[wstore] put" in "".join(log[-8:]):
            put_at = time.time()
            print("\n[REPRO] 凭据已写盘，%ds 后进网收页\n" % 22)


try:
    while put_at is None and time.time() - t0 < 150:
        pump()
    if put_at is None:
        print("\n[REPRO] 超时未观察到凭据写盘，退出")
        sys.exit(1)
    while time.time() - put_at < 22:
        pump()
    n_at = time.time()
    ser.write(b"N")
    print("\n[REPRO] sent N")
    while time.time() - n_at < 35:
        pump()
    ser.write(b"Q")
    print("\n[REPRO] sent Q")
    deadline = time.time() + 10
    while time.time() < deadline:
        pump()
finally:
    ser.close()
    open("cap8.txt", "w", encoding="utf-8").write("".join(log))
    print("saved cap8.txt")
