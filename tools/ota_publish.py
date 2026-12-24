#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""OTA 平台一键发版（docs/OTA发版SOP.md；渠道=OTA 管理平台站点，2026-10-04 v2.23.0 实战定稿）

前置（缺一即中止并提示）：
  1. include/FwVersion.h 版本已递增（必须 > 设备当前运行版本，设备只升不降）；
  2. pio run 编译通过；
  3. python tools/release_fw.py 已产出 release/firmware-<ver>.bin。

用法（推荐 token-file=无人值守；密码可交互输入避免进 shell 历史）：
  C:/.platformio/penv/Scripts/python.exe tools/ota_publish.py --token-file tools/.ota_token
  C:/.platformio/penv/Scripts/python.exe tools/ota_publish.py --user admin --password XXX
  C:/.platformio/penv/Scripts/python.exe tools/ota_publish.py --user admin

流程：读版本 → 校验产物 → [token 直连 | 登录(CSRF)] → multipart 上传（带 expect 互证）→
      activate（token 路径平台强制只升不降）→ 公网 manifest 验证 → 报告。
凭证仅内存；token 文件须 600 权限并 gitignore。401/429 一律 fail-fast 不重试（附录 G）。
"""
import argparse
import getpass
import json
import os
import re
import sys
import urllib.request
import urllib.error
import uuid

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FWVER_H = os.path.join(ROOT, "include", "FwVersion.h")
DEFAULT_BASE = "http://192.168.30.100:20002"          # 平台内网直连（NAS 宿主 Node）
DEFAULT_PUBLIC = "http://ieomkg.myds.me:20001"        # 公网反代（设备侧同一入口）


def read_version():
    txt = open(FWVER_H, encoding="utf-8").read()
    m = re.search(r'#define\s+FW_VERSION_STRING\s+"([^"]+)"', txt)
    if not m:
        sys.exit("[pub] FwVersion.h 缺 FW_VERSION_STRING")
    return m.group(1)


def http(url, data=None, headers=None, method=None, timeout=30):
    req = urllib.request.Request(url, data=data, headers=headers or {}, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, r.read(), dict(r.headers)
    except urllib.error.HTTPError as e:
        return e.code, e.read(), dict(e.headers)


def api_json(base, path, payload, csrf=None, timeout=30):
    """POST JSON；返回 (status, obj)。写操作带 X-CSRF-Token。"""
    h = {"Content-Type": "application/json"}
    if csrf:
        h["X-CSRF-Token"] = csrf
    st, body, _ = http(base + path, json.dumps(payload).encode(), h, "POST", timeout)
    try:
        return st, json.loads(body.decode("utf-8", "replace"))
    except Exception:
        return st, {"raw": body.decode("utf-8", "replace")[:200]}


def multipart(fields, file_field, file_name, file_bytes):
    b = uuid.uuid4().hex
    q = chr(34)  # 双引号（heredoc 转义地狱规避）
    parts = []
    for k, v in fields.items():
        parts.append("--%s\r\nContent-Disposition: form-data; name=%s%s%s\r\n\r\n%s\r\n" % (b, q, k, q, v))
    parts.append("--%s\r\nContent-Disposition: form-data; name=%s%s%s; filename=%s%s%s\r\n"
                 "Content-Type: application/octet-stream\r\n\r\n" % (b, q, file_field, q, q, file_name, q))
    body = "".join(parts).encode("utf-8") + file_bytes + ("\r\n--%s--\r\n" % b).encode()
    ct = "multipart/form-data; boundary=%s" % b
    return ct, body


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--token-file", default=None, help="API 令牌文件（附录 G；无人值守首选，优于密码）")
    ap.add_argument("--channel", default="stable", choices=["stable", "beta"], help="发布通道（附录 H：beta=测试通道，实机验证后 promote 转正）")
    ap.add_argument("--user", default="admin")
    ap.add_argument("--password", default=None, help="不给则交互输入（getpass，不进历史）")
    ap.add_argument("--project", default="my4732radio")
    ap.add_argument("--base", default=DEFAULT_BASE)
    ap.add_argument("--public", default=DEFAULT_PUBLIC)
    ap.add_argument("--notes", default="")
    ap.add_argument("--notes-file", default=None,
                    help="notes 从 UTF-8 文件读（每行一条，≤48B/行≤4 行）。"
                         "命令行传中文经 argv 编码链路不稳（v2.23.10 notes 乱码事故），多行中文一律用本参数")
    a = ap.parse_args()

    ver = read_version()
    bin_path = os.path.join(ROOT, ".pio", "build", "lilygo-t-display-s3",
                            "release", "firmware-%s.bin" % ver)
    if not os.path.isfile(bin_path):
        sys.exit("[pub] 缺 %s —— 先 pio run && python tools/release_fw.py" % bin_path)
    data = open(bin_path, "rb").read()
    if data[0] != 0xE9:
        sys.exit("[pub] bin 首字节非 0xE9（平台防呆也会拒）")
    print("[pub] 版本 %s  bin %d bytes  sha256 前 16=%s"
          % (ver, len(data), __import__("hashlib").sha256(data).hexdigest()[:16]))

    import requests  # PIO python 自带
    s = requests.Session()
    sha_full = __import__("hashlib").sha256(data).hexdigest()
    if a.token_file:
        # token 模式（附录 G）：无登录无 CSRF；401/429 fail-fast（禁止自动重试）
        if not os.path.isfile(a.token_file):
            sys.exit("[pub] 缺 token 文件 %s" % a.token_file)
        token = open(a.token_file, encoding="utf-8").read().strip()
        if not token.startswith("ot_"):
            sys.exit("[pub] token 文件内容须为 ot_ 开头的令牌原文")
        TH = {"Authorization": "Bearer " + token}
        def wcheck(r, what):
            if r.status_code in (401, 429):
                sys.exit("[pub] %s %s（令牌问题，fail-fast 不重试；必要时管理页换令牌）" % (what, r.status_code))
            if r.status_code != 200:
                sys.exit("[pub] %s 失败 %s %s" % (what, r.status_code, r.text[:200]))
    else:
        pwd = a.password or getpass.getpass("平台密码（%s）: " % a.user)
        r = s.post(a.base + "/api/login", json={"username": a.user, "password": pwd}, timeout=15)
        if r.status_code != 200:
            sys.exit("[pub] 登录失败 %s %s" % (r.status_code, r.text[:120]))
        csrf = r.json()["csrf_token"]
        print("[pub] 登录 OK")
        TH = {"X-CSRF-Token": csrf}
        def wcheck(r, what):
            if r.status_code != 200:
                sys.exit("[pub] %s 失败 %s %s" % (what, r.status_code, r.text[:200]))

    # 发布前自查：本地版本必须 > 平台当前 active（agent 纪律，附录 G.4）
    r = s.get(a.base + "/api/projects/%s" % a.project, headers=TH, timeout=15)
    if r.status_code == 200:
        cur = (r.json().get("current") or {}).get("version")
        if cur:
            def vp(v):
                return [int(x) for x in v.split(".")]
            if vp(ver) <= vp(cur):
                sys.exit("[pub] 本地版本 %s 不高于平台当前 %s——请先升 FwVersion.h" % (ver, cur))

    notes = a.notes
    if a.notes_file:
        notes = open(a.notes_file, encoding="utf-8").read().rstrip("\n")  # UTF-8 文件读，绕开 argv 编码
    notes = notes or ("release %s" % ver)
    ct, body = multipart({"version": ver, "notes": notes, "channel": a.channel,
                          "filename": "firmware-%s.bin" % ver,
                          "expect_size": str(len(data)),
                          "expect_sha256": sha_full}, "firmware",
                         "firmware-%s.bin" % ver, data)
    r = s.post(a.base + "/api/projects/%s/firmware" % a.project, data=body,
               headers=dict(TH, **{"Content-Type": ct}), timeout=180)
    if r.status_code == 409:
        ex = (r.json().get("existing") or {})
        if ex.get("sha256") == sha_full and not ex.get("deleted"):
            print("[pub] 版本已存在且内容一致 → 幂等续跑（跳过上传）")
            up = {"id": ex.get("id"), "sha256": ex.get("sha256")}
        else:
            sys.exit("[pub] 版本 %s 已存在且内容不同（existing sha=%s）——必须升 patch，禁止覆盖" % (ver, str(ex.get("sha256"))[:16]))
    else:
        wcheck(r, "上传")
        up = r.json()
    print("[pub] 上传 OK id=%s sha256=%s…" % (up.get("id"), str(up.get("sha256"))[:16]))

    r = s.post(a.base + "/api/projects/%s/activate" % a.project, json={"id": up.get("id"), "channel": a.channel},
               headers=TH, timeout=15)
    wcheck(r, "激活")
    print("[pub] 已发布到 %s 通道: %s" % (a.channel, r.json()))

    murl = "%s/%s/fw/%smanifest.json" % (a.public, a.project, "" if a.channel == "stable" else "beta/")
    try:
        st, body, _ = http(murl, timeout=20)
        man = json.loads(body.decode("utf-8", "replace"))
        ok = (man.get("version") == ver)
        print("[pub] 公网 manifest %s -> %s %s" % (murl, man.get("version"), "一致 ✓" if ok else "不一致 ✗"))
        if not ok:
            sys.exit(1)
    except Exception as e:
        print("[pub] 公网验证失败（不影响发布，人工核对）:", e)

    print("[pub] 完成：设备下次心跳自动升级到 %s" % ver)


if __name__ == "__main__":
    main()
