#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""VHF 官方 vs 自研 autoscan 对比 v2：物理键导航（k1=菜单/k2=UP/k3=DOWN + z c=确认）
绕开拨轮长按开菜单（长按路径在闲置后不可靠：WakeGuard/吞拍层叠）。"""
import os, sys, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
PORT = "COM38"
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "algo_cmp")
os.makedirs(OUT, exist_ok=True)

ser = serial.Serial(PORT, 115200, timeout=1)
log = bytearray()

def drain(t=0.5):
    time.sleep(t)
    d = ser.read(65536)
    if d:
        log.extend(d)

def k(key, g=0, wait=0.5):
    ser.write(("k%d%d\n" % (key, g)).encode())
    drain(wait)

def zc(wait=0.8):
    ser.write(b"zc\n")
    drain(wait)

def zn(cmd, wait=0.8):
    ser.write(("z" + cmd + "\n").encode())
    drain(wait)

def snap(name, settle=0.8):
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
    if payload:
        im = Image.new("RGB", (W, H))
        px = im.load()
        for y in range(H):
            for x in range(W):
                i = (y * W + x) * 2
                p = payload[i] | (payload[i + 1] << 8)
                px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
        im.save(os.path.join(OUT, name + ".png"))
        print("snap OK", name)
        return True
    print("snap FAIL", name)
    return False

def clear_presets():
    k(1, 0)          # 键1=菜单
    k(2, 0); k(2, 0) # 键2×1 → MI_STATION（0→1）
    zc()             # 进二级
    k(2, 0); k(2, 0) # 返回→自动搜索存台→全部删除
    zc()             # 执行清空
    drain(1.0)

def autoscan_run():
    k(1, 0)
    k(2, 0)
    zc()
    k(2, 0)          # 行1=自动搜索存台
    zc()             # 执行（起扫）

def toggle_algo():
    k(1, 0)
    for _ in range(11):
        k(2, 0, 0.3)
    zc()             # toggle 算法（值列翻转）

def wait_end(timeout=150):
    txt_prev = len(log)
    t0 = time.time()
    while time.time() - t0 < timeout:
        drain(0.8)
        if "seek end(round)" in bytes(log[txt_prev:]).decode("utf-8", "replace"):
            return True
    return False

def parse(tag):
    txt = bytes(log).decode("utf-8", "replace")
    lines = txt.splitlines()
    algo = "?"
    stores = []
    for l in lines:
        if "autoscan from band head" in l:
            algo = "自研(逐点)"  # 先设，后面 lib 行覆盖
        if "lib seek algo" in l:
            algo = "官方(芯片SEEK)"
        if "autoscan store" in l:
            stores.append(l.split("autoscan store ")[1].strip())
    print("== %s == 算法=%s 存台=%d" % (tag, algo, len(stores)))
    for s in stores:
        print("    ", s)
    return algo, stores

print("== 归位 ==")
time.sleep(8)
ser.write(b"H"); drain(1.5)
ser.write(b"A1"); drain(3.0)
snap("v2_before")

print("== 验证开菜单（键1） ==")
k(1, 0, 1.2)
snap("v2_menu_open")
zn("l", 0.8)   # 关菜单（拨轮长按=整层关闭；若失败下步继续）

print("== 清空预置 ==")
clear_presets()

print("== Round1: autoscan（当前=官方默认） ==")
mark = len(log)
autoscan_run()
wait_end()
drain(2)
snap("v2_round1")
a1, l1 = parse("Round1")

print("== 清空 ==")
clear_presets()

print("== 切换算法 ==")
toggle_algo()
snap("v2_after_toggle")

print("== Round2: autoscan（切换后） ==")
mark2 = len(log)
autoscan_run()
wait_end()
drain(2)
snap("v2_round2")
a2, l2 = parse("Round2")

ser.close()
with open(os.path.join(OUT, "serial2.log"), "w", encoding="utf-8") as f:
    f.write(bytes(log).decode("utf-8", "replace"))

def freqs(lst):
    out = []
    for s in lst:
        try:
            out.append(int(s.split("=")[1].replace("kHz", "").strip()))
        except Exception:
            pass
    return out
f1, f2 = freqs(l1), freqs(l2)
print("\n===== 对比 =====")
print("Round1: %s %d 台" % (a1, len(f1)))
print("Round2: %s %d 台" % (a2, len(f2)))
print("共有:", sorted(set(f1) & set(f2)))
print("仅R1:", sorted(set(f1) - set(f2)))
print("仅R2:", sorted(set(f2) - set(f1)))
