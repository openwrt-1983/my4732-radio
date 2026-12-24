# -*- coding: utf-8 -*-
"""门户页 PC mock 服务器（127.0.0.1:8765）——浏览器验收用。
GET 覆盖页面全部数据接口；POST 按路径返回结构化结果，?case= 切换场景：
  ok（默认，含 report）/ err（设备明确拒绝）/ 413（超限）。
GET /api/txt/net?case=full 返回 8 类近满额目录。用法：python sim/portal/mock_server.py"""
import http.server
import json
import os
from urllib.parse import urlparse, parse_qs

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# ---- 天气搜索真码表（tools/city_table_src/city_3240.csv，与设备端 WeatherCities 同源数据） ----
import csv as _csv

CITY_CSV = os.path.join(ROOT, 'tools', 'city_table_src', 'city_3240.csv')


def _city_label(prov, city, county):
    segs = [s for s in (prov.strip(), city.strip(), county.strip()) if s]
    out = []
    for s in segs:
        if out and (out[-1] == s or out[-1] + "市" == s):
            continue  # 相邻去重 / 包含去重（北京 北京市 → 北京）
        out.append(s)
    return " ".join(out)


CITY_TABLE = []
with open(CITY_CSV, encoding="gbk") as _f:
    _rd = _csv.reader(_f)
    next(_rd, None)
    for _r in _rd:
        _r = (_r + [""] * 6)[:6]
        _code, _county, _city, _prov = _r[0], _r[2], _r[3], _r[4]
        if not _code.isdigit() or len(_code) != 9:
            continue
        CITY_TABLE.append((int(_code), _city_label(_prov, _city, _county),
                           _prov.strip(), _city.strip(), _county.strip()))


def _city_suffix_variants(s):
    cands = [s]
    for suf in ("区", "县", "市", "旗"):
        if s.endswith(suf) and len(s) > 1:
            cands.append(s[: -len(suf)])
    return cands


def city_search(q, limit=10):
    """多段空格切分，每段在 省|市|县区 文本中子串 AND；末段可剥后缀；
    单段查询时精确名（县区/市 == 段）排前。返回 (hits, truncated)。"""
    q = (q or "").strip()
    if not q or all(ord(c) < 0x80 for c in q):
        return [], False
    segs = [s for s in q.split() if s]
    hits = []
    for it in CITY_TABLE:
        full = it[2] + "|" + it[3] + "|" + it[4]
        ok = True
        for si, s in enumerate(segs):
            cands = _city_suffix_variants(s) if si == len(segs) - 1 else [s]
            if not any(c and c in full for c in cands):
                ok = False
                break
        if ok:
            hits.append(it)
    if len(segs) == 1:
        names_of = lambda it: {it[4], it[3]} | set(_city_suffix_variants(segs[0]))
        hits.sort(key=lambda it: 0 if segs[0] in names_of(it) else 1)
    return hits[:limit], len(hits) > limit

CATS2 = ('NET_CATEGORY_COUNT = 2\n'
         'CATEGORY_NAME_0 = "默认"\nCATEGORY_CONTENT_0_START\n'
         '中国之声,http://ngcdn001.cnr.cn/live/zgzs/index.m3u8\n'
         '经济之声,http://ngcdn001.cnr.cn/live/jjzs/index.m3u8\n'
         '怀集音乐之声,http://lhttp.qingting.fm/live/4804/64k.mp3\n'
         'CATEGORY_CONTENT_0_END\n'
         'CATEGORY_NAME_1 = "大猫电台"\nCATEGORY_CONTENT_1_START\n'
         '大猫怀旧音乐,http://183.220.53.251:7999/01\n'
         '大猫榜单音乐,http://183.220.53.251:7999/02\n'
         'CATEGORY_CONTENT_1_END\n')


def cats_full():
    out = 'NET_CATEGORY_COUNT = 8\n'
    for c in range(8):
        out += 'CATEGORY_NAME_%d = "分类%d"\nCATEGORY_CONTENT_%d_START\n' % (c, c, c)
        for s in range(120):
            out += '台%d_%d,http://192.168.1.%d:%d/stream\n' % (c, s, 10 + c, 8000 + s)
        out += 'CATEGORY_CONTENT_%d_END\n' % c
    return out


def builtin_fm_line():
    # 附录 T（2026-10-31）：与真机内置台名兜底同账——无用户表时导出外观=内置表
    # （lib/Radio/StationNames.h 单一数据源，正则直读；码表改动 mock 自动跟随）。
    # 台名预裁剪 48B 整字符（设备端 builtinFmFill 的 ctxClipUtf8 同语义），
    # 否则页面会多出"超 48 字节"提示——真机导出物不会有的假差异。
    import re as _re2
    path = os.path.join(ROOT, 'lib', 'Radio', 'StationNames.h')
    rows = _re2.findall(r'\{(\d+),\s*"([^"]+)"\}', open(path, encoding='utf-8').read())
    def clip48(s):
        b = s.encode('utf-8')
        if len(b) <= 48:
            return s
        return b[:48].decode('utf-8', errors='ignore')
    return 'stationname = ' + ','.join('%s=%s' % (f, clip48(n)) for f, n in rows) + '\n'


FM_LINE = builtin_fm_line()


class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    # 电台列表 per-band 内存存储（附录 L：差异化数据 + POST 落存，保存→复拉对账可走通）
    # 网格已核（2026-10-12 LW 拆分）：97500/99900 ∈调频(50k)；198-153=45 %9=0 ∈长波；630/891-531=99/360 %9=0 ∈中波
    OTA_STORE = {"url": "http://ieomkg.myds.me:20001/my4732radio", "dirurl": ""}
    WX_CITY = "101090601"
    FM_TEXT = FM_LINE
    NET_TEXT = CATS2
    WIFI_LIST = [
        {"i": 0, "s": "Bright-R1D", "hasP": True},
        {"i": 1, "s": "Tenda_22DB10", "hasP": True},
        {"i": 2, "s": "Phone-Hotspot", "hasP": True},
    ]
    MOCK_STATUS = {"st": "wait", "s": "", "ip": "", "err": ""}
    RD_STORE = {
        0: {"rev": 5, "slots": [{"f": 97500, "n": "北京音乐广播"}, {"f": 99900, "n": "音乐之声"}]},
        1: {"rev": 3, "slots": [{"f": 198, "n": "长波测试"}]},
        2: {"rev": 2, "slots": [{"f": 630, "n": "经济之声"}, {"f": 891, "n": "中国之声"}]},
    }
    for _b in range(3, 19):
        RD_STORE[_b] = {"rev": 1, "slots": []}
    # §11：WebDav 配置内存态（pwd 内部持有；GET 永不回传——镜像 hWdavGet :1178）
    # 预置演示配置=浏览器走查可直接看到回显/「已设置」占位
    WD_STORE = {"url": "http://192.168.1.10:5005/", "user": "demo", "pwd": "demopass", "dir": "/media/"}
    WD_LAST_WRITE = [0.0]  # §11 互审 F3：429 写限流（进程级 500ms 窗，镜像设备全局 apiWriteGuard）

    def _raw(self, body, ctype="application/json; charset=utf-8", code=200):
        b = body if isinstance(body, bytes) else body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def _j(self, obj, code=200):
        self._raw(json.dumps(obj, ensure_ascii=False), code=code)

    def do_GET(self):
        u = urlparse(self.path)
        p, q = u.path, parse_qs(u.query)
        if p in ("/", "/index.html"):
            b = open(os.path.join(ROOT, "sim/portal/index.html"), "rb").read()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(b)))
            self.send_header("Cache-Control", "no-store")  # 生成器重写期间防浏览器吃到旧缓存页
            self.end_headers()
            self.wfile.write(b)
        elif p == "/api/scan":
            # 12 个信号（2026-10-27 门户 WiFi 分页需求）：走两段展开 5→10→12
            self._j({"phase": "ready", "age": 1, "list": [
                {"s": "Bright-R1D", "r": -41, "l": True},
                {"s": "Tenda_22DB10", "r": -58, "l": True},
                {"s": "CMCC-Web", "r": -63, "l": True},
                {"s": "ChinaNet-Ax3Q", "r": -66, "l": True},
                {"s": "TP-LINK_886", "r": -68, "l": True},
                {"s": "Xiaomi_Router", "r": -70, "l": True},
                {"s": "Office-5G", "r": -74, "l": True},
                {"s": "FAST_A62C", "r": -76, "l": True},
                {"s": "Guest-WiFi", "r": -78, "l": False},
                {"s": "Moon-2.4G", "r": -79, "l": True},
                {"s": "H3C_Office", "r": -80, "l": True},
                {"s": "", "r": -81, "l": False}]})
        elif p == "/api/wifi/list":
            self._j(H.WIFI_LIST)
        elif p == "/api/status":
            self._j(H.MOCK_STATUS)
        elif p == "/api/txt/fm":
            if q.get("case", [""])[0] == "empty":
                self._raw("", ctype="text/plain; charset=utf-8")
            else:
                self._raw(H.FM_TEXT, ctype="text/plain; charset=utf-8")
        elif p == "/api/txt/net":
            _case = q.get("case", [""])[0]
            if _case == "empty":
                self._raw("NET_CATEGORY_COUNT = 0\n", ctype="text/plain; charset=utf-8")
            else:
                self._raw(cats_full() if _case == "full" else H.NET_TEXT,
                          ctype="text/plain; charset=utf-8")
        elif p == "/api/weather/cfg":
            self._j({"city": H.WX_CITY, "custom": bool(H.WX_CITY)})  # 附录 O：未配置=空回显（对齐 hWeatherGet）
        elif p == "/api/ota/cfg":
            u = self.OTA_STORE.get("url", "")
            d = self.OTA_STORE.get("dirurl", "")
            self._j({"url": u, "has": True, "dirurl": d, "dirHas": bool(d),
                     "dirEff": d or u})
        elif p == "/api/webdav/cfg":
            w = self.WD_STORE  # §11：镜像 hWdavGet（url/user/dir/has/pwdSet；pwd 永不回传）
            self._j({"url": w["url"], "user": w["user"], "dir": w["dir"],
                     "has": bool(w["url"]), "pwdSet": bool(w["pwd"])})
        elif p == "/api/weather/search":
            q = parse_qs(u.query).get("q", [""])[0]
            if q.isdigit() and 6 <= len(q) <= 12:
                # 与设备端 hWeatherSearch 对齐（2026-10-27 iOS 兼容批）：纯数字=按码精确反查
                code = int(q)
                hit = next(({"code": c, "label": lb} for c, lb, _, _, _ in CITY_TABLE
                            if c == code), None)
                self._j({"ok": True, "list": [hit] if hit else [], "truncated": False})
            else:
                hits, trunc = city_search(q)
                self._j({"ok": True, "list": [{"code": c, "label": lb} for c, lb, _, _, _ in hits],
                         "truncated": trunc})
        elif p == "/api/radio/presets":
            case = parse_qs(u.query).get("case", [""])[0]
            if case == "broken":
                self._j({"rev": 7, "empty": False, "broken": True, "slots": []})
            else:
                band = int(parse_qs(u.query).get("band", ["0"])[0])
                rec = self.RD_STORE.get(band, {"rev": 1, "slots": []})
                slots = list(rec["slots"]) + [{"f": 0, "n": ""}] * (20 - len(rec["slots"]))
                self._j({"rev": rec["rev"], "empty": len(rec["slots"]) == 0,
                         "broken": False, "slots": slots})
        else:
            self._j({"err": "mock"})

    def do_POST(self):
        u = urlparse(self.path)
        p = u.path
        case = parse_qs(u.query).get("case", ["ok"])[0]
        ln = int(self.headers.get("Content-Length", 0) or 0)
        self._last_body = self.rfile.read(ln) if ln else b""
        if case == "413":
            self._j({"err": "too large"}, code=413)
            return
        if case == "err":
            if p == "/api/txt/fm":
                self._j({"ok": False, "err": "[stationname] 无法解析，剔除：'xxx'"})
            elif p == "/api/txt/net":
                self._j({"ok": False, "err": "目录写入失败"})
            else:
                self._j({"ok": False, "err": "mock 拒绝"})
            return
        if p == "/api/_mock/status":  # 测试钩子（附录 P）：POST {"st":"ok","s":..,"ip":..,"err":..}
            body = json.loads(self._last_body or b"{}")
            H.MOCK_STATUS = {"st": str(body.get("st", H.MOCK_STATUS["st"])),
                             "s": str(body.get("s", H.MOCK_STATUS["s"])),
                             "ip": str(body.get("ip", H.MOCK_STATUS["ip"])),
                             "err": str(body.get("err", H.MOCK_STATUS["err"]))}
            self._j({"ok": True, "status": H.MOCK_STATUS})
        elif p == "/api/save":
            if case == "409":
                self._j({"ok": False, "err": "busy"}, code=409)  # OK_CLOSING 镜像
                return
            body = json.loads(self._last_body or b"{}")
            H.MOCK_STATUS = {"st": "conn", "s": str(body.get("s", "") or ""), "ip": "", "err": ""}
            import threading as _th

            def _finish():
                import time as _t
                _t.sleep(1.2)
                H.MOCK_STATUS = {"st": "ok" if case != "failconn" else "fail",
                                 "s": str(body.get("s", "") or ""),
                                 "ip": "192.168.1.42" if case != "failconn" else "",
                                 "err": "" if case != "failconn" else "NO_AP_FOUND"}
            _th.Thread(target=_finish, daemon=True).start()
            self._j({"ok": True})
        elif p == "/api/wifi/set":
            body = json.loads(self._last_body or b"{}")
            s = str(body.get("s", "") or "")
            pw = str(body.get("p", "") or "")
            H.WIFI_LIST = [x for x in H.WIFI_LIST if x["s"] != s]  # 同名去重
            H.WIFI_LIST.insert(0, {"i": 0, "s": s, "hasP": bool(pw)})  # 置顶
            H.WIFI_LIST = H.WIFI_LIST[:5]  # 满员淘汰末位
            for k, x in enumerate(H.WIFI_LIST):
                x["i"] = k
            self._j({"ok": True})
        elif p == "/api/wifi/del":
            body = json.loads(self._last_body or b"{}")
            di = body.get("i", -1)
            H.WIFI_LIST = [x for k, x in enumerate(H.WIFI_LIST) if k != di]
            for k, x in enumerate(H.WIFI_LIST):
                x["i"] = k
            self._j({"ok": True})
        elif p == "/api/wifi/top":
            body = json.loads(self._last_body or b"{}")
            ti = body.get("i", -1)
            if 0 <= ti < len(H.WIFI_LIST):
                H.WIFI_LIST.insert(0, H.WIFI_LIST.pop(ti))
                for k, x in enumerate(H.WIFI_LIST):
                    x["i"] = k
            self._j({"ok": True})
        elif p == "/api/txt/fm":
            _fm = (self._last_body or b"").decode("utf-8", errors="replace")
            if not _fm.strip():
                self._j({"err": "empty text"}, code=400)  # 设备 configTxtImport 空文本 400 同账
                return
            H.FM_TEXT = _fm
            self._j({"ok": True, "report": "[stationname] 导入 %d 条" % _fm.count("=")})
        elif p == "/api/txt/net":
            _nt = (self._last_body or b"").decode("utf-8", errors="replace")
            if "http" not in _nt:
                self._j({"err": "no live category"}, code=422)  # 设备 catsOut==0 422 近似同账
                return
            H.NET_TEXT = _nt
            self._j({"ok": True, "report": "目录导入：%d 类" % _nt.count("_START")})
        elif p == "/api/weather/cfg":
            import re as _re
            body = json.loads(self._last_body or b"{}")
            if "city" not in body or not isinstance(body["city"], str):
                self._j({"err": "no field"}, code=400)  # 镜像 hWeatherSet 类型门（附录 O P0-1）
                return
            city = body["city"]
            if city == "":
                H.WX_CITY = ""  # 显式空串=清空恢复默认（严格匹配，空白串仍 422）
                self._j({"ok": True})
                return
            if not _re.match(r"^\d{6,12}$", city):
                self._j({"err": "city code 6..12 digits"}, code=422)
                return
            H.WX_CITY = city
            self._j({"ok": True})
        elif p == "/api/sys/reboot":
            # 真机此刻 ESP.restart()；mock 常驻不重启——页面轮询 /api/status 会立即成功并刷新
            self._j({"ok": True})
        elif p == "/api/ota/cfg":
            # v3 契约（附录 P.2 六条）：类型判断→缺字段不动→confirm 仅 url→原子先验后写
            body = json.loads(self._last_body or "{}")
            has_url = "url" in body
            has_dir = "dirurl" in body
            if not has_url and not has_dir:
                self._j({"err": "no field"}, code=400)
                return
            url = body.get("url")
            dirurl = body.get("dirurl")
            if has_url and not isinstance(url, str):
                self._j({"err": "url must be string"}, code=400)
                return
            if has_dir and not isinstance(dirurl, str):
                self._j({"err": "dirurl must be string"}, code=400)
                return
            if has_url and url == "" and self.OTA_STORE.get("url") and not body.get("confirm"):
                self._j({"err": "clear needs confirm"}, code=422)
                return

            def _valid(v):
                u2 = v.strip(" \t")
                if u2 == "":
                    return True, ""  # 清除语义（OtaUrl 规则 2）
                pre = u2.startswith("http://") or u2.startswith("https://")
                host_off = 8 if u2.startswith("https://") else 7
                vis = all(0x21 <= ord(ch) <= 0x7E for ch in u2)
                bad = (not pre or len(u2) == host_off
                       or (len(u2) > host_off and u2[host_off] == "/")
                       or not vis or len(u2.encode("utf-8")) > 96)
                return (not bad), u2

            if has_url:
                ok_u, clean_u = _valid(url)
                if not ok_u:
                    self._j({"err": "url: lowercase http(s)://, visible ascii, <=96 bytes"}, code=422)
                    return
            if has_dir:
                ok_d, clean_d = _valid(dirurl)
                if not ok_d:
                    self._j({"err": "dirurl: lowercase http(s)://, visible ascii, <=96 bytes"}, code=422)
                    return
            if has_url:
                self.OTA_STORE["url"] = "" if url.strip(" \t") == "" else url.strip(" \t")
            if has_dir:
                self.OTA_STORE["dirurl"] = "" if dirurl.strip(" \t") == "" else dirurl.strip(" \t")
            self._j({"ok": True})
        elif p == "/api/net/reseed":
            H.NET_TEXT = CATS2
            self._j({"ok": True})
        elif p == "/api/webdav/cfg":
            # §11：镜像 hWdavSet（WifiProv.cpp:1196-1308）七条契约——
            # ①字段全显式 ②真缓冲预校验任一败零写 422 ③缺字段不动（pwd 缺失=保留）
            # ④全缺 400 no-field（clrPwd 单独算字段）⑤url 清空需 confirm（清空=四清含 pwd）
            # ⑥clrPwd 免 confirm 只清 pwd（user 由 user 字段决定——镜像设备，勿按 wdCfgClean 连清）
            # ⑦pwd:"" 且无 clrPwd 且【url 字段缺席】才 422（:1255 是 !hasUrl 的不对称，精确镜像）
            # 校验用字节长（对齐 C trimCopy 口径的【应拒】形态；真机截断语义=挂账 §11.3-6）
            import time as _t2
            now = _t2.time()
            if now - H.WD_LAST_WRITE[0] < 0.5:
                self._j({"err": "busy"}, code=429)
                return
            H.WD_LAST_WRITE[0] = now
            raw = self._last_body or b""
            if len(raw) > 512:
                self._j({"err": "too large"}, code=413)
                return
            try:
                body = json.loads(raw or b"{}")
            except Exception:
                self._j({"err": "bad json"}, code=400)
                return
            if not isinstance(body, dict):
                self._j({"err": "bad json"}, code=400)
                return

            def _bs(v):
                return isinstance(v, str)

            has = {k: (k in body) for k in ("url", "user", "dir", "pwd")}
            has_clrpwd = "clrPwd" in body
            if not any(has.values()) and not has_clrpwd:
                self._j({"err": "no field"}, code=400)
                return
            for k in ("url", "user", "dir", "pwd"):
                if has[k] and not _bs(body[k]):
                    self._j({"err": k + " must be string"}, code=400)
                    return
            clr = bool(body.get("clrPwd"))
            w = self.WD_STORE
            url_clear = has["url"] and body["url"].strip(" \t") == ""
            if has["url"] and body["url"] == "" and w["url"] and not body.get("confirm"):
                self._j({"err": "clear needs confirm"}, code=422)
                return
            if has["pwd"] and body["pwd"] == "" and not clr and not has["url"]:
                self._j({"err": "pwd clear needs clrPwd"}, code=422)
                return

            def _blen(s):
                return len(s.encode("utf-8"))

            # 字段校验（缺字段=用原值，镜像 hWdavSet 预校验用原值+新值混合）
            u2 = body["url"].strip(" \t") if has["url"] else w["url"]
            user2 = body["user"] if has["user"] else w["user"]
            dir2 = body["dir"] if has["dir"] else w["dir"]
            if u2:
                if not (u2.startswith("http://") or u2.startswith("https://")):
                    self._j({"err": "url: 协议需为小写 http:// 或 https://"}, code=422)
                    return
                rest = u2.split("://", 1)[1]
                if any(c in rest for c in "@?#%\"\\") or not all(0x21 <= ord(c) <= 0x7E for c in u2):
                    self._j({"err": "url: 不允许查询/锚/userinfo/百分号/引号/反斜杠"}, code=422)
                    return
                host, sep, after = rest.partition("/")
                if not host:
                    self._j({"err": "url: 主机为空"}, code=422)
                    return
                # 2026-11-19：允许路径（WebDAV 可挂 /dav 等子路径）；压缩连续 /、补尾 /
                p = ("/" + after) if sep else "/"
                while "//" in p:
                    p = p.replace("//", "/")
                if not p.endswith("/"):
                    p += "/"
                u2 = u2[: len(u2) - (len(after) + (1 if sep else 0))] + p
                if _blen(u2) > 128:
                    self._j({"err": "url: 长度超 128 字节"}, code=422)
                    return
            if user2:
                if any(ord(c) < 0x20 or ord(c) == 0x7F or c == ":" for c in user2) or _blen(user2) > 63:
                    self._j({"err": "user: 控制字符/冒号/超 63 字节"}, code=422)
                    return
            pwd2 = body["pwd"] if has["pwd"] else w["pwd"]
            if pwd2 and _blen(pwd2) > 63:
                self._j({"err": "pwd: 超 63 字节"}, code=422)
                return
            if dir2:
                if not dir2.startswith("/"):
                    dir2 = "/" + dir2
                import re as _re3
                dir2 = _re3.sub("/{2,}", "/", dir2)
                if len(dir2) > 1 and not dir2.endswith("/"):
                    dir2 += "/"
                if _blen(dir2) > 128:
                    self._j({"err": "dir: 超 128 字节"}, code=422)
                    return
            # 落存（缺字段不动；url 清空=四清；clrPwd 只清 pwd）
            if url_clear:
                w.update({"url": "", "user": "", "pwd": "", "dir": ""})
            else:
                if has["url"]:
                    w["url"] = u2
                if has["user"]:
                    w["user"] = user2
                if has["dir"]:
                    w["dir"] = dir2
                if has["pwd"]:
                    w["pwd"] = "" if (clr or body["pwd"] == "") else body["pwd"]
                if clr:
                    w["pwd"] = ""
            self._j({"ok": True})
        elif p == "/api/radio/presets":
            if case == "err":
                self._j({"err": "slot 0 freq not on grid"}, code=422)
            elif case == "409":
                self._j({"err": "rev 6 != 5"}, code=409)
            elif case == "413":
                self._j({"err": "band table over limit"}, code=413)
            else:
                body = json.loads(self._last_body or "{}")
                band = int(body.get("band", -1))
                rev = int(body.get("rev", 0))
                slots = [{"f": int(s.get("f", 0) or 0), "n": str(s.get("n", "") or "")}
                         for s in body.get("slots", []) if int(s.get("f", 0) or 0) != 0]
                if 0 <= band < 19:
                    self.RD_STORE[band] = {"rev": rev + 1, "slots": slots}
                self._j({"ok": True})
        else:
            self._j({"ok": True})


if __name__ == "__main__":
    # ThreadingHTTPServer（2026-10-31）：连接级异常只死当前请求线程——原 HTTPServer
    # 单线程 accept 循环，单个 WSAECONNRESET 即整进程退出（traceback 走 stderr，
    # 后台包装器只收 stdout=「空日志退出 1」假象的历史根因）；serve 循环再兜一层
    # OSError 自愈重启；关键信息一律 stdout+flush（KeyboardInterrupt 才真退出）。
    _srv = http.server.ThreadingHTTPServer(("127.0.0.1", 8765), H)
    _srv.daemon_threads = True
    print("[mock] serving http://127.0.0.1:8765/", flush=True)
    while True:
        try:
            _srv.serve_forever(poll_interval=0.5)
        except KeyboardInterrupt:
            raise
        except Exception as _e:
            print("[mock] serve_forever restarted after:", repr(_e), flush=True)
