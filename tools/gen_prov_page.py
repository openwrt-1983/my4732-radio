#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""设备配置门户页 v7 WiFi-only（2026-11-21 用户定案②：配置职能移交 RC 页 :8123，
门户=开机首配引导+断网救援唯一通道；v4-v6 历史见 docs/设备配置门户方案.md 附录链）
布局：标题 + 蓝色手风琴（WiFi 设置：扫描分页/选网弹窗直录/已存网络管理）+ 红色重启设备。
要点：
- 端点白名单 8 个：/api/scan|save|status、/api/wifi/list|set|del|top、/api/sys/reboot
  （check.js §11④ 锁死；其余端点已随段删除，RC 页有自己的 /api/rc/* 面）。
- 门户优先（定案①）：设备端 beginSession 起 rcHttpEntrySuppress(true) 让 RC 入口口 80
  （API 口 8123 不动），endSession 解除=RC 自动拿回。
- 页内弹窗（uiDlg/连接直录 pConn）沿用；成功连接→跳日历天气页收尾不变。
- 零外部依赖（AP 首次引导可用）；gzip → lib/WifiProv/prov_page.h（生成物勿手改）。
→ 同时产出 sim/portal/index.html 与 sim/portal/pure.js（纯逻辑块整块保留，供 Node 回归
  check.js——页面已不调 FM/NET/天气解析，但镜像测试面继续守护 ConfigTxtParse 同源语义）。"""
import gzip
import io
import json as _json
import os
import re
import sys

HTML_HEAD = r'''<!DOCTYPE html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>My4732 设备配网</title>
<style>
body{font-family:system-ui,-apple-system,sans-serif;background:#f0f2f5;margin:0;color:#222;font-size:15px}
.wrap{max-width:560px;margin:0 auto;padding:4px 12px 28px}
h1{text-align:center;color:#34495e;font-size:22px;margin:20px 0 14px}
button{cursor:pointer;border:0;border-radius:6px;color:#fff;font-size:15px;font-family:inherit}
.b{flex:1;padding:13px 0}
.b.blue{background:#3498db}.b.red{background:#e74c3c}.b.green{background:#2ecc71}
button:disabled{opacity:.5;cursor:default}
.acc{margin-top:12px}
.ahead{background:#3498db;color:#fff;padding:13px 14px;border-radius:6px;display:flex;
  align-items:center;font-size:15px;cursor:pointer;user-select:none}
.ahead .tt{flex:1}
.ahead .pm{font-size:19px;line-height:1;margin-left:8px;font-weight:300}
.abody{display:none;background:#f7f8fa;border-radius:0 0 6px 6px;padding:6px 12px 12px}
.acc.open .abody{display:block}
.gtitle{font-weight:600;color:#2c3e50;font-size:14px;margin:14px 0 2px}
label{display:block;font-size:13px;color:#444;margin:10px 0 4px}
input,select,textarea{width:100%;box-sizing:border-box;padding:9px;border:1px solid #ccc;border-radius:5px;
  font-size:15px;background:#fff;font-family:inherit}
select{appearance:auto}
.qlist{border:1px solid #d5d9dd;border-radius:6px;background:#fff;margin-top:4px;max-height:190px;overflow:auto;display:none}
.qlist .ql{padding:8px 10px;border-bottom:1px solid #eceef1;cursor:pointer;font-size:14px}
.qlist .ql:hover{background:#eef4fb}
.qlist .ql .c{color:#888;font-size:12px;margin-left:6px}
input:disabled,textarea:disabled{background:#eceff3;color:#888}
textarea{font-size:13px;font-family:ui-monospace,Consolas,monospace;line-height:1.5}
.hint{font-size:12px;color:#999;margin-top:4px}
.note{font-size:12px;color:#667;background:#eef4fb;border-radius:6px;padding:6px 8px;margin:8px 0}
.sm{font-size:12px;color:#888;margin-top:6px}
.msg{font-size:13px;color:#c0392b;min-height:1.1em;margin:6px 0 0}
.msg.ok{color:#1e8449}.msg.warn{color:#9a7d00}
.row{display:flex;gap:8px;align-items:flex-end;margin-top:8px}
.row input{flex:1;min-width:0}
.row button{padding:10px 16px;white-space:nowrap}
.item{display:flex;justify-content:space-between;align-items:center;padding:9px 4px;
  border-bottom:1px solid #e6e9ed;font-size:14px;gap:6px}
.item .t{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.item button{padding:5px 10px;font-size:12px;background:#3498db;border-radius:4px}
.item button.gray{background:#95a5a6}
.brow{display:flex;gap:8px;margin-top:16px}
.brow .b{flex:1;padding:14px 0;font-size:16px;font-weight:600}
.toast{position:fixed;left:50%;bottom:26px;transform:translateX(-50%);background:rgba(40,50,60,.92);
  color:#fff;padding:9px 16px;border-radius:6px;font-size:13px;display:none;max-width:86%;z-index:60}
.ovl{position:fixed;inset:0;background:rgba(0,0,0,.45);display:none;align-items:center;
  justify-content:center;z-index:50;padding:14px}
.ovl.show{display:flex}
.panel{background:#fff;border-radius:8px;max-width:540px;width:100%;max-height:84vh;
  display:flex;flex-direction:column;padding:14px}
.panel h3{margin:0 0 8px;font-size:15px;color:#2c3e50}
.pbtns{display:flex;gap:8px;margin-top:10px}
.pbtns button{flex:1;padding:10px 0;font-size:13px}
#pDlg{display:none}
#dHint{white-space:pre-wrap;font-size:13px;color:#555;line-height:1.5}
.wmore{width:100%;padding:9px 0;margin-top:6px;background:#95a5a6;font-size:13px}
#pConn{display:none}
#cDel{display:none;margin-top:8px;font-size:12px;color:#c0392b;cursor:pointer;text-align:center}
</style></head><body><div class="wrap">
<h1>My4732 设备配网</h1>

<div class="acc open" id="secWifi">
  <div class="ahead" data-sec="wifi"><span class="tt">WiFi 设置</span><span class="pm">+</span></div>
  <div class="abody">
    <div class="note">以下操作保存后立即生效；配置中心（固件升级/电台/天气/订阅等）请在设备联网后用远程控制页。</div>
    <div class="gtitle">快速配网</div>
    <div id="list"><div class="sm">扫描中…</div></div>
    <label>目标网络</label><input id="ssid" placeholder="先在上方选择网络" readonly>
    <label>密码（开放网络留空）</label>
    <div class="row"><input id="pass" type="password" placeholder="Wi-Fi 密码">
      <button class="b blue" id="btnConn" style="flex:0 0 auto">连接</button></div>
    <div id="msg" class="msg"></div>
    <div class="gtitle">已存网络（<span id="wn">0</span>/5）</div>
    <div id="wlist"><div class="sm">加载中…</div></div>
    <label>新网络 SSID</label><input id="ws" placeholder="SSID">
    <label>密码</label><input id="wp" type="password" placeholder="密码">
    <div class="row"><button class="b blue" id="btnWadd" style="flex:0 0 auto">添加</button></div>
    <div class="hint">输入后点「添加」立即保存生效；设备未联网时会当场尝试连接并报告结果</div>
    <div id="wmsg" class="msg"></div>
    <div class="sm" id="winfo"></div>
  </div>
</div>

<div class="brow">
  <button class="b red" id="btnReboot">重启设备</button>
</div>
</div>
<div class="toast" id="toast"></div>
<div class="ovl" id="ovl"><div class="panel" id="pDlg">
  <h3 id="dTitle"></h3>
  <div id="dHint"></div>
  <div class="pbtns">
    <button class="b gray" id="dNo">取消</button>
    <button class="b green" id="dYes">确定</button>
  </div>
</div>
<div class="panel" id="pConn">
  <h3 id="cTitle">连接网络</h3>
  <div class="sm" id="cInfo"></div>
  <label>密码（开放网络留空）</label>
  <input id="cPass" type="password" placeholder="Wi-Fi 密码" autocomplete="off">
  <div id="cMsg" class="msg"></div>
  <div id="cDel">删除该网络（从已存列表移除）</div>
  <div class="pbtns">
    <button class="b gray" id="cCancel">取消</button>
    <button class="b green" id="cGo">连接</button>
  </div>
</div></div>
<script>
'''

# ---------------------------------------------------------------- 纯逻辑块 ----
PURE_JS = r'''"use strict";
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
'''

# ---------------------------------------------------------------- 应用块 ----
APP_JS = r'''
/* ===== 应用：配网 / 弹窗 / 重启（门户 v7 WiFi-only，配置职能移交 RC 页） ===== */
function $(id) { return document.getElementById(id); }
function el(tag, cls, text) { var e = document.createElement(tag); if (cls) e.className = cls; if (text != null) e.textContent = text; return e; }
var P = window.__portal;

/* ---- toast ---- */
var toastTimer = null;
function toast(t) {
  var e = $("toast"); e.textContent = t; e.style.display = "block";
  if (toastTimer) clearTimeout(toastTimer);
  toastTimer = setTimeout(function () { e.style.display = "none"; }, 3200);
}
/* ---- 页内弹窗（2026-10-27 iOS 兼容批）：原生 confirm/alert 在 iOS 配网迷你窗口
 * （CNA）等 webview 里被静默屏蔽（返回 false 且无任何显示=保存点按钮无反应的根因），
 * 全页 21 处一律改走 DOM 层；冲突面板与通用弹窗共用 #ovl，互斥显示。 ---- */
var dlgCb = null;
function uiDlg(title, body, yesTxt, noTxt, cb, danger) {
  $("ovl").classList.add("show");
  $("pDlg").style.display = "flex";
  $("pConn").style.display = "none";
  $("dTitle").textContent = title;
  $("dHint").textContent = body;
  $("dYes").textContent = yesTxt;
  $("dYes").className = "b " + (danger ? "red" : "green");
  $("dNo").style.display = noTxt ? "" : "none";
  $("dNo").textContent = noTxt || "取消";
  dlgCb = cb;
}
function uiAlert(title, body) { uiDlg(title, body, "确定", null, null); }
function dlgClose(v) { $("ovl").classList.remove("show"); var c = dlgCb; dlgCb = null; if (c) c(v); }
$("dYes").onclick = function () { dlgClose(true); };
$("dNo").onclick = function () { dlgClose(false); };

/* ---- fetch（8s 超时；分类见 D′/A′） ---- */
function fetchTo(url, opt, cb) {
  var ctl = (typeof AbortController !== "undefined") ? new AbortController() : null;
  var to = ctl ? setTimeout(function () { ctl.abort(); }, 8000) : null;
  if (ctl) opt.signal = ctl.signal;
  fetch(url, opt).then(function (r) {
    return r.text().then(function (t) { return { status: r.status, text: t }; });
  }).then(function (res) {
    if (to) clearTimeout(to);
    cb(null, res);
  }).catch(function () {
    if (to) clearTimeout(to);
    cb("net");
  });
}
function getText(url, cb) {
  fetchTo(url, { method: "GET" }, function (err, res) {
    if (err) return cb({ kind: "unknown" });
    if (res.status < 200 || res.status >= 300) return cb({ kind: "fail", err: "HTTP " + res.status });
    cb(null, res.text);
  });
}
function postJson(url, obj, cb) {
  fetchTo(url, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(obj) },
    function (err, res) { classifyRes(err, res, cb); });
}
function classifyRes(err, res, cb) { /* v5 A′：分支穷尽 */
  if (err) return cb({ kind: "unknown" });
  if (res.status < 200 || res.status >= 300) {
    var e = null;
    try { var j0 = JSON.parse(res.text); if (j0 && j0.err) e = j0.err; } catch (x) {}
    return cb({ kind: "fail", err: e || ("HTTP " + res.status) });
  }
  var j = null;
  try { j = JSON.parse(res.text); } catch (x) {}
  if (j && typeof j.ok === "boolean") {
    if (j.ok) cb({ kind: "ok", report: j.report || "" });
    else cb({ kind: "fail", err: j.err || "设备拒绝" });
  } else cb({ kind: "unknown" });
}

/* ---- 手风琴 ---- */
(function () {
  var heads = document.querySelectorAll(".ahead");
  for (var i = 0; i < heads.length; i++) {
    heads[i].onclick = function () {
      var sec = this.parentNode;
      var open = sec.classList.toggle("open");
      this.querySelector(".pm").textContent = open ? "\u2212" : "+";
    };
  }
  var init = document.querySelector(".acc.open .ahead .pm");
  if (init) init.textContent = "\u2212";
})();

/* ---- WiFi：快速配网 + 管理（即时生效） ---- */
var scanStop = false, scanShow = 5; /* 扫描列表展开条数：5 起步（用户 2026-10-27：>5 折叠免长列表） */
function loadList() {
  if (scanStop) return;
  setTimeout(loadList, 1500);
  getText("/api/scan", function (e, t) {
    if (scanStop || e) return;
    var j; try { j = JSON.parse(t); } catch (x) { return; }
    if (j.phase !== "ready") return;
    scanStop = true;
    if (!j.list || !j.list.length) { $("list").textContent = ""; $("list").appendChild(el("div", "sm", "未发现网络")); return; }
    renderScan(j.list.sort(function (a, b) { return b.r - a.r; })); /* 强信号在前：前 5 条=最优候选 */
  });
}
function renderScan(list) { /* 5→+5→剩余 两段展开；扫描只渲染一次（scanStop），状态不会被刷新冲掉 */
  var box = $("list"); box.textContent = "";
  var n = Math.min(scanShow, list.length), i;
  for (i = 0; i < n; i++) {
    (function (ap) {
      var it = el("div", "item");
      var name = ap.s ? ap.s : "<隐藏网络>";
      it.appendChild(el("span", "t", name + (ap.l ? " \uD83D\uDD12" : "")));
      it.appendChild(el("span", "sm", ap.r + "dBm"));
      it.onclick = function () { openConn(ap); }; /* 点信号即弹窗录密码（免下拉找密码框） */
      box.appendChild(it);
    })(list[i]);
  }
  if (list.length > n) {
    var rest = list.length - n;
    var more = el("button", "wmore", scanShow >= 10 ? "显示剩余 " + rest + " 个" : "显示更多（还有 " + rest + " 个）");
    more.onclick = function () { scanShow = scanShow >= 10 ? list.length : scanShow + 5; renderScan(list); };
    box.appendChild(more);
  }
}
function connStatus() { /* 连接后轮询 /api/status（ok=设备收尾） */
  var n = 0;
  var tm = setInterval(function () {
    n++;
    getText("/api/status", function (e, t) {
      if (e) return;
      var j; try { j = JSON.parse(t); } catch (x) { return; }
      if (j.st === "ok") {
        clearInterval(tm);
        msg("msg", "连接成功，正在打开配置门户…", "ok");
        /* 六项优化方案 §C：设备热点保持（10min 无操作收尾），4s 覆盖 softAP 换信道瞬断重连窗 */
        setTimeout(function () { location.href = "http://192.168.4.1/"; }, 4000);
      }
      else if (j.st === "fail") { clearInterval(tm); msg("msg", "连接失败：" + (j.err || "未知原因")); }
      else if (n > 20) { clearInterval(tm); msg("msg", "等待超时，请重试"); }
    });
  }, 1000);
}
$("btnConn").onclick = function () {
  var s = $("ssid").value;
  if (!s) { msg("msg", "请先在上方选择网络"); return; }
  msg("msg", "提交中…");
  postJson("/api/save", { s: s, p: $("pass").value }, function (r) {
    if (r.kind === "ok") { msg("msg", "提交成功，等待设备连接…"); connStatus(); }
    else if (r.kind === "fail") msg("msg", "失败：" + r.err);
    else msg("msg", "网络异常，请重试");
  });
};
/* ---- 选网弹窗直录密码（2026-10-27 用户需求：点信号即弹窗，免下拉找密码框） ---- */
var connBusy = false, connSsid = "";
function openConn(ap) {
  if (!ap.s) { /* 隐藏网络 SSID 未知：回退行内表单手输名称（弹窗收不了名称） */
    $("ssid").value = "";
    msg("msg", "隐藏网络：请在下方「目标网络」框手动输入名称，再点「连接」");
    return;
  }
  connSsid = ap.s;
  $("ovl").classList.add("show");
  $("pDlg").style.display = "none";
  $("pConn").style.display = "flex";
  $("cTitle").textContent = "连接「" + ap.s + "」";
  $("cInfo").textContent = "信号 " + ap.r + "dBm" + (ap.l ? " · 加密网络" : " · 开放网络（密码可留空）");
  $("cPass").value = ""; $("cPass").disabled = false;
  msg("cMsg", "");
  $("cDel").style.display = "none";
  $("cGo").disabled = false; $("cGo").textContent = "连接";
  setTimeout(function () { $("cPass").focus(); }, 120); /* 打开即聚焦：键盘直弹免再点 */
}
function connClose() { $("pConn").style.display = "none"; $("ovl").classList.remove("show"); connBusy = false; }
function connFailUi(why, saved) { /* 失败面：可改密码重试；已落库的给出删除口（保留将拖慢每次联网） */
  connBusy = false;
  $("cGo").disabled = false;
  var hint = /NO_AP|not found/i.test(why) ? "（请确认名称与信号范围）"
           : /密码|鉴权|auth/i.test(why) ? "（密码可能错误，可直接改密重试）" : "";
  msg("cMsg", "连接失败：" + why + hint + "。保留该网络设备每次联网会先试它，连不上每次多等 12~15 秒。", "warn");
  $("cDel").style.display = saved ? "block" : "none";
}
function connWatch() { /* 就地轮询：ok=与 btnConn 同账收尾；fail=失败面；30s 超时按已落库处理 */
  var n = 0;
  var tm = setInterval(function () {
    if (++n > 30) { clearInterval(tm); connFailUi("等待超时", true); return; }
    getText("/api/status", function (e, t) {
      if (e) return;
      var j; try { j = JSON.parse(t); } catch (x) { return; }
      if (j.st === "ok") {
        clearInterval(tm); connBusy = false;
        msg("cMsg", "连接成功，正在打开配置门户…", "ok");
        /* §C：设备热点保持 10min，4s 覆盖 softAP 换信道瞬断重连窗（与 btnConn 同账） */
        setTimeout(function () { location.href = "http://192.168.4.1/"; }, 4000);
      } else if (j.st === "fail") { clearInterval(tm); connFailUi(j.err || "未知原因", true); }
    });
  }, 1000);
}
function connTry() {
  if (connBusy) return;
  connBusy = true;
  $("cDel").style.display = "none";
  msg("cMsg", "连接中…");
  $("cGo").disabled = true;
  postJson("/api/save", { s: connSsid, p: $("cPass").value }, function (r) {
    if (r.kind === "ok") { connWatch(); return; }
    if (r.kind === "fail") connFailUi(r.err === "busy" ? "设备正忙（配网收尾中），稍候重试" : (r.err || "设备拒绝"), false);
    else connFailUi("网络异常，请重试", false);
  });
}
$("cGo").onclick = connTry;
$("cCancel").onclick = connClose;
$("cPass").addEventListener("keydown", function (ev) { if (ev.key === "Enter") { ev.preventDefault(); connTry(); } });
$("cDel").onclick = function () {
  connClose();
  wifiDelBySsid(connSsid, "已删除「" + connSsid + "」"); /* 按 SSID 复核定位删（互审 P1-1 同路） */
};
function wLoad() {
  getText("/api/wifi/list", function (e, t) {
    var box = $("wlist"); box.textContent = "";
    if (e) { box.appendChild(el("div", "sm", "读取失败")); return; }
    var j; try { j = JSON.parse(t); } catch (x) { j = []; }
    if (!j.length) box.appendChild(el("div", "sm", "尚未存储网络"));
    j.forEach(function (x) {
      var it = el("div", "item");
      it.appendChild(el("span", "t", x.s + (x.hasP ? " \uD83D\uDD11" : "")));
      var ops = el("span");
      var bt = el("button", "", "优先");
      if (x.i === 0) { bt.disabled = true; bt.title = "已是优先网络"; } /* wstoreTop 对 idx0 恒 false，静默无效→禁用（附录 P） */
      else bt.onclick = function () { wApi("/api/wifi/top", x.i, null); };
      var bd = el("button", "gray", "删");
      bd.onclick = function () { /* 二次确认（附录 P：原单击即删） */
        uiDlg("删除已存网络", "删除「" + x.s + "」？删除后设备不再自动连接它（不可恢复）。", "删除", "取消", function (ok) {
          if (ok) wApi("/api/wifi/del", x.i, "已删除「" + x.s + "」");
        }, true);
      };
      ops.appendChild(bt); ops.appendChild(document.createTextNode(" ")); ops.appendChild(bd);
      it.appendChild(ops); box.appendChild(it);
    });
    $("wn").textContent = j.length;
    $("winfo").textContent = "已存 " + j.length + " / 5 组（密码不回显）";
  });
}
function wApi(u, i, doneMsg) {
  postJson(u, { i: i }, function (r) { /* 失败不再静默（附录 P：429/404/503 原全吞） */
    if (r.kind === "ok") { if (doneMsg) msg("wmsg", doneMsg, "ok"); }
    else if (r.kind === "fail") msg("wmsg", "操作失败：" + (r.err === "rate limited" ? "操作过快，请稍等 1 秒重试" : r.err || "设备拒绝"), "warn");
    else msg("wmsg", "网络异常，请重试", "warn");
    wLoad();
  });
}
$("btnWadd").onclick = function () {
  var s = $("ws").value.replace(/^[ \t]+|[ \t]+$/g, ""), p = $("wp").value;
  if (!s) { msg("wmsg", "SSID 必填"); return; }
  if (P.byteLen(s) > 32 || (p && (P.byteLen(p) < 8 || P.byteLen(p) > 63)))
  { msg("wmsg", "格式不符：SSID ≤32 字节；密码留空（开放网络）或 8~63 字节", "warn"); return; } /* 客户端字节级防呆（附录 P） */
  msg("wmsg", "添加中…");
  postJson("/api/wifi/set", { i: -1, s: s, p: p }, function (r) {
    if (r.kind === "fail") { msg("wmsg", "添加失败：" + (r.err === "ssid/pass invalid" ? "SSID ≤32 字节；密码留空或 8~63 字节" : r.err), "warn"); return; }
    if (r.kind !== "ok") { msg("wmsg", "添加请求结果未知，请点「重新加载」核对列表", "warn"); return; }
    $("ws").value = ""; $("wp").value = "";
    wLoad();
    wifiAfterAdd(s, p); /* 保证链（附录 P）：按设备连接态决定当场试连或话术披露 */
  });
};
$("ws").addEventListener("keydown", function (ev) { if (ev.key === "Enter") { ev.preventDefault(); $("btnWadd").click(); } });
$("wp").addEventListener("keydown", function (ev) { if (ev.key === "Enter") { ev.preventDefault(); $("btnWadd").click(); } });
/* ---- 手动添加保证链（附录 P；互审判据=/api/status 设备态直读，不用 hostname——
 * OK_CLOSING 时手机仍在热点上访问，hostname 区分不了"已联网"） ---- */
function wifiAfterAdd(ssid, pass)
{
  getText("/api/status", function (e, t) {
    var j = null;
    if (!e) { try { j = JSON.parse(t); } catch (x) {} }
    var st = j ? j.st : "";
    if (st === "conn")
    { msg("wmsg", "已保存「" + ssid + "」。设备正在执行其它连接操作，稍后会自动尝试；也可稍后在此页用「连接」验证", "warn"); return; }
    if (st === "ok")
    { msg("wmsg", "已保存「" + ssid + "」并置顶。设备当前已连接 " + (j.s || "网络") + (j.ip ? "（" + j.ip + "）" : "") +
                 "，新网络将在下次联网时优先尝试", "ok"); return; } /* 已联网不试连：防断正在使用的管理页面 */
    /* wait/fail = 设备未联网（配网态）→ 当场试连给保证 */
    msg("wmsg", "已保存「" + ssid + "」，正在尝试连接…");
    postJson("/api/save", { s: ssid, p: pass }, function (r2) {
      if (r2.kind === "fail")
      { msg("wmsg", r2.err === "busy" ? "已保存「" + ssid + "」，设备正忙（配网收尾中）暂不能当场验证；设备联网时会自动优先尝试它"
                                      : "已保存「" + ssid + "」，但发起连接失败：" + r2.err, "warn"); return; }
      if (r2.kind !== "ok")
      { msg("wmsg", "已保存「" + ssid + "」。连接请求结果未知，可稍后用「连接」验证", "warn"); return; }
      wifiConnWatch(ssid);
    });
  });
}
/* 就地轮询试连结果（不复用 connStatus——那个 4s 跳转会丢其它分区未保存编辑，互审 P0-2） */
function wifiConnWatch(ssid)
{
  var n = 0;
  var tm = setInterval(function () {
    if (++n > 30) { clearInterval(tm); msg("wmsg", "连接「" + ssid + "」仍在进行，可稍后查看设备或回到本页重试", "warn"); return; }
    getText("/api/status", function (e, t) {
      if (e) return;
      var j; try { j = JSON.parse(t); } catch (x) { return; }
      if (j.st === "ok")
      { clearInterval(tm); msg("wmsg", "已连接「" + ssid + "」" + (j.ip ? "（IP " + j.ip + "）" : "") + "，凭据已生效", "ok"); wLoad(); return; }
      if (j.st === "fail")
      {
        clearInterval(tm);
        var why = j.err || "未知原因";
        var hint = /NO_AP|not found|找不到/i.test(why) ? "（请确认 SSID 拼写与信号范围）"
                 : /密码|鉴权|auth/i.test(why) ? "（密码可能错误）" : "";
        uiDlg("连接失败", "连接「" + ssid + "」失败：" + why + hint +
              "\n\n保留该网络吗？保留后设备每次联网会先尝试它，若一直连不上，每次可能多等 12~15 秒。",
              "保留", "删除", function (keep) {
          if (keep) { msg("wmsg", "已保留「" + ssid + "」（置顶，下次联网优先尝试）", "warn"); return; }
          wifiDelBySsid(ssid, "已删除「" + ssid + "」");
        });
      }
    });
  }, 1000);
}
/* 按 SSID 复核定位再删（互审 P1-1：恒按 idx0 删在同名/并发/连加场景会删错对象） */
function wifiDelBySsid(ssid, doneMsg)
{
  getText("/api/wifi/list", function (e, t) {
    if (e) { msg("wmsg", "删除失败：列表读取失败，请在列表中手动删除「" + ssid + "」", "warn"); return; }
    var j; try { j = JSON.parse(t); } catch (x) { j = []; }
    var idx = -1;
    for (var i = 0; i < j.length; i++)
      if (j[i].s === ssid) { idx = j[i].i; break; }
    if (idx < 0) { msg("wmsg", doneMsg + "（列表中已无该网络）"); wLoad(); return; }
    setTimeout(function () { /* 与上一次写间隔 ≥600ms，避开设备 500ms 写限流 429（附录 K） */
      postJson("/api/wifi/del", { i: idx }, function (r) {
        if (r.kind === "ok") { msg("wmsg", doneMsg, "ok"); wLoad(); }
        else msg("wmsg", "删除失败（" + (r.err || "设备拒绝") + "），请在列表中手动删除「" + ssid + "」", "warn");
      });
    }, 700);
  });
}

/* 保存并重启（2026-10-27）：POST /api/sys/reboot 后轮询 /api/status，设备回来即自动刷新 */
function doReboot() {
  postJson("/api/sys/reboot", {}, function (r) {
    if (r.kind !== "ok") { /* 被拒（如写限流 429）不再静默空转误导「重启中」 */
      toast(r.kind === "fail" ? "重启请求被设备拒绝：" + (r.err || "") + "，请稍候 1 秒重试" : "重启请求结果未知，请稍后手动核对设备状态");
      return;
    }
    uiDlg("设备重启中", "设备正在重启（约 20~40 秒）。页面将在设备就绪后自动刷新；若长时间未恢复，请重新打开本页。", "知道了", null, null);
    var n = 0;
    var tm = setInterval(function () {
      if (++n > 40) { clearInterval(tm); return; }
      getText("/api/status", function (e) { if (!e) { clearInterval(tm); location.reload(); } });
    }, 1500);
  });
}
function msg(id, t, cls) { var e = $(id); e.textContent = t; e.className = "msg" + (cls ? " " + cls : ""); }
/* ---- 启动 ---- */
$("btnReboot").onclick = function () {
  uiDlg("确认重启设备", "将重启设备（页面会短暂失联，就绪后自动刷新）。", "重启设备", "取消", function (ok) {
    if (ok) doReboot();
  }, true);
};
loadList(); wLoad();
</script></body></html>
'''

def minify_js(js):
    """生成物压缩：丢整行注释/空行、去行首缩进、剥行内块注释（本页 JS 字符串
    内不含 /*、*/、// 序列以外的斜杠注释，URL 的 // 在字符串中不受影响）；
    sim/portal/pure.js 保留注释版。"""
    import re as _re
    cm = _re.compile(r"/\*[^*]*\*+(?:[^/*][^*]*\*+)*/")
    out = []
    for ln in js.split("\n"):
        s = ln.lstrip()
        if not s or s.startswith("//") or (s.startswith("/*") and s.rstrip().endswith("*/")):
            continue
        s = cm.sub(" ", s)
        if s.strip():
            out.append(s.rstrip())
    return "\n".join(out)

def parse_radio_bands():
    """解析 lib/RadioBands/RadioBands.cpp 的 RADIO_BANDS_DEFAULT（§28：波段表唯一
    真源迁至独立库，本生成器注入语义=出厂默认宽表范围，前端不地区感知）；
    排除 ALL（BAND 19，不存预置）。解析失败 fail loudly（波段名静默丢失比失败更糟）。"""
    src = io.open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                               "lib", "RadioBands", "RadioBands.cpp"), encoding="utf-8").read()
    m = re.search(r"static const RadioBandInfo RADIO_BANDS_DEFAULT\[BAND_COUNT\] = \{(.*?)\n\};", src, re.S)
    assert m, "RADIO_BANDS_DEFAULT 表未找到"
    bands = []
    for row in re.findall(r"\{((?:[^{}]|\{[^{}]*\})*)\}", m.group(1)):
        mm = re.match(r'"([^"]+)",\s*"([^"]+)",\s*\w+,\s*(\d+),\s*(\d+),\s*\d+,'
                      r'\s*\{([^}]*)\},\s*\d+,\s*"([^"]+)"', row.strip())
        assert mm, "波段行解析失败: " + row[:60]
        name, _fam, lo, hi, steps_s, cn = mm.groups()
        if name == "ALL":
            continue  # ALL=19 不存预置
        steps = [int(x) for x in steps_s.split(",") if x.strip() and x.strip() != "0"]
        bands.append({"id": len(bands), "name": name, "cn": cn,
                      "lo": int(lo), "hi": int(hi), "steps": steps})
    assert bands, "波段表为空"
    return bands


BANDS = parse_radio_bands()
import json as _json
BANDS_JSON = _json.dumps(BANDS, ensure_ascii=False)

# BANDS 拼进 PURE 块尾部（浏览器全局 + node require("/pure.js").BANDS 回归共用）
PURE_WITH_BANDS = (PURE_JS
    + "\n/* ---- 波段表（生成器自 RadioLogic.h 注入，排除 ALL；node 回归共用） ---- */\n"
    + "var BANDS = " + BANDS_JSON + ";\n"
    + "if (typeof module !== \"undefined\" && module.exports) module.exports.BANDS = BANDS;\n")

HTML = (
    HTML_HEAD
    + minify_js(PURE_WITH_BANDS)
    + '</script>\n<script>\n'
    + minify_js(APP_JS)
    + '\n'
)



GZ = gzip.compress(HTML.encode("utf-8"), 9, mtime=0)
GZ_BUDGET = 34816  # 附录 K 16384→P v3 25600→附录 N 28672→2026-10-27 iOS 兼容批 30720→§9 32768
                   # →§11 34816（+2048B 先例步进：WebDav 段死接线补全 loadWd/对账 8 处/复选框/披露；
                   # app 槽 0x640000=6.25MB，当前固件 5.4MB 余 ~0.9MB，2KB 占槽 0.03%）
if len(GZ) > GZ_BUDGET:
    print("gz %d 超预算 %d" % (len(GZ), GZ_BUDGET))
    sys.exit(1)

hdr = [
    "/** 设备配置门户页 v7（gzip HTML，PROGMEM）——由 tools/gen_prov_page.py 生成，勿手改。",
    " * v7 WiFi-only（2026-11-21 用户定案②）：只留配网职能（扫描分页/选网弹窗直录/已存网络",
    " * 管理/重启），配置职能移交 RC 页 :8123；门户=开机首配引导+断网救援唯一通道。",
    " * 门户优先（定案①）：起会话时 RC 入口口 80 让位（rcHttpEntrySuppress），endSession 归还。",
    " * 改版记录见 docs/设备配置门户方案.md（附录 U）与 docs/WiFi配网方案.md。 */",
    "#pragma once",
    "#include <pgmspace.h>",
    "",
    "#define PROV_PAGE_GZ_LEN %du" % len(GZ),
    "",
    "static const unsigned char PROV_PAGE_GZ[] PROGMEM = {",
]
rows = [
    "    " + ", ".join("0x%02X" % b for b in GZ[i : i + 16])
    for i in range(0, len(GZ), 16)
]
content = "\n".join(hdr) + "\n" + ",\n".join(rows) + "\n};\n"
open("lib/WifiProv/prov_page.h", "w", encoding="utf-8").write(content)
open("sim/portal/index.html", "w", encoding="utf-8").write(HTML)
open("sim/portal/pure.js", "w", encoding="utf-8").write(PURE_WITH_BANDS)
print("prov_page.h v7: raw=%d gz=%d (budget %d, bands=%d)"
      % (len(HTML.encode("utf-8")), len(GZ), GZ_BUDGET, len(BANDS)))
