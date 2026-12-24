#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mock_server.py 加 /api/ota/cfg 真存取（一次性补丁）"""
import re

p = "sim/portal/mock_server.py"
src = open(p, encoding="utf-8").read()

# 1) GET 分支
old1 = '''        elif p == "/api/weather/cfg":
            self._j({"city": "101090601", "custom": True})
        elif p == "/api/weather/search":'''
new1 = '''        elif p == "/api/weather/cfg":
            self._j({"city": "101090601", "custom": True})
        elif p == "/api/ota/cfg":
            self._j({"url": self.OTA_STORE.get("url", ""), "has": bool(self.OTA_STORE.get("url"))})
        elif p == "/api/weather/search":'''
assert src.count(old1) == 1
src = src.replace(old1, new1)

# 2) POST 分支（内联同源校验规则）
old2 = '''        elif p == "/api/weather/cfg":
            self._j({"ok": True})
        elif p == "/api/radio/presets":'''
new2 = '''        elif p == "/api/weather/cfg":
            self._j({"ok": True})
        elif p == "/api/ota/cfg":
            body = json.loads(self._last_body or "{}")
            url = body.get("url")
            if not isinstance(url, str):
                self._j({"err": "url must be string"}, code=400)
            elif url == "" and self.OTA_STORE.get("url") and not body.get("confirm"):
                self._j({"err": "clear needs confirm"}, code=422)
            else:
                # 页内同源规则（otaUrlClean）：小写协议+主机非空+可见 ASCII+≤96 字节
                u2 = url.strip(" \\t")
                pre = u2.startswith("http://") or u2.startswith("https://")
                host_off = 8 if u2.startswith("https://") else 7
                vis = all(0x21 <= ord(ch) <= 0x7E for ch in u2)
                bad = (not pre or len(u2) == host_off
                       or (len(u2) > host_off and u2[host_off] == "/")
                       or not vis or len(u2.encode("utf-8")) > 96)
                if bad:
                    self._j({"err": "url format: lowercase http(s)://, visible ascii, <=96 bytes"}, code=422)
                else:
                    self.OTA_STORE["url"] = u2
                    self._j({"ok": True})
        elif p == "/api/radio/presets":'''
assert src.count(old2) == 1
src = src.replace(old2, new2)

# 3) OTA_STORE 初始化（挂 H 类，找 RD_STORE 同区）
m = re.search(r"^(\s*)RD_STORE(\s*)=\s*\{", src, re.M)
assert m, "RD_STORE init not found"
indent = m.group(1)
src = src.replace(m.group(0),
                  indent + 'OTA_STORE = {"url": "http://192.168.30.100:20001/my4732radio"}\n' + m.group(0), 1)

open(p, "w", encoding="utf-8").write(src)
import ast
ast.parse(src)
print("MOCK_OK + SYNTAX_OK")
