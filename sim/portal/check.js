/* -*- coding: utf-8 -*-
 * 门户页纯逻辑回归（Node 直跑）：node sim/portal/check.js
 * 被测对象 = sim/portal/pure.js（由 tools/gen_prov_page.py 生成，与烧录页同源）。
 * 覆盖：清洗/站点行校验/去重/截断/FM 修正/序列化往返/语义视图/v1 容器/裸单段/
 * 电台列表全集（附录 L：first-fit 归类边界/MHz 写法/diff 移动清空/broken 隔离/不动点）。
 * 用例矩阵对应 docs/设备配置门户方案.md 改版附录（2026-09-29 互审 v5）。 */
"use strict";
const P = require("./pure.js");
let pass = 0, fail = 0;
function eq(name, got, want) {
  const g = JSON.stringify(got), w = JSON.stringify(want);
  if (g === w) { pass++; }
  else { fail++; console.log("FAIL %s\n  got:  %s\n  want: %s", name, g && g.slice(0, 300), w && w.slice(0, 300)); }
}
function ok(name, cond, detail) {
  if (cond) pass++;
  else { fail++; console.log("FAIL %s %s", name, detail || ""); }
}
function notesOf(r, kind) { const n = r.notes.get(kind); return n ? n.count : 0; }

/* ---------- 清洗 ---------- */
eq("cleanLine FEFF/全角/trim", P.cleanLine("\uFEFF 中国之声\uFF0Chttp://a "), "中国之声,http://a");
ok("hasCtl NUL 拒", P.hasCtl("a\u0000b"), true);
ok("hasCtl VT 拒", P.hasCtl("a\u000Bb"), true);
ok("hasCtl 中间tab放行", !P.hasCtl("a\tb"), true);
eq("clipUtf8 中文48B", P.byteLen(P.clipUtf8("央".repeat(30), 48)), 48);

/* ---------- parseNet：正典样本 + 序列化往返 ---------- */
const CANON = 'NET_CATEGORY_COUNT = 2\n' +
  'CATEGORY_NAME_0 = "默认"\nCATEGORY_CONTENT_0_START\n' +
  '中国之声,http://ngcdn001.cnr.cn/live/zgzs/index.m3u8\n' +
  '经济之声,http://ngcdn001.cnr.cn/live/jjzs/index.m3u8\n' +
  'CATEGORY_CONTENT_0_END\n' +
  'CATEGORY_NAME_1 = "大猫电台"\nCATEGORY_CONTENT_1_START\n' +
  '大猫怀旧音乐,http://183.220.53.251:7999/01\n' +
  'CATEGORY_CONTENT_1_END\n';
{
  const r = P.parseNet(CANON);
  ok("canon 无fatal", !r.fatal);
  eq("canon 2类", r.cats.length, 2);
  eq("canon 类名", [r.cats[0].name, r.cats[1].name], ["默认", "大猫电台"]);
  eq("canon 台数", [r.cats[0].stations.length, r.cats[1].stations.length], [2, 1]);
  eq("canon URL含逗号", P.parseNet('NET_CATEGORY_COUNT = 1\nCATEGORY_NAME_0 = "a"\nCATEGORY_CONTENT_0_START\n名,http://x/a,b?c=1,2\nCATEGORY_CONTENT_0_END\n').cats[0].stations[0].url, "http://x/a,b?c=1,2");
  eq("roundtrip 恒等", P.serializeNet(r.cats), CANON);
}
/* ---------- 站点行边界 ---------- */
{
  const t = 'NET_CATEGORY_COUNT = 1\nCATEGORY_NAME_0 = "a"\nCATEGORY_CONTENT_0_START\n' +
    "\uFEFF凤凰中文,http://play.tv/a\n" +
    "名，http://q.com/x\n" +
    "# 注释行\n" +
    "无逗号行\n" +
    ",http://e.com\n" +
    "名,\n" +
    "睋睋睋睋睋睋睋睋睋睋睋睋睋睋睋睋睋,http://long.name\n" +
    "名,ftp://x.com/f\n" +
    "a\x01b,http://ctl.com\n" +
    "重复台,http://d.com/1\n重复台,http://d.com/1\n" +
    "CATEGORY_CONTENT_0_END\n";
  const r = P.parseNet(t);
  ok("边界 无fatal", !r.fatal);
  eq("边界 存活3", r.cats[0].stations.length, 3);
  eq("边界 FEFF清洗", r.cats[0].stations[0].name, "凤凰中文");
  ok("边界 注释计数", notesOf(r, "注释行") === 1, JSON.stringify(r.notes.list));
  ok("边界 空名计数", notesOf(r, "名称或 URL 为空") === 2);
  ok("边界 超长计数", notesOf(r, "台名超 48 字节") === 1);
  ok("边界 非http计数", notesOf(r, "非 http(s) 地址") === 1);
  ok("边界 控制字符计数", notesOf(r, "含控制字符") === 1);
  ok("边界 类内重复计数", notesOf(r, "类内重复") === 1);
  ok("边界 缺逗号计数", notesOf(r, "缺逗号") === 1);
}
/* ---------- 跨类去重 / 结构异常 ---------- */
{
  const t = 'NET_CATEGORY_COUNT = 3\n' +
    'CATEGORY_NAME_0 = "A"\nCATEGORY_CONTENT_0_START\n同台,http://x/1\n独有,http://x/2\nCATEGORY_CONTENT_0_END\n' +
    'CATEGORY_NAME_1 = "B"\nCATEGORY_CONTENT_1_START\n同台,http://x/1\nCATEGORY_CONTENT_1_END\n' +
    'CATEGORY_NAME_2 = "C"\nCATEGORY_CONTENT_2_START\nCATEGORY_CONTENT_2_END\n';
  const r = P.parseNet(t);
  eq("跨类 存活", [r.cats.length, r.cats[0].stations.length], [1, 2]);
  ok("跨类 计数", notesOf(r, "跨类重复(与更早分类)") === 1);
  ok("空类 计数", notesOf(r, "空分类丢弃") === 1, JSON.stringify(r.notes.list));
  ok("类全重复丢弃", notesOf(r, "类全重复丢弃") === 1);
}
{
  const r = P.parseNet('CATEGORY_NAME_0 = "X"\nCATEGORY_NAME_1 = "Y"\nCATEGORY_CONTENT_0_START\na,http://x/1\nCATEGORY_CONTENT_0_END\n');
  eq("NAME覆盖", r.cats[0].name, "Y");
  ok("NAME覆盖计数", notesOf(r, "分类名被覆盖") === 1);
}
{
  const r = P.parseNet('CATEGORY_NAME_0 = "A"\nCATEGORY_CONTENT_0_START\nCATEGORY_NAME_1 = "B"\na,http://x/1\n');
  ok("未闭合 fatal", r.fatal);
  ok("块内NAME计数", notesOf(r, "块内 NAME 行忽略") === 1);
  eq("未闭合 无产出", r.cats.length, 0);
}
{
  const r = P.parseNet('CATEGORY_CONTENT_0_END\na,http://x/1\nCATEGORY_NAME_0 = "A"\nCATEGORY_CONTENT_0_START\nCATEGORY_CONTENT_0_START\na,http://x/1\nCATEGORY_CONTENT_0_END\n');
  ok("孤立END计数", notesOf(r, "孤立 END 忽略") === 1);
  ok("重复START计数", notesOf(r, "重复 START 忽略") === 1);
  eq("孤立END后正常类", r.cats.length, 1);
}
{
  const r = P.parseNet('stationname = 97500=a\nssid = MyWifi\npass = 12345678\njunkline\nCATEGORY_NAME_0 = "A"\nCATEGORY_CONTENT_0_START\na,http://x/1\nCATEGORY_CONTENT_0_END\n');
  ok("ssid/pass忽略", notesOf(r, "ssid/pass 行忽略") === 2);
  ok("stationname计数", notesOf(r, "stationname 行(非目录内容)") === 1);
  ok("块外忽略计数", notesOf(r, "块外内容忽略") === 1);
}
/* ---------- 128 截断 ---------- */
{
  let body = "";
  for (let i = 0; i < 130; i++) body += "台" + i + ",http://x/" + i + "\n";
  const r = P.parseNet('NET_CATEGORY_COUNT = 1\nCATEGORY_NAME_0 = "a"\nCATEGORY_CONTENT_0_START\n' + body + "CATEGORY_CONTENT_0_END\n");
  eq("128截断", r.cats[0].stations.length, 128);
  ok("128截断计数", notesOf(r, "超 128 台截断") === 2);
}

/* ---------- parseFm ---------- */
{
  const r = P.parseFm("stationname = 106100=中央台中国之声,97500=北京音乐广播,975 修正台,坏行,97500=重复台\n");
  eq("fm 排序+保首条", r.entries.map(e => [e.freq, e.name]), [[97500, "北京音乐广播"], [106100, "中央台中国之声"]]);
  eq("fm 修正x100", r.fixed, 1);
  eq("fm 频率重复", r.dup, 2);
  eq("fm 坏行", r.dropped, 1);
  eq("fm 存活数", r.entries.length, 2);
}
{
  let v = [];
  for (let i = 0; i < 131; i++) v.push((90000 + i) + "=台" + i);
  const r = P.parseFm("stationname = " + v.join(",") + "\n");
  eq("fm 120截断", [r.entries.length, r.trunc], [120, 11]);
}
{
  const r = P.parseFm("stationname = 97500=" + "名".repeat(30) + "\n");
  eq("fm 超长截48B", P.byteLen(r.entries[0].name), 48);
  eq("fm 超长计数", r.longName, 1);
}
{
  eq("semFm 乱序等价", P.semFm("stationname = 106100=甲,97500=乙\n"), P.semFm("stationname = 97500=乙,106100=甲\n"));
  const n1 = 'NET_CATEGORY_COUNT = 1\nCATEGORY_NAME_0 = "a"\nCATEGORY_CONTENT_0_START\nx,http://x/1\nCATEGORY_CONTENT_0_END\n';
  eq("semNet 相同", P.semNet(n1), P.semNet(n1));
  ok("semNet 未闭合 null", P.semNet('CATEGORY_CONTENT_0_START\na,http://x/1\n') === null);
}

/* ---------- v1 容器 ---------- */
{
  const c = P.buildContainer("stationname = 97500=甲,106100=乙\n", CANON, "101090601");
  const r = P.parseContainer(c);
  ok("容器 roundtrip ok", r.ok, JSON.stringify(r.errs && r.errs.slice(0, 3)));
  eq("容器 fm", r.ok ? r.segs.fm : "", "stationname = 97500=甲,106100=乙");
  eq("容器 net", r.ok ? r.segs.net : "", CANON.replace(/\n+$/, ""));
  eq("容器 wx", r.ok ? r.segs.wx : "", "101090601");
}
{
  /* 附录 O：空 FM 段省略（不再导出 [FM] 空段——自产文件可往返） */
  const c = P.buildContainer("", CANON, "");
  const r = P.parseContainer(c);
  ok("容器 空FM省略 ok", r.ok, JSON.stringify(r.errs && r.errs.slice(0, 3)));
  ok("容器 空FM段不导出", r.ok && !r.segs.fmPresent);
  ok("容器 无WX", r.ok && !r.segs.wxPresent);
  ok("容器 NET 段保留", r.ok && r.segs.netPresent && r.segs.net.indexOf("中国之声") >= 0);
}
{
  const cases = [
    ["缺END", "#EXPORT_V1\n[FM]\nstationname = 97500=a\n[/FM]\n"],
    ["未知段", "#EXPORT_V1\n[ABC]\nx\n[/ABC]\n#END\n"],
    ["重复段", "#EXPORT_V1\n[FM]\nstationname = 97500=a\n[/FM]\n[FM]\nstationname = 97500=b\n[/FM]\n#END\n"],
    ["FM两行", "#EXPORT_V1\n[FM]\nstationname = 97500=a\nstationname = 97600=b\n[/FM]\n#END\n"],
    ["WX坏码", "#EXPORT_V1\n[WX]\ncity = abc\n[/WX]\n#END\n"],
    ["WX重复", "#EXPORT_V1\n[WX]\ncity = 101090601\ncity = 101090602\n[/WX]\n#END\n"],
    ["END后有内容", "#EXPORT_V1\n#END\njunk\n"],
    ["缺头", "[FM]\nstationname = 97500=a\n[/FM]\n#END\n"],
    ["段外内容", "#EXPORT_V1\njunk\n[FM]\nstationname = 97500=a\n[/FM]\n#END\n"],
    ["空段集", "#EXPORT_V1\n#END\n"],
  ];
  for (const [name, text] of cases) {
    const r = P.parseContainer(text);
    ok("容器拒绝:" + name, !r.ok);
  }
}
{
  const c = "\uFEFF# 手工备注\r\n#EXPORT_V1\r\n[FM]\r\nstationname = 97500=a\r\n[/FM]\r\n#END\r\n";
  const r = P.parseContainer(c);
  ok("容器 BOM/CRLF/注释 ok", r.ok, JSON.stringify(r.errs && r.errs.slice(0, 3)));
  eq("容器 CRLF后fm", r.ok ? r.segs.fm : "", "stationname = 97500=a");
}
/* ---------- 裸单段 ---------- */
eq("裸FM", P.tryBareSegments("stationname = 97500=a,106100=b\n"), { fm: "stationname = 97500=a,106100=b" });
{
  const b = P.tryBareSegments(CANON);
  ok("裸NET", b && !!b.net);
}
ok("裸拒绝混合", P.tryBareSegments("stationname = 97500=a\nNET_CATEGORY_COUNT = 0\n") === null);
ok("裸拒绝垃圾", P.tryBareSegments("hello\n") === null);

/* ---------- 附录 L：电台列表全集（无头纯频率制，first-fit 归类） ---------- */
{
  const BANDS = P.BANDS;
  const CN = {}; for (const b of BANDS) CN[b.id] = b.cn;
  const LK = (m) => m; /* locked map 构造 */
  const badsOf = (r) => r.issues.filter((i) => i.sev === "bad");
  const warnsOf = (r) => r.issues.filter((i) => i.sev === "warn");

  /* --- 字面量：kHz / MHz 小数 / 64~108 整数按 MHz / 前导零 / 格式 --- */
  eq("freq 97500", P.rdFreqParse("97500"), { f: 97500, mhz: false });
  eq("freq 97.5", P.rdFreqParse("97.5"), { f: 97500, mhz: true });
  eq("freq 98.65 浮点取整", P.rdFreqParse("98.65").f, 98650);
  eq("freq 98 整数按 MHz", P.rdFreqParse("98"), { f: 98000, mhz: true });
  eq("freq 63 不转", P.rdFreqParse("63"), { f: 63, mhz: false });
  ok("freq 0975 前导零拒", !!P.rdFreqParse("0975").err);
  ok("freq abc 拒", !!P.rdFreqParse("abc").err);
  ok("freq 97500.5 拒(疑似 kHz 写成 MHz)", !!P.rdFreqParse("97500.5").err);
  ok("freq 空拒", !!P.rdFreqParse("").err);

  /* --- first-fit 归类边界（互审核定数值） --- */
  eq("97500→调频", P.rdClassify(97500, BANDS, {}).band, 0);
  eq("630→中波", P.rdClassify(630, BANDS, {}).band, 2);
  eq("198 网格唯一→长波", P.rdClassify(198, BANDS, {}).band, 1);
  eq("550 MW 网格外→无候选", P.rdClassify(550, BANDS, {}).band, -1);
  eq("1701→中波", P.rdClassify(1701, BANDS, {}).band, 2);
  eq("7299→短波3", P.rdClassify(7299, BANDS, {}).band, 8);
  eq("11000→短波4", P.rdClassify(11000, BANDS, {}).band, 9);
  eq("18000→短波8", P.rdClassify(18000, BANDS, {}).band, 14);
  eq("28400→10米", P.rdClassify(28400, BANDS, {}).band, 18);
  eq("8300 空洞→无候选", P.rdClassify(8300, BANDS, {}).band, -1);
  eq("锁定长波: 630→中波", P.rdClassify(630, BANDS, LK({ 1: 1 })).band, 2);
  eq("锁定全部 AM: 630→无候选", P.rdClassify(630, BANDS, LK({ 1: 1, 2: 1, 3: 1 })).band, -1);

  /* --- 解析：分桶 / 槽序 / 注释 / 重复行 / 坏行 --- */
  {
    const r = P.rdParseAll("# 头部注释\n97500=北京音乐广播\n630=经济之声\n891=中国之声\n97.5=音乐台\n", BANDS, {});
    eq("分桶+槽序", r.buckets, { 0: [[97500, "北京音乐广播"], [97500, "音乐台"]], 2: [[630, "经济之声"], [891, "中国之声"]] });
    eq("total", r.total, 4);
    eq("注释剥离", badsOf(r).length + warnsOf(r).length, 0);
  }
  {
    const r = P.rdParseAll("97500=甲\n97500=甲\n97500=乙\n", BANDS, {});
    eq("完全同行保留两条+warn", [r.buckets[0].length, warnsOf(r).length], [3, 1]);
    ok("同频不同名无 warn", warnsOf(P.rdParseAll("97500=甲\n97500=乙\n", BANDS, {})).length === 0);
  }
  {
    const r = P.rdParseAll("98600=" + "名".repeat(20) + "\n", BANDS, {});
    eq("名超 48B 拒", badsOf(r).length, 1);
    const r2 = P.rdParseAll("98600= 台名 \n98601=台名，逗\n", BANDS, {});
    eq("名字规范化 warn", warnsOf(r2).length, 2);
  }
  {
    let t = "";
    for (let i = 0; i < 61; i++) t += (87500 + i * 100) + "=台" + i + "\n";
    const r = P.rdParseAll(t, BANDS, {});
    eq("60 行截断", [r.buckets[0].length, badsOf(r).length], [60, 1]); /* 批2 20→60 */
    ok("截断文案带波段名", badsOf(r)[0].msg.indexOf("调频") >= 0, badsOf(r)[0].msg);
  }
  {
    const r = P.rdParseAll("8300=空洞台\n149=孤频\nx=坏行\n无等号\n98600=\n\u0001行\n", BANDS, {});
    eq("坏行 6 拒", badsOf(r).length, 6);
    ok("空洞提示 ALL", badsOf(r)[0].msg.indexOf("ALL") >= 0, badsOf(r)[0].msg);
    eq("坏行不进桶", r.total, 0);
  }
  {
    const r = P.rdParseAll("98=整数台\n", BANDS, {});
    eq("98→98MHz 进调频", r.buckets[0][0], [98000, "整数台"]);
    ok("整数 MHz 有提示", warnsOf(r).length === 1, JSON.stringify(r.issues));
  }

  /* --- 序列化 round-trip 不动点（first-fit 收敛） --- */
  {
    const b1 = P.rdParseAll("630=甲\n", BANDS, {}).buckets; /* 630→中波 */
    const t2 = P.rdSerializeAll(b1, BANDS);
    const b2 = P.rdParseAll(t2, BANDS, {}).buckets;
    eq("roundtrip 不动点", b2, b1);
    const dev = { 1: [[630, "甲"]] }; /* 旧 MW1 残留（LW 拆分前存 band1）→ 归一化后在中波 */
    const t3 = P.rdSerializeAll(dev, BANDS);
    eq("旧 MW1 残留 630 归一化到中波", P.rdParseAll(t3, BANDS, {}).buckets, { 2: [[630, "甲"]] });
  }
  {
    const bk = { 0: [[97500, "a"], [99900, "b"]], 2: [[891, "c"]] };
    eq("serialize 波段序+槽序", P.rdSerializeAll(bk, BANDS), "97500=a\n99900=b\n891=c\n");
  }

  /* --- diff：归一化移动 / 清空披露 / 锁定段隔离 --- */
  {
    const pend = { 0: { broken: false, saved: [] }, 1: { broken: false, saved: [[630, "甲"]] } };
    const r = P.rdDiffBands({ 2: [[630, "甲"]] }, pend, BANDS, {});
    eq("移动: dirty", r.dirty.slice().sort(), [1, 2]);
    eq("移动: from→to", r.moves["长波"], { "中波": 1 });
    eq("移动: cleared", r.cleared, [{ id: 1, cn: "长波", cnt: 1, to: { "中波": 1 } }]);
  }
  {
    const pend = { 0: { broken: false, saved: [[97500, "a"]] } };
    const r = P.rdDiffBands({}, pend, BANDS, {});
    eq("删除: 仅 dirty 无 move", [r.dirty, Object.keys(r.moves).length], [[0], 0]);
  }
  {
    const pend = { 1: { broken: true, saved: [] }, 2: { broken: false, saved: [[891, "c"]] } };
    const r = P.rdDiffBands({ 2: [[891, "c"]] }, pend, BANDS, LK({ 1: 1 }));
    eq("broken 段锁定不 dirty", r.dirty, []);
  }
  ok("2040 上限口径", P.escapedBandLen([[97500, "名".repeat(50)]]) > 100);
}


/* ===== OTA base_url 校验（附录 P.3；与 test/test_ota_logic 的 C 版同名对齐） ===== */
function ucase(name, inp, want) { eq("ota_url: " + name, P.otaUrlClean(inp), want); }

ucase("valid", "http://192.168.30.100:20001/my4732radio",
      { ok: true, url: "http://192.168.30.100:20001/my4732radio", clear: false, warn: false, err: "" });
ucase("valid-https", "https://ieomkg.myds.me:20001/proj",
      { ok: true, url: "https://ieomkg.myds.me:20001/proj", clear: false, warn: false, err: "" });
ucase("clear", "", { ok: true, url: "", clear: true, warn: false, err: "" });
ucase("clear-spaces", "   ", { ok: true, url: "", clear: true, warn: false, err: "" });
ucase("trim", "  http://a.b  ", { ok: true, url: "http://a.b", clear: false, warn: false, err: "" });
ucase("trim-tab", "\thttp://a.b\t", { ok: true, url: "http://a.b", clear: false, warn: false, err: "" });
ucase("no-scheme", "192.168.1.1",
      { ok: false, url: "192.168.1.1", clear: false, warn: false, err: "协议需为小写 http:// 或 https://" });
ucase("ftp", "ftp://x",
      { ok: false, url: "ftp://x", clear: false, warn: false, err: "协议需为小写 http:// 或 https://" });
ucase("single-slash", "http:/x",
      { ok: false, url: "http:/x", clear: false, warn: false, err: "协议需为小写 http:// 或 https://" });
ucase("triple-slash", "http:///x",
      { ok: false, url: "http:///x", clear: false, warn: false, err: "协议需为小写 http:// 或 https://" });
ucase("uppercase", "HTTP://x",
      { ok: false, url: "HTTP://x", clear: false, warn: false, err: "协议需为小写 http:// 或 https://" });
ucase("space-in", "http://a b",
      { ok: false, url: "http://a b", clear: false, warn: false, err: "仅允许可见 ASCII 字符" });
ucase("cjk", "http://中.b",
      { ok: false, url: "http://中.b", clear: false, warn: false, err: "仅允许可见 ASCII 字符" });
(function () { /* 96/97 字节边界 */
  var ok96 = "https://" + new Array(89).join("a");
  if (ok96.length !== 96) { fail++; console.log("FAIL ota_url: boundary-setup len=%d", ok96.length); return; }
  ucase("len-96", ok96, { ok: true, url: ok96, clear: false, warn: false, err: "" });
  var bad97 = ok96 + "a";
  ucase("len-97", bad97,
        { ok: false, url: bad97, clear: false, warn: false, err: "长度超 96 字节" });
})();
ucase("trailing-slash", "http://a.b/",
      { ok: true, url: "http://a.b/", clear: false, warn: true, err: "" });

/* ===== 同源一致性：prov_page.h 的 gzip 数组解压后与 sim/portal/index.html 字节相等
 * （抓"忘跑生成器烧旧页"；比较解压字节而非 gz 字节——python/node 压缩器策略差异跨引擎不稳） ===== */
(function () {
  var fs = require("fs"), zlib = require("zlib"), path = require("path");
  try {
    var hdr = fs.readFileSync(path.join(__dirname, "..", "..", "lib", "WifiProv", "prov_page.h"), "utf-8");
    var m2 = hdr.match(/PROV_PAGE_GZ\[\] PROGMEM = \{([^}]*)\}/);
    if (!m2) { fail++; console.log("FAIL gz-source: PROV_PAGE_GZ array not found"); return; }
    var bytes = m2[1].split(",").map(function (s) { return parseInt(s.trim().replace("0x", ""), 16); });
    var html = zlib.gunzipSync(Buffer.from(bytes));
    var sim = fs.readFileSync(path.join(__dirname, "index.html"));
    /* 换行归一后比较（写盘层可能 LF→CRLF，生成器内容同为 LF） */
    var norm = function (b2) { return b2.toString("utf-8").replace(/\r\n/g, "\n"); };
    eq("gz-source: prov_page.h 内容 == index.html", norm(html) === norm(sim), true);
  } catch (e2) { fail++; console.log("FAIL gz-source: " + e2.message); }
})();
/* ---------- 附录 M：FM 台名表裸格式兼容 ---------- */
{
  const BARE = "87900=日照交通生活,88700=沂南综合,92800=山东文艺";
  const dev = P.fmDeviceForm(BARE);
  eq("M 裸→设备形", dev, "stationname = " + BARE);
  eq("M 裸→显示恒等", P.fmDisplay(dev), BARE);
  eq("M 前缀形原样", P.fmDeviceForm("stationname = 97500=甲"), "stationname = 97500=甲");
  eq("M 设备形→裸值", P.fmDisplay("stationname = 97500=甲,106100=乙"), "97500=甲,106100=乙");
  eq("M 设备形无空格→裸值", P.fmDisplay("stationname=97500=甲"), "97500=甲");
  eq("M 裸显示原样", P.fmDisplay(BARE), BARE);
  eq("M 空→空", P.fmDeviceForm(""), "");
  eq("M 多行裸拼", P.fmDeviceForm("97500=甲\n106100=乙\n"), "stationname = 97500=甲,106100=乙");
  eq("M 空白行跳过", P.fmDeviceForm("  \n97500=甲\n"), "stationname = 97500=甲");
  const pb = P.parseFm(dev);
  eq("M 裸/前缀解析同账", P.semFm(dev), P.semFm("stationname = " + BARE));
  eq("M 裸格式条目数", pb.entries.length, 3);
  ok("M 存活口径 dropped0", pb.dropped === 0);
}

/* ---------- 附录 N：批次1 修复（serializeNet 裁48B / fmNormalizeSubmit / 天气码 6~12） ---------- */
{
  /* P2-3：分类名提交边界裁 48B（整字符），parseNet(serializeNet) 不动点 */
  const mk = (nm) => [{ name: nm, stations: [{ name: "台", url: "http://x/1" }] }];
  eq("N 47B 名不裁", P.serializeNet(mk("A".repeat(47))), 'NET_CATEGORY_COUNT = 1\nCATEGORY_NAME_0 = "' + "A".repeat(47) + '"\nCATEGORY_CONTENT_0_START\n台,http://x/1\nCATEGORY_CONTENT_0_END\n');
  const nm48 = "中".repeat(16); /* 恰 48B */
  const out48 = P.serializeNet(mk(nm48));
  ok("N 48B 名不裁", out48.indexOf(nm48) >= 0, "");
  const nm49 = "A".repeat(46) + "中中"; /* 46+6=52B → 裁到 46B（"中"整字符放不下） */
  const clipped = P.serializeNet(mk(nm49));
  ok("N 52B 名裁到 46B", clipped.indexOf("A".repeat(46) + '"') >= 0, clipped.slice(0, 80));
  const rt = P.parseNet(clipped);
  ok("N 裁后不动点", !rt.fatal && rt.cats.length === 1 && rt.cats[0].name === "A".repeat(46), JSON.stringify(rt.cats[0] && rt.cats[0].name));
  const nm48cut = "A".repeat(47) + "中"; /* 47+3=50B，切点落在"中"第 1 字节 → 裁到 47B，无孤立前导字节 */
  const outCut = P.serializeNet(mk(nm48cut));
  ok("N 切点劈字符安全", outCut.indexOf("A".repeat(47) + '"') >= 0, outCut.slice(0, 80));

  /* P2-4/N-7：fmNormalizeSubmit = 设备将存内容 */
  eq("N fmNorm 重复保首条", P.fmNormalizeSubmit("stationname = 97500=甲,97500=乙"), "stationname = 97500=甲");
  eq("N fmNorm ×100 修正", P.fmNormalizeSubmit("stationname = 975 修正台"), "stationname = 97500=修正台");
  const longNm = "stationname = 97500=" + "名".repeat(30); /* 90B 名 → 裁 48B */
  const normed = P.fmNormalizeSubmit(longNm);
  eq("N fmNorm 超长裁48B", normed, "stationname = 97500=" + "名".repeat(16));
  eq("N fmNorm 全角逗号→半角→换空格", P.fmNormalizeSubmit("stationname = 97500=甲，乙台"), "stationname = 97500=甲 乙台");
  eq("N fmNorm 升序重排", P.fmNormalizeSubmit("stationname = 106100=乙,97500=甲"), "stationname = 97500=甲,106100=乙");
  eq("N fmNorm 裸格式走通", P.fmNormalizeSubmit("97500=甲\n88700=乙"), "stationname = 88700=乙,97500=甲");
  eq("N fmNorm 空文本", P.fmNormalizeSubmit(""), "");
  eq("N fmNorm 全坏行返回原文", P.fmNormalizeSubmit("stationname = 坏行"), "stationname = 坏行");
  eq("N fmNorm 显示形恒等", P.fmDisplay(P.fmNormalizeSubmit("stationname = 97500=甲,97500=乙")), "97500=甲");
  ok("N fmNorm 提交体名≤48B", P.byteLen(P.parseFm(normed).entries[0].name) <= 48);
  eq("N commaName 计数", P.parseFm("stationname = 97500=甲，乙台").commaName, 1);
  ok("N 常规名无 commaName", P.parseFm("stationname = 97500=甲乙").commaName === 0);

  /* P3-6：容器 [WX] 11~12 位码放行（6~12） */
  const c11 = P.parseContainer("#EXPORT_V1\n[WX]\ncity = 10109060123\n[/WX]\n#END\n");
  ok("N 容器 11 位码通过", c11.ok && c11.segs.wx === "10109060123", JSON.stringify(c11.errs && c11.errs.slice(0, 2)));
  ok("N 容器 14 位码拒", !P.parseContainer("#EXPORT_V1\n[WX]\ncity = 10109060123456\n[/WX]\n#END\n").ok);
}

/* ---------- 附录 O：清空恢复默认 / 省段 / 零段兜底 ---------- */
{
  /* NET 0 成活类（count=0 非空文本）→ 省略 [NET] 段 */
  const c0 = P.buildContainer("stationname = 97500=甲", "NET_CATEGORY_COUNT = 0\n", "101090601");
  const r0 = P.parseContainer(c0);
  ok("O count0 NET省略", r0.ok && !r0.segs.netPresent, JSON.stringify(r0.errs && r0.errs.slice(0, 2)));
  ok("O count0 FM保留", r0.ok && r0.segs.fmPresent);
  ok("O count0 WX保留", r0.ok && r0.segs.wxPresent && r0.segs.wx === "101090601");
  /* 三段全空 → 防零段：保留 [FM] 空段（导入侧友好终止提示） */
  const call = P.buildContainer("", "NET_CATEGORY_COUNT = 0\n", "");
  const rall = P.parseContainer(call);
  ok("O 全空防零段", rall.ok && rall.segs.fmPresent, JSON.stringify(rall.errs && rall.errs.slice(0, 2)));
  /* 正常三段不省略（回归） */
  const cfull = P.buildContainer("stationname = 97500=甲\n", CANON, "101090601");
  const rfull = P.parseContainer(cfull);
  ok("O 正常三段全在", rfull.ok && rfull.segs.fmPresent && rfull.segs.netPresent && rfull.segs.wxPresent);
  /* WX-only 容器（FM+NET 均空省略但 WX 在 → 非零段） */
  const cw = P.buildContainer("", "NET_CATEGORY_COUNT = 0\n", "101121501");
  const rw = P.parseContainer(cw);
  ok("O WX-only 容器 ok", rw.ok && rw.segs.wxPresent && !rw.segs.fmPresent && !rw.segs.netPresent);
}

/* ---------- wdCfgClean（§9.3 v2.1） ---------- */
{
  var r = P.wdCfgClean("http://nas:5005", "user", "pwd", "/三体", false);
  ok("wd ok", r.ok);
  eq("wd url 归一尾/", r.url, "http://nas:5005/");
  eq("wd dir 归一头尾/", r.dir, "/三体/");
}
{
  var r = P.wdCfgClean("https://nas.local:5006/", "u", "p", "", false);
  ok("wd https ok", r.ok);
  eq("wd dir 空=根", r.dir, "");
}
{ ok("wd 大写拒", !P.wdCfgClean("HTTP://nas/", "", null, "", false).ok); }
{ ok("wd ftp 拒", !P.wdCfgClean("ftp://nas/", "", null, "", false).ok); }
{ ok("wd 带路径过", P.wdCfgClean("http://nas:5005/dav/", "", null, "", false).ok); }
{
  var r = P.wdCfgClean("http://nas:5005//dav//x", "", null, "", false);
  eq("wd 路径压缩双斜杠补尾", r.url, "http://nas:5005/dav/x/");
}
{
  var r = P.wdCfgClean("http://nas:5005/dav", "", null, "", false);
  eq("wd 路径补尾斜杠", r.url, "http://nas:5005/dav/");
}
{ ok("wd 超 128 拒", !P.wdCfgClean("http://nas:5005/" + "a".repeat(120), "", null, "", false).ok); }
{ ok("wd 引号拒", !P.wdCfgClean("http://nas/a\"b/", "", null, "", false).ok); }
{ ok("wd 反斜杠拒", !P.wdCfgClean("http://nas/a\\b/", "", null, "", false).ok); }
{ ok("wd 带查询拒", !P.wdCfgClean("http://nas:5005?q=1", "", null, "", false).ok); }
{ ok("wd userinfo 拒", !P.wdCfgClean("http://user@nas/", "", null, "", false).ok); }
{ ok("wd user 冒号拒", !P.wdCfgClean("http://nas/", "a:b", "p", "", false).ok); }
{ ok("wd pwd 空无 clrPwd 拒", !P.wdCfgClean("http://nas/", "u", "", "/d/", false).ok); }
{ ok("wd pwd 空带 clrPwd 过", P.wdCfgClean("http://nas/", "u", "", "/d/", true).ok); }
{
  var r = P.wdCfgClean("http://nas/", "u", "p", "/d/", true);
  eq("wd clrPwd 清 user", r.user, "");
  eq("wd clrPwd 清 pwd", r.pwd, "");
}
{
  var r = P.wdCfgClean("", "", "", "", false);
  eq("wd url 清空四清", [r.url, r.user, r.pwd, r.dir], ["", "", "", ""]);
}
{
  var r = P.wdCfgClean("http://nas/", "u", null, "//a//b//", false);
  eq("wd dir 压缩双斜杠", r.dir, "/a/b/");
  ok("wd pwd NULL 不触发空串拒", r.ok);
}
{ ok("wd url 96B 边界", P.wdCfgClean("http://" + "a".repeat(88) + "/", "", null, "", false).ok); }
{ ok("wd url 129B 拒", !P.wdCfgClean("http://" + "a".repeat(121) + "/", "", null, "", false).ok); }
{ ok("wd url 128B 过", P.wdCfgClean("http://" + "a".repeat(120) + "/", "", null, "", false).ok); }
{ ok("wd user 63B 边界", P.wdCfgClean("http://nas/", "u".repeat(63), "p", "", false).ok); }
{ ok("wd user 64B 拒", !P.wdCfgClean("http://nas/", "u".repeat(64), "p", "", false).ok); }
/* §11 互审 F1：CJK 按字节算（UTF-16 length 口径曾放行超限→真机截断劈字符；甲=3 字节 UTF-8） */
{ ok("wd user CJK 63B 过(21字)", P.wdCfgClean("http://nas/", "甲".repeat(21), "p", "", false).ok); }
{ ok("wd user CJK 66B 拒(22字)", !P.wdCfgClean("http://nas/", "甲".repeat(22), "p", "", false).ok); }
{ ok("wd pwd CJK 66B 拒(22字)", !P.wdCfgClean("http://nas/", "u", "乙".repeat(22), "", false).ok); }
{ ok("wd dir CJK 131B 拒(43字+/)", !P.wdCfgClean("http://nas/", "u", null, "/" + "丙".repeat(43) + "/", false).ok); }

/* ---------- §11 渲染态不变量（v7 WiFi-only 契约，2026-11-21 门户退化批重写） ----------
 * 数据源=sim/portal/index.html（gz-source 用例已保证其==烧录页）。v7 定案：门户只留
 * 配网职能（配置职能移交 RC 页 :8123），故断言方向翻转——①已删段必须真不在页里；
 * ②WiFi 段接线齐全；③通用 id↔JS 配对不变；④端点白名单锁死（防静默回增）。 */
(function () {
  var fs = require("fs"), path = require("path");
  var html = fs.readFileSync(path.join(__dirname, "index.html"), "utf-8");
  var js = html; /* 单文件页：HTML+内嵌 JS 同源，直接全文扫描 */
  /* ①已移除段=零残留（loadFn 定义/HTML 手风琴/保存流符号全部不得回现） */
  var gone = ["loadFm", "loadNet", "loadRdAll", "loadOta", "loadWx", "loadWd",
              "secOta", "secSub", "secWd", "secFm", "secNet", "secRd", "secWx",
              "btnSave", "btnSaveReb", "sbadge", "conflictPanel", "runSegments",
              "btnExport", "btnImport", "rbar", "pBox", "fmin", "wxc", "wxq",
              "otau", "diru", "rdText", "btnReseed", "radiosubu", "podsubu",
              "podlocal", "wdu", "btnRestore"];
  for (var gi = 0; gi < gone.length; gi++)
    ok("§11 v7 已删段零残留: " + gone[gi], js.indexOf(gone[gi]) < 0);
  /* ②WiFi 段接线齐全：入口/弹窗直录/分页/已存网络/重启（v7 唯一系统动作） */
  ok("§11 v7 WiFi 扫描启动", js.indexOf("loadList(); wLoad();") >= 0);
  ok("§11 v7 选网弹窗定义", js.indexOf("function openConn(") >= 0);
  ok("§11 v7 分页渲染定义", js.indexOf("function renderScan(") >= 0);
  ok("§11 v7 手动添加链", js.indexOf("function wifiAfterAdd(") >= 0);
  ok("§11 v7 重启按钮接线", js.indexOf('$("btnReboot").onclick') >= 0);
  ok("§11 v7 doReboot 定义", js.indexOf("function doReboot(") >= 0);
  ok("§11 v7 HTML 仅 WiFi 手风琴", html.indexOf('id="secWifi"') >= 0 &&
     html.indexOf('class="acc"') < 0);
  /* ③通用 id↔JS 配对（「元素存在但 JS 从不提及」=死接线；不变量原样保留） */
  var allIds = [], rid = /\bid="([^"]+)"/g, mm;
  while ((mm = rid.exec(html))) allIds.push(mm[1]);
  var uniq = {};
  for (var ai = 0; ai < allIds.length; ai++) uniq[allIds[ai]] = 1;
  for (var k in uniq) {
    ok("§11 id↔JS 引用: " + k, js.indexOf(k) >= 0);
  }
  /* ④端点白名单锁死（v7 保留 8 个；多一个=静默回增已删段的 API 依赖） */
  var eps = js.match(/\/api\/[a-z/]+/g) || [];
  var uniqEps = {};
  for (var ei = 0; ei < eps.length; ei++) uniqEps[eps[ei]] = 1;
  var allow = ["/api/scan", "/api/save", "/api/status", "/api/sys/reboot",
               "/api/wifi/list", "/api/wifi/set", "/api/wifi/del", "/api/wifi/top"].sort();
  var epsSeen = Object.keys(uniqEps).sort();
  ok("§11 v7 端点白名单: " + epsSeen.join(","),
     epsSeen.length === allow.length &&
     epsSeen.every(function (e, i) { return e === allow[i]; }));
})();

/* ---------- §12 RC 页·网站解析下发契约（订阅网站解析下发方案 §7，2.26.49；
 * ---------- 2026-12-01 用户改版=解析结果弹窗：左源清单/右节目/进度/下发闭环）----------
 * 数据源=tools/rc_page/rc_app.js（RC 页唯一真源；三副本部署时逐字节拷贝）。
 * 断言方向：①解析基础地址与能力门齐全；②kind=4 上传链（1050B 块）接线；
 * ③mode 2 展示态+退出按钮；④podapi 交互路径（POST 建 job/GET 轮询/限流话术）；
 * ⑤弹窗结构（ppWrap 左右双栏+逐源状态+进度条+下发/关闭）。 */
(function () {
  var fs = require("fs"), path = require("path");
  var js = fs.readFileSync(path.join(__dirname, "..", "..", "tools", "rc_page", "rc_app.js"), "utf-8");
  /* ①解析基础地址与能力门 */
  ok("§12 podParseBase 定义", js.indexOf("function podParseBase(") >= 0);
  ok("§12 RC_NAS_BASE 优先", js.indexOf("window.RC_NAS_BASE") >= 0);
  ok("§12 设备壳无注入=空串不可达", js.indexOf('return "";') >= 0);
  ok("§12 能力门 podPrepared", js.indexOf('typeof j.podPrepared !== "undefined"') >= 0);
  ok("§12 同值跳过含 podGen", js.indexOf("g0 === g1") >= 0);
  /* ②kind=4 上传链 */
  ok("§12 cfgTxtSave 块长参数", js.indexOf("function cfgTxtSave(kind, text, onProg, timeoutMs, chunkBytes)") >= 0);
  ok("§12 下发走 kind=4", js.indexOf("cfgTxtSave(4, g_podParse.text") >= 0);
  ok("§12 下发块长 1050", js.indexOf(", 1050)") >= 0);
  ok("§12 podGen 基线在 commit 前", js.indexOf("podPrepWaitGen(oldGen") >= 0);
  ok("§12 podGen 推进轮询", js.indexOf("function podPrepWaitGen(") >= 0);
  /* ③下发后专用视图已撤销（2026-12-01 用户复核：弹窗即终态）+ 退出按钮移除 */
  ok("§12 下发后视图/退出零残留", js.indexOf("podExitPrep") < 0 &&
     js.indexOf("podPrepExit") < 0 && js.indexOf("已导入 ") < 0 &&
     js.indexOf('kind: 1, mode: "url"') < 0);
  ok("§12 ③ 行设备状态小字（唯一状态锚）", js.indexOf("stTxt = \"设备：\"") >= 0);
  ok("§12 mode2 下保存确认防误覆盖", js.indexOf("现有解析清单将被覆盖）") >= 0);
  /* ④podapi 交互 */
  ok("§12 POST 建 job", js.indexOf('"/podapi/parse"') >= 0);
  ok("§12 GET 轮询带 job", js.indexOf('"/podapi/parse?job="') >= 0);
  ok("§12 job 404 话术（服务重启）", js.indexOf("任务已失效") >= 0);
  ok("§12 429 限流话术", js.indexOf("解析请求过频") >= 0);
  ok("§12 URL ≤16 页面门", js.indexOf("最多 16 条 URL") >= 0);
  /* ⑤解析结果弹窗（2026-12-01 用户定案交互改版） */
  ok("§12 弹窗容器 ppWrap", js.indexOf('id="ppWrap"') >= 0);
  ok("§12 左源清单 ppLeft", js.indexOf('id="ppLeft"') >= 0);
  ok("§12 左栏汇总指标（成功源/节目数）", js.indexOf("成功源 ") >= 0 &&
     js.indexOf('" · 节目 "') >= 0 && js.indexOf('pp-sum') >= 0);
  ok("§12 每源节目数独立行（pp-n，不与标题同行）", js.indexOf('"节目 " + (s.eps || 0) + " 集"') >= 0 &&
     js.indexOf('pp-n bad') >= 0);
  ok("§12 右节目栏 ppRight", js.indexOf('id="ppRight"') >= 0);
  ok("§12 进度条 ppBar", js.indexOf('id="ppBarI"') >= 0);
  ok("§12 弹窗打开/关闭成对", js.indexOf("function podModalOpen(") >= 0 &&
     js.indexOf("function podModalClose(") >= 0);
  ok("§12 逐源状态渲染 podRenderSrcs", js.indexOf("function podRenderSrcs(") >= 0);
  ok("§12 节目列表渲染 podSelectSrc", js.indexOf("function podSelectSrc(") >= 0);
  ok("§12 逐源三态图标 ⏳/✓/✗", js.indexOf("pp-st run") >= 0 &&
     js.indexOf('pp-st ok') >= 0 && js.indexOf('pp-st bad') >= 0);
  ok("§12 排队/解析中分区（仅当前源显示解析中）", js.indexOf('i === srcs.length') >= 0 &&
     js.indexOf("排队等待") >= 0);
  ok("§12 逐源耗时/缓存自证标注", js.indexOf('" · 缓存"') >= 0 &&
     js.indexOf('s.ms / 1000') >= 0 && js.indexOf("命中 5 分钟缓存") >= 0);
  ok("§12 done 取结构化 feeds", js.indexOf("g_podParse.feeds = j.feeds") >= 0);
  ok("§12 done 自动展开首个成功源", js.indexOf("podSelectSrc(firstOk)") >= 0);
  ok("§12 弹窗内下发接线 ppPush", js.indexOf('getElementById("ppPush")') >= 0 &&
     js.indexOf('getElementById("podParseBtn")') >= 0);
  ok("§12 解析中关闭=取消", js.indexOf("已取消解析") >= 0);
  ok("§12 弹窗点暗底关闭", js.indexOf('e.target === $("ppWrap")') >= 0);
  /* ⑥三概念改版（2026-12-01 用户定案，网收/播客同构） */
  ok("§12 三概念模板 ①②③", js.indexOf("① 订阅地址") >= 0 &&
     js.indexOf("② 本地文本") >= 0 && js.indexOf("③ 解析并下发") >= 0);
  ok("§12 数据源单选零残留（模式概念隐藏）", js.indexOf("srcmode") < 0);
  ok("§12 唯一保存双写（URL+文本）", js.indexOf("function cfgSaveContentSrc(") >= 0);
  ok("§12 解析读②本地文本", js.indexOf("function podParseStart(text)") >= 0 &&
     js.indexOf('podParseStart(ta ? ta.value : "")') >= 0);
  ok("§12 同步先存地址", js.indexOf("订阅地址保存失败，无法同步") >= 0);
  ok("§12 保存按钮仍接 cfgSaveSub", js.indexOf('getElementById("cfgSaveBtn")') >= 0 &&
     js.indexOf("cfgSaveContentSrc(kindOfSub())") >= 0);
  ok("§12 防误清空（空文本不落设备）", js.indexOf("本地文本为空，未保存（防误清空）") >= 0);
})();
/* ---------- 结果 ---------- */
console.log("结果: pass=%d fail=%d", pass, fail);
process.exit(fail ? 1 : 0);
