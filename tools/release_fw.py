#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""OTA 发布包生成（docs/OTA与心跳上报方案.md §3.3）

读 include/FwVersion.h 校验三段一致性 → 对 firmware.bin 算 SHA256/size →
产出 release/firmware-<ver>.bin + release/manifest.json。
防呆：与上次发布的 manifest.json 比对，版本未递增则中止（防旧版本号覆盖新固件）。

用法：python tools/release_fw.py [--allow-same]
产物：人工拷贝两个文件至 NAS /srv/my4732/fw/（SMB/scp）。
"""
import hashlib
import json
import os
import re
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FWVER_H = os.path.join(ROOT, "include", "FwVersion.h")
BIN = os.path.join(ROOT, ".pio", "build", "lilygo-t-display-s3", "firmware.bin")
REL_DIR = os.path.join(os.path.dirname(BIN), "release")


def read_version():
    txt = open(FWVER_H, encoding="utf-8").read()
    v = {}
    for k in ("MAJOR", "MINOR", "PATCH"):
        m = re.search(r"#define\s+FW_VERSION_%s\s+(\d+)" % k, txt)
        if not m:
            sys.exit("[release] FwVersion.h 缺 FW_VERSION_%s" % k)
        v[k] = int(m.group(1))
    m = re.search(r'#define\s+FW_VERSION_STRING\s+"([^"]+)"', txt)
    if not m:
        sys.exit("[release] FwVersion.h 缺 FW_VERSION_STRING")
    s = m.group(1)
    expect = "%d.%d.%d" % (v["MAJOR"], v["MINOR"], v["PATCH"])
    if s != expect:
        sys.exit("[release] 三段不一致: STRING=%s vs MAJOR.MINOR.PATCH=%s" % (s, expect))
    return s


def ver_tuple(s):
    try:
        return tuple(int(x) for x in s.split("."))
    except ValueError:
        return (0, 0, 0)


def main():
    allow_same = "--allow-same" in sys.argv
    ver = read_version()
    if not os.path.isfile(BIN):
        sys.exit("[release] 找不到 %s（先 env -u MSYSTEM pio run）" % BIN)
    data = open(BIN, "rb").read()
    sha = hashlib.sha256(data).hexdigest()
    size = len(data)

    # 防呆：与上次发布记录比对（比对对象=release/manifest.json，非本次 FwVersion.h）
    last_manifest = os.path.join(REL_DIR, "manifest.json")
    if os.path.isfile(last_manifest):
        try:
            last = json.load(open(last_manifest, encoding="utf-8"))
            lv = last.get("version", "0.0.0")
            if ver_tuple(ver) < ver_tuple(lv):
                sys.exit("[release] 版本回退: 本次 %s < 上次发布 %s（改 FwVersion.h 后重来）" % (ver, lv))
            if ver_tuple(ver) == ver_tuple(lv) and not allow_same:
                sys.exit("[release] 版本未递增: %s 已发布过（升版本号，或 --allow-same 强制覆盖）" % ver)
        except (ValueError, KeyError):
            pass  # 上次记录损坏：跳过比对

    os.makedirs(REL_DIR, exist_ok=True)
    bin_out = os.path.join(REL_DIR, "firmware-%s.bin" % ver)
    open(bin_out, "wb").write(data)
    manifest = {
        "version": ver,
        "url": "/fw/firmware-%s.bin" % ver,
        "size": size,
        "sha256": sha,
        "notes": "",
    }
    man_out = os.path.join(REL_DIR, "manifest.json")
    with open(man_out, "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)
        f.write("\n")
    with open(os.path.join(REL_DIR, "build.info"), "w", encoding="utf-8") as f:
        f.write("build_utc=%s\nversion=%s\nsize=%d\nsha256=%s\n" % (
            time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), ver, size, sha))

    print("[release] v%s  size=%d  sha256=%s" % (ver, size, sha[:16] + "..."))
    print("[release] 产物:")
    print("  %s" % bin_out)
    print("  %s" % man_out)
    print("[release] 下一步: 两文件拷至 NAS /srv/my4732/fw/（旧 bin 保留）；建议 git tag v%s" % ver)


if __name__ == "__main__":
    main()
