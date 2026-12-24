#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""缺字拉取并入（附录 I 联动闭环）：从 OTA-Manager 平台拉取设备上报的库外缺字，
幂等并入 tools/gen_fonts.sh 的 CHARS（追加在末尾，保持原序——与 add_chars.py/
check_font_chars.py --fix 同规则），随后人工跑 gen_fonts.sh 重新生成字体。

两种数据源（至少给一种）：
  --url + --token-file / --token   平台 API（附录 G 令牌，Bearer；release 作用域已含
                                   项目级 missing-chars 只读）
  --file <txt>                     平台缺字页「导出待并字（txt）」的产物（每行一字）

用法：
  python tools/pull_missing_chars.py --file missing-chars-2026-10-12.txt
  python tools/pull_missing_chars.py --token-file .ota-token              # 默认公网入口
  python tools/pull_missing_chars.py --url http://192.168.30.100:20002 --project my4732radio --token-file .ota-token

并入后自检：CHARS∪COMMON_CHARS 已覆盖的字跳过（打印明细）；新字追加末尾。
跑完后：bash tools/gen_fonts.sh（自动跑 check_font_chars + check_font_budget 护栏）。
"""
import argparse
import io
import json
import os
import re
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS_SH = os.path.join(ROOT, "tools", "gen_fonts.sh")
DEFAULT_URL = "http://ieomkg.myds.me:20001"  # 公网唯一入口（方案附录 G 快照；--url 可覆盖）
DEFAULT_PROJECT = "my4732radio"

RE_CJK = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff]")


def extract_var(text, name):
    m = re.search(r'^%s="(.*)"\s*$' % name, text, re.M)
    if not m:
        raise SystemExit("[pull-miss] gen_fonts.sh 中找不到变量 %s（格式变更？）" % name)
    return m.group(1)


def fetch_url(url, project, token):
    req = urllib.request.Request(
        "%s/api/projects/%s/missing-chars" % (url.rstrip("/"), project),
        headers={"Authorization": "Bearer %s" % token, "Accept": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=15) as r:
            doc = json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        detail = ""
        try:
            detail = json.loads(e.read().decode("utf-8")).get("error", "")
        except Exception:
            pass
        raise SystemExit("[pull-miss] 平台返回 %d %s%s（检查 --url/--project/令牌作用域与项目绑定）"
                         % (e.code, e.reason, ("：" + detail) if detail else ""))
    except urllib.error.URLError as e:
        raise SystemExit("[pull-miss] 无法连接 %s：%s（检查地址与网络）" % (url, e.reason))
    # in_font=true 的字已在库（旧固件误报/伪造），只并库外字
    return [row["ch"] for row in doc.get("rows", []) if not row.get("in_font")]


def read_file(path):
    chars = []
    for line in io.open(path, encoding="utf-8-sig"):
        line = line.strip()
        if line and not line.startswith("#"):
            chars.append(line)
    return chars


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default=DEFAULT_URL, help="平台入口（默认公网 %s）" % DEFAULT_URL)
    ap.add_argument("--project", default=DEFAULT_PROJECT)
    ap.add_argument("--token", help="API 令牌明文（不推荐：会进 shell 历史）")
    ap.add_argument("--token-file", help="存放 API 令牌的文件（附录 G 惯例）")
    ap.add_argument("--file", help="平台缺字页导出的 txt（每行一字）")
    ap.add_argument("--dry-run", action="store_true", help="只打印将并入的字，不写文件")
    args = ap.parse_args()

    if args.file:
        raw = read_file(args.file)
        src = "文件 %s" % args.file
    else:
        token = args.token
        if not token and args.token_file:
            token = io.open(args.token_file, encoding="utf-8").read().strip()
        if not token:
            raise SystemExit("[pull-miss] 需要 --file 或 --token/--token-file")
        raw = fetch_url(args.url, args.project, token)
        src = "%s/api/projects/%s/missing-chars" % (args.url.rstrip("/"), args.project)

    # 清洗：只取行内 CJK 字符（导出文件可能带注释/空行；API 已保证形状）
    chars_in = []
    for item in raw:
        for ch in item:
            if RE_CJK.match(ch) and ch not in chars_in:
                chars_in.append(ch)
    if not chars_in:
        print("[pull-miss] 来源 %s：无库外缺字，无需并入" % src)
        return 0

    text = io.open(FONTS_SH, encoding="utf-8").read()
    chars = extract_var(text, "CHARS")
    common = extract_var(text, "COMMON_CHARS")
    known = set(chars) | set(common)
    # 符号预置变量（2026-10-19）一并算已覆盖，防未来上报白名单扩容后符号被重复并入
    for var in ("SYMBOL_CHARS", "SYMBOL_CHARS_14"):
        try:
            known |= set(extract_var(text, var))
        except SystemExit:
            pass

    add = []
    for ch in chars_in:
        if ch in known:
            print("[pull-miss] 跳过「%s」（CHARS/COMMON_CHARS 已覆盖）" % ch)
        elif ch not in add:
            add.append(ch)
    if not add:
        print("[pull-miss] 全部 %d 字已覆盖，无需并入" % len(chars_in))
        return 0

    print("[pull-miss] 来源 %s；并入 %d 字：%s" % (src, len(add), "".join(add)))
    if args.dry_run:
        print("[pull-miss] --dry-run：未写文件")
        return 0
    text = text.replace('CHARS="%s"' % chars, 'CHARS="%s%s"' % (chars, "".join(add)), 1)
    io.open(FONTS_SH, "w", encoding="utf-8", newline="\n").write(text)
    print("[pull-miss] 已写入 tools/gen_fonts.sh（CHARS 末尾追加，原序保持）")
    print("[pull-miss] 下一步：bash tools/gen_fonts.sh（自动校验缺字 + bitmap 体积护栏）")
    print("[pull-miss] 再：env -u MSYSTEM pio run && python tools/release_fw.py")
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())
