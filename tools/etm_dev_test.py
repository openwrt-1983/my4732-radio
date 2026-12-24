#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ETM 扫频真机专项测试 v4（时序修正版）
约束：'P' 抓屏串口传输 ~10s > 菜单 5s 闲置自动关闭——菜单序列必须原子执行（z 钩子），
抓屏只对长驻态（进度层/结果页/主界面）。菜单行画面断言由 sim 承载（out_etm/menuetm.png）。
T2 进度层 / T3 结果页 / T4 直达 / T5 旧结果直看 / T6 操作项回绕 / T7 重扫+长按取消
T9 G.0 瀑布接管 / T10 换波段失效"""
import os, sys, time, serial
from PIL import Image

W, H = 320, 170
N = W * H * 2
HDR = b"\xAA\x55\xAA\x55"
PORT = "COM38"
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "etm_dev")
os.makedirs(OUT, exist_ok=True)

ser = serial.Serial(PORT, 115200, timeout=1)
log = bytearray()

def drain(t=0.5):
    time.sleep(t)
    d = ser.read(16384)
    if d:
        log.extend(d)
    return d

def z(cmd, wait=0.8):
    ser.write(("z" + cmd + "\n").encode())
    drain(wait)

def snap(name, settle=0.8):
    time.sleep(settle)
    drain(0.3)
    ser.write(b"P")
    search_from = max(0, len(log) - 4096)
    payload = None
    t0 = time.time()
    while time.time() - t0 < 14:
        d = ser.read(16384)
        if d:
            log.extend(d)
        i = log.find(HDR, search_from)
        if i >= 0 and len(log) >= i + 8 + N:
            ln = int.from_bytes(log[i + 4:i + 8], "little")
            if ln == N:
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
        print("[T] %-22s OK" % name)
        return True
    print("[T] %-22s FAIL(无帧)" % name)
    return False

steps = []
print("== T0 干净进收音机页 ==")
ser.write(b"H")
drain(1.5)
ser.write(b"A1")
drain(2.5)
steps.append(("T0_radio_page", snap("T0_radio_page")))

print("== T1 发起 ETM（z17c 原子：开菜单17格+确认）→ 快抓进度层 ==")
z("r17c", 0.3)
steps.append(("T1_scan_progress", snap("T1_scan_progress", settle=0.3)))

print("== T2 完成转场结果页（LW 41 点 ~2s 完成） ==")
time.sleep(5)
drain(1.0)
steps.append(("T2_list_done", snap("T2_list_done")))

print("== T3 操作项回绕 d×2（焦点=返回域） ==")
z("d", 0.4)
z("d", 0.4)
steps.append(("T3_ops_focus", snap("T3_ops_focus")))

print("== T4 回绕反向：u×2 回列表行 0 → 直达出声退层 ==")
z("u", 0.3)
z("u", 0.3)
z("c", 1.5)
steps.append(("T4_tune_back", snap("T4_tune_back")))

print("== T5 旧结果直看（es==2&&count>0→直进结果页） ==")
z("r17c", 1.5)
steps.append(("T5_reenter_list", snap("T5_reenter_list")))

print("== T6 重扫→4s→长按取消退层（P1-9）→重进看保留结果 ==")
z("dc", 1.2)                    # d=回绕到重扫（sel0→末域）……以实际日志为准
time.sleep(4)
z("l", 0.5)
time.sleep(3)
z("r17c", 1.5)
steps.append(("T6_cancel_keep", snap("T6_cancel_keep")))

print("== T7 归位（长按退层） ==")
z("l", 1.2)

print("== T8 G.0 瀑布接管回归（频谱=16） ==")
z("r17dlc", 2.0)                 # 菜单17格→DOWN到频谱→确认开瀑布
time.sleep(3)
z("l", 1.5)                     # 长按退瀑布
z("r17c", 2.5)                   # 进 ETM（接管在途 cancel）
steps.append(("T8_takeover", snap("T8_takeover")))

print("== T9 归位 ==")
z("l", 1.2)

print("== T10 换波段失效（菜单波段项=9：进波段列表→转1格→落地） ==")
z("r9c", 1.5)                    # 菜单「波段」→二级列表/轮盘
z("u", 0.6)                     # 转一格
z("c", 2.5)                     # 落地切波段
steps.append(("T10_band_switched", snap("T10_band_switched")))
z("r17c", 2.0)                   # 进 ETM（旧结果已清=重新扫描→进度/结果）
time.sleep(4)
steps.append(("T10_rescan", snap("T10_rescan")))
z("l", 1.0)

ser.close()
txt = bytes(log).decode("utf-8", "replace")
with open(os.path.join(OUT, "serial.log"), "w", encoding="utf-8") as f:
    f.write(txt)
keys = [l for l in txt.splitlines()
        if "[radio] etm" in l or "trigger 'z'" in l or "bandSwitch" in l]
print("== 串口关键行 ==")
for l in keys[:80]:
    print("  |", l[:110])
ok = sum(1 for _, r in steps if r)
print("== 结果: %d/%d 抓屏成功 ==" % (ok, len(steps)))
sys.exit(0 if ok == len(steps) else 1)
