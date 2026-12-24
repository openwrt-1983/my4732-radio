# -*- coding: utf-8 -*-
"""
tools/webdav_server.py — My4732Radio 配套 WebDAV 服务器（PC/NAS 侧部署组件）

实现 WebDAV 订阅播放所需的最小协议面：OPTIONS / PROPFIND（Depth 0/1）/ GET（Range 续传）/
Basic Auth。纯 Python 标准库，无第三方依赖（Python 3.8+）。

用法：
    python tools/webdav_server.py --dir "H:\\迅雷下载\\有声书" --port 8080 --user radio --pass 1234

- 目录映射：--dir 即 WebDAV 根「/」，其下子目录=设备端一级分类（如 三体一/三体二），
  子目录中的 .wma/.mp3/.flac 文件=设备端二级可播放文件。
- 设备端配置（门户「订阅播放」段）填：http://<PC 的 IP>:8080/ + 上述账号密码。
- 中文文件名：PROPFIND 响应统一 UTF-8 + percent-encoding（RFC 3986，非 unreserved 全编码）。
- Range：支持 bytes=a-b / bytes=a-，206 分片响应（WMA/FLAC 断点续播依赖）。

已知边界（docs/WebDAV订阅播放方案.md §3.1-viii）：
- 仅实现设备端用到的子集（无 LOCK/PUT/DELETE/MKCOL）；写操作返回 403。
- 单线程 Each-Request-Per-Thread（ThreadingHTTPServer），并发足够设备端单客户端浏览+播放。
"""
import argparse
import base64
import html
import os
import re
import socket
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote, quote

MEDIA_EXTS = {'.mp3', '.wma', '.flac', '.m4a', '.aac', '.ogg', '.wav'}
DAV_NS = 'D'

# ---------------------------------------------------------------- percent-encoding
SAFE = set("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~/")


def enc_path(p):
    """路径 percent-encode（保留 '/'；中文/空格/特殊符全编码——与设备端编码器约定一致）"""
    out = []
    for ch in p:
        if ch in SAFE:
            out.append(ch)
        else:
            out.extend('%%%02X' % b for b in ch.encode('utf-8'))
    return ''.join(out)


# ---------------------------------------------------------------- XML 生成
def xml_response(fs_path, url_path, depth, host):
    """PROPFIND 响应体：url_path 目录（depth>=1 时含子项）。返回 bytes。"""
    parts = []

    def entry(href, is_dir, size, mtime):
        disp = unquote(href).rstrip('/')
        disp = disp.rsplit('/', 1)[-1] if '/' in disp else disp
        parts.append(
            '<D:response>'
            '<D:href>%s</D:href>'
            '<D:propstat><D:prop>'
            '<D:displayname>%s</D:displayname>'
            '%s'
            '%s'
            '<D:getlastmodified>%s</D:getlastmodified>'
            '</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat>'
            '</D:response>' % (
                html.escape(href, quote=True),
                html.escape(disp),
                '<D:resourcetype><D:collection/></D:resourcetype>' if is_dir
                else '<D:resourcetype/>',
                ('<D:getcontentlength>%d</D:getcontentlength>' % size) if not is_dir
                else '',
                time.strftime('%a, %d %b %Y %H:%M:%S GMT', time.gmtime(mtime)),
            ))

    # 根/目录自身
    entry(enc_path(url_path), True, 0, os.path.getmtime(fs_path) if os.path.exists(fs_path) else time.time())

    if depth >= 1:
        try:
            names = sorted(os.listdir(fs_path))
        except OSError:
            names = []
        for n in names:
            sub_fs = os.path.join(fs_path, n)
            sub_url = url_path.rstrip('/') + '/' + enc_path(n)
            if os.path.isdir(sub_fs):
                entry(sub_url + '/', True, 0, os.path.getmtime(sub_fs))
            else:
                ext = os.path.splitext(n)[1].lower()
                if ext not in MEDIA_EXTS:
                    continue  # 设备端只列可播放格式（方案 §3.2-2 过滤口径）
                entry(sub_url, False, os.path.getsize(sub_fs), os.path.getmtime(sub_fs))

    body = ('<?xml version="1.0" encoding="utf-8"?>'
            '<D:multistatus xmlns:D="DAV:">%s</D:multistatus>' % ''.join(parts))
    return body.encode('utf-8')


# ---------------------------------------------------------------- Handler
class DavHandler(BaseHTTPRequestHandler):
    server_version = 'My4732RadioDav/1.0'
    protocol_version = 'HTTP/1.1'

    def log_message(self, fmt, *args):
        sys.stderr.write('[dav] %s - %s\n' % (self.address_string(), fmt % args))

    # ---- 认证 ----
    def check_auth(self):
        cfg = self.server.auth  # (user, pwd) 或 None
        if not cfg:
            return True
        h = self.headers.get('Authorization', '')
        if not h.startswith('Basic '):
            return False
        try:
            cred = base64.b64decode(h[6:].strip()).decode('utf-8')
        except Exception:
            return False
        return cred == '%s:%s' % cfg

    def deny(self):
        self.send_response(401)
        self.send_header('WWW-Authenticate', 'Basic realm="my4732radio"')
        self.send_header('Content-Length', '0')
        self.end_headers()

    # ---- 路径安全映射 ----
    def fs_of(self, url_path):
        rel = unquote(url_path).lstrip('/')
        if not rel:
            return self.server.root, '/'
        parts = [p for p in rel.split('/') if p and p not in ('.', '..')]
        fs = self.server.root
        for p in parts:
            fs = os.path.join(fs, p)
        return fs, '/' + '/'.join(parts)

    # ---- 方法 ----
    def do_OPTIONS(self):
        if not self.check_auth():
            return self.deny()
        self.send_response(200)
        self.send_header('DAV', '1')
        self.send_header('MS-Author-Via', 'DAV')
        self.send_header('Allow', 'OPTIONS, PROPFIND, GET')
        self.send_header('Content-Length', '0')
        self.end_headers()

    def do_PROPFIND(self):
        if not self.check_auth():
            return self.deny()
        depth = self.headers.get('Depth', '1')
        try:
            depth = max(0, min(1, int(depth)))
        except ValueError:
            depth = 1
        fs, url = self.fs_of(self.path)
        if not os.path.isdir(fs):
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        body = xml_response(fs, url, depth, self.headers.get('Host', ''))
        self.send_response(207)
        self.send_header('Content-Type', 'application/xml; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if not self.check_auth():
            return self.deny()
        fs, url = self.fs_of(self.path)
        if not os.path.isfile(fs):
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        size = os.path.getsize(fs)
        rng = self.headers.get('Range')
        start, end = 0, size - 1
        code = 200
        if rng:
            m = re.match(r'bytes=(\d*)-(\d*)', rng)
            if m:
                if m.group(1):
                    start = int(m.group(1))
                if m.group(2):
                    end = min(int(m.group(2)), size - 1)
                elif not m.group(1):
                    start = 0
                if start >= size:
                    self.send_response(416)
                    self.send_header('Content-Range', 'bytes */%d' % size)
                    self.send_header('Content-Length', '0')
                    self.end_headers()
                    return
                end = min(end, size - 1)
                code = 206
        length = end - start + 1
        self.send_response(code)
        self.send_header('Content-Type', 'application/octet-stream')
        self.send_header('Content-Length', str(length))
        self.send_header('Accept-Ranges', 'bytes')
        if code == 206:
            self.send_header('Content-Range', 'bytes %d-%d/%d' % (start, end, size))
        self.end_headers()
        with open(fs, 'rb') as fp:
            fp.seek(start)
            remain = length
            while remain > 0:
                chunk = fp.read(min(64 * 1024, remain))
                if not chunk:
                    break
                self.wfile.write(chunk)
                remain -= len(chunk)

    def do_HEAD(self):
        if not self.check_auth():
            return self.deny()
        fs, url = self.fs_of(self.path)
        if not os.path.isfile(fs):
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        self.send_response(200)
        self.send_header('Content-Type', 'application/octet-stream')
        self.send_header('Content-Length', str(os.path.getsize(fs)))
        self.send_header('Accept-Ranges', 'bytes')
        self.end_headers()  # HEAD 不发体（HTTP/1.1 keep-alive 对账）


def main():
    ap = argparse.ArgumentParser(description='My4732Radio WebDAV server (minimal)')
    ap.add_argument('--dir', required=True, help='共享目录（即 WebDAV 根 /）')
    ap.add_argument('--port', type=int, default=8080)
    ap.add_argument('--user', default=None, help='Basic Auth 用户名（缺省=不认证）')
    ap.add_argument('--pass', dest='pwd', default=None, help='Basic Auth 密码')
    ap.add_argument('--host', default='0.0.0.0')
    args = ap.parse_args()

    if not os.path.isdir(args.dir):
        print('目录不存在：%s' % args.dir)
        sys.exit(1)

    srv = ThreadingHTTPServer((args.host, args.port), DavHandler)
    srv.root = os.path.abspath(args.dir)
    srv.auth = (args.user, args.pwd) if args.user else None
    print('WebDAV serving %s at http://*:%d/  auth=%s' %
          (srv.root, args.port, 'on' if srv.auth else 'off'))
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
