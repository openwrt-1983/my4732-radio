# -*- coding: utf-8 -*-
"""设备串口日志器：打开 COM3（触发复位→重新进首次引导配网），持续读串口写日志。
用法：python tools/serial_logger.py [秒数]；日志 = sim/portal/dev_serial.log"""
import sys
import time

import serial

DUR = int(sys.argv[1]) if len(sys.argv) > 1 else 900

def find_port():
    """自动探测 ESP32-S3 内置 USB-Serial/JTAG（VID:PID=303A:1001）——
    端口号会随 USB 位置漂移（COM3→COM4 实历），勿硬编码"""
    import serial.tools.list_ports
    for p in serial.tools.list_ports.comports():
        if p.vid == 0x303A and p.pid == 0x1001:
            return p.device
    return 'COM3'

s = serial.Serial(find_port(), 115200, timeout=1)
f = open('sim/portal/dev_serial.log', 'wb')
t0 = time.time()
while time.time() - t0 < DUR:
    d = s.read(1024)
    if d:
        f.write(d)
        f.flush()
f.close()
s.close()
