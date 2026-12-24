# -*- coding: utf-8 -*-
"""ETM 底行台名真机专项（2026-10-29 用户需求②）：进 ETM 扫完→键3 选台→等 RDS 同步 7s→抓屏。
台名三级链：RDS PS（预听同步后）> FM 导入表 > 内置 100k 网格表；无台名=空（「如果有」）。"""
import os, sys, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
PORT = "COM38"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "etm_dev220")
os.makedirs(OUT, exist_ok=True)

ser = serial.Serial(PORT, 115200, timeout=1)
log = bytearray()

def drain(t=0.5):
    time.sleep(t)
    d = ser.read(65536)
    if d:
        log.extend(d)

def k(key, g=0, wait=1.0):
    ser.write(("k%d%d\n" % (key, g)).encode())
    drain(wait)

def snap(name, settle=0.6):
    time.sleep(settle)
    drain(0.3)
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
    path = os.path.join(OUT, name + ".png")
    if payload:
        im = Image.new("RGB", (W, H))
        px = im.load()
        for y in range(H):
            for x in range(W):
                i = (y * W + x) * 2
                p = payload[i] | (payload[i + 1] << 8)
                px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
        im.save(path)
        print("[T] %-16s OK" % name)
        return True
    print("[T] %-16s FAIL" % name)
    return False

print("== boot 归位进收音机页 ==")
time.sleep(12)
ser.write(b"H"); drain(1.5)
ser.write(b"A1"); drain(3.0)

print("== 进 ETM（r17c）扫完自动进列表 ==")
ser.write(b"zr17c\n"); drain(0.5)
time.sleep(34)
drain(1.0)

print("== S1 列表默认选中台（底行台名=表名或空） ==")
snap("S1_list_default")

print("== S2 键3 选下一个台→等 7s RDS 同步→抓屏（底行应现台名如果有） ==")
k(3, 0, 1.0)
time.sleep(7)
drain(0.5)
snap("S2_next_rds")

print("== S3 键3 再下一个→等 7s→抓屏 ==")
k(3, 0, 1.0)
time.sleep(7)
drain(0.5)
snap("S3_next2_rds")

print("== S4 键1 切波形（波形态台名同链） ==")
k(1, 0, 1.0)
time.sleep(2)
snap("S4_wave_name")

ser.close()
txt = bytes(log).decode("utf-8", "ignore")
keys = [l for l in txt.splitlines() if "[radio] etm" in l or "rds" in l.lower() or "ENTER" in l]
print("== 串口关键行 ==")
for l in keys[:20]:
    print("  |", l[:110])
