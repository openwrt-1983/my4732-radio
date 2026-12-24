# -*- coding: utf-8 -*-
"""ETM 2.23.227 长按键位重排专项：键1=RSSI/键2=SNR/键3=步进 三弹窗+换档+回层。
抓屏时序压缩：弹窗打开后 0.2s 内发 'P'（帧头落 3s 寿命窗内）。"""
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

def snap(name):
    drain(0.2)
    ser.write(b"P")   # 立即抓：帧头≈弹窗打开后 0.2~0.5s（3s 寿命窗内）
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
        print("[T] %-18s OK" % name)
        return True
    print("[T] %-18s FAIL" % name)
    return False

print("== boot + 进 ETM 扫频（r17c，VHF 34s） ==")
time.sleep(12)
ser.write(b"H"); drain(1.5)
ser.write(b"A1"); drain(3.0)
ser.write(b"zr17c"); drain(0.5)
time.sleep(34)
drain(1.0)

print("== T1 键1 长按=RSSI 弹窗 ==")
ser.write(b"k12\n"); drain(0.2)
snap("T1_rssi")

print("== T2 关+键2 长按=SNR 弹窗 ==")
ser.write(b"zc\n"); drain(0.4)
ser.write(b"k22\n"); drain(0.2)
snap("T2_snr")

print("== T3 关+键3 长按=步进弹窗 ==")
ser.write(b"zc\n"); drain(0.4)
ser.write(b"k32\n"); drain(0.2)
snap("T3_step")

print("== T4 弹窗内拨轮 u=换档 ==")
ser.write(b"zu\n"); drain(0.3)
snap("T4_step_turn")

print("== T5 确认关弹窗回 ETM 层 ==")
ser.write(b"zc\n"); drain(0.6)
snap("T5_back_etm")

ser.close()
txt = bytes(log).decode("utf-8", "ignore")
keys = [l for l in txt.splitlines() if "[radio] etm" in l or "step" in l.lower()][:12]
print("== 串口关键行 ==")
for l in keys:
    print("  |", l[:110])
okn = 0
