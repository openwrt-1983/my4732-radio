# -*- coding: utf-8 -*-
"""ETM 2.23.222 真机四点终验素材采集：切回 VHF→ETM 扫频→列表选台（台名+五栏）→
键1 切波形（刻度+黑底垫标注）→抓屏。裁片判读交 _audit_dev222.py。"""
import os, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
PORT = "COM38"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "etm_dev222")
os.makedirs(OUT, exist_ok=True)

ser = serial.Serial(PORT, 115200, timeout=1)
log = bytearray()

def drain(t=0.5):
    time.sleep(t)
    d = ser.read(65536)
    if d:
        log.extend(d)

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
        print("[T] %-18s OK" % name)
        return True
    print("[T] %-18s FAIL" % name)
    return False

print("== boot 归位 ==")
time.sleep(12)
ser.write(b"H"); drain(1.5)
ser.write(b"A1"); drain(3.0)

# 自适应切段：读 boot 日志当前波段号（表序），列表内 DOWN×N 回绕落到 0=VHF
import re
cur = bytes(log).decode("utf-8", "ignore")
m = re.findall(r"\[radio\] band=(\d+) mod=", cur)
band_cur = int(m[-1]) if m else 2
dn = band_cur % 20  # 表序回绕：DOWN×band_cur 次=落表序 0（VHF）
print("== 当前波段表序=%d → 列表 DOWN×%d 落 VHF ==" % (band_cur, dn))
ser.write(b"k10"); drain(1.2)          # 键1=KA_MENU 开菜单（焦点=0 音量）
ser.write(b"zuuuuuuuuuc"); drain(2.5)  # 菜单内 UP×9=波段项+CLICK → 波段列表（焦点=当前波段）
ser.write(("z" + "d" * dn + "c").encode()); drain(2.5)  # 列表内 DOWN×N+CLICK 落地 VHF
snap("P1_band_landed")

print("== 进 ETM（r17c）VHF 扫频 ==")
ser.write(b"zr17c"); drain(0.5)
time.sleep(34)
drain(1.0)
snap("P2_list")            # 列表：五栏顶栏+台名贴左
ser.write(b"k30\n"); drain(1.0)
time.sleep(7)              # RDS 同步
drain(0.3)
snap("P3_list_rds")
ser.write(b"k10\n"); drain(1.5)
snap("P4_wave")            # 波形：刻度行+黑底垫标注

ser.close()
txt = bytes(log).decode("utf-8", "ignore")
keys = [l for l in txt.splitlines() if "[radio] etm" in l or "band" in l.lower()][:15]
for l in keys:
    print("  |", l[:110])
