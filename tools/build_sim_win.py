#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""交互式 Win32 模拟器构建（真实 LVGL 渲染 + 可操作窗口）"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LV = os.path.join(ROOT, ".pio", "libdeps", "lilygo-t-display-s3", "lvgl")
# 主机 MinGW 工具链：优先 SIM_GCC_BIN 环境变量 → PIO 自带 → 本机 D:\mingw64 回退
GCC = os.environ.get("SIM_GCC_BIN") or os.path.join(os.path.expanduser("~"), ".platformio", "packages",
                                                    "toolchain-gccmingw32", "bin")
if not os.path.isfile(os.path.join(GCC, "g++.exe")):
    GCC = r"D:\mingw64\bin"
AR = os.path.join(GCC, "ar.exe")

INCLUDES = ["-I" + os.path.join(ROOT, "include"),
            "-I" + LV, "-I" + os.path.join(LV, "src"),
            "-I" + os.path.join(ROOT, "lib", "RadioUI"),
            "-I" + os.path.join(ROOT, "lib", "Radio"),
            "-I" + os.path.join(ROOT, "lib", "RadioBands"),
            "-I" + os.path.join(ROOT, "lib", "NetRadioUI"),
            "-I" + os.path.join(ROOT, "lib", "NetLogo"),
            "-I" + os.path.join(ROOT, "lib", "NetRadio"),
            "-I" + os.path.join(ROOT, "lib", "WifiCreds"),
            "-I" + os.path.join(ROOT, "lib", "WifiConn"),  # v2.23.194（stub 在 wifi_prov_stub.cpp）
            "-I" + os.path.join(ROOT, "lib", "OtaAgent"),
            "-I" + os.path.join(ROOT, "lib", "ConfigStore"),
            "-I" + os.path.join(ROOT, "lib", "VolumeMap"),
            "-I" + os.path.join(ROOT, "lib", "SleepTimer"),
            "-I" + os.path.join(ROOT, "lib", "AlarmClock"),
            "-I" + os.path.join(ROOT, "lib", "RbSync"),
            "-I" + os.path.join(ROOT, "lib", "RadioSub"),
            "-I" + os.path.join(ROOT, "lib", "PodSub"),
            "-I" + os.path.join(ROOT, "lib", "SubSync"),   # 2.26.2 订阅强制刷新（进度/结果模型）
            "-I" + os.path.join(ROOT, "lib", "SubSyncUI"), # 2.26.2 刷新进度弹窗
            "-I" + os.path.join(ROOT, "lib", "WifiProv"),
            "-I" + os.path.join(ROOT, "lib", "WifiProvUI"),
            "-I" + os.path.join(ROOT, "lib", "Brightness"),
            "-I" + os.path.join(ROOT, "lib", "UiFont"),
            "-I" + os.path.join(ROOT, "lib", "UiTheme"),  # UI 唯一色源（风格统一；与 build_sim.py 同步）
            "-I" + os.path.join(ROOT, "lib", "HwKeys"),   # 四物理按键（物理按键与收藏方案；与 build_sim.py 同步）
            "-I" + os.path.join(ROOT, "lib", "FavStore"),
            "-I" + os.path.join(ROOT, "lib", "FavUI"),
            "-I" + os.path.join(ROOT, "lib", "CastSvc"),
            "-I" + os.path.join(ROOT, "lib", "CastUI"),
        "-I" + os.path.join(ROOT, "lib", "WebDavUI"),
        "-I" + os.path.join(ROOT, "lib", "WmaDec"),
        "-I" + os.path.join(ROOT, "lib", "WebDav"),
            "-I" + os.path.join(ROOT, "lib", "Dlna"),
            "-I" + os.path.join(ROOT, "lib", "Dlna", "src"),
            "-I" + os.path.join(ROOT, "lib", "AirPlay", "src"),  # AirPlay 门面头（sim 不编协议库本体）  # AirPlay 占位页（与 build_sim.py 同步）
            "-I" + os.path.join(ROOT, "lib", "CrashLog"),  # §17.1 关于页快照（与 build_sim.py 同步）
            "-I" + os.path.join(ROOT, "lib", "LogGate"),  # 2.26.13 日志门头（SettingsUI include；本体不进 sim，stub 在 LogGate.h）
            "-I" + os.path.join(ROOT, "lib", "SettingsUI"),
            "-I" + os.path.join(ROOT, "lib", "RemoteCtl"),  # 远程控制行头（SettingsUI include；本体不进 sim，桩在 radio_stub.cpp）
            "-I" + os.path.join(ROOT, "lib", "WeatherUI"),
            "-I" + os.path.join(ROOT, "lib", "ClockUI"),  # v1.4 时钟独立入口（与 build_sim.py 同步）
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
OBJDIR = os.path.join(ROOT, "sim", "obj")

# 与 build_sim.py 的 proj 清单保持同源（曾因两脚本各自维护而失同步：
# OTA 集成后 win 版缺 ota_stub/WeatherUI/LunarCal 链接必败）
SRC = [
    ("sim/win_main.cpp", True),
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
    ("lib/NetRadioUI/NetSrcPicker.cpp", True),  # npick* 双击源类弹层效果稿（与 build_sim.py 同步）
    ("lib/WifiProvUI/WifiProvUI.cpp", True),
    ("lib/SettingsUI/SettingsUI.cpp", True),
    ("lib/HwKeys/HwKeys.cpp", True),    # 四物理按键（与 build_sim.py 同步；SIM 分支无 GPIO/NVS）
    ("lib/FavStore/FavStore.cpp", True),  # 收藏纯逻辑核（与 build_sim.py 同步）
    ("lib/FavUI/FavUI.cpp", True),      # 收藏列表页（与 build_sim.py 同步）
    ("lib/CastSvc/CastService.cpp", True),  # 音频推送服务管理器（与 build_sim.py 同步）
    ("lib/CastUI/CastUI.cpp", True),  # 音频推送统一播放页（门面在 radio_stub 桩，与 build_sim.py 同步）
    ("lib/WmaDec/src/wma_mem.cpp", True),  # v2-28 WebDAV：WMA 解码 arena（与 build_sim.py 同步）
    ("lib/WmaDec/src/asf_stream.c", True), # v2-28：ASF push 解析（同上）
    ("lib/WebDav/WebDav.cpp", True),       # v2-28：WebDAV 纯逻辑层（同上）
    ("lib/WebDavUI/WebDavUI.cpp", True),   # v2-28：定阅播放页（stub 桩覆盖 ext 接口，同上）
    ("lib/WebDavUI/WdPlaySkin.cpp", True), # §13：播放覆盖层六皮肤
    ("lib/CrashLog/CrashLog.cpp", True),  # §17.1 关于页崩溃快照（sim 桩分支，与 build_sim.py 同步）
    ("lib/UiFont/UiFont.cpp", True),  # 字体档位访问器（字体大小方案 §4.1）
    ("lib/UiTheme/UiTheme.cpp", True),  # UI 唯一色源（风格统一方案 P0a，与 build_sim.py 同步）
    ("lib/UiTheme/ui_lcd_grid.c", False),  # 宣纸像素格栅覆层资产（老式液晶主题 2026-10-26）
    ("lib/UiTheme/UiTopbar.cpp", True),  # 顶栏右四件共享构建（P1-5，与 build_sim.py 同步）
    ("lib/UiTheme/UiBattGauge.cpp", True),  # 五段电池组件（标题栏方案 §C.1，与 build_sim.py 同步）
    ("lib/UiTheme/UiMemOverlay.cpp", True),  # 内存余量全局浮层（标题栏方案 v1.4，与 build_sim.py 同步）
    ("lib/AlarmClock/AlarmClockLogic.cpp", True),  # 闹钟纯逻辑（SettingsUI 值列表用）
    ("lib/WeatherUI/WeatherUI.cpp", True),
    ("lib/ClockUI/ClockUI.cpp", True),  # v1.4 时钟页（三样式，与 build_sim.py 同步）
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
    ("src/font_flip80.c", False),  # §13 翻页时钟（与 build_sim.py 同步）
    ("src/font_heart_48.c", False),
    ("src/font_book_48.c", False),  # menu_book 48px  # 收藏心形图标字体（与 build_sim.py 同步）
    ("src/font_heart_24.c", False),  # 收藏功能补全：菜单行/网收播放页心形
    ("src/font_heart_18.c", False),  # 收藏功能补全：收音机页/简约页心形
    ("src/font_favicons_18.c", False),  # 二轮优化：收藏行图标三字形（电波塔/无线/叉）
]
# 天气图标 C 数组（生成物，与 build_sim.py 同源）
for _base, _, _files in os.walk(os.path.join(ROOT, "lib", "WeatherUI", "icons")):
    for _f in sorted(_files):
        if _f.endswith(".c"):
            SRC.append((os.path.relpath(os.path.join(_base, _f), ROOT).replace("\\\\", "/"), False))
# 主菜单彩色图标：定版 F3D 套件（真机源，与 pio 同链）+ tw/om 审核套件（sim 专用）
for _f in sorted(os.listdir(os.path.join(ROOT, "lib", "MainMenu", "icons"))):
    if _f.endswith(".c"):
        SRC.append(("lib/MainMenu/icons/" + _f, False))
for _f in sorted(os.listdir(os.path.join(ROOT, "sim", "menu_icons"))):
    if _f.endswith(".c"):
        SRC.append(("sim/menu_icons/" + _f, False))


def compile_one(src, obj, cxx):
    cc = os.path.join(GCC, "g++.exe" if cxx else "gcc.exe")
    # SIM_BUILD=真机分支豁免（与 build_sim.py 同步；AirPlayUI 仲裁 gpio/freertos 分支用）
    cmd = [cc, "-std=gnu++11" if cxx else "-std=c11", "-O1", "-w", "-D", "SIM_BUILD"] + INCLUDES + \
        ["-c", src, "-o", obj]
    r = subprocess.run(cmd, capture_output=True, text=True, env=ENV, cwd=ROOT)
    return r.returncode, (r.stderr or "")


def main():
    os.makedirs(OBJDIR, exist_ok=True)
    objs = []
    lv_c = []
    for base, _, files in os.walk(os.path.join(LV, "src")):
        for f in files:
            if f.endswith(".c") and "sdl" not in f and "x11" not in f:
                lv_c.append(os.path.join(base, f))
    print("[win] lvgl 源文件: %d" % len(lv_c))

    import hashlib
    from concurrent.futures import ThreadPoolExecutor

    def build_one(src, cxx):
        h = hashlib.md5(src.encode()).hexdigest()[:10]
        is_lv = src.startswith(LV)
        obj = os.path.join(OBJDIR, ("lv_" if is_lv else "p_") + h + ".o")
        # 仅 lvgl 走 mtime 缓存；项目源一律强制重编（NAS mtime 粒度粗，防旧 obj 混入，
        # 与 build_sim.py 口径一致——Radio.h 结构体变更曾致旧布局 obj 混链段错误）
        if is_lv and os.path.exists(obj) and os.path.getmtime(obj) > os.path.getmtime(src):
            return obj
        code, err = compile_one(src, obj, cxx)
        if code != 0:
            print("[win] 编译失败:", src, "\n", err[:3000])
            sys.exit(1)
        return obj

    tasks = [(s, c) for s, c in SRC] + [(s, False) for s in lv_c]
    with ThreadPoolExecutor(8) as ex:
        for obj in ex.map(lambda t: build_one(t[0], t[1]), tasks):
            objs.append(obj)
    print("[win] 编译完成")

    ar_list = [o for o in objs if "lv_" in os.path.basename(o)]
    proj_objs = [o for o in objs if "lv_" not in os.path.basename(o)]
    ar_path = os.path.join(ROOT, "sim", "lvgl.a")
    if os.path.exists(ar_path):
        os.remove(ar_path)
    B = 80
    for i in range(0, len(ar_list), B):
        r = subprocess.run([AR, "rcs", ar_path] + ar_list[i:i + B],
                           capture_output=True, env=ENV)
        if r.returncode != 0:
            print(r.stderr[:800])
            sys.exit(1)

    gpp = os.path.join(GCC, "g++.exe")

    def link(out_name):
        # 静态链接 GCC 运行时（-static-libgcc/-static-libstdc++/-static）——否则 exe 依赖
        # libgcc_s_dw2-1.dll 等工具链目录 DLL，双击启动时系统 PATH 找不到直接报错
        # （2026-10-26 用户实锤「找不到 libgcc_s_dw2-1.dll」）；-mwindows=无控制台窗口
        cmd = [gpp, "-std=gnu++11", "-o", os.path.join(ROOT, "sim", out_name),
               "-mwindows", "-static", "-static-libgcc", "-static-libstdc++"] \
            + proj_objs + [ar_path, "-lgdi32", "-luser32"]
        return subprocess.run(cmd, capture_output=True, text=True, env=ENV, cwd=ROOT)

    out_name = "sim_ui_v2.exe"
    r = link(out_name)
    if r.returncode != 0 and "Permission denied" in (r.stderr or ""):
        # 旧窗口占用 exe：直接杀掉重链（项目级规范，用户定案 2026-10-12——
        # 旧版落到带后缀新名+提示，实测残留文件堆积且旧窗口数据早失效，无保留价值）
        subprocess.run(["taskkill", "/IM", out_name, "/F"], capture_output=True)
        r = link(out_name)
    if r.returncode != 0:
        print(r.stderr[-3000:])
        sys.exit(1)
    print("[win] build OK: sim/%s （双击运行，键盘操作）" % out_name)


if __name__ == "__main__":
    main()
