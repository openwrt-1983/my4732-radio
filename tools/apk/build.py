# -*- coding: utf-8 -*-
"""MyRadio 遥控 APK 壳手工流水线（零 Gradle/AGP）：aapt2 → javac → d8 → zip → zipalign → apksigner。
用法：python tools/apk/build.py  （须先按 tools/apk/README.md 布好 sdk/）"""
import os
import shutil
import subprocess
import sys
import zipfile

APK = os.path.dirname(os.path.abspath(__file__))
SDK = os.path.join(APK, "sdk")
BT = os.path.join(SDK, "build-tools", "34.0.0")
AJ = os.path.join(SDK, "platforms", "android-34", "android.jar")
BUILD = os.path.join(APK, "build")
JAVA_HOME = os.environ.get("JAVA_HOME", r"D:\Program Files\GreenSoftWare\dbeaver\jdk-21.0.10")
KEYTOOL = os.path.join(JAVA_HOME, "bin", "keytool.exe")
KEYSTORE = os.path.join(APK, "release.keystore")
# 签名密码：优先环境变量 MYRADIO_KS_PASS；否则首跑随机生成并存 tools/apk/.ks_pass（gitignore 不入库）
KS_PASS = os.environ.get("MYRADIO_KS_PASS")
if not KS_PASS:
    _pf = os.path.join(APK, ".ks_pass")
    if os.path.isfile(_pf):
        with open(_pf, encoding="utf-8") as _f:
            KS_PASS = _f.read().strip()
    if not KS_PASS:
        import secrets
        KS_PASS = secrets.token_urlsafe(12)
        with open(_pf, "w", encoding="utf-8") as _f:
            _f.write(KS_PASS + "\n")
        print("[ks] 已随机生成签名密码 →", _pf)
OUT = os.path.join(APK, "MyRadio-rc-v%s.apk" % "1.1")


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode != 0:
        print("FAIL:", " ".join(cmd[:3]), "\n", (r.stdout or "")[-1500:], (r.stderr or "")[-1500:])
        sys.exit(1)
    return r


def main():
    if not (os.path.isfile(os.path.join(BT, "aapt2.exe")) and os.path.isfile(AJ)):
        sys.exit("sdk/ 未布好：缺 aapt2.exe 或 android.jar")
    if os.path.isdir(BUILD):
        shutil.rmtree(BUILD, ignore_errors=True)
    os.makedirs(os.path.join(BUILD, "gen"))
    os.makedirs(os.path.join(BUILD, "classes"))
    os.makedirs(os.path.join(BUILD, "dex"))

    aapt2 = os.path.join(BT, "aapt2.exe")
    # 1) compile 资源（styles + mipmap 图标）
    flats = os.path.join(BUILD, "res.zip")
    rc = subprocess.run([aapt2, "compile", "--dir", os.path.join(APK, "res"),
                         "-o", flats], capture_output=True, text=True)
    if rc.returncode != 0:
        sys.exit("aapt2 compile:\n" + rc.stderr[-1500:])
    # 2) link（manifest+资源+android.jar → 壳 APK 骨架 + R.java）
    run([aapt2, "link", "-o", os.path.join(BUILD, "unsigned.apk"),
         "-I", AJ, "--manifest", os.path.join(APK, "AndroidManifest.xml"),
         "--java", os.path.join(BUILD, "gen"), "--auto-add-overlay", flats])

    # 3) javac（R.java + MainActivity；--release 11 用系统 JDK21）
    javac = os.path.join(JAVA_HOME, "bin", "javac.exe")
    srcs = []
    for root, _, files in os.walk(os.path.join(BUILD, "gen")):
        srcs += [os.path.join(root, f) for f in files if f.endswith(".java")]
    srcs += [os.path.join(root, f)
             for root, _, fs in os.walk(os.path.join(APK, "java"))
             for f in fs if f.endswith(".java")]
    run([javac, "--release", "11", "-classpath", AJ, "-d",
         os.path.join(BUILD, "classes")] + srcs)

    # 4) d8 → classes.dex
    d8 = os.path.join(BT, "d8.bat")
    cls = []
    for root, _, files in os.walk(os.path.join(BUILD, "classes")):
        cls += [os.path.join(root, f) for f in files if f.endswith(".class")]
    run([d8, "--release", "--lib", AJ, "--min-api", "26",
         "--output", os.path.join(BUILD, "dex")] + cls)

    # 5) classes.dex 追加进 APK
    dex = os.path.join(BUILD, "dex", "classes.dex")
    with zipfile.ZipFile(os.path.join(BUILD, "unsigned.apk"), "a") as z:
        z.write(dex, "classes.dex")

    # 6) zipalign
    run([os.path.join(BT, "zipalign.exe"), "-f", "-p", "4",
         os.path.join(BUILD, "unsigned.apk"), os.path.join(BUILD, "aligned.apk")])

    # 7) keystore（首建生成）+ 签名
    if not os.path.isfile(KEYSTORE):
        run([KEYTOOL, "-genkeypair", "-alias", "myradio", "-keyalg", "RSA",
             "-keysize", "2048", "-validity", "10000",
             "-dname", "CN=MyRadio RC", "-storepass", KS_PASS, "-keypass", KS_PASS,
             "-keystore", KEYSTORE])
    run([os.path.join(BT, "apksigner.bat"), "sign",
         "--ks", KEYSTORE, "--ks-pass", "pass:" + KS_PASS,
         "--key-pass", "pass:" + KS_PASS,
         "--out", OUT, os.path.join(BUILD, "aligned.apk")])

    # 8) verify
    run([os.path.join(BT, "apksigner.bat"), "verify", OUT])
    print("[OK]", OUT, os.path.getsize(OUT), "bytes")


if __name__ == "__main__":
    main()
