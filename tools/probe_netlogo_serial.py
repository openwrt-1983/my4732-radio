#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""台标图真机取证（COM3 串口读日志；docs/网络收音机台标图方案.md §9 排障）

流程：开 COM3（USB-Serial/JTAG 开口即复位）→ 等 15s 启动 → 'N' 进网收页（自动播上次台）
→ 等 10s 连网开播 → 'O' 开播放页覆盖层（真 600ms 稳定窗+取图链）→ 抓 20s [netlogo] 日志。
用法：python tools/probe_netlogo_serial.py
"""
import serial
import sys
import time

PORT = "COM3"
BAUD = 115200


def main():
    ser = serial.Serial(PORT, BAUD, timeout=1)
    buf = b""

    def pump(dur):
        nonlocal buf
        t0 = time.time()
        while time.time() - t0 < dur:
            chunk = ser.read(4096)
            if chunk:
                buf += chunk
                sys.stdout.write(chunk.decode("utf-8", "replace"))
                sys.stdout.flush()

    print("=== open (device resets), wait 15s boot ===")
    pump(15)
    print("\n=== send 'N' go netradio page ===")
    ser.write(b"N")
    pump(10)
    print("\n=== send 'U120 0' play QTFM cat120 stn0 (河北新闻广播 cid=1644) ===")
    ser.write(b"U120 0")
    pump(10)
    print("\n=== send 'O' open play overlay ===")
    ser.write(b"O")
    pump(25)
    print("\n=== extra idle 5s ===")
    pump(5)
    ser.close()
    # 摘要
    text = buf.decode("utf-8", "replace")
    hits = [l for l in text.splitlines() if "[netlogo]" in l or "[netradio]" in l or "Guru" in l]
    print("\n=== summary (%d netlogo/netradio lines) ===" % len(hits))
    for l in hits[-40:]:
        print(l)


if __name__ == "__main__":
    main()
