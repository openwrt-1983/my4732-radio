#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""LVGL 脱机模拟器构建（Python 驱动，分组并行编译 lvgl→静态库→链接 sim.exe）"""
import hashlib
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LV = os.path.join(ROOT, ".pio", "libdeps", "lilygo-t-display-s3", "lvgl")
# 主机 MinGW 工具链：优先 SIM_GCC_BIN 环境变量 → PIO 自带 → 本机 D:\mingw64 回退
GCC = os.environ.get("SIM_GCC_BIN") or os.path.join(os.path.expanduser("~"), ".platformio", "packages",
                                                    "toolchain-gccmingw32", "bin")
if not os.path.isfile(os.path.join(GCC, "g++.exe")):
    GCC = r"D:\mingw64\bin"
AR = os.path.join(GCC, "ar.exe")
OBJDIR = os.path.join(ROOT, "sim", "obj")

INCLUDES = ["-I" + os.path.join(ROOT, "include"),
            "-I" + LV, "-I" + os.path.join(LV, "src"),
            "-I" + os.path.join(ROOT, "lib", "RadioUI"),
            "-I" + os.path.join(ROOT, "lib", "Radio"),
            "-I" + os.path.join(ROOT, "lib", "RadioBands"),
            "-I" + os.path.join(ROOT, "lib", "NetRadioUI"),
            "-I" + os.path.join(ROOT, "lib", "NetLogo"),
            "-I" + os.path.join(ROOT, "lib", "NetRadio"),
            "-I" + os.path.join(ROOT, "lib", "WifiCreds"),
            "-I" + os.path.join(ROOT, "lib", "WifiConn"),  # v2.23.194 优先连接/连接信息（本体不进 sim，stub 在 wifi_prov_stub.cpp）
            "-I" + os.path.join(ROOT, "lib", "OtaAgent"),
            "-I" + os.path.join(ROOT, "lib", "ConfigStore"),
            "-I" + os.path.join(ROOT, "lib", "VolumeMap"),
            "-I" + os.path.join(ROOT, "lib", "SleepTimer"),
            "-I" + os.path.join(ROOT, "lib", "AlarmClock"),
            "-I" + os.path.join(ROOT, "lib", "RbSync"),
            "-I" + os.path.join(ROOT, "lib", "RadioSub"),  # 2.25.0 订阅配置（本体不进 sim，桩在 radio_stub.cpp）
            "-I" + os.path.join(ROOT, "lib", "PodSub"),
            "-I" + os.path.join(ROOT, "lib", "SubSync"),   # 2.26.2 订阅强制刷新（进度/结果模型）
            "-I" + os.path.join(ROOT, "lib", "SubSyncUI"), # 2.26.2 刷新进度弹窗    # 2.25.0 播客订阅（同上）
            "-I" + os.path.join(ROOT, "lib", "WifiProv"),
            "-I" + os.path.join(ROOT, "lib", "WifiProvUI"),
            "-I" + os.path.join(ROOT, "lib", "Brightness"),
            "-I" + os.path.join(ROOT, "lib", "UiFont"),
            "-I" + os.path.join(ROOT, "lib", "UiTheme"),
            "-I" + os.path.join(ROOT, "lib", "HwKeys"),
            "-I" + os.path.join(ROOT, "lib", "FavStore"),
            "-I" + os.path.join(ROOT, "lib", "FavUI"),
            "-I" + os.path.join(ROOT, "lib", "CastSvc"),
            "-I" + os.path.join(ROOT, "lib", "CastUI"),
            "-I" + os.path.join(ROOT, "lib", "WebDavUI"),
            "-I" + os.path.join(ROOT, "lib", "WmaDec"),
            "-I" + os.path.join(ROOT, "lib", "WebDav"),
            "-I" + os.path.join(ROOT, "lib", "Dlna"),  # DLNA 门面头（协议库本体不进 sim，桩在 radio_stub.cpp）
            "-I" + os.path.join(ROOT, "lib", "Dlna", "src"),
            "-I" + os.path.join(ROOT, "lib", "AirPlay", "src"),  # AirPlay 门面头（协议库本体不进 sim，桩在 radio_stub.cpp）
            "-I" + os.path.join(ROOT, "lib", "SettingsUI"),
            "-I" + os.path.join(ROOT, "lib", "RemoteCtl"),  # 远程控制行头（SettingsUI include；本体不进 sim，桩在 radio_stub.cpp）
            "-I" + os.path.join(ROOT, "lib", "CrashLog"),
            "-I" + os.path.join(ROOT, "lib", "LogGate"),  # 2.26.13 日志门头（SettingsUI include；本体不进 sim，stub 在 LogGate.h）
            "-I" + os.path.join(ROOT, "lib", "WeatherUI"),
            "-I" + os.path.join(ROOT, "lib", "ClockUI"),  # v1.4 时钟独立入口
            "-I" + os.path.join(ROOT, "lib", "Weather"),
            "-I" + os.path.join(ROOT, "lib", "WeatherParse"),
            "-I" + os.path.join(ROOT, "lib", "LunarCal"),
            "-I" + os.path.join(ROOT, "lib", "AppUI"),
            "-I" + os.path.join(ROOT, "lib", "DialEncoder"),
            "-I" + os.path.join(ROOT, "lib", "TuneAccel"),  # §33 手动调谐加速
            "-I" + os.path.join(ROOT, "lib", "Battery"),
            "-I" + os.path.join(ROOT, "lib", "BootAnim"),
            "-I" + os.path.join(ROOT, "lib", "MainMenu"),
            "-I" + os.path.join(ROOT, "sim", "menu_icons"),
            "-D LV_CONF_INCLUDE_SIMPLE", "-D LV_LVGL_H_INCLUDE_SIMPLE"]

ENV = dict(os.environ)
ENV["PATH"] = GCC + os.pathsep + ENV.get("PATH", "")


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True, env=ENV, cwd=ROOT)
    return r.returncode, (r.stderr or "")


def compile_one(src, obj, cxx=False):
    cc = os.path.join(GCC, "g++.exe" if cxx else "gcc.exe")
    cmd = [cc, "-std=gnu++11" if cxx else "-std=c11", "-O1", "-w", "-D", "SIM_BUILD"] + INCLUDES + \
        ["-c", src, "-o", obj]
    return run(cmd)


def main():
    os.makedirs(OBJDIR, exist_ok=True)
    objs = []

    # 1) lvgl 全量 .c → obj（并行 8 路）
    lv_c = []
    for base, _, files in os.walk(os.path.join(LV, "src")):
        for f in files:
            if f.endswith(".c") and "sdl" not in f and "x11" not in f:
                lv_c.append(os.path.join(base, f))
    print("[sim] lvgl 源文件: %d" % len(lv_c))

    def build_lv(src):
        h = hashlib.md5(src.encode()).hexdigest()[:10]
        obj = os.path.join(OBJDIR, "lv_" + h + ".o")
        # 时间戳检测：src 比 obj 新则重编（修改源码后缓存自动失效）
        if os.path.exists(obj) and os.path.getmtime(obj) > os.path.getmtime(src):
            return obj, None
        code, err = compile_one(src, obj, cxx=False)
        return (obj, None) if code == 0 else (obj, err)

    with ThreadPoolExecutor(8) as ex:
        results = list(ex.map(build_lv, lv_c))
    for obj, err in results:
        objs.append(obj)
        if err:
            print("[sim] lvgl 编译失败:")
            print(err[:3000])
            sys.exit(1)
    print("[sim] lvgl 编译完成")

    # 2) 项目 C/C++（RadioUI/RadioUiMenu/RadioUiWheel/AppUI/DialEncoder/stub/字体）
    proj = [
        ("sim/main.cpp", True),
        ("sim/radio_stub.cpp", True),
        ("sim/alarm_stub.cpp", True),
        ("sim/weather_stub.cpp", True),
        ("sim/wifi_prov_stub.cpp", True),
        ("sim/ota_stub.cpp", True),
        ("sim/subsync_stub.cpp", True),   # 2.26.2 SubSync 请求层假体
        ("lib/SubSync/SubSync.cpp", True),   # 2.26.2 进度/结果模型 + 纯函数
        ("lib/SubSyncUI/SubSyncUI.cpp", True), # 2.26.2 刷新进度弹窗
        ("lib/RadioBands/RadioBands.cpp", True), # 28: RadioBands (RadioLogic.h include)
        ("lib/RadioUI/RadioUI.cpp", True),
        ("lib/RadioUI/RadioUiMenu.cpp", True),
        ("lib/RadioUI/RadioUiWheel.cpp", True),
        ("lib/RadioUI/RadioUiBandList.cpp", True),  # §17.22 兜底列表（效果稿）
        ("lib/RadioUI/wheel_gear.c", False),
        ("lib/RadioUI/wheel_disc.c", False),
        ("lib/RadioUI/RadioUiTools.cpp", True),
        ("lib/NetRadioUI/NetRadioUI.cpp", True),
        ("lib/NetRadioUI/NetRadioPlayUI.cpp", True),
        ("lib/NetRadioUI/NetSrcPicker.cpp", True),  # npick* 双击源类弹层效果稿（docs/网收双击源类弹层方案.md §7）
        ("lib/WifiProvUI/WifiProvUI.cpp", True),
        ("lib/SettingsUI/SettingsUI.cpp", True),
        ("lib/HwKeys/HwKeys.cpp", True),   # 四物理按键（物理按键与收藏方案；SIM 分支无 GPIO/NVS）
        ("lib/FavStore/FavStore.cpp", True), # 收藏纯逻辑核（sim：RAM 持久化装配在 sim/main.cpp）
        ("lib/FavUI/FavUI.cpp", True),     # 收藏列表页
        ("lib/CastSvc/CastService.cpp", True),  # 音频推送服务管理器+中央仲裁（SIM 分支：无 WiFi/heap 实体）
        ("lib/CastUI/CastUI.cpp", True),  # 音频推送统一播放页（AirPlayUI/DlnaUI 合并；门面在 radio_stub 桩）
        ("lib/WmaDec/src/wma_mem.cpp", True),  # v2-28 WebDAV：WMA 解码 arena（native 形态无 Arduino 依赖）
        ("lib/WmaDec/src/asf_stream.c", True), # v2-28：ASF push 解析
        ("lib/WebDav/WebDav.cpp", True),       # v2-28：WebDAV 纯逻辑层
        ("lib/WebDavUI/WebDavUI.cpp", True),   # v2-28：定阅播放页（stub 桩覆盖 ext 接口）
        ("lib/WebDavUI/WdPlaySkin.cpp", True), # §13：播放覆盖层六皮肤
        ("lib/CrashLog/CrashLog.cpp", True),  # §17.1 关于页崩溃快照（sim 桩分支）
        ("lib/UiFont/UiFont.cpp", True),
        ("lib/UiTheme/UiTheme.cpp", True),  # UI 唯一色源（风格统一方案 P0a）
        ("lib/UiTheme/ui_lcd_grid.c", False),  # 宣纸像素格栅覆层资产（老式液晶主题 2026-10-26）
        ("lib/UiTheme/UiTopbar.cpp", True),  # 顶栏右四件共享构建（P1-5）
        ("lib/UiTheme/UiBattGauge.cpp", True),  # 五段电池组件（标题栏方案 §C.1）
        ("lib/UiTheme/UiMemOverlay.cpp", True),  # 内存余量全局浮层（标题栏方案 v1.4）  # 字体档位访问器（字体大小方案 §4.1；disp_uifont 走 radio_stub 桩）
        ("lib/AlarmClock/AlarmClockLogic.cpp", True),  # 闹钟纯逻辑（SettingsUI 值列表用）
        ("lib/WeatherUI/WeatherUI.cpp", True),
        ("lib/ClockUI/ClockUI.cpp", True),  # v1.4 时钟页（三样式）
        ("lib/WeatherUI/weather_icons.c", False),
        ("lib/LunarCal/LunarCal.cpp", True),
        ("lib/AppUI/AppUI.cpp", True),
        ("lib/BootAnim/BootAnim.cpp", True),
        ("lib/MainMenu/MainMenu.cpp", True),
        ("lib/DialEncoder/DialEncoder.cpp", True),
        ("lib/TuneAccel/TuneAccel.cpp", True),  # §33
        ("lib/RadioUI/stereo_icon.c", False),
        ("src/qr_about.c", False),  # 关于页二维码（A8，方案 B 2026-10-19）
        ("src/font_cn_16.c", False),  # 唯一小档（2026-11-03 归一：cn_14 已删）
        ("src/font_cn_22.c", False),  # 大字档正文 22px（2026-11-03）
        ("src/font_cn_40.c", False),
        ("src/font_scale_16.c", False),
        ("src/font_dseg72.c", False),
                ("src/font_seg_7seg.c", False),
    ("src/font_mono_14.c", False), ("src/font_mono_16.c", False),  # §26 定宽数字,
        ("src/font_strip_clock.c", False),  # 主菜单顶带时钟（Logisoso 21px，2026-11-03）
        ("src/font_flip80.c", False),  # §13 翻页时钟
        ("src/font_heart_48.c", False),
        ("src/font_book_48.c", False),  # menu_book 48px  # 主菜单收藏心形图标字体（FontAwesome U+F004 单字形）
        ("src/font_heart_24.c", False),  # 收藏功能补全：菜单行/网收播放页心形（收藏功能补全方案 §2.4）
        ("src/font_heart_18.c", False),  # 收藏功能补全：收音机页/简约页心形（同上 §3）
        ("src/font_favicons_18.c", False),  # 二轮优化：收藏行图标三字形（电波塔/无线/叉）
    ]
    # 天气图标 C 数组（生成物 32 枚）
    for base, _, files in os.walk(os.path.join(ROOT, "lib", "WeatherUI", "icons")):
        for f in sorted(files):
            if f.endswith(".c"):
                proj.append((os.path.relpath(os.path.join(base, f), ROOT).replace("\\\\", "/"), False))
    # 主菜单彩色图标：定版 F3D 套件（真机源 lib/MainMenu/icons，与 pio 同链）
    # + tw/om 审核套件（gen_menu_icons.py 生成物，sim 专用）
    for f in sorted(os.listdir(os.path.join(ROOT, "lib", "MainMenu", "icons"))):
        if f.endswith(".c"):
            proj.append(("lib/MainMenu/icons/" + f, False))
    for f in sorted(os.listdir(os.path.join(ROOT, "sim", "menu_icons"))):
        if f.endswith(".c"):
            proj.append(("sim/menu_icons/" + f, False))
    # 头文件全局时间戳：任一头文件比 obj 新则重编该项目源
    # （Radio.h 结构体变更曾致旧布局 obj 与新布局混链段错误）
    hdr_mt = 0
    for hd, _, hfs in os.walk(os.path.join(ROOT, "include")):
        for hf in hfs:
            if hf.endswith(".h"):
                hdr_mt = max(hdr_mt, os.path.getmtime(os.path.join(hd, hf)))
    for libd in ("RadioBands", "RadioUI", "Radio", "NetRadioUI", "NetRadio", "NetLogo", "AppUI", "DialEncoder",
                 "WeatherUI", "Weather", "LunarCal", "WifiCreds", "WifiProv",
                 "WifiProvUI", "SettingsUI", "OtaAgent", "HwKeys", "FavStore", "FavUI", "CastSvc", "CastUI", "Dlna", "WmaDec", "WebDav", "WebDavUI"):
        ld = os.path.join(ROOT, "lib", libd)
        if os.path.isdir(ld):
            for hf in os.listdir(ld):
                if hf.endswith(".h"):
                    hdr_mt = max(hdr_mt, os.path.getmtime(os.path.join(ld, hf)))
    for src, cxx in proj:
        h = hashlib.md5(src.encode()).hexdigest()[:8]
        obj = os.path.join(OBJDIR, "p_" + h + ".o")
        objs.append(obj)
        src_path = os.path.join(ROOT, src)
        # NAS 盘 mtime 粒度粗：项目源码一律强制重编（仅 lvgl 走缓存），防旧 obj 静默混入
        pass
        code, err = compile_one(src_path, obj, cxx=cxx)
        if code != 0:
            print("[sim] 编译失败:", src, "\n", err[:2000])
            sys.exit(1)

    # 3) 归档 lvgl objs（分批追加，避开命令行长度限制）+ 链接
    ar_path = os.path.join(ROOT, "sim", "lvgl.a")
    if os.path.exists(ar_path):
        os.remove(ar_path)
    ar_list = [o for o in objs if "lv_" in os.path.basename(o)]
    B = 80
    for i in range(0, len(ar_list), B):
        code, err = run([AR, "rcs", ar_path] + ar_list[i:i + B])
        if code != 0:
            print("[sim] ar 失败:", err[:800])
            sys.exit(1)
    # 显式补索引：分批 rcs 在 MinGW binutils 上偶发不写索引（链接报
    # "Archive has no index; run ranlib"），ranlib 幂等兜底
    ranlib = os.path.join(GCC, "ranlib.exe")
    if os.path.isfile(ranlib):
        code, err = run([ranlib, ar_path])
        if code != 0:
            print("[sim] ranlib 失败:", err[:800])
            sys.exit(1)
    gpp = os.path.join(GCC, "g++.exe")
    # 静态链接 GCC 运行时（与 build_sim_win.py 同修 2026-10-26：免工具链目录 DLL 依赖）
    link = [gpp, "-std=gnu++11", "-static", "-static-libgcc", "-static-libstdc++",
            "-o", os.path.join(ROOT, "sim", "sim.exe")] + \
        [o for o in objs if "lv_" not in os.path.basename(o)] + \
        [ar_path]
    code, err = run(link)
    if code != 0:
        print("[sim] 链接失败:\n", err[-3000:])
        sys.exit(1)
    print("[sim] build OK: sim/sim.exe")


if __name__ == "__main__":
    main()
