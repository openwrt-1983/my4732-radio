"use strict";
/* ===== 纯逻辑：文本预处理 / 解析 / 序列化 / 容器（镜像 ConfigTxtParse.h） ===== */
var TE = (typeof TextEncoder !== "undefined") ? new TextEncoder() : null;
function byteLen(s) {
  if (TE) return TE.encode(s).length;
  var n = 0, i, c;
  for (i = 0; i < s.length; i++) {
    c = s.charCodeAt(i);
    if (c < 0x80) n += 1; else if (c < 0x800) n += 2; else if (c >= 0xD800 && c <= 0xDBFF) { n += 4; i++; } else n += 3;
  }
  return n;
}
function clipUtf8(s, cap) { /* 按 UTF-8 字节截断（掉整字符，防设备端 snprintf 劈开 UTF-8） */
  var out = "", i, c, n = 0, w;
  for (i = 0; i < s.length; i++) {
    c = s.charCodeAt(i);
    w = c < 0x80 ? 1 : c < 0x800 ? 2 : (c >= 0xD800 && c <= 0xDBFF) ? 4 : 3;
    if (n + w > cap) break;
    if (w === 4) { out += s[i] + s[i + 1]; i++; n += 4; } else { out += s[i]; n += w; }
  }
  return out;
}
function stripBom(t) { return t.charCodeAt(0) === 0xFEFF ? t.slice(1) : t; }
function splitLines(t) { return t.split(/\r\n|\n|\r/); }
function hasCtl(s) { /* C0 控制（\t 除外）；行分隔符已由切行消费 */
  var i, c;
  for (i = 0; i < s.length; i++) { c = s.charCodeAt(i); if (c < 32 && c !== 9) return true; }
  return false;
}
function trimSt(s) { return s.replace(/^[ \t]+/, "").replace(/[ \t]+$/, ""); }
/* otaUrlClean：OTA base_url 校验（附录 P.3；与 lib/OtaAgent/OtaUrl.cpp 权威 C 版逐行同源，
 * 用例与 test/test_ota_logic 同名 17 条——改任一侧必须同步另一侧）。
 * 规则顺序钉死：trim(空格/tab) → 空=清除 → 小写协议前缀+主机非空 → 可见 ASCII 0x21-0x7E
 * → ≤96 字节 → 尾斜杠 warn。返回 {ok, url, clear, warn, err}。 */
function otaUrlClean(v) {
  var s = trimSt(v), i, c;
  if (s === "") return { ok: true, url: "", clear: true, warn: false, err: "" };
  var m = s.match(/^https?:\/\//);
  if (!m) return { ok: false, url: s, clear: false, warn: false, err: "协议需为小写 http:// 或 https://" };
  var hostOff = s.slice(0, 8) === "https://" ? 8 : 7;
  if (s.length === hostOff || s.charCodeAt(hostOff) === 47)
    return { ok: false, url: s, clear: false, warn: false, err: "协议需为小写 http:// 或 https://" };
  for (i = 0; i < s.length; i++) {
    c = s.charCodeAt(i);
    if (c < 0x21 || c > 0x7E) return { ok: false, url: s, clear: false, warn: false, err: "仅允许可见 ASCII 字符" };
  }
  if (byteLen(s) > 96) return { ok: false, url: s, clear: false, warn: false, err: "长度超 96 字节" };
  var warn = s.charAt(s.length - 1) === "/";
  return { ok: true, url: s, clear: false, warn: warn, err: "" };
}
/* subUrlClean：订阅 URL 校验（radio/pod 共用；≤255 字节，规则同 OtaUrl 前缀/字符） */
function subUrlClean(v) {
  var s = trimSt(v), i, c;
  if (s === "") return { ok: true, url: "", clear: true, err: "" };
  if (!/^https?:\/\//.test(s)) return { ok: false, url: s, clear: false, err: "协议需为小写 http:// 或 https://" };
  for (i = 0; i < s.length; i++) {
    c = s.charCodeAt(i);
    if (c < 0x21 || c > 0x7E) return { ok: false, url: s, clear: false, err: "仅允许可见 ASCII 字符" };
  }
  if (byteLen(s) > 255) return { ok: false, url: s, clear: false, err: "长度超 255 字节" };
  return { ok: true, url: s, clear: false, err: "" };
}
/* wdCfgClean：WebDav 四字段校验+归一（§9.3 v2.1；与 lib/WebDav/WebDavCfg.c 逐行同源）。
 * 返回 {ok,url,user,pwd,dir,errs:[字段前缀字符串]}。 */
function wdCfgClean(inUrl, inUser, inPwd, inDir, clrPwd) {
  var errs = [];
  var url = (inUrl || "").replace(/^[ \t]+|[ \t]+$/g, "");
  var user = (inUser || "").replace(/^[ \t]+|[ \t]+$/g, "");
  var pwd = (inPwd != null) ? inPwd : null;
  var dir = (inDir || "").replace(/^[ \t]+|[ \t]+$/g, "");
  var urlClear = (inUrl != null && url === "");

  /* url */
  if (url) {
    if (!/^https?:\/\//.test(url)) errs.push("url: 协议需为小写 http:// 或 https://");
    else {
      var rest = url.replace(/^https?:\/\//, "");
      var hi = rest.indexOf("/");
      var host = hi >= 0 ? rest.slice(0, hi) : rest;
      var after = hi >= 0 ? rest.slice(hi) : "";
      if (!host) errs.push("url: 主机为空");
      else if (/[@?#%"\\]/.test(rest)) errs.push("url: 不允许查询/锚/userinfo/百分号/引号/反斜杠");
      else if (!/^[\x21-\x7E]+$/.test(url)) errs.push("url: 仅允许可见 ASCII");
      else {
        /* 2026-11-19：允许路径（WebDAV 可挂 /dav 等子路径）；压缩连续 /、补尾 / */
        var p = after || "/";
        p = p.replace(/\/{2,}/g, "/");
        if (p.charAt(p.length - 1) !== "/") p += "/";
        url = url.slice(0, url.length - after.length) + p;
        if (byteLen(url) > 128) errs.push("url: 长度超 128 字节");
      }
    }
    if (url && !/^https?:\/\//.test(url) === false && url.charAt(url.length - 1) !== "/" && !errs.length)
      url += "/";
  }

  /* user */
  if (user) {
    if (/[\x00-\x1F\x7F:]/.test(user)) errs.push("user: 不允许控制字符或冒号");
    else if (byteLen(user) > 63) errs.push("user: 长度超 63 字节"); /* §11 互审 F1：byteLen 对齐 C 字节口径（UTF-16 length 放行 CJK 超限→真机截断劈字符） */
  }

  /* pwd */
  if (pwd != null && pwd !== "") {
    if (byteLen(pwd) > 63) errs.push("pwd: 长度超 63 字节");
  } else if (pwd === "" && !clrPwd && !urlClear && inPwd != null) {
    errs.push("pwd: 清除密码请勾选\u201c同时清除凭据\u201d");
  }
  if (clrPwd) { user = ""; pwd = ""; }

  /* dir */
  if (dir) {
    /* UTF-8 合法性（structural check） */
    try { dir = decodeURIComponent(encodeURIComponent(dir)); } catch (e) { errs.push("dir: 非法 UTF-8"); }
    if (!/^\//.test(dir)) dir = "/" + dir;
    dir = dir.replace(/\/{2,}/g, "/");
    if (dir.length > 1 && dir.charAt(dir.length - 1) !== "/") dir += "/";
    if (byteLen(dir) > 128) errs.push("dir: 长度超 128 字节");
  }

  /* url 清空 = 四字段全清 */
  if (urlClear) { user = ""; pwd = ""; dir = ""; url = ""; }

  return { ok: errs.length === 0, url: url, user: user, pwd: pwd, dir: dir, errs: errs };
}
function cleanLine(s) { /* 镜像 ctxCleanLine：去 U+FEFF、全角逗号→半角、trim 空白 */
  var out = "", i, c;
  for (i = 0; i < s.length; i++) {
    c = s[i];
    if (c === "\uFEFF") continue;
    if (c === "\uFF0C") c = ",";
    out += c;
  }
  return trimSt(out.replace(/^[ \t\r\n]+/, "").replace(/[ \t\r\n]+$/, ""));
}
function isDig(ch) { return ch >= "0" && ch <= "9"; }
function skipDig(t, i) { while (i < t.length && isDig(t[i])) i++; return i; }
function skipBl(t, i) { while (i < t.length && (t[i] === " " || t[i] === "\t")) i++; return i; }

function mkNotes() {
  var arr = [];
  function find(kind) { var i; for (i = 0; i < arr.length; i++) if (arr[i].kind === kind) return arr[i]; return null; }
  return {
    list: arr,
    add: function (kind, sev, sample) {
      var n = find(kind);
      if (!n) { n = { kind: kind, sev: sev, count: 0, samples: [] }; arr.push(n); }
      n.count++;
      if (sample && n.samples.length < 3 && n.samples.indexOf(sample) < 0) n.samples.push(sample);
    },
    get: function (kind) { return find(kind); }
  };
}

/* ---- 网络电台目录解析（镜像 ctxFeedLine 的 NET 侧语义） ----
 * 返回 {cats:[{name,stations:[{name,url}]}], notes, fatal}。
 * fatal=结构损坏（未闭合块等），该文本不得参与语义对账/导入。 */
function parseNet(text) {
  var res = { cats: [], notes: mkNotes(), fatal: false };
  var lines = splitLines(stripBom(text));
  var inBlock = false, hasName = false, curName = "", rawStn = 0;
  var cur = null, curSeen = {}, seen = {}, hasFm = false, i, t, q, v, L;
  function closeBlock() {
    if (hasName) {
      if (cur && cur.stations.length > 0) res.cats.push(cur);
      else if (rawStn > 0) res.notes.add("类全重复丢弃", "warn", "「" + curName + "」原 " + rawStn + " 行");
      else res.notes.add("空分类丢弃", "warn", curName || "(未命名)");
    } else if (rawStn > 0) {
      res.notes.add("空名分类丢弃", "warn", "(未命名,原 " + rawStn + " 行)");
    }
    inBlock = false; hasName = false; curName = ""; cur = null; curSeen = {};
  }
  for (i = 0; i < lines.length; i++) {
    t = trimSt(lines[i]);
    if (!t) continue;
    /* ssid/pass 行：设备解析到即忽略（防密码扩散） */
    if ((t.slice(0, 4) === "ssid" || t.slice(0, 4) === "pass")) {
      var c5 = t[4];
      if (c5 === undefined || c5 === " " || c5 === "=" || isDig(c5)) { res.notes.add("ssid/pass 行忽略", "warn", t); continue; }
    }
    if (t.slice(0, 18) === "NET_CATEGORY_COUNT") continue; /* 设备端无此分支→静默忽略，页面同账 */
    /* stationname 行：非本段内容，仅首行记一笔 */
    if (t.slice(0, 11) === "stationname") {
      q = skipBl(t, 11);
      if (t[q] === "=" && trimSt(t.slice(q + 1))) {
        if (!hasFm) { hasFm = true; res.notes.add("stationname 行(非目录内容)", "warn", t.slice(0, 40)); }
        else res.notes.add("多余 stationname 行忽略", "warn", t.slice(0, 40));
      }
      continue;
    }
    if (t.slice(0, 14) === "CATEGORY_NAME_") {
      q = skipDig(t, 14);
      q = skipBl(t, q);
      if (t[q] !== "=") { res.notes.add("NAME 行格式异常忽略", "warn", t.slice(0, 40)); continue; }
      v = trimSt(t.slice(q + 1));
      L = v.length;
      if (L >= 2 && v[0] === "\u0022" && v[L - 1] === "\u0022") v = trimSt(v.slice(1, L - 1));
      if (inBlock) { res.notes.add("块内 NAME 行忽略", "warn", t.slice(0, 40)); continue; }
      if (hasName) res.notes.add("分类名被覆盖", "warn", "「" + curName + "」→「" + v + "」");
      curName = v; hasName = v !== "";
      continue;
    }
    if (t.slice(0, 17) === "CATEGORY_CONTENT_") {
      q = skipDig(t, 17);
      if (t.slice(q, q + 6) === "_START") {
        q = skipBl(t, q + 6);
        if (q < t.length) { res.notes.add("START 行尾有多余内容忽略", "warn", t.slice(0, 40)); continue; }
        if (!inBlock) { inBlock = true; rawStn = 0; curSeen = {}; cur = { name: curName, stations: [] }; }
        else res.notes.add("重复 START 忽略", "warn", t.slice(0, 40));
        continue;
      }
      if (t.slice(q, q + 4) === "_END") {
        q = skipBl(t, q + 4);
        if (q < t.length) { res.notes.add("END 行尾有多余内容忽略", "warn", t.slice(0, 40)); continue; }
        if (inBlock) closeBlock();
        else res.notes.add("孤立 END 忽略", "warn", t.slice(0, 40));
        continue;
      }
      res.notes.add("CATEGORY 行无法识别忽略", "warn", t.slice(0, 40));
      continue;
    }
    if (inBlock) {
      /* ---- 站点行（镜像 ctxStationLine） ---- */
      var line = cleanLine(lines[i]);
      if (!line) continue;
      if (line[0] === "#") { res.notes.add("注释行", "warn", line); continue; }
      var ci = line.indexOf(",");
      if (ci < 0) { res.notes.add("缺逗号", "bad", line); continue; }
      var nm = trimSt(line.slice(0, ci)), url = trimSt(line.slice(ci + 1));
      rawStn++;
      if (!nm || !url) { res.notes.add("名称或 URL 为空", "bad", line); continue; }
      if (hasCtl(nm) || hasCtl(url)) { res.notes.add("含控制字符", "bad", line); continue; }
      if (byteLen(nm) > 48) { res.notes.add("台名超 48 字节", "bad", line); continue; }
      if (byteLen(url) > 160) { res.notes.add("URL 超 160 字节", "bad", line); continue; }
      if (!/^https?:\/\//.test(url)) { res.notes.add("非 http(s) 地址", "bad", line); continue; }
      var key = nm + "\u0000" + url;
      if (curSeen[key]) { res.notes.add("类内重复", "warn", nm + "," + url); continue; }
      curSeen[key] = 1;
      if (seen[key]) { res.notes.add("跨类重复(与更早分类)", "warn", "「" + seen[key] + "」← " + nm); continue; }
      if (cur.stations.length >= 128) { res.notes.add("超 128 台截断", "bad", "「" + (curName || "?") + "」"); continue; }
      cur.stations.push({ name: nm, url: url });
      seen[key] = curName || "?";
    } else {
      res.notes.add("块外内容忽略", "warn", t.slice(0, 40));
    }
  }
  if (inBlock) { res.notes.add("块未闭合(缺 END)整类丢弃", "bad", "「" + curName + "」原 " + rawStn + " 行"); res.fatal = true; }
  return res;
}

/* ---- 网络电台目录序列化（与 configTxtExport 输出同构） ---- */
function serializeNet(cats) {
  /* 分类名在提交边界按 UTF-8 整字符截 48B（附录 N P2-3）：设备端按字节 snprintf 截断
   * 可劈开多字节字符→装载层 cfgValidName 判非法→回退/重seed（N-1）；页面整字符截
   * 后设备 snprintf 成为无操作拷贝，两端逐字节一致。 */
  var out = "NET_CATEGORY_COUNT = " + cats.length + "\n", i, j, c, nm;
  for (i = 0; i < cats.length; i++) {
    c = cats[i];
    nm = clipUtf8(c.name, 48);
    out += "CATEGORY_NAME_" + i + " = \u0022" + nm + "\u0022\n";
    out += "CATEGORY_CONTENT_" + i + "_START\n";
    for (j = 0; j < c.stations.length; j++) out += c.stations[j].name + "," + c.stations[j].url + "\n";
    out += "CATEGORY_CONTENT_" + i + "_END\n";
  }
  return out;
}

/* ---- 站点行单卡解析（卡片 textarea → 存活条目 + 行级问题） ----
 * 返回 {stations:[{name,url}], issues:[{sev:'bad'|'warn', msg, line}]} */
function parseStationLines(text, seenBefore) {
  var r = { stations: [], issues: [] }, lines = splitLines(stripBom(text)), i, line, ci, nm, url, key;
  var curSeen = {}, seen = seenBefore || {};
  for (i = 0; i < lines.length; i++) {
    line = cleanLine(lines[i]);
    if (!line) continue;
    if (line[0] === "#") { r.issues.push({ sev: "warn", msg: "注释行", line: line }); continue; }
    if (hasCtl(line)) { r.issues.push({ sev: "bad", msg: "含控制字符", line: line }); continue; }
    ci = line.indexOf(",");
    if (ci < 0) { r.issues.push({ sev: "bad", msg: "缺少逗号", line: line }); continue; }
    nm = trimSt(line.slice(0, ci)); url = trimSt(line.slice(ci + 1));
    if (!nm || !url) { r.issues.push({ sev: "bad", msg: "名称或 URL 为空", line: line }); continue; }
    if (byteLen(nm) > 48) { r.issues.push({ sev: "bad", msg: "台名超 48 字节", line: line }); continue; }
    if (byteLen(url) > 160) { r.issues.push({ sev: "bad", msg: "URL 超 160 字节", line: line }); continue; }
    if (!/^https?:\/\//.test(url)) { r.issues.push({ sev: "bad", msg: "非 http(s) 地址", line: line }); continue; }
    key = nm + "\u0000" + url;
    if (curSeen[key]) { r.issues.push({ sev: "warn", msg: "类内重复", line: line }); continue; }
    curSeen[key] = 1;
    if (seen[key]) { r.issues.push({ sev: "warn", msg: "与「" + seen[key] + "」重复", line: line }); continue; }
    if (r.stations.length >= 128) { r.issues.push({ sev: "bad", msg: "超 128 台截断", line: line }); continue; }
    r.stations.push({ name: nm, url: url });
  }
  return r;
}

/* ---- FM 台名表解析（镜像 stationname 侧语义） ----
 * 返回 {entries:[{freq,name}] 升序, fixed, dropped, dup, trunc, longName, hasLine} */
/* ---- FM 台名表裸格式兼容（附录 M）：设备端语法要求 stationname= 整行，页面提示教
 * 用户裸写 频率=名称,…。fmDeviceForm=裸→设备形（多行裸行逗号拼接；已带前缀原样；
 * 空文本→空）；fmDisplay=设备形→裸值（取第一处 stationname 行的值，镜像 ctxFeedLine）。
 * dirty 比较两侧都走 fmDisplay（显示形），保存/解析/POST 都走 fmDeviceForm（设备形）。 */
function fmDeviceForm(text)
{
  var lines = splitLines(stripBom(text)), i, t, vals = [];
  for (i = 0; i < lines.length; i++)
  {
    t = trimSt(lines[i]);
    if (!t) continue;
    if (t.slice(0, 11) === "stationname") return text; /* 已是设备形：原样 */
    vals.push(t);
  }
  if (!vals.length) return "";
  return "stationname = " + vals.join(",");
}
function fmDisplay(text)
{
  var lines = splitLines(stripBom(text)), i, raw, t, p;
  for (i = 0; i < lines.length; i++)
  {
    raw = lines[i];
    t = trimSt(raw);
    if (!t || t.slice(0, 11) !== "stationname") continue;
    p = skipBl(raw, 0);
    if (raw.slice(p, p + 11) !== "stationname") continue;
    p = skipBl(raw, p + 11);
    if (raw[p] !== "=") continue;
    return trimSt(raw.slice(p + 1));
  }
  return text; /* 无前缀（裸/空）：原样 */
}
/* ---- FM 提交体规范化（附录 N P2-4/N-7）：解析（cleanLine/clip48/去重/×100/升序）
 * 后重建设备形，使提交体=设备将存储的内容——消除 重复/×100修正/超长截断/全角逗号
 * 四类"回读≠提交"伪冲突与台名半字符乱码。0 条时原样返回（precheck 出可读错误）。 */
function fmNormalizeSubmit(text)
{
  var dev = fmDeviceForm(text);
  if (!dev) return "";
  var r = parseFm(dev), parts = [], i;
  if (!r.entries.length) return dev;
  for (i = 0; i < r.entries.length; i++)
    /* 名内半角逗号→空格：逗号是条目分隔符，不替换设备会劈条目（对齐导出规则） */
    parts.push(r.entries[i].freq + "=" + r.entries[i].name.replace(/,/g, " "));
  return "stationname = " + parts.join(",");
}
function parseFm(text) {
  var res = { entries: [], fixed: 0, dropped: 0, dup: 0, trunc: 0, longName: 0, commaName: 0, hasLine: false };
  var lines = splitLines(stripBom(text)), i, t, q, val, ent, out, nd, j, fq, nm;
  for (i = 0; i < lines.length; i++) {
    t = trimSt(lines[i]);
    if (!t) continue;
    if (t.slice(0, 11) !== "stationname") continue; /* FM 段外内容设备忽略 */
    if (res.hasLine) { continue; } /* 只取第一处（后续行设备静默忽略） */
    var rawl = lines[i];
    var p = skipBl(rawl, 0);
    if (rawl.slice(p, p + 11) !== "stationname") continue;
    p = skipBl(rawl, p + 11);
    if (rawl[p] !== "=") continue;
    p = skipBl(rawl, p + 1);
    val = rawl.slice(p);
    if (!trimSt(val)) continue; /* 值为空：设备按非本行处理 */
    res.hasLine = true;
    out = val.split(",");
    for (j = 0; j < out.length; j++) {
      ent = cleanLine(out[j]);
      if (!ent) continue;
      nd = 0;
      while (nd < ent.length && isDig(ent[nd])) nd++;
      if (nd >= 4 && nd <= 6 && (ent[nd] === "=" || ent[nd] === " " || ent[nd] === "\t")) {
        q = skipBl(ent, nd);
        if (ent[q] === "=") {
          q = skipBl(ent, q + 1);
          if (q < ent.length) {
            fq = parseInt(ent.slice(0, nd), 10);
            nm = ent.slice(q);
            if (nm.indexOf(",") >= 0) res.commaName++; /* 全角转半角落在名内（附录 N：提交时换空格对齐导出规则） */
            if (byteLen(nm) > 48) { nm = clipUtf8(nm, 48); res.longName++; }
            fmInsert(res, fq, nm);
            continue;
          }
        }
      }
      if (nd >= 3 && nd <= 4 && (ent[nd] === " " || ent[nd] === "\t")) {
        q = skipBl(ent, nd);
        if (q < ent.length) {
          fq = parseInt(ent.slice(0, nd), 10) * 100;
          nm = ent.slice(q);
          if (nm.indexOf(",") >= 0) res.commaName++;
          if (byteLen(nm) > 48) { nm = clipUtf8(nm, 48); res.longName++; }
          res.fixed++;
          fmInsert(res, fq, nm);
          continue;
        }
      }
      res.dropped++;
    }
  }
  return res;
}
function fmInsert(res, fq, nm) { /* 镜像 ctxFmInsert：频率重复保首条、升序、120 截断 */
  var i, j;
  if (res.entries.length >= 120) { res.trunc++; return; }
  for (i = 0; i < res.entries.length; i++) {
    if (res.entries[i].freq === fq) { res.dup++; return; }
    if (res.entries[i].freq > fq) break;
  }
  res.entries.splice(i, 0, { freq: fq, name: nm });
}

/* ---- 语义视图（三方对账用；解析失败返回 null） ---- */
function semFm(text) {
  var r = parseFm(text), i, a = [];
  for (i = 0; i < r.entries.length; i++) a.push([r.entries[i].freq, r.entries[i].name]);
  return JSON.stringify(a);
}
function semNet(text) {
  var r = parseNet(text);
  if (r.fatal) return null;
  var a = [], i, j, c, s = [];
  for (i = 0; i < r.cats.length; i++) {
    c = r.cats[i]; s = [];
    for (j = 0; j < c.stations.length; j++) s.push([c.stations[j].name, c.stations[j].url]);
    a.push([c.name, s]);
  }
  return JSON.stringify(a);
}

/* ---- v1 容器（导出/导入） ----
 * 语法：UTF-8（BOM 剥离）；CRLF/LF/CR 切行；标记=trim 整行精确匹配（大小写敏感）；
 * #EXPORT_V1 必为首个非注释非空行；段序 FM→NET→WX，可省（≥1）；重复/未知段=错；
 * #END 必需，其后仅空行/# 注释；段内容器层不处理（[NET] 原样传段语义，[FM]/[WX]
 * 剥空行后须恰一行合法内容，段内 # 行=错）。 */
function parseContainer(text) {
  var errs = [], out = null;
  var lines = splitLines(stripBom(text)), i, t;
  var seenMark = {}, order = [], cur = null, ended = false, started = false, after = false;
  var segs = { fm: [], net: [], wx: [] };
  var MARKS = ["#EXPORT_V1", "[FM]", "[/FM]", "[NET]", "[/NET]", "[WX]", "[/WX]", "#END"];
  function markOf(s) { var i; for (i = 0; i < MARKS.length; i++) if (s === MARKS[i]) return MARKS[i]; return null; }
  for (i = 0; i < lines.length; i++) {
    t = trimSt(lines[i]);
    if (!t) continue;
    var m = markOf(t);
    if (!m && t[0] === "#" && !started) continue; /* 头部前空行/# 注释（保留标记优先判定） */
    if (m) {
      if (after) { errs.push({ ln: i + 1, msg: "#END 之后出现 " + m }); continue; }
      if (m === "#EXPORT_V1") {
        if (started) errs.push({ ln: i + 1, msg: "#EXPORT_V1 重复" });
        started = true;
      } else if (m === "#END") {
        if (!started) errs.push({ ln: i + 1, msg: "缺少 #EXPORT_V1" });
        after = true;
      } else if (m === "[FM]" || m === "[NET]" || m === "[WX]") {
        if (!started) { errs.push({ ln: i + 1, msg: "缺 #EXPORT_V1，先遇到 " + m }); break; }
        if (cur) errs.push({ ln: i + 1, msg: "段未闭合：" + cur });
        if (seenMark[m]) errs.push({ ln: i + 1, msg: "重复段 " + m });
        seenMark[m] = 1; cur = m; order.push(m);
      } else {
        if (!cur || m !== "[/" + cur.slice(1)) { errs.push({ ln: i + 1, msg: "段标记不匹配：" + t }); continue; }
        cur = null;
      }
      continue;
    }
    if (!started) { errs.push({ ln: i + 1, msg: "首行必须是 #EXPORT_V1" }); break; }
    if (t[0] === "#") { continue; } /* 段间注释 */
    if (!cur) { errs.push({ ln: i + 1, msg: "段外内容：" + t.slice(0, 30) }); continue; }
    segs[cur === "[FM]" ? "fm" : cur === "[NET]" ? "net" : "wx"].push({ ln: i + 1, t: t });
  }
  if (!started && !errs.length) errs.push({ ln: 1, msg: "空文件" });
  if (!after && started && !errs.length) errs.push({ ln: lines.length, msg: "缺少 #END" });
  if (started && order.indexOf("[FM]") < 0 && order.indexOf("[NET]") < 0 && order.indexOf("[WX]") < 0 && !errs.length)
    errs.push({ ln: 1, msg: "未包含任何分区" });
  /* 段序校验 FM→NET→WX */
  var seq = { "[FM]": 0, "[NET]": 1, "[WX]": 2 }, last = -1;
  for (i = 0; i < order.length; i++) { if (seq[order[i]] < last) errs.push({ ln: 0, msg: "段顺序错误（应为 FM→NET→WX）" }); last = seq[order[i]]; }
  if (errs.length) return { ok: false, errs: errs };

  out = {};
  /* [FM]：剥空行后 0~1 行（0 行=导入空表即清空；1 行须为 stationname） */
  if (seenMark["[FM]"]) {
    var fl = segs.fm.filter(function (x) { return x.t !== ""; });
    if (fl.length === 0) out.fm = "";
    else if (fl.length === 1 && /^stationname[ \t]*=/.test(fl[0].t)) out.fm = fl[0].t;
    else errs.push({ ln: fl.length ? fl[0].ln : 0, msg: "[FM] 段须恰为一行 stationname = …（或留空）" });
  }
  /* [NET]：完整 NET 配置（COUNT 行起），结构无致命错误 */
  if (seenMark["[NET]"]) {
    var nt = segs.net.map(function (x) { return x.t; }).join("\n");
    var nr = parseNet(nt);
    if (!/NET_CATEGORY_COUNT/.test(nt)) errs.push({ ln: segs.net.length ? segs.net[0].ln : 0, msg: "[NET] 段须从 NET_CATEGORY_COUNT 开始" });
    else if (nr.fatal) errs.push({ ln: 0, msg: "[NET] 结构损坏（未闭合块等）" });
    else out.net = nt;
  }
  /* [WX]：恰一行 city = 数字(6~12 位) */
  if (seenMark["[WX]"]) {
    var wl = segs.wx.filter(function (x) { return x.t !== ""; });
    if (wl.length !== 1) errs.push({ ln: wl.length ? wl[0].ln : 0, msg: "[WX] 段须恰为一行 city = …" });
    else {
      var mm = /^city[ \t]*=[ \t]*(\d{6,12})$/.exec(wl[0].t);
      if (!mm) errs.push({ ln: wl[0].ln, msg: "[WX] 行须为 city = 6~12 位数字" });
      else out.wx = mm[1];
    }
  }
  if (errs.length) return { ok: false, errs: errs };
  out.fmPresent = !!seenMark["[FM]"]; out.netPresent = !!seenMark["[NET]"]; out.wxPresent = !!seenMark["[WX]"];
  return { ok: true, segs: out };
}
function buildContainer(fmTxt, netTxt, city) {
  /* 空段省略（附录 O）：空 [FM]/0 成活类 [NET] 导出后再导入必被拦（设备不支持经导入
   * 清空）——省略后"缺失段=不动"语义自洽，自产文件可往返。NET 判据=parseNet 成活 0 类
   * （设备导出 count=0 的文本非空，不能按 trim 判）。三段全空时保留 [FM] 空段防零段容器。 */
  var fmEmpty = !fmTxt || !fmTxt.replace(/^[ \t]+|[ \t]+$/g, "");
  var netEmpty = !netTxt || parseNet(netTxt).cats.length === 0; /* PURE 块内直调（P 在 APP 块才定义） */
  var s = "# My4732 radio config v1（不含 Wi-Fi 凭据）\n#EXPORT_V1\n";
  if (!fmEmpty || (netEmpty && !city)) s += "[FM]\n" + fmTxt + "\n[/FM]\n";
  if (!netEmpty) s += "[NET]\n" + netTxt + "\n[/NET]\n";
  if (city) s += "[WX]\ncity = " + city + "\n[/WX]\n";
  s += "#END\n";
  return s;
}

/* ---- 裸单段识别（整份恰为一个 stationname 行或完整 NET 配置） ---- */
function tryBareSegments(text) {
  var lines = splitLines(stripBom(text)).filter(function (x) { return trimSt(x) !== ""; });
  if (lines.length === 1 && trimSt(lines[0]).slice(0, 11) === "stationname") return { fm: trimSt(lines[0]) };
  var t = trimSt(text);
  if (/^NET_CATEGORY_COUNT[ \t]*=/.test(t)) {
    var r = parseNet(text);
    if (!r.fatal && r.notes.get("块外内容忽略") === null) return { net: stripBom(text) };
  }
  return null;
}

/* ---- 电台列表全集（附录 L）：无头纯频率制 ----
 * BANDS 作入参（生成器自 RadioLogic.h 注入，排除 ALL=19 不存预置）。
 * 归类 = 第一个"范围含 f 且网格接受 f"的波段（first fit，用户定案）；校验与设备端同账。
 * 桶内行序 = 框内相对顺序（=设备预设槽序，保存不重排顺序）。 */
function rdFreqParse(fs)
{ /* 字面量 → kHz；返回 {f, mhz} 或 {err}。MHz 小数优先于整数分支；整数 64~108
   * 在 kHz 下无任何波段可收 → 按 MHz 解释（用户照设备屏输 98.5 类值的最常见形态）。 */
  if (fs.indexOf(".") >= 0)
  {
    if (!/^\d{1,4}\.\d+$/.test(fs))
      return { err: "频率格式非法（kHz 整数，或 97.5 表示 MHz）" };
    var v = Math.round(parseFloat(fs) * 1000);
    if (v > 4294967295) return { err: "频率超 uint32（疑似把 kHz 写成了 MHz）" };
    return { f: v, mhz: true };
  }
  if (!/^\d+$/.test(fs)) return { err: "频率须为数字（kHz，或 97.5 表示 MHz）" };
  if (fs.length > 1 && fs[0] === "0") return { err: "频率前导零" };
  var f2 = parseInt(fs, 10);
  if (f2 > 4294967295) return { err: "频率超 uint32" };
  if (f2 >= 64 && f2 <= 108) return { f: f2 * 1000, mhz: true };
  return { f: f2, mhz: false };
}
function rdClassify(f, bands, locked)
{ /* 候选 = 未锁定 && f∈[lo,hi] && 某可选步进对齐；取 BANDS 序第一个（用户定案：
   * 多波段重复取第一个符合）。band=-1 = 无候选（含空洞频点 8300 类）。 */
  var cands = [], i, st;
  for (i = 0; i < bands.length; i++)
  {
    if (locked[bands[i].id]) continue;
    if (f < bands[i].lo || f > bands[i].hi) continue;
    for (st = 0; st < bands[i].steps.length; st++)
      if ((f - bands[i].lo) % bands[i].steps[st] === 0) { cands.push(i); break; }
  }
  if (!cands.length) return { band: -1, cands: [] };
  return { band: bands[cands[0]].id, cands: cands };
}
function rdParseAll(text, bands, locked)
{ /* 全集解析 → {buckets:{id:[[f,n]..]}, issues:[{sev,line,band,msg}], total}。
   * 坏行不进桶；# 行=注释静默剥离；完全重复行仅黄警不删（设备支持同频多条，
   * 零静默删台）；名字含首尾空白/全角逗号黄警（round-trip 规范化披露）。 */
  var r = { buckets: {}, issues: [], total: 0 };
  var lines = splitLines(stripBom(text)), i, raw, line, eq, fs, nm, fp, ci, key;
  var seenKey = {};
  for (i = 0; i < lines.length; i++)
  {
    raw = lines[i];
    line = cleanLine(raw);
    if (!line || line[0] === "#") continue;
    if (hasCtl(line)) { r.issues.push({ sev: "bad", line: line, band: -1, msg: "含控制字符" }); continue; }
    eq = line.indexOf("=");
    if (eq < 0) { r.issues.push({ sev: "bad", line: line, band: -1, msg: "缺少 =" }); continue; }
    fs = trimSt(line.slice(0, eq));
    nm = trimSt(line.slice(eq + 1));
    fp = rdFreqParse(fs);
    if (fp.err) { r.issues.push({ sev: "bad", line: line, band: -1, msg: fp.err }); continue; }
    if (fp.f === 0) { r.issues.push({ sev: "bad", line: line, band: -1, msg: "频率 0（删行即可，无需 0= 行）" }); continue; }
    if (!nm) { r.issues.push({ sev: "bad", line: line, band: -1, msg: "名称为空" }); continue; }
    if (byteLen(nm) > 48) { r.issues.push({ sev: "bad", line: line, band: -1, msg: "名称超 48 字节" }); continue; }
    /* 规范化披露须在原始行上检测：cleanLine 已转全角逗号并 trim，nm 上测恒 false */
    var rawEq = raw.indexOf("=");
    var rawNm = rawEq >= 0 ? raw.slice(rawEq + 1) : "";
    if (rawNm !== trimSt(rawNm) || rawNm.indexOf("，") >= 0)
      r.issues.push({ sev: "warn", line: line, band: -1, msg: "名称含首尾空白或全角逗号，保存时将被规范化" });
    if (fp.mhz && fs.indexOf(".") < 0)
      r.issues.push({ sev: "warn", line: line, band: -1, msg: "已按 " + fs + "MHz=" + fp.f + "kHz 解释（该整数 kHz 无波段可收）" });
    ci = rdClassify(fp.f, bands, locked);
    if (ci.band < 0)
    {
      r.issues.push({ sev: "bad", line: line, band: -1,
        msg: (fp.f > 150 && fp.f <= 30000) ? "无波段可存（设备全频(ALL)波段不保存电台列表）" : "无波段可存此频率" });
      continue;
    }
    key = ci.band + "\u0000" + fp.f + "\u0000" + nm;
    if (seenKey[key])
      r.issues.push({ sev: "warn", line: line, band: ci.band, msg: "完全重复行（保留；设备轮盘将出现两条）" });
    seenKey[key] = 1;
    if (!r.buckets[ci.band]) r.buckets[ci.band] = [];
    if (r.buckets[ci.band].length >= 60)
    {
      r.issues.push({ sev: "bad", line: line, band: ci.band, msg: bands[ci.band].cn + "超过 60 行截断" });
      continue;
    }
    r.buckets[ci.band].push([fp.f, nm]);
    r.total++;
  }
  return r;
}
function rdSerializeAll(buckets, bands)
{ /* 打开/保存成功后合成文本：波段序 + 槽序，无任何波段标注 */
  var out = "", i, arr, k;
  for (i = 0; i < bands.length; i++)
  {
    arr = buckets[bands[i].id] || [];
    for (k = 0; k < arr.length; k++)
      out += arr[k][0] + "=" + arr[k][1] + "\n";
  }
  return out;
}
function rdDiffBands(buckets, pend, bands, locked)
{ /* 多重集 diff（设备原状 vs 桶）→ {dirty:[id..], moves:{fromCn:[..]}, cleared:[..]}。
   * removed 行若其 key 出现在任何波段的新增池 → "移入"（去向 = rdClassify first fit，
   * 确定性）；否则为用户删除。锁定波段不参与。 */
  var dirty = [], moves = {}, cleared = [], i, b, p, k2, d;
  function ms(a)
  {
    var m = {}, j;
    for (j = 0; j < a.length; j++)
    {
      k2 = a[j][0] + "\u0000" + a[j][1];
      m[k2] = (m[k2] || 0) + 1;
    }
    return m;
  }
  for (i = 0; i < bands.length; i++)
  {
    b = bands[i].id; p = pend[b];
    if (p && p.broken) continue; /* 锁定段不参与；pend 缺失=空波段 saved=[] 照常对比 */
    if (JSON.stringify(buckets[b] || []) !== JSON.stringify(p ? p.saved : [])) dirty.push(b);
  }
  var added = {};
  for (i = 0; i < bands.length; i++)
  {
    b = bands[i].id; p = pend[b];
    if (p && p.broken) continue;
    var bm = ms(buckets[b] || []), sm = ms(p ? p.saved : []);
    for (k2 in bm)
    {
      d = bm[k2] - (sm[k2] || 0);
      if (d > 0) added[k2] = (added[k2] || 0) + d;
    }
  }
  for (i = 0; i < bands.length; i++)
  {
    b = bands[i].id; p = pend[b];
    if (p && p.broken) continue;
    var bm2 = ms(buckets[b] || []), sm2 = ms(p ? p.saved : []), k3, removed = 0, toCn = {};
    for (k3 in sm2)
    {
      var rem = sm2[k3] - (bm2[k3] || 0);
      while (rem-- > 0 && added[k3] > 0)
      {
        added[k3]--; removed++;
        var f1 = parseInt(k3.split("\u0000")[0], 10);
        var cj = rdClassify(f1, bands, locked);
        var toC = cj.band >= 0 ? bands[cj.band].cn : "?";
        toCn[toC] = (toCn[toC] || 0) + 1;
      }
    }
    if (removed)
    {
      moves[bands[b].cn] = toCn;
      if (!(buckets[b] || []).length)
        cleared.push({ id: b, cn: bands[b].cn, cnt: removed, to: toCn });
    }
  }
  return { dirty: dirty, moves: moves, cleared: cleared };
}
function serializeRadioText(slots)
{
    var out = "", i;
    for (i = 0; i < slots.length; i++)
        out += slots[i][0] + "=" + slots[i][1] + "\n";
    return out;
}
/* 整表序列化字节估算（与设备 cfgOutJsonStr 转义同口径：" 与 \ 各 +1）；
 * >8184 超设备 band 域写门（批2 60 槽扩门 CFG_BAND_JSON_CAP-8=8184；附录 K 余量纪律）。 */
function escapedBandLen(slots)
{
    var n = 64, i, k, b;
    for (i = 0; i < slots.length; i++)
    {
        n += String(slots[i][0]).length + 12;
        b = byteLen(slots[i][1]);
        for (k = 0; k < slots[i][1].length; k++)
            if (slots[i][1][k] === '"' || slots[i][1][k] === "\\")
                b++;
        n += b;
    }
    return n;
}

var __portal = { byteLen: byteLen, clipUtf8: clipUtf8, stripBom: stripBom, splitLines: splitLines,
  hasCtl: hasCtl, cleanLine: cleanLine, parseNet: parseNet, serializeNet: serializeNet,
  parseStationLines: parseStationLines, parseFm: parseFm, semFm: semFm, semNet: semNet,
  parseContainer: parseContainer, buildContainer: buildContainer, tryBareSegments: tryBareSegments,
  rdFreqParse: rdFreqParse, rdClassify: rdClassify, rdParseAll: rdParseAll,
  rdSerializeAll: rdSerializeAll, rdDiffBands: rdDiffBands,
  serializeRadioText: serializeRadioText, escapedBandLen: escapedBandLen,
  otaUrlClean: otaUrlClean,
  wdCfgClean: wdCfgClean,
  fmDeviceForm: fmDeviceForm, fmDisplay: fmDisplay, fmNormalizeSubmit: fmNormalizeSubmit };
if (typeof window !== "undefined") window.__portal = __portal;
if (typeof module !== "undefined" && module.exports) module.exports = __portal;

/* ---- 波段表（生成器自 RadioLogic.h 注入，排除 ALL；node 回归共用） ---- */
var BANDS = [{"id": 0, "name": "VHF", "cn": "调频", "lo": 64000, "hi": 108000, "steps": [50, 100, 200]}, {"id": 1, "name": "LW", "cn": "长波", "lo": 153, "hi": 513, "steps": [9]}, {"id": 2, "name": "MW", "cn": "中波", "lo": 531, "hi": 1701, "steps": [9, 10]}, {"id": 3, "name": "MW3", "cn": "中波3", "lo": 1700, "hi": 3500, "steps": [5, 9, 10]}, {"id": 4, "name": "80M", "cn": "80米", "lo": 3500, "hi": 4000, "steps": [5, 9, 10]}, {"id": 5, "name": "SW1", "cn": "短波1", "lo": 4000, "hi": 5500, "steps": [5, 9, 10]}, {"id": 6, "name": "SW2", "cn": "短波2", "lo": 5500, "hi": 6500, "steps": [5, 9, 10]}, {"id": 7, "name": "40M", "cn": "40米", "lo": 6500, "hi": 7300, "steps": [5, 9, 10]}, {"id": 8, "name": "SW3", "cn": "短波3", "lo": 7200, "hi": 8000, "steps": [5, 9, 10]}, {"id": 9, "name": "SW4", "cn": "短波4", "lo": 9000, "hi": 11000, "steps": [5, 9, 10]}, {"id": 10, "name": "SW5", "cn": "短波5", "lo": 11100, "hi": 13000, "steps": [5, 9, 10]}, {"id": 11, "name": "SW6", "cn": "短波6", "lo": 13000, "hi": 14000, "steps": [5, 9, 10]}, {"id": 12, "name": "20M", "cn": "20米", "lo": 14000, "hi": 15000, "steps": [5, 9, 10]}, {"id": 13, "name": "SW7", "cn": "短波7", "lo": 15000, "hi": 17000, "steps": [5, 9, 10]}, {"id": 14, "name": "SW8", "cn": "短波8", "lo": 17000, "hi": 18000, "steps": [5, 9, 10]}, {"id": 15, "name": "15M", "cn": "15米", "lo": 20000, "hi": 21400, "steps": [5, 9, 10]}, {"id": 16, "name": "SW9", "cn": "短波9", "lo": 21400, "hi": 22800, "steps": [5, 9, 10]}, {"id": 17, "name": "CB", "cn": "民用", "lo": 26000, "hi": 28000, "steps": [5, 9, 10]}, {"id": 18, "name": "10M", "cn": "10米", "lo": 28000, "hi": 30000, "steps": [5, 9, 10]}];
if (typeof module !== "undefined" && module.exports) module.exports.BANDS = BANDS;
