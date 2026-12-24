#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""用户操作手册批量出图：sim.exe <scene> 120 man_raw/<name>.raw → docs/手册图/<name>.png（2x 放大）
用法：python tools/gen_manual_shots.py [scene ...]（不传参=全量重出）
场景名与输出名的对应表维护在 SHOTS。"""
import os
import subprocess
import sys

from PIL import Image

W, H = 320, 170
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUTDIR = os.path.join(ROOT, "docs", "手册图")
RAWDIR = "man_raw"

# (场景名, 输出文件名)
SHOTS = [
    # 开机与主菜单
    ("boot", "boot"),
    ("firstboot", "firstboot_prov"),
    ("mm0", "menu_weather"),
    ("mm1", "menu_radio"),
    ("mm2", "menu_net"),
    ("mm3", "menu_settings"),
    ("mm4", "menu_about"),
    # 收音机主页各状态
    ("normal", "radio_normal"),
    ("fm100", "radio_fm100"),
    ("mw", "radio_mw"),
    ("sw4", "radio_sw4"),
    ("weak", "radio_weak"),
    ("chg", "radio_charging"),
    ("noclock", "radio_noclock"),
    # 收音机菜单/电台列表/搜台/轮盘/弹窗
    ("menu", "radio_menu_top"),
    ("menun20", "radio_menu_bottom"), # ETM 恢复插位 17 后 21 项，底部=menun20（MI_HOME=20）
    ("menu10", "radio_station_list"),
    ("stdel", "radio_station_del"),
    ("seekauto", "radio_seekauto"),
    ("seekcancel", "radio_seekcancel"),
    ("band", "radio_wheel"),
    ("volc", "radio_volume"),
    ("bfo", "radio_bfo"),
    ("sigfield", "radio_field"),
    ("sigfall", "radio_spectrum"),
    ("bgmenu", "radio_bgplay"),
    # 网络收音机
    ("netlist", "net_list"),
    ("netcat", "net_cat"),
    ("netmenu", "net_menu_top"),
    ("netmenu6", "net_menu_bottom"), # 收藏功能补全 §2.2：9 项菜单旋 6 格窗口落底（焦点=后台，窗内收藏/主页可见）
    ("netsrc", "net_src"),
    ("netqtfm", "net_qtfm"),
    ("netqtfmst", "net_qtfm_st"),
    ("netplay", "net_play"),
    ("netplay_pause", "net_play_pause"),
    ("netpause", "net_list_pause"),
    ("netvol", "net_volume"),
    ("netclock_off", "net_noclock"),
    # 日历天气
    ("wea", "wea_calendar"),
    ("wea_time", "wea_time_dseg"),
    ("wea_time3", "wea_time_bold"),
    ("wea_flip", "wea_time_alt"),
    ("wea_offline", "wea_offline"),
    # 配网
    ("prov", "prov_qr"),
    ("prov_conn", "prov_conn"),
    ("prov_ok", "prov_ok"),
    ("prov_fail", "prov_fail"),
    # 设置
    ("settings", "set_main"),
    ("settings_b", "set_main_bottom"),  # 一级底部：关于本机行值列版本号（2026-10-13）
    ("wifiset", "set_wifi"),
    ("setlight", "set_light"),
    ("setlightadj", "set_light_adj"),
    ("setsleep", "set_sleep"),
    ("setloud", "set_loud_row"),
    ("setloudadj", "set_loud_adj"),
    ("seticon", "set_icon"),
    ("setregion_jp", "set_region"),
    ("setboot2", "set_boot"),
    ("setsaved", "set_saved"),
    ("setota", "set_ota"),
    ("setotaupd", "set_ota_upd"),
    ("setotamax", "set_ota_max"),
    ("setotascroll", "set_ota_scroll"),  # 附录 R v3：6 条满配滚到底态
    ("setotaprog", "set_ota_prog"),
    ("about", "about"),
    ("alarmset", "set_alarm"),
    ("alarmadj", "set_alarm_adj"),
    ("alarmvol", "set_alarm_vol"),
    ("alarmring", "alarm_ring"),
]


def raw2png(raw, out, scale=2):
    data = open(raw, "rb").read()
    im = Image.new("RGB", (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            i = (y * W + x) * 2
            p = data[i] | (data[i + 1] << 8)
            px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
    im.resize((W * scale, H * scale), Image.NEAREST).save(out)


def main():
    only = set(sys.argv[1:])
    os.makedirs(OUTDIR, exist_ok=True)
    os.makedirs(os.path.join(ROOT, "sim", RAWDIR), exist_ok=True)
    for scene, name in SHOTS:
        if only and scene not in only:
            continue
        raw = f"{RAWDIR}/{name}.raw"
        exe = os.path.join(ROOT, "sim", "sim.exe")
        r = subprocess.run([exe, scene, "120", raw], capture_output=True, cwd="sim")
        out = r.stdout + r.stderr
        if b"written" not in out:
            print(scene, "FAIL:", out[-400:].decode("utf-8", "replace"))
            sys.exit(1)
        raw2png(os.path.join("sim", raw), os.path.join(OUTDIR, name + ".png"))
        print(scene, "->", name + ".png")
    print("done:", len(SHOTS) if not only else len(only), "shots")


if __name__ == "__main__":
    main()
