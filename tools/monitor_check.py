#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""串口运行时验证：读 COM38 15 秒，检查启动日志/I2C 建链/周期状态/复位循环"""
import sys

try:
    import serial
except ImportError:
    print("[monitor] pyserial 未安装")
    sys.exit(2)

lines = []
try:
    ser = serial.Serial(None, 115200, timeout=1)
    ser.port = "COM38"
    # 打开前先置位 DTR/RTS 避免 EN/BOOT 误触发；打开后用脉冲复位板子
    ser.dtr = False
    ser.rts = True
    ser.open()
    ser.rts = False   # RTS 拉低脉冲 → EN 复位
    import time as _t
    _t.sleep(0.12)
    ser.rts = True
except Exception as ex:
    print("[monitor] 串口打开失败:", ex)
    sys.exit(2)

import time
end = time.time() + (25 if "--selftest" in sys.argv else 15)
fired = "--selftest" in sys.argv
fired_at = 0
while time.time() < end:
    if fired and time.time() > 6 and not fired_at:
        # 启动 6 秒后（主菜单已就绪）发自测触发
        ser.write(b"S")
        fired_at = time.time()
        print("[monitor] 已发送 'S' 触发自测")
    data = ser.read(512)
    if data:
        try:
            text = data.decode("utf-8", errors="replace")
        except Exception:
            continue
        for ln in text.splitlines():
            if ln.strip():
                lines.append(ln.strip())
ser.close()

print("[monitor] 采集 %d 行" % len(lines))
for ln in lines[:80]:
    print(" ", ln)

# 自测模式判定
joined = "\n".join(lines)
if "--selftest" in sys.argv:
    st_pass = joined.count("[SELFTEST] PASS")
    st_fail = joined.count("[SELFTEST] FAIL")
    print("[自测] PASS=%d FAIL=%d" % (st_pass, st_fail))
    for ln in lines:
        if "[SELFTEST] FAIL" in ln or "FAIL " in ln:
            print("  失败项:", ln)
    print("[自测] 结论:", "全部通过" if st_fail == 0 and st_pass >= 10 else "存在失败")
else:
    boots = joined.count("[INIT] 产品固件启动")
    probes = [l for l in lines if "addr probe" in l]
    i2c_ok = any("0x11 OK" in p or "0x63 OK" in p for p in probes)
    i2c_fail = any("no response" in p for p in probes)
    enter_done = "ENTER done" in joined
    diag = [l for l in lines if "[radio] band=" in l]
    rst = joined.count("rst:0") + joined.count("boot:0x")
    print("[判定]")
    print("  复位次数(启动行):", boots, "| rst/boot 痕迹:", rst)
    print("  I2C 探测行:", len(probes), "| 建链:", "OK" if i2c_ok else ("FAIL" if i2c_fail else "无(未采集到)"))
    print("  ENTER done:", enter_done, "| 周期状态行:", len(diag))
    if boots > 1 or rst > 1:
        print("  *** 疑似 boot loop！ ***")
    elif i2c_fail and not i2c_ok:
        print("  *** 芯片未建链（硬件问题，UI 表现'芯片未就绪'） ***")
    else:
        print("  固件运行正常" if (i2c_ok or enter_done or diag) else "  未捕获关键日志（板子可能静默运行或已休眠）")
