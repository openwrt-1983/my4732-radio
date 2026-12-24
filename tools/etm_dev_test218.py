#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ETM 2.23.218 真机专项（手势表 v2）：
T1 扫完列表（序号+R/S 双条）/ T2 键2 单击=上一个 / T3 键3 单击=下一个 / T4 键1 切图表
（Y 轴+三色+选中红）/ T5 拨轮下=下一个台（图表选台，窗口跟随）/ T6 键2 长按=RSSI 设置弹窗 /
T7 键3 长按=SNR 设置弹窗 / T8 键2 双击=清空 / T9 键4 长按=返回"""
import os, sys, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
PORT = "COM38"
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "etm_dev218")
os.makedirs(OUT, exist_ok=True)

ser = serial.Serial(PORT, 115200, timeout=1)
log = bytearray()

def drain(t=0.5):
    time.sleep(t)
    d = ser.read(65536)
    if d:
        log.extend(d)

def k(key, g=0, wait=1.2):
    ser.write(("k%d%d\n" % (key, g)).encode())
    drain(wait)

def z(cmd, wait=0.8):
    ser.write(("z" + cmd + "\n").encode())
    drain(wait)

def snap(name, settle=1.0):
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
        print("[T] %-20s OK" % name)
        return True
    print("[T] %-20s FAIL" % name)
    return False

steps = []
print("== 等 boot 归位进收音机页 ==")
time.sleep(12)
ser.write(b"H"); drain(1.5)
ser.write(b"A1"); drain(3.0)

print("== 进 ETM（r17c）扫完自动进列表 ==")
z("r17c", 0.5)
time.sleep(34)
drain(1.0)
steps.append(("T1_list", snap("T1_list")))

print("== T2 键2=选择上一个 ==")
k(2, 0, 1.5)
steps.append(("T2_k2_prev", snap("T2_k2_prev")))

print("== T3 键3=选择下一个 ==")
k(3, 0, 1.5)
steps.append(("T3_k3_next", snap("T3_k3_next")))

print("== T4 键1 切图表（Y 轴+三色+选中红竖线） ==")
k(1, 0, 1.5)
steps.append(("T4_wave_sel", snap("T4_wave_sel")))

print("== T5 拨轮下=下一个台（键4 同义） ==")
z("u", 1.5)   # z 的 u=DIAL_UP=拨轮向上=上一个（用户口径）——先反向验证
steps.append(("T5_wave_prev", snap("T5_wave_prev")))

print("== T6 键1 长按=RSSI 设置弹窗（2026-10-29 键位重排） ==")
k(1, 2, 0.6)   # 时序压缩：弹窗寿命 3s，注入+settle 须整体 <3s（曾 2.8s 临界超时=T6 假绿根因）
steps.append(("T6_rssi_adj", snap("T6_rssi_adj", settle=0.5)))

print("== T7 关弹窗（拨轮单击确认）+键2 长按=SNR 设置弹窗（键位重排） ==")
z("c", 0.5)   # 弹窗开着时 c=确认回 ETM；弹窗已超时关时 c=确认选台退层（勿踩，时序是命门）
k(2, 2, 0.6)
steps.append(("T7_snr_adj", snap("T7_snr_adj", settle=0.5)))

print("== T7b 关弹窗+键3 长按=步进弹窗（新增）+拨轮换档 ==")
z("c", 0.5)
k(3, 2, 0.6)
steps.append(("T7b_step_adj", snap("T7b_step_adj", settle=0.5)))
z("u", 0.6)   # 弹窗内拨轮=档位步进（FM 100k→50k/200k 方向按表序）
steps.append(("T7b_step_turn", snap("T7b_step_turn", settle=0.5)))

print("== T8 关弹窗+键2 双击=清空 ==")
z("c", 0.5)
k(2, 1, 0.6)
steps.append(("T8_cleared", snap("T8_cleared", settle=0.5)))

print("== T9 键4 长按=返回 ==")
k(4, 2, 0.6)
steps.append(("T9_back", snap("T9_back", settle=0.5)))

ser.close()
txt = bytes(log).decode("utf-8", "ignore")
with open(os.path.join(OUT, "serial.log"), "w", encoding="utf-8") as f:
    f.write(txt)
keys = [l for l in txt.splitlines()
        if "[radio] etm" in l or "trigger 'k'" in l or "seek end(etm)" in l]
print("== 串口关键行 ==")
for l in keys[:60]:
    print("  |", l[:110])
ok = sum(1 for _, r in steps if r)
print("== 结果: %d/%d 抓屏成功 ==" % (ok, len(steps)))
sys.exit(0 if ok == len(steps) else 1)
