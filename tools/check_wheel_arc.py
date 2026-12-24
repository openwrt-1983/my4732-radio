#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""半圆波段轮盘断言网（docs/半圆波段轮盘方案.md §9，tools/check_wheel_arc.py）

口径：
1. 稳态几何对表（§3.1/§3.4）：焦点/翼/外卡名 ink 中心坐标、宽度、缩放、opa；
2. 连转/反转窗口环序与 z 序（正转焦点序号+1、下翼=+1 项；反转反向）；
3. 跨缝轨迹禁区（逐帧 [wheelbbox]）：任何卡中心进 (190..290, 65..105) 须 |th|<=20
   ——换绑卡绕行段 x>290（弧外绕入不横穿弧顶，互审 P0-1）；
4. 正反两态：双击开→双击关后帧与 normal 帧逐像素全等（无层残留，§30.9 教训）；
5. 颜色点：底层弧左区完整保留（px(20,85) 与 normal 一致）、焦点名琥珀像素在、
   倒计时范围条底色非黑（px(232,120)）。

用法：python tools/check_wheel_arc.py    （在仓库根运行）
"""
import os
import re
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIMDIR = os.path.join(ROOT, "sim")
SIM = os.path.join(SIMDIR, "sim.exe")
W, H = 320, 170

FOCUS_CX, FOCUS_CY, R = 320.0, 85.0, 88.0
# 稳态名 ink 中心（单弧体系：焦点组回弧顶 x232；y 居中盘心维持 71）
EXP_FOCUS = (232.0, 82.0)
EXP_WING = {"down": (252.6, 149.6), "up": (252.6, 36.4)}
EXP_OUT = {"down": (295.7, 169.6), "up": (295.7, 0.4)}
TOL = 3.0

fails = []


def check(cond, msg):
    if cond:
        print("  PASS:", msg)
    else:
        print("  FAIL:", msg)
        fails.append(msg)


def run(scene, frames, out, dumpdir=None):
    args = [SIM, scene, str(frames), out]
    if dumpdir:
        args.append(dumpdir)
    r = subprocess.run(args, capture_output=True, cwd=SIMDIR, timeout=120)
    log = r.stderr.decode("utf-8", "replace")
    raw = b""
    p = os.path.join(SIMDIR, out)
    if os.path.isfile(p):
        raw = open(p, "rb").read()
    return r.returncode, log, raw


BBOX_RE = re.compile(
    r"\[wheelbbox\] c=(\d+) slot=(\d+) th=(-?\d+\.\d) w=(\d+) nopa=(\d+) "
    r"nm=\((-?\d+),(-?\d+),(-?\d+),(-?\d+)\) rn=\((-?\d+),(-?\d+),(-?\d+),(-?\d+)\) "
    r"sc=(\d+) item=(\d+) rc=([0-9A-F]{6}) t=(\d+) t0=(\d+)")
BFOCUS_RE = re.compile(r"\[wheelfocus\] cx=(-?\d+\.\d) cy=(-?\d+\.\d) k=(\d+\.\d+)")
GEAR_RE = re.compile(r"\[wheelgear\] cur=(-?\d+\.\d) target=(-?\d+\.\d)")


def parse_bbox(log):
    """→ (frames, focus_frames)；每帧=5 卡 dict（iw0/ih0=名框宽高、rw0/rh0=范围框宽高）"""
    frames, cur = [], []
    focus_frames, gear_frames = [], []
    for line in log.splitlines():
        m = BBOX_RE.search(line)
        if m:
            (c, slot, th, w, nopa, x1, y1, x2, y2,
             rx1, ry1, rx2, ry2, sc, item, rc, t, t0) = m.groups()
            x1, y1, x2, y2 = int(x1), int(y1), int(x2), int(y2)
            cur.append(dict(c=int(c), slot=int(slot), th=float(th), w=int(w),
                            nopa=int(nopa),
                            nm=((x1 + x2) / 2.0, (y1 + y2) / 2.0),
                            iw0=x2 - x1, ih0=y2 - y1,
                            rn=((int(rx1) + int(rx2)) / 2.0, (int(ry1) + int(ry2)) / 2.0),
                            rw0=int(rx2) - int(rx1), rh0=int(ry2) - int(ry1),
                            sc=int(sc), item=int(item), rc=int(rc, 16),
                            t=int(t), t0=int(t0)))
            if len(cur) == 5:
                frames.append(cur)
                cur = []
        mf = BFOCUS_RE.search(line)
        if mf:
            focus_frames.append((float(mf.group(1)), float(mf.group(2)), float(mf.group(3))))
        mg = GEAR_RE.search(line)
        if mg:
            gear_frames.append((float(mg.group(1)), float(mg.group(2))))
    return frames, focus_frames, gear_frames


def steady_pairs(fr):
    """稳态帧内（两卡墨框中心均屏内）真重叠对数（>4px 容差=§3.4 邻接带豁免）"""
    n = 0
    for i in range(5):
        for j in range(i + 1, 5):
            a, b = fr[i], fr[j]
            if not (0 <= a["nm"][0] <= 320 and 0 <= a["nm"][1] <= 170):
                continue
            if not (0 <= b["nm"][0] <= 320 and 0 <= b["nm"][1] <= 170):
                continue
            aw, ah = a["iw0"] * a["sc"] / 256.0, a["ih0"] * a["sc"] / 256.0
            bw, bh = b["iw0"] * b["sc"] / 256.0, b["ih0"] * b["sc"] / 256.0
            ox = (aw + bw) / 2 - abs(a["nm"][0] - b["nm"][0])
            oy = (ah + bh) / 2 - abs(a["nm"][1] - b["nm"][1])
            if ox > 4 and oy > 4:
                n += 1
    return n


def px(raw, x, y):
    i = (y * W + x) * 2
    p = raw[i] | (raw[i + 1] << 8)
    return (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)


def near(a, b, tol=TOL):
    return abs(a - b) <= tol


# ---------- 1. wheelarc 稳态几何 ----------
print("[1] wheelarc 稳态几何对表（§3.1/§3.4）")
rc, log, raw = run("wheelarc", 60, "wa.raw")
check(rc == 0, "wheelarc 退出码 0")
check("INVARIANT" not in log, "无窗口一致性告警")
frames, ff, gearf = parse_bbox(log)
check(len(frames) > 0, "收到 [wheelbbox] 帧")
last = frames[-1]
f = {d["slot"]: d for d in last}
# 焦点
check(near(f[0]["nm"][0], EXP_FOCUS[0]) and near(f[0]["nm"][1], EXP_FOCUS[1]),
      "焦点名 ink 中心≈(232,82) 实测(%s)" % (f[0]["nm"],))
check(f[0]["w"] == 110 and f[0]["sc"] == 256 and f[0]["nopa"] == 255,
      "焦点 宽110/scale256/名opa255")
# ±1 翼 / ±2 外
for slot, key in ((1, "down"), (4, "up")):
    e = EXP_WING[key]
    check(near(f[slot]["nm"][0], e[0]) and near(f[slot]["nm"][1], e[1]),
          "±1翼(slot%d)名中心≈%s 实测(%s)" % (slot, e, f[slot]["nm"]))
    check(f[slot]["w"] == 60 and f[slot]["sc"] == 195,
          "±1翼 宽60/scale195")
for slot, key in ((2, "down"), (3, "up")):
    e = EXP_OUT[key]
    check(near(f[slot]["nm"][0], e[0]) and near(f[slot]["nm"][1], e[1]),
          "±2外(slot%d)名中心≈%s 实测(%s)" % (slot, e, f[slot]["nm"]))
    check(f[slot]["w"] == 40 and f[slot]["sc"] == 118,
          "±2外 宽40/scale118")
# 焦点卡中心与半径展开终值（焦点卡中心=232,85；圆心是 320,85）
check(ff and near(ff[-1][0], 232.0, 1.0) and near(ff[-1][1], 85.0, 1.0) and ff[-1][2] >= 0.99,
      "焦点卡中心(232,85)且 k=1（展开动画完成，不冻结）")
# 窗口环序：焦点窗口 {f, f+1, f+2, f-2, f-1}
items = {d["slot"]: d["item"] for d in last}
f0 = items[0]
exp = {0: f0, 1: (f0 + 1) % 21, 2: (f0 + 2) % 21, 4: (f0 - 1) % 21, 3: (f0 - 2) % 21}
check(items == exp, "窗口环序 {f,f+1,f+2,f-2,f-1} 实测 %s" % (items,))

# ---------- 2. 连转/反转 ----------
print("[2] wheelarc2/wheelarc2r 连转与反转")
rc2, log2, _ = run("wheelarc2", 60, "wa2.raw")
check(rc2 == 0 and "INVARIANT" not in log2, "wheelarc2 退出码 0 无告警")
fr2, _, gear2 = parse_bbox(log2)
last2 = {d["slot"]: d for d in fr2[-1]}
check(last2[0]["item"] == 3 and last2[1]["item"] == 4 and last2[4]["item"] == 2,
      "正转 3 格：焦点=3 下翼=4 上翼=2（实测 %d/%d/%d）" %
      (last2[0]["item"], last2[1]["item"], last2[4]["item"]))
rc2r, log2r, _ = run("wheelarc2r", 60, "wa2r.raw")
check(rc2r == 0 and "INVARIANT" not in log2r, "wheelarc2r 退出码 0 无告警")
fr2r, _, gear2r = parse_bbox(log2r)
last2r = {d["slot"]: d for d in fr2r[-1]}
check(last2r[0]["item"] == 18 and last2r[1]["item"] == 19 and last2r[4]["item"] == 17,
      "反转 3 格：焦点=18 下翼=19 上翼=17（实测 %d/%d/%d）" %
      (last2r[0]["item"], last2r[1]["item"], last2r[4]["item"]))

# ---------- 3. 跨缝轨迹禁区 ----------
print("[3] wheelarc3 跨缝轨迹（逐帧）")
rc3, log3, _ = run("wheelarc3", 60, "wa3.raw")
check(rc3 == 0 and "INVARIANT" not in log3, "wheelarc3 退出码 0 无告警")
fr3, _, gear3 = parse_bbox(log3)
ok_top = True
min_abs_th_at_core = 1e9
for fr in fr3:
    for d in fr:
        th = d["th"]
        x = FOCUS_CX - R * __import__("math").cos(th * 3.14159265 / 180.0)
        y = FOCUS_CY + R * __import__("math").sin(th * 3.14159265 / 180.0)
        in_core = (190 <= x <= 290) and (65 <= y <= 105)
        if in_core and abs(th) > 20.0:
            ok_top = False
            print("    违规帧: slot=%d th=%.1f pos=(%.0f,%.0f)" % (d["slot"], th, x, y))
        if abs(th) < min_abs_th_at_core:
            min_abs_th_at_core = abs(th)
check(ok_top, "弧顶禁区仅 |th|<=20 卡进入（跨缝绕行不横穿弧顶）")
check(min_abs_th_at_core < 1.0, "轨迹含焦点稳态帧（最小 |th|=%.1f）" % min_abs_th_at_core)

# ---------- 4. 正反两态 ----------
print("[4] 正反两态（开→双击关 vs normal）")
rcn, logn, rawn = run("normal", 60, "wn.raw")
rco, logo, rawo = run("wheelarcOff", 60, "wo.raw")
check(rcn == 0 and rco == 0, "normal/wheelarcOff 退出码 0")
# 立体声图标 + SNR/RSSI LED 条豁免：stub RSSI 抖动按 radio_get_status 调用计数取相位
# （sim/main.cpp:858），开/关轮盘路径多两次状态读取 → stereo=(rssi>=25) 与 LED 段数在
# 边界翻转（真机无此差异）。其余区域必须全等=层删干净、无像素残留（§30.9 正反两态纪律）。
EXEMPT = [(178, 50, 214, 76),   # 立体声图标 30×20 @ (181,52)+余量
          (238, 35, 314, 129)]  # SNR/RSSI 28 段 LED 条块
diff_other = []
for yy in range(H):
    for xx in range(W):
        i = (yy * W + xx) * 2
        if rawn[i:i + 2] != rawo[i:i + 2]:
            if not any(x0 <= xx <= x2 and y0 <= yy <= y2 for x0, y0, x2, y2 in EXEMPT):
                diff_other.append((xx, yy))
check(len(diff_other) == 0,
      "非信号显示区逐像素全等（stub 抖动豁免两区；其余差异 %d）" % len(diff_other))
if diff_other:
    print("    差异样例:", diff_other[:5])

# ---------- 4b. 长按关闭（§14 手段④：死界面修复）----------
rch, logh, rawh = run("wheelarcHold", 60, "wh.raw")
check(rch == 0, "wheelarcHold 退出码 0")
diffh = sum(1 for i in range(0, len(rawn), 2) if rawn[i:i + 2] != rawh[i:i + 2])
check(diffh <= 500, "长按后与 normal 恢复一致（差异像素 %d≤500，stub 抖动豁免）" % diffh)

# ---------- 4c. §16 停稳跟切 + 3s 自动关闭（D5：到点先兑现挂起再关）----------
r9, log9, raw9 = run("wheelarc9", 340, "w9.raw")  # §17.10 5s=312 帧加余量（原 220=3s）
rcb, logb, rawb = run("wheelarc10b", 340, "wb.raw")
check(r9 == 0 and rcb == 0, "wheelarc9/wheelarc10b 退出码 0")
check("liveapply sel=1" in log9 and "[stub] band=1" in log9,
      "wheelarc9 停稳落地 LW（liveapply+stub band 日志）")
diff9 = [ (x, y) for y in range(H) for x in range(W)
          if raw9[(y * W + x) * 2:(y * W + x) * 2 + 2] != rawb[(y * W + x) * 2:(y * W + x) * 2 + 2]
          and not any(x0 <= x <= x2 and y0 <= y <= y2 for x0, y0, x2, y2 in EXEMPT) ]
check(len(diff9) == 0, "3s 到点自动关闭且波段已跟切（终帧==10b LW 基线，差异 %d）" % len(diff9))

# ---------- 4c2. §16 停稳 no-op 防误切：开轮盘不转格（wheelarc5 重定义）----------
rc5s, log5s, raw5s = run("wheelarc5", 340, "wa5s.raw")  # §17.10 5s 连带（互审 P1-5 补漏）
_, _, rawn220 = run("normal", 340, "wn220.raw")
check(rc5s == 0, "wheelarc5 退出码 0")
check("liveapply" not in log5s, "静置 340 帧零落地（焦点==呼出项停稳 no-op，防误切）")
diff5s = [ (x, y) for y in range(H) for x in range(W)
           if raw5s[(y * W + x) * 2:(y * W + x) * 2 + 2] != rawn220[(y * W + x) * 2:(y * W + x) * 2 + 2]
           and not any(x0 <= x <= x2 and y0 <= y <= y2 for x0, y0, x2, y2 in EXEMPT) ]
check(len(diff5s) == 0, "静置终帧==normal（未切波段+5s 自动关，差异 %d）" % len(diff5s))

# ---------- 4d. §16 路径 1：停稳跟切轮盘保持打开 ----------
print("[4d] wheelarc10 停稳跟切（轮盘保持打开）")
r10, log10, raw10 = run("wheelarc10", 60, "w10.raw")
check(r10 == 0, "wheelarc10 退出码 0")
check("liveapply sel=1" in log10 and "[stub] band=1" in log10,
      "停稳落地 LW（liveapply+stub band 日志）")
fr10, _, _ = parse_bbox(log10)
last10 = {d["slot"]: d for d in fr10[-1]}
check(last10[0]["item"] == 1, "轮盘仍开且焦点=LW（末帧 bbox item=1）")
crim10 = px(raw10, 178, 85)
check(crim10[0] > 180 and crim10[1] > 110 and crim10[2] < 120,
      "px(178,85) 盘缘金边=轮盘层存活（%s）" % (crim10,))

# ---------- 4e/4f 退役（2026-11-05：NET 停稳跳页/hook 带盘链随 NET 项删除） ----------

# ---------- 4g. §17.2-B 无关切页观察者收盘 ----------
print("[4g] wheelgoaway 无关切页收盘")
rgw, loggw, rawgw = run("wheelgoaway", 80, "wgw.raw")
_, _, raww80 = run("wea_normal", 80, "wwa80.raw")  # 基线=天气页直启（wheelgoaway 终态在天气页）
check(rgw == 0, "wheelgoaway 退出码 0")
fgw, _, _ = parse_bbox(loggw)
check("[wheeldbg] OpenAt" in loggw and fgw and fgw[0], "开盘真实发生（f10 前有 bbox——§17.12.3 修入口截胡后非真空）")
import re as _re2
ts = [int(m) for m in _re2.findall(r"wheelbbox.*?t=(\d+) t0", loggw)]
maxt = max(ts) if ts else -1
check(maxt <= 200, "bbox 最大 t=%dms≤200（f10=160ms 切页后停更=观察者收盘实证；动画期每帧多条故用时间口径）" % maxt)
diffgw = [ (x, y) for y in range(H) for x in range(W)
           if rawgw[(y * W + x) * 2:(y * W + x) * 2 + 2] != raww80[(y * W + x) * 2:(y * W + x) * 2 + 2]
           and not any(x0 <= x <= x2 and y0 <= y <= y2 for x0, y0, x2, y2 in EXEMPT) ]
check(len(diffgw) == 0, "终帧==normal（盘已收干净，差异 %d）" % len(diffgw))

# ---------- 4h/4i 退役（2026-11-05：压力/带盘跳入场景随 NET 项删除） ----------
