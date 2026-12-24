# -*- coding: utf-8 -*-
"""探针：统计所需图标 SVG 的方言（命令集/特殊属性），为自写光栅化器做依据"""
import re
import glob
import sys
import os

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "pkg", "package")

cmds = set()
attrs = set()
files = glob.glob(os.path.join(SRC, "flat", "*.svg")) + glob.glob(os.path.join(SRC, "line", "*.svg"))
fills = set()
for fp in files:
    with open(fp, encoding="utf-8") as fh:
        s = fh.read()
    for d in re.findall(r'\sd="([^"]+)"', s):
        for ch in re.finditer(r"([A-Za-z])", d):
            cmds.add(ch.group(1))
    for a in re.findall(r"\b(transform|stroke|opacity|fill-opacity|gradient|clip-path|mask|filter|use|defs)=", s):
        attrs.add(a)
    for f in re.findall(r'fill="(#[0-9A-Fa-f]+)"', s):
        fills.add(f)

print("文件数:", len(files))
print("path 命令集:", "".join(sorted(cmds)))
print("特殊属性:", attrs if attrs else "无")
print("填充色数:", len(fills))
