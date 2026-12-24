#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""串口日志捕获（COM3，115200）。

用法：python tools/serial_log.py [输出文件] [--reset]
开埠后立即释放 DTR/RTS（native USB-Serial/JTAG 的虚拟线会拉 EN，长按会卡复位）；
--reset 则先脉冲 DTR/RTS 一次让设备重启再捕获（拿完整启动日志用）。
Ctrl+C 退出。
"""
import sys
import time

import serial

PORT = "COM3"
BAUD = 115200


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "serial_log.txt"
    do_reset = "--reset" in sys.argv
    ser = serial.Serial(PORT, BAUD, timeout=0.2)
    if do_reset:
        # esptool USBJTAGSerialReset 同款序列（USB-Serial/JTAG 外设专用）
        time.sleep(0.1)
        ser.dtr = True
        ser.rts = False
        time.sleep(0.1)
        ser.rts = True
        ser.dtr = False
        ser.rts = True
        time.sleep(0.1)
        ser.dtr = False
        ser.rts = False
        time.sleep(0.05)
    ser.rts = False
    ser.dtr = False
    with open(out_path, "w", encoding="utf-8", errors="replace") as f:
        print("[serial_log] -> %s (Ctrl+C 停止)" % out_path)
        t0 = time.time()
        while True:
            data = ser.read(4096)
            if data:
                ts = time.time() - t0
                text = data.decode("utf-8", errors="replace")
                f.write("[%7.1fs] %s" % (ts, text))
                f.flush()
                sys.stdout.write(text)
                sys.stdout.flush()


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
