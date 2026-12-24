#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""闲置变暗真机验证（docs/亮度变暗方案.md §8 自动化子集）

COM 口默认 COM4（当前设备枚举口；开/关端口都会使设备复位——正好用于重启验证）。
序列：
  P1 开口等 15s：[INIT] bl dimsec=0（老 NVS 无值默认关）+ 无 panic，记录 autooff 原值
  P2 'D'（3s 变暗）→ 5s 内 [BL] idle -> dim 10%
  P3 再 'D' → wake dim->normal + 5s 后再次 dim
  P4 'F'（8s 熄屏）→ 9.5s 内先 dim(3s) 后 off(8s)（顺序断言）
  P5 复位重开口：[INIT] dimsec=3s（NVS 持久化）+ 重启后自然三态链（boot 3s dim 8s off）
  P6 清理：'D0' 关变暗 + 'F<原autooff>' 恢复原熄屏档
"""
import re
import sys
import time
import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM4"
BAUD = 115200
fails = []


def drain(ser, seconds):
    buf = b""
    end = time.time() + seconds
    while time.time() < end:
        n = ser.in_waiting
        if n:
            buf += ser.read(n)
        else:
            time.sleep(0.05)
    return buf.decode("utf-8", "replace")


def check(name, cond, detail=""):
    print(("  PASS " if cond else "  FAIL ") + name + (" | " + detail if detail else ""))
    if not cond:
        fails.append(name)


print("P1 开口（复位+启动）...")
ser = serial.Serial(PORT, BAUD, timeout=1)
boot_log = drain(ser, 15)
m = re.search(r"\[INIT\] bl: pct=(\d+) autooff=(\d+)s dimsec=(\d+)s", boot_log)
check("启动 [BL] 恢复日志", m is not None, m.group(0) if m else boot_log[-200:])
if m:
    check("dimsec 默认 0（老设备无感）", m.group(3) == "0", "dimsec=%s" % m.group(3))
orig_autooff = m.group(2) if m else "60"
check("无 panic", "Guru Meditation" not in boot_log and "backtrace" not in boot_log)

print("P2 变暗链 'D'...")
ser.write(b"D")
log = drain(ser, 5)
check("D 钩子应答", "trigger 'D': dim after 3s" in log, log.strip().splitlines()[-1] if log.strip() else "")
check("3s 后变暗 10%", "[BL] idle -> dim 10%" in log)

print("P3 唤醒+再变暗链 'D'...")
ser.write(b"D")
log = drain(ser, 7)
check("活动恢复全亮", "[BL] wake dim->normal" in log)
check("再次 3s 变暗", "[BL] idle -> dim 10%" in log)

print("P4 三态链 'B'（dim 3s → off 8s）...")
ser.write(b"B")
log = drain(ser, 9.5)
i_dim = log.find("[BL] idle -> dim")
i_off = log.find("[BL] idle -> off")
check("8s 内先 dim 后 off", i_dim >= 0 and i_off > i_dim, "dim@%d off@%d" % (i_dim, i_off))

print("P5 复位重启 → NVS 记忆 + 自然三态链...")
ser.close()
time.sleep(1)
ser = serial.Serial(PORT, BAUD, timeout=1)
log = drain(ser, 15)
m = re.search(r"\[INIT\] bl: .*dimsec=(\d+)s", log)
check("重启后 dimsec=3 持久化", m is not None and m.group(1) == "3", m.group(0) if m else log[-200:])
check("重启后自然 dim→off", "[BL] idle -> dim" in log and "[BL] idle -> off" in log)

print("P6 清理测试残留...")
ser.write(b"D0")
time.sleep(0.3)
ser.write(("B%s" % orig_autooff).encode())
log = drain(ser, 3)
check("关变暗", "trigger 'D': dim after 0s" in log)
check("恢复熄屏档 %ss" % orig_autooff, ("trigger 'B': autooff after %ss" % orig_autooff) in log)
ser.close()

print("\n结果：%s（%d 失败）" % ("ALL PASS" if not fails else "FAILED: " + "; ".join(fails), len(fails)))
sys.exit(1 if fails else 0)
