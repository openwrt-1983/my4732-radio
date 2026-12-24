"""core3 迁移辅助（2026-09-28）：pioarduino 55.x 的 xtensa 工具链包是"桩包 + tools.json"
布局（真实编译器在 <包>/xtensa-esp-elf/bin/），官方 PIO core 只把 <包>/bin 挂进 PATH，
导致构建报"xtensa-esp32s3-elf-g++ 不是内部或外部命令"。此 pre 脚本在构建前把真实
bin 目录补进 PATH。若日后换用 pioarduino fork core（含 tools.json 支持），本脚本自动
幂等（目录重复加入 PATH 无副作用）。
2026-10-22 适配工具链 15.2.0 布局：新包直接平铺 <包>/bin/（xtensa-esp-elf/ 子目录
取消），两代布局都探测，存在哪个挂哪个。"""
Import("env")
import os

_tc = env.PioPlatform().get_package_dir("toolchain-xtensa-esp-elf") or ""
print("[core3_env] tc dir =", _tc or "(EMPTY)")
for _bin in (os.path.join(_tc, "xtensa-esp-elf", "bin"),  # 14.x 旧布局
             os.path.join(_tc, "bin")):                   # 15.2.0 起平铺布局
    _hit = os.path.isfile(os.path.join(_bin, "xtensa-esp32s3-elf-g++.exe"))
    print("[core3_env] probe", _bin, "->", _hit)
    if _hit:
        env.PrependENVPath("PATH", _bin)


# ===== TLS1.3 全量重建补丁（2026-11-16）=====
# custom_sdkconfig 全量重建时 framework-espidf 会被重装覆盖，本 patch 幂等：
# S3 的 BLE controller 复用 c3 的 bt.c（bt/CMakeLists: CONFIG_IDF_TARGET_ESP32S3 →
# TARGET_SRC_NAME "esp32c3"），该文件调用 esp_ipc_call_blocking——其声明在 esp_ipc.h
# 受 CONFIG_FREERTOS_UNICORE 守卫；pioarduino 全量重建的 include 路径机制下声明不可见
# （双核 sdkconfig 已生效仍 implicit，上游靠公共依赖 include 路径）。补显式声明即可
# （函数实体由双核 libesp_system 提供，链接无碍）。
def _patch_bt_c3_decl():
    pkg = env.PioPlatform().get_package_dir("framework-espidf") or ""
    f = os.path.join(pkg, "components", "bt", "controller", "esp32c3", "bt.c")
    if not os.path.isfile(f):
        print("[core3_env] bt c3 patch: file missing, skip")
        return
    with open(f, "r", encoding="utf-8", errors="replace") as fp:
        s = fp.read()
    MARK = "/* myradio-tls13-patch: esp_ipc_call_blocking extern */"
    if MARK in s:
        print("[core3_env] bt c3 patch: already applied")
        return
    anchor = '#include "esp_ipc.h"'
    if anchor not in s:
        print("[core3_env] bt c3 patch: anchor missing, skip")
        return
    decl = (anchor + "\n" + MARK + "\n"
            "extern esp_err_t esp_ipc_call_blocking(uint32_t cpu_id, "
            "void (*func)(void *arg), void *arg);")
    s = s.replace(anchor, decl, 1)
    with open(f, "w", encoding="utf-8", newline="") as fp:
        fp.write(s)
    print("[core3_env] bt c3 patch: applied")


_patch_bt_c3_decl()
