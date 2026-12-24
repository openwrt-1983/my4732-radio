# -*- coding: utf-8 -*-
"""比对已发布 manifest 与当前编译 bin 的 SHA。"""
import hashlib
import json

m = json.load(open(".pio/build/lilygo-t-display-s3/release/manifest.json", encoding="utf-8"))
print("release/manifest.json:", m.get("version"), "sha=", str(m.get("sha256"))[:16], "size=", m.get("size"))
cur = hashlib.sha256(open(".pio/build/lilygo-t-display-s3/firmware.bin", "rb").read()).hexdigest()
print("当前编译 bin sha     :", cur[:16], "size=", len(open(".pio/build/lilygo-t-display-s3/firmware.bin", "rb").read()))
print("一致（顶栏两修已在已发布包内）" if m.get("sha256") == cur else "不一致→需升版本重发")
