# -*- coding: utf-8 -*-
"""多通道重试抓取 ArduinoJson 7.4.2 源码（jsDelivr data API 列树 + 三 CDN 轮换逐文件），
vendor 到 lib/ArduinoJson（对齐 AudioI2S 先例）。运行：python tools/weather_icons_src/fetch_arduinojson.py"""
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
DEST = os.path.join(ROOT, "lib", "ArduinoJson")
VER = "7.4.2"

CHANNELS = [
    "https://cdn.jsdelivr.net/gh/bblanchon/ArduinoJson@v" + VER,
    "https://fastly.jsdelivr.net/gh/bblanchon/ArduinoJson@v" + VER,
    "https://raw.githubusercontent.com/bblanchon/ArduinoJson/v" + VER,
]

def fetch(rel, tries=14):
    rel = rel.lstrip("/")
    out = os.path.join(DEST, rel)
    if os.path.isfile(out) and os.path.getsize(out) > 0:
        return True  # 断点续传
    os.makedirs(os.path.dirname(out), exist_ok=True)
    for i in range(tries):
        url = CHANNELS[i % len(CHANNELS)] + "/" + rel
        r = subprocess.run(["curl", "-s", "-m", "30", "-f", "-o", out, url],
                           capture_output=True, text=True)
        if r.returncode == 0 and os.path.getsize(out) > 0:
            return True
        if os.path.exists(out):
            os.remove(out)
        time.sleep(0.5 + i * 0.5)
    return False

def main():
    # 文件树（本地缓存重试）
    tree = os.path.join(HERE, "aj_tree.json")
    if not os.path.isfile(tree):
        ok = False
        for i in range(12):
            r = subprocess.run(["curl", "-s", "-m", "20", "-f", "-o", tree,
                                "https://data.jsdelivr.com/v1/packages/gh/bblanchon/ArduinoJson@"
                                + VER + "?structure=flat"], capture_output=True, text=True)
            if r.returncode == 0:
                ok = True
                break
            time.sleep(1 + i)
        if not ok:
            print("[ERR] 文件树拉取失败")
            return 1
    d = json.load(open(tree, encoding="utf-8"))
    # vendor 范围：src/ 全部 + 根 ArduinoJson.h（v7 是 src/include 式? 以树为准）
    want = [f["name"] for f in d["files"]
            if f["name"].startswith("/src/") or f["name"] == "/ArduinoJson.h"
            or f["name"] == "/LICENSE.md" or f["name"] == "/library.json"
            or f["name"] == "/library.properties"]
    print("待抓文件 %d 个" % len(want))
    fail = []
    for i, rel in enumerate(want):
        if not fetch(rel):
            fail.append(rel)
            print("[FAIL]", rel)
        elif (i + 1) % 10 == 0:
            print("  %d/%d" % (i + 1, len(want)))
    if fail:
        print("[ERR] 失败 %d 个，重跑本脚本续传" % len(fail))
        return 1
    print("[OK] ArduinoJson v%s vendor → %s" % (VER, DEST))
    return 0

if __name__ == "__main__":
    sys.exit(main())
