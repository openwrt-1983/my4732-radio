# -*- coding: utf-8 -*-
"""ETM 2.23.227 长按三窗专项 v2（日志断言模式）：
弹窗开着时 z("c")=弹窗消费（回 ETM，无 seek 日志）；没开=落主页（产生 seek start）。
断言：k12/k22/k32 后紧接 zc，串口**无**新增 seek start = 弹窗曾打开 ✓"""
import os, sys, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
PORT = "COM38"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "etm_dev227")
os.makedirs(OUT, exist_ok=True)

ser = serial.Serial(PORT, 115200, timeout=1)
log = bytearray()

def drain(t=0.3):
    time.sleep(t)
    d = ser.read(65536)
    if d:
        log.extend(d)

def seek_count():
    return bytes(log).decode("utf-8", "ignore").count("seek start")

def snap(name):
    drain(0.2)
    ser.write(b"P")
    frm = max(0, len(log) - 4096)
    payload = None
    t0 = time.time()
    while time.time() - t0 < 14:
        d = ser.read(65536)
        if d:
            log.extend(d)
        i = log.find(HDR, frm)
        if i >= 0 and len(log) >= i + 8 + N:
            if int.from_bytes(log[i + 4:i + 8], "little") == N:
                payload = bytes(log[i + 8:i + 8 + N])
                break
    if payload:
        im = Image.new("RGB", (W, H))
        px = im.load()
        for y in range(H):
            for x in range(W):
                i = (y * W + x) * 2
                p = payload[i] | (payload[i + 1] << 8)
                px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
        im.save(os.path.join(OUT, name + ".png"))
        print("[T] %-16s OK(抓屏)" % name)
        return True
    print("[T] %-16s FAIL" % name)
    return False

def probe_long(key, name):
    """长按弹窗开窗断言：注入长按→0.8s 后 zc→比对该段 seek start 增量（0=弹窗消费 ✓）"""
    drain(0.2)
    n0 = seek_count()
    ser.write(("k%d2\n" % key).encode())
    drain(0.8)          # 弹窗打开（寿命 3s 内）
    ser.write(b"zc\n")  # 确认关弹窗（开着=被消费；没开=落主页切模式/无 seek）
    drain(0.8)
    n1 = seek_count()
    ok = (n1 == n0)
    print("[T] %-18s %s (seek 增量=%d)" % (name, "PASS 弹窗曾打开" if ok else "FAIL 未开窗", n1 - n0))
    return ok

print("== boot + 进 ETM 扫频 ==")
time.sleep(12)
ser.write(b"H"); drain(1.5)
ser.write(b"A1"); drain(3.0)
ser.write(b"zr17c"); drain(0.5)
time.sleep(34)
drain(1.0)
snap("T0_list")  # 确认在 ETM 列表态（基线）

r = []
r.append(probe_long(1, "T1_键1长按_RSSI"))
r.append(probe_long(2, "T2_键2长按_SNR"))
r.append(probe_long(3, "T3_键3长按_步进"))

print("== T4 步进弹窗内换档（k32 开窗→u 换档→c 确认，全程 <3s） ==")
drain(0.2)
n0 = seek_count()
ser.write(b"k32\n"); drain(0.6)
ser.write(b"zu\n"); drain(0.5)    # 弹窗内拨轮=档位步进（ST_ADJUST 态路由 uiAdjValue）
ser.write(b"zc\n"); drain(0.8)
n1 = seek_count()
ok4 = (n1 == n0)
print("[T] %-18s %s" % ("T4_步进换档链", "PASS" if ok4 else "FAIL"))
r.append(ok4)

print("== T5 确认回 ETM 层（再 zc 应无动作；抓屏=ETM 列表） ==")
zcnt0 = seek_count()
ser.write(b"zc\n"); drain(0.6)
snap("T5_back_etm")
r.append(seek_count() == zcnt0)

ser.close()
print("== 结果: %d/%d ==" % (sum(r), len(r)))
sys.exit(0 if all(r) else 1)
