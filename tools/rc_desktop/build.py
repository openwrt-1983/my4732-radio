#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""构建 MyRadioRcDesk（绿色单 exe）并输出到 dist/。"""
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))


def cargo_exe():
    p = shutil.which("cargo")
    if p:
        return p
    cand = os.path.expanduser(r"~\.cargo\bin\cargo.exe")
    return cand if os.path.exists(cand) else "cargo"


def main():
    env = os.environ.copy()
    env.pop("MSYSTEM", None)  # 防 MSYS 干扰（项目构建惯例）
    print("== cargo build --release --locked ==")
    r = subprocess.run([cargo_exe(), "build", "--release", "--locked"], cwd=ROOT, env=env)
    if r.returncode != 0:
        sys.exit(r.returncode)

    src = os.path.join(ROOT, "target", "release", "MyRadioRcDesk.exe")
    dist = os.path.join(ROOT, "dist")
    os.makedirs(dist, exist_ok=True)
    dst = os.path.join(dist, "MyRadioRcDesk.exe")
    try:
        shutil.copy2(src, dst)
    except PermissionError:
        print("ERROR: %s 被占用（程序正在运行？先退出再构建）" % dst)
        sys.exit(1)
    with open(dst, "rb") as f:
        data = f.read()
    import hashlib
    print("OK -> %s (%.2f MB, sha256=%s)" % (
        dst, len(data) / 1024.0 / 1024.0, hashlib.sha256(data).hexdigest()[:16]))


if __name__ == "__main__":
    main()
