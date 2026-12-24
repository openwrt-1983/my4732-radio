#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Radio Browser → 设备网收目录产物生成（docs/闹钟SSB与在线电台目录方案.md §3.2）。

在群晖任务计划跑（python3 标准库 only），产物落 nginx 静态目录
<WEBROOT>/my4732radio/netdir/{manifest.json, cat_N.json}，设备 netSvc 会话拉取导入。
抓取失败时保留上次产物（设备端 ver 不变零动作）。

用法：
  python3 rb_fetch.py --out /volume2/docker/nginx-ota/web/my4732radio/netdir
  python3 rb_fetch.py --out ./netdir_local --cats 2 --per-cat 120   # 本地调试
产物自检：单类 JSON ≤24KB（设备端序列化硬限 32768B，骨架开销 ~36B/台，P1-6 口径）。
"""
import argparse
import io
import json
import os
import sys
import time
import urllib.request
import urllib.error

MIRRORS = [
    "https://de1.api.radio-browser.info",
    "https://de2.api.radio-browser.info",
    "https://at1.api.radio-browser.info",
    "https://fi1.api.radio-browser.info",
]
UA = "My4732RadioDirFetch/1.0 (NAS cron; personal radio device)"
NAME_MAX = 48    # CFG_NAME_MAX
URL_MAX = 160    # CFG_URL_MAX
CAT_BYTES_MAX = 24 * 1024  # 产物字节预算（P1-6：设备序列化硬限 32768 的保守线）

SEARCH_PATH = ("/json/stations/search?limit={limit}&hidebroken=true"
               "&lastcheckok=1&order=clickcount&reverse=true{extra}")


def http_json(base, path, timeout=20):
    url = base + path
    req = urllib.request.Request(url, headers={"User-Agent": UA})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8", "replace"))


def fetch_with_retry(path, tries=2):
    last_err = None
    for attempt in range(tries):
        for base in MIRRORS:
            try:
                return http_json(base, path)
            except (urllib.error.URLError, OSError, ValueError) as e:
                last_err = e
                continue
        time.sleep(3)
    raise RuntimeError("all mirrors failed: %s" % last_err)


def truncate_utf8(s, cap):
    """UTF-8 码点边界截断（与设备端 rbTruncateUtf8 同约定，P1-7 双保险）"""
    b = s.encode("utf-8")
    if len(b) <= cap:
        return s
    cut = cap
    while cut > 0 and (b[cut] & 0xC0) == 0x80:
        cut -= 1
    return b[:cut].decode("utf-8", "ignore")


def clean_stations(raw, per_cat):
    """过滤+去重+排序（clickcount 降序；同名同 URL 合并取高点击）"""
    seen = {}
    for st in raw:
        name = truncate_utf8((st.get("name") or "").strip(), NAME_MAX)
        url = (st.get("url_resolved") or st.get("url") or "").strip()
        if not name or len(url.encode("utf-8")) > URL_MAX:
            continue
        if not (url.startswith("http://") or url.startswith("https://")):
            continue
        key = (name, url)
        clicks = int(st.get("clickcount") or 0)
        if key not in seen or clicks > seen[key]:
            seen[key] = clicks
    ranked = sorted(seen.items(), key=lambda kv: kv[1], reverse=True)
    out = [{"name": k[0], "url": k[1]} for k, _ in ranked[:per_cat]]
    # 字节预算裁剪（P1-6：超限砍 clickcount 末位）
    while out and len(json.dumps(out, ensure_ascii=False).encode("utf-8")) > CAT_BYTES_MAX:
        out.pop()
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True, help="产物输出目录（nginx 静态）")
    ap.add_argument("--per-cat", type=int, default=120)
    args = ap.parse_args()

    # 单次全量抓取按语言分桶（v1.1：v1 的"CN/中文语言"两查询内容高度重复——CN 台
    # 语言字段本身就是中文，两类样例一致。国际类必须排除中文台才有区分度）
    try:
        raw = fetch_with_retry(SEARCH_PATH.format(limit=800, extra=""))
    except RuntimeError as e:
        print("FAIL fetch: %s（保留旧产物）" % e, file=sys.stderr)
        sys.exit(1)

    zh, intl = [], []
    for st in raw:
        codes = (st.get("languagecodes") or "").lower()
        is_zh = st.get("countrycode") == "CN" or "zh" in codes.split(",") if codes else st.get("countrycode") == "CN"
        (zh if is_zh else intl).append(st)

    cats = [("华语热门", zh), ("国际热门", intl)]

    os.makedirs(args.out, exist_ok=True)
    manifest = {"ver": time.strftime("%Y%m%d"), "cats": []}
    fi = 0
    for name, raw in cats:
        try:
            st = clean_stations(raw, args.per_cat)
        except Exception as e:
            print("FAIL clean %s: %s（保留旧产物）" % (name, e), file=sys.stderr)
            continue
        if len(st) < 10:
            print("SKIP %s: only %d valid" % (name, len(st)), file=sys.stderr)
            continue
        fi += 1
        fname = "cat_%d.json" % fi
        with io.open(os.path.join(args.out, fname), "w", encoding="utf-8", newline="\n") as f:
            json.dump(st, f, ensure_ascii=False)
        manifest["cats"].append({"name": name, "file": fname, "count": len(st)})
        print("OK %s -> %s (%d 台, %d B)" % (
            name, fname, len(st),
            len(json.dumps(st, ensure_ascii=False).encode("utf-8"))))

    if not manifest["cats"]:
        print("FAIL: 无任何类成功，不写 manifest（旧产物保留）", file=sys.stderr)
        sys.exit(1)
    with io.open(os.path.join(args.out, "manifest.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(manifest, f, ensure_ascii=False)
    print("DONE ver=%s cats=%d" % (manifest["ver"], len(manifest["cats"])))


if __name__ == "__main__":
    main()
