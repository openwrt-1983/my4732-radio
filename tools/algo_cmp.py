#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""VHF 频段「官方芯片 SEEK」vs「自研逐点」自动搜索存台真机对比（2026-10-28）
流程：清空预置→autoscan 第一轮（记录算法与清单）→清空→菜单切算法→autoscan 第二轮→对比。
清单来源=串口日志 "[radio] autoscan store Pnn = xxx kHz"；算法判别=起扫后有无
"[radio] lib seek algo" 行（官方独有）。"""
import os, sys, time, serial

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

def z(cmd, wait=1.0):
    ser.write(("z" + cmd + "\n").encode())
    drain(wait)

def wait_for(anchor, timeout, since=None):
    t0 = time.time()
    s = since if since is not None else 0
    while time.time() - t0 < timeout:
        drain(0.8)
        if anchor in bytes(log[s:]).decode("utf-8", "replace"):
            return True
    return False

def parse_round(tag):
    """从日志解析本轮的算法与存台清单"""
    txt = bytes(log).decode("utf-8", "replace")
    lines = txt.splitlines()
    algo = None
    stores = []
    for i, l in enumerate(lines):
        if "lib seek algo" in l:
            algo = "官方(芯片SEEK)"
        elif "seek start" in l and "autoscan=1" in l:
            if algo is None:
                algo = "自研(逐点)"
        if "autoscan store" in l:
            try:
                stores.append(l.split("autoscan store ")[1].strip())
            except IndexError:
                pass
    print("== %s ==" % tag)
    print("  算法: %s" % (algo or "?"))
    print("  存台 %d 个:" % len(stores))
    for s in stores:
        print("    ", s)
    return algo, stores

print("== 归位进收音机页 ==")
time.sleep(8)
ser.write(b"H"); drain(1.5)
ser.write(b"A1"); drain(2.5)

print("== 清空 VHF 预置 ==")
z("r1cuuc", 1.5)   # 菜单→电台→二级→全部删除
drain(1.0)

print("== Round 1: autoscan（当前算法） ==")
mark0 = len(log)
z("r1cuc", 2.0)    # 菜单→电台→自动搜索存台→执行
wait_for("seek end(round)", 150)
drain(2.0)
algo1, list1 = parse_round("Round 1")

print("== 清空预置 ==")
z("r1cuuc", 1.5)
drain(1.0)

print("== 切换算法（菜单「算法」toggle） ==")
z("r11c", 1.5)
drain(1.0)

print("== Round 2: autoscan（切换后算法） ==")
z("r1cuc", 2.0)
wait_for("seek end(round)", 150)
drain(2.0)
algo2, list2 = parse_round("Round 2")

ser.close()
txt = bytes(log).decode("utf-8", "replace")
with open(os.path.join(OUT, "serial.log"), "w", encoding="utf-8") as f:
    f.write(txt)

# 对比
def freqs(lst):
    out = []
    for s in lst:
        try:
            out.append(int(s.split("=")[1].replace("kHz", "").strip()))
        except Exception:
            pass
    return out
f1, f2 = freqs(list1), freqs(list2)
only1 = sorted(set(f1) - set(f2))
only2 = sorted(set(f2) - set(f1))
common = sorted(set(f1) & set(f2))
print("\n===== 对比 =====")
print("Round1 算法=%s 台数=%d" % (algo1, len(f1)))
print("Round2 算法=%s 台数=%d" % (algo2, len(f2)))
print("共有: %s" % common)
print("仅 Round1: %s" % only1)
print("仅 Round2: %s" % only2)
sys.exit(0)
