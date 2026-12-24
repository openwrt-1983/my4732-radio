#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""OTA 真机验收模拟 NAS（docs/OTA与心跳上报方案.md §11 验收工具，一次性）

提供三个端点（对齐 tools/nginx_my4732.conf.sample 的契约）：
  GET /hb?sn=&fw=&epoch=&bc=   → 204，请求行追加 sim/hb_recv.log（心跳证据）
  GET /fw/manifest.json?t=     → 200，json（每次请求时重读 sim/ota_manifest.json，
                                  验收中途改文件即可切场景：正常/坏 sha/不可达关闭）
  GET /fw/<file>               → 200，二进制（serve 目录 sim/ota_fw/）

用法：python tools/ota_test_server.py [port=8088]
文件：sim/ota_manifest.json（脚本启动时若缺失则用 --make 生成默认 9.9.9 manifest）
"""
import http.server
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FWDIR = os.path.join(ROOT, "sim", "ota_fw")
MANIFEST = os.path.join(ROOT, "sim", "ota_manifest.json")
HBLOG = os.path.join(ROOT, "sim", "hb_recv.log")


def default_manifest():
    """以 release 产物为固件源生成 9.9.9 manifest（版本比较必>2.21.0 触发发现新版；
    固件内容=当前 2.21.0 bin，刷写后 FW_VERSION_STRING 不变，无碍链路验证）"""
    rel = os.path.join(ROOT, ".pio", "build", "lilygo-t-display-s3", "release")
    import hashlib
    data = open(os.path.join(rel, "firmware-2.21.0.bin"), "rb").read()
    dst = os.path.join(FWDIR, "firmware-2.21.0.bin")
    os.makedirs(FWDIR, exist_ok=True)
    open(dst, "wb").write(data)
    m = {"version": "9.9.9", "url": "/fw/firmware-2.21.0.bin", "size": len(data),
         "sha256": hashlib.sha256(data).hexdigest(), "notes": "acceptance-test"}
    json.dump(m, open(MANIFEST, "w", encoding="utf-8"), ensure_ascii=False, indent=2)
    print("[srv] default manifest 9.9.9 ->", MANIFEST)


class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.split("?")[0]
        if path == "/hb":
            with open(HBLOG, "a", encoding="utf-8") as f:
                f.write(self.path + "\n")
            self.send_response(204)
            self.end_headers()
            print("[hb]", self.path)
        elif path == "/fw/manifest.json":
            try:
                body = open(MANIFEST, "rb").read()
            except OSError:
                self.send_response(500)
                self.end_headers()
                return
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            print("[manifest]", len(body), "bytes")
        elif path.startswith("/fw/"):
            name = os.path.basename(path)
            fp = os.path.join(FWDIR, name)
            if not os.path.isfile(fp):
                self.send_response(404)
                self.end_headers()
                return
            body = open(fp, "rb").read()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            print("[fw]", name, len(body), "bytes")
        else:
            self.send_response(404)
            self.end_headers()

    def log_message(self, *a):
        pass


if __name__ == "__main__":
    if "--make" in sys.argv or not os.path.isfile(MANIFEST):
        default_manifest()
    port = int(sys.argv[1]) if len(sys.argv) > 1 and sys.argv[1].isdigit() else 8088
    print("[srv] listen 0.0.0.0:%d  manifest=%s  fwdir=%s" % (port, MANIFEST, FWDIR))
    http.server.ThreadingHTTPServer(("0.0.0.0", port), H).serve_forever()
