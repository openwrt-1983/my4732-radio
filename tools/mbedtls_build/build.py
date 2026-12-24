# -*- coding: utf-8 -*-
"""mbedtls TLS1.3 重编（v2：cmake+ninja 直构，绕开 idf.py 的 python 依赖链）。
用法：python tools/mbedtls_build/build.py [--build-only]
"""
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PROJ = os.path.join(ROOT, "tools", "mbedtls_build")
BUILD = os.path.join(PROJ, "build")
LIBS = r"C:/Users/ieomk/.platformio/packages/framework-arduinoespressif32-libs/esp32s3"
IDF = r"C:/Users/ieomk/.platformio/packages/framework-espidf"
TOOLCHAIN = r"C:/Users/ieomk/.platformio/packages/toolchain-xtensa-esp-elf/bin"
CMAKE_BIN = r"C:/Users/ieomk/.platformio/packages/tool-cmake/bin"
NINJA_DIR = r"C:/Users/ieomk/.platformio/packages/tool-ninja"
PYENV = r"C:/Users/ieomk/.platformio/penv/.espidf-5.5.5"
PYBIN = os.path.join(PYENV, "Scripts", "python.exe")

LIBS_TO_COPY = ("libmbedtls.a", "libmbedtls_2.a", "libmbedcrypto.a", "libmbedx509.a")


def env_prep():
    env = os.environ.copy()
    env.pop("MSYSTEM", None)
    env.pop("TERM", None)
    env["IDF_PATH"] = IDF
    env["IDF_PYTHON_ENV_PATH"] = PYENV
    env["PATH"] = ";".join([TOOLCHAIN, CMAKE_BIN, NINJA_DIR,
                            os.path.join(PYENV, "Scripts"), env.get("PATH", "")])
    return env


def prep_sdkconfig():
    s = open(os.path.join(LIBS, "sdkconfig"), encoding="utf-8", errors="replace").read()
    s = s.replace("# CONFIG_MBEDTLS_SSL_PROTO_TLS1_3 is not set",
                  "CONFIG_MBEDTLS_SSL_PROTO_TLS1_3=y")
    s = s.replace("# CONFIG_MBEDTLS_PSA_CRYPTO_C is not set",
                  "CONFIG_MBEDTLS_PSA_CRYPTO_C=y")
    # TLS1.3 应用数据层与 ESP 硬件加速 port 的兼容排查（2026-11-16 实锤：
    # 握手 OK 但 body 0 字节）——改纯软件 AES/SHA（TLS 握手性能降但低带宽无感）
    s = s.replace("CONFIG_MBEDTLS_HARDWARE_AES=y", "# CONFIG_MBEDTLS_HARDWARE_AES is not set")
    s = s.replace("CONFIG_MBEDTLS_HARDWARE_SHA=y", "# CONFIG_MBEDTLS_HARDWARE_SHA is not set")
    assert "CONFIG_MBEDTLS_SSL_PROTO_TLS1_3=y" in s
    open(os.path.join(PROJ, "sdkconfig"), "w", encoding="utf-8", newline="").write(s)
    print("[mbed] sdkconfig ready")


def build():
    env = env_prep()
    cmake = os.path.join(CMAKE_BIN, "cmake.exe")
    cfg = [cmake, "-G", "Ninja", "-S", PROJ, "-B", BUILD,
           "-DIDF_TARGET=esp32s3", "-DPYTHON=" + PYBIN,
           "-DPYTHON_DEPS_CHECKED=1",
           "-DCCACHE_ENABLE=0", "-DCMAKE_BUILD_TYPE="]
    r = subprocess.run(cfg, env=env, capture_output=True, text=True, timeout=900)
    if r.returncode != 0:
        print("CONFIGURE FAIL\n", (r.stdout or "")[-2000:], (r.stderr or "")[-1500:])
        sys.exit(1)
    print("[mbed] configure OK")
    r = subprocess.run([cmake, "--build", BUILD], env=env,
                       capture_output=True, text=True, timeout=1800)
    if r.returncode != 0:
        print("BUILD FAIL\n", (r.stdout or "")[-2500:], (r.stderr or "")[-1000:])
        sys.exit(1)
    print("[mbed] build OK")


def install():
    mb = os.path.join(BUILD, "esp-idf", "mbedtls")
    up = os.path.join(mb, "mbedtls", "library")
    found = {
        "libmbedtls.a": os.path.join(mb, "libmbedtls.a"),      # IDF 组件层（port+esp_crt_bundle）
        "libmbedtls_2.a": os.path.join(up, "libmbedtls.a"),    # 上游 ssl 实现（arduino-libs 里叫 _2）
        "libmbedcrypto.a": os.path.join(up, "libmbedcrypto.a"),
        "libmbedx509.a": os.path.join(up, "libmbedx509.a"),
    }
    for k, v in found.items():
        if not os.path.isfile(v):
            sys.exit("缺库: " + v)
        print("[mbed]", k, os.path.getsize(v), "B")
    # TLS1.3 符号验证（上游 ssl 库必须真含 tls13 才换）
    nm = os.path.join(TOOLCHAIN, "xtensa-esp32s3-elf-nm.exe")
    r = subprocess.run([nm, "-g", found["libmbedtls_2.a"]], capture_output=True, text=True, timeout=120)
    has13 = (r.stdout or "").lower().count("tls13")
    print("[mbed] upstream ssl tls13 symbols:", has13)
    if has13 < 20:
        sys.exit("TLS1.3 符号不足（%d），换库中止" % has13)
    bak = os.path.join(LIBS, "lib", "_mbedtls_backup")
    os.makedirs(bak, exist_ok=True)
    for f in LIBS_TO_COPY:
        dst = os.path.join(LIBS, "lib", f)
        if not os.path.exists(os.path.join(bak, f + ".orig")):
            shutil.copy2(dst, os.path.join(bak, f + ".orig"))
        shutil.copy2(found[f], dst)
        print("[mbed] replaced", f)
    new_hdr = os.path.join(mb, "mbedtls", "include", "mbedtls")
    hdst = os.path.join(LIBS, "include", "mbedtls", "mbedtls", "include", "mbedtls")
    if os.path.isdir(new_hdr) and os.path.isdir(hdst):
        cnt = 0
        for f in os.listdir(new_hdr):
            if f.endswith(".h"):
                shutil.copy2(os.path.join(new_hdr, f), os.path.join(hdst, f))
                cnt += 1
        print("[mbed] headers synced:", cnt)
    print("DONE")


if __name__ == "__main__":
    prep_sdkconfig()
    if "--install" not in sys.argv:  # --install=复用已有库产物直接换
        build()
    if "--build-only" not in sys.argv:
        install()
