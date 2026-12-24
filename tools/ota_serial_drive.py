#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""OTA 真机验收串口驱动（一次性工具；docs/OTA与心跳上报方案.md §11）

行为约束（记忆 serial-probe-selfverify）：USB-Serial/JTAG 开口即复位（DTR/RTS），
故每次 open = 一次可控重启；开口后等 wait_boot 秒再发命令；发完收 listen 秒存日志。

用法：python tools/ota_serial_drive.py <tag> <wait_boot> <listen> "<cmds>"
  cmds 分段语法：字符串间以 ||<ms>|| 分隔段与段间延迟，段内逐字符 20ms。
  例：'M||2000||http://1.2.3.4:18088\n||4000||V'
  传 '-' 表示不发命令纯观察。
"""
import serial
import sys
import time

PORT = "COM3"


def send_seg(ser, text):
    # ≤4 字符短命令一次性 write+flush（单 USB 包整达，杜绝钩子 'V1' 拆读竞态）；
    # 长段（URL 等）逐字符 3ms
    if len(text) <= 4:
        ser.write(text.encode())
        ser.flush()
        return
    for ch in text:
        ser.write(ch.encode())
        ser.flush()
        time.sleep(0.003)


def drain(ser, out, seconds):
    """容错收流：设备 esp_restart 时 USB-CDC 重枚举会抛 SerialException（正常现象）"""
    t0 = time.time()
    while time.time() - t0 < seconds:
        try:
            if ser.in_waiting:
                out.append(ser.read(ser.in_waiting).decode("utf-8", "replace"))
        except Exception:
            time.sleep(0.5)


def main():
    tag, wait_boot, listen, cmds = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
    out = []
    if len(sys.argv) > 5 and sys.argv[5] == "--keep":
        # 无复位开口：open 前拉低 dtr/rts 电平（默认 True 会触发 USB-Serial/JTAG 复位），
        # 用于抓完整启动日志（rst:/init/rollback detected 行）
        ser = serial.Serial()
        ser.port, ser.baudrate, ser.timeout = PORT, 115200, 1
        ser.dtr = False
        ser.rts = False
        ser.open()
        print("[drv] keep-open (no reset)")
    else:
        ser = serial.Serial(PORT, 115200, timeout=1)
        print("[drv] open=reset, boot wait %ds..." % wait_boot)
    drain(ser, out, wait_boot)

    if cmds != "-":
        import re
        parts = re.split(r"\|\|(\d+)\|\|", cmds)
        # parts: [seg0, ms1, seg1, ms2, seg2, ...] —— 发 seg、睡 ms、发下一段
        # bash 单引号里 \n 被 MSYS 参数转换吃成 /n（反斜杠→正斜杠），段尾统一按 /n 约定转真换行
        for i in range(0, len(parts), 2):
            if parts[i].endswith("/n"):
                parts[i] = parts[i][:-2] + "\n"
            parts[i] = parts[i].replace("\\n", "\n").replace("\\r", "\r")
        idx = 0
        while idx < len(parts):
            seg = parts[idx]
            print("[drv] send:", repr(seg[:60]))
            send_seg(ser, seg)
            idx += 1
            if idx >= len(parts):
                break
            delay_ms = int(parts[idx])
            idx += 1
            print("[drv] delay %dms" % delay_ms)
            drain(ser, out, delay_ms / 1000.0)

    print("[drv] listen %ds..." % listen)
    drain(ser, out, listen)
    try:
        ser.close()
    except Exception:
        pass
    text = "".join(out)
    path = "sim/ota_serial_%s.log" % tag
    open(path, "w", encoding="utf-8").write(text)
    print("[drv] log -> %s (%d bytes)" % (path, len(text)))


if __name__ == "__main__":
    main()
