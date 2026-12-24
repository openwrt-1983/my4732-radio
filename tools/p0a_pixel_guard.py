#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P0a 令牌迁移像素守护：基线出图 / 迁移后逐字节对比（docs/UI风格统一方案.md §5 P0a）

用法：
  python tools/p0a_pixel_guard.py            # 出图到 tools/p0a_baseline/（迁移前跑）
  python tools/p0a_pixel_guard.py --check    # 重新出图并与基线逐字节对比（迁移后跑）
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASE = os.path.join(ROOT, "tools", "p0a_baseline")
SIM = os.path.join(ROOT, "sim", "sim.exe")
FRAMES = "120"

# 覆盖：收音机主页/菜单/弹窗/轮盘/信号工具/简约页 + 网收列表/播放/菜单/轮盘 + 设置全形态 + 天气 + 开机/主菜单/配网
SCENES = [
    # 收音机
    "normal", "fm100", "mw", "sw10", "weak", "chg", "noclock", "wifi2",
    "menu", "menu2", "menu7", "volc", "bfo", "notready", "mutewarn",  # lightset 退役（自由值方案 §4.1）；menu7=20=MI_HOME（ETM 恢复插位 17 后 21 项，基线随本批重出）
    "bwmenu", "stdel", "station2", "seekauto", "simplefm", "simplekhz", "rdscenter",
    "wheelarc3", "wheelarcHold", ,
    # 信号工具
    "sigfield", "sigplot", "sigfall",
    # 网收
    "netlist", "netcat", "netplay_ok", "netplay_ridge", "netplay_menu", "netplay_pause",
    "netvol", "netsrc", "netqtfm", "netroll", "netui_toggle", "netclock_off",
    # 设置
    "settings", "setboot", "setdial", "setloud", "setota", "setotaprog", "about", "alarmadj",
    "wifiset", "setregion_ok", "settoast",
    # 天气（wea_time/wea_flip 显示真实时钟，跨分钟必 DIFF；静态视觉由 wea_offline 覆盖）
    "wea_offline",
    # 开机/主菜单/配网
    "firstboot", "bootnet", "promomenu", "menutoggle", "prov_ok",
]


def raw_bytes(scene):
    r = subprocess.run([SIM, scene, FRAMES, scene + ".raw"],
                       capture_output=True, cwd=os.path.join(ROOT, "sim"))
    out = r.stdout + r.stderr
    raw_path = os.path.join(ROOT, "sim", scene + ".raw")
    if not os.path.isfile(raw_path):
        print(scene, "FAIL(无输出):", out[-300:])
        return None
    data = open(raw_path, "rb").read()
    os.remove(raw_path)
    return data


def main():
    check = "--check" in sys.argv
    os.makedirs(BASE, exist_ok=True)
    bad = []
    for sc in SCENES:
        data = raw_bytes(sc)
        if data is None:
            bad.append(sc)
            continue
        bp = os.path.join(BASE, sc + ".raw")
        if not check:
            open(bp, "wb").write(data)
            print(sc, "baseline", len(data), "B")
        else:
            if not os.path.isfile(bp):
                print(sc, "无基线，跳过")
                continue
            if open(bp, "rb").read() == data:
                print(sc, "SAME")
            else:
                print(sc, "DIFF !!!")
                bad.append(sc)
    print("=" * 40)
    if check:
        print("结论:", ("像素级一致 PASS" if not bad else "差异场景: " + " ".join(bad)))
        sys.exit(1 if bad else 0)
    else:
        print("基线完成:", len(SCENES) - len(bad), "/", len(SCENES))
        sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
