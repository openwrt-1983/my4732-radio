#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 assets/icon_master.png 生成 exe 资源 .ico 与任务栏/托盘 RGBA。

素材：docs/rc_mockups/rcdesk_icon_B.png（复古收音机方案，1024×1024）。
"""
import os
import sys

from PIL import Image

ROOT = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.join(ROOT, "assets")
SRC = os.path.join(ASSETS, "icon_master.png")


def main():
    im = Image.open(SRC).convert("RGBA")
    im.save(
        os.path.join(ASSETS, "icon.ico"),
        sizes=[(16, 16), (20, 20), (24, 24), (32, 32), (40, 40), (48, 48),
               (64, 64), (128, 128), (256, 256)],
    )
    for size, name in ((32, "icon32.rgba"), (64, "icon64.rgba")):
        raw = im.resize((size, size), Image.LANCZOS).tobytes()
        with open(os.path.join(ASSETS, name), "wb") as f:
            f.write(raw)
    print("icon.ico / icon32.rgba / icon64.rgba regenerated")


if __name__ == "__main__":
    sys.exit(main())
