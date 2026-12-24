/**
 * @file test_main.cpp
 * @brief 远程控制纯逻辑单元测试（native + Unity；直接 include RcCmdLogic.h）
 *
 * 运行：pio test -e native（必须显式指定 -e）
 * 覆盖（docs/远程控制方案.md §9.1）：请求头解析（方法/路径/查询串/X-RC/Origin/
 * Content-Length 边界/TE 拒/Expect 标记）、Origin 白名单（空/null/环回/RFC1918/
 * 域名/IPv6/边界值）、扁平 JSON 解析、各端点参数校验（钳制/越界）、查询串取值、
 * JSON 转义（引号/反斜杠/控制字符/UTF-8 透传/截断安全）。
 */
#include <stdint.h>
#include <string.h>
#include <unity.h>
#include "../../../../lib/RemoteCtl/RcCmdLogic.h"
#include "../../../../lib/RemoteCtl/RcTxtLogic.h" /* 2.26.49 kind=4 纯逻辑 */

void setUp(void) {}
void tearDown(void) {}

/* ===== 请求头解析 ===== */

static void parseOk(const char *hdr, RcHttpReq *r)
{
    int rc = rcHttpParseRequest(hdr, strlen(hdr), r);
    TEST_ASSERT_EQUAL_INT(RC_PARSE_OK, rc);
}

void test_get_status_line(void)
{
    RcHttpReq r;
    parseOk("GET /api/rc/status HTTP/1.1\r\nHost: x\r\n", &r);
    TEST_ASSERT_EQUAL_UINT8(RC_M_GET, r.method);
    TEST_ASSERT_EQUAL_STRING("/api/rc/status", r.path);
    TEST_ASSERT_EQUAL_INT(0, r.hasXrc);
    TEST_ASSERT_EQUAL_INT(-1, r.contentLen);
}

void test_post_path_query_split(void)
{
    RcHttpReq r;
    parseOk("POST /api/rc/netstations?v=2&off=48 HTTP/1.1\r\n", &r);
    TEST_ASSERT_EQUAL_UINT8(RC_M_POST, r.method);
    TEST_ASSERT_EQUAL_STRING("/api/rc/netstations", r.path);
    TEST_ASSERT_EQUAL_STRING("v=2&off=48", r.query);
}

void test_options_and_unknown_method(void)
{
    RcHttpReq r;
    parseOk("OPTIONS /api/rc/vol HTTP/1.1\r\n", &r);
    TEST_ASSERT_EQUAL_UINT8(RC_M_OPTIONS, r.method);
    parseOk("PUT /api/rc/vol HTTP/1.1\r\n", &r);
    TEST_ASSERT_EQUAL_UINT8(RC_M_OTHER, r.method);
}

void test_xrc_origin_expect_markers(void)
{
    RcHttpReq r;
    parseOk("POST /api/rc/vol HTTP/1.1\r\nX-RC: 1\r\nOrigin: http://192.168.1.7:20001\r\n"
            "Expect: 100-continue\r\nContent-Length: 9\r\n\r\n",
            &r);
    TEST_ASSERT_EQUAL_INT(1, r.hasXrc);
    TEST_ASSERT_EQUAL_STRING("http://192.168.1.7:20001", r.origin);
    TEST_ASSERT_EQUAL_INT(1, r.expect100);
    TEST_ASSERT_EQUAL_INT(9, r.contentLen);
}

void test_content_length_rejects(void)
{
    RcHttpReq r;
    /* 重复 CL → 400 */
    TEST_ASSERT_EQUAL_INT(400, rcHttpParseRequest(
        "POST /x HTTP/1.1\r\nContent-Length: 3\r\nContent-Length: 3\r\n", 58, &r));
    /* 非数字 → 400 */
    TEST_ASSERT_EQUAL_INT(400, rcHttpParseRequest(
        "POST /x HTTP/1.1\r\nContent-Length: abc\r\n", 40, &r));
    /* 超上限 → 413（读体前拒） */
    TEST_ASSERT_EQUAL_INT(413, rcHttpParseRequest(
        "POST /x HTTP/1.1\r\nContent-Length: 99999\r\n", 42, &r));
    /* TE 一律拒 → 411 */
    TEST_ASSERT_EQUAL_INT(411, rcHttpParseRequest(
        "POST /x HTTP/1.1\r\nTransfer-Encoding: chunked\r\n", 46, &r));
    /* 空请求行 → 400 */
    TEST_ASSERT_EQUAL_INT(400, rcHttpParseRequest("", 0, &r));
}

/* ===== Origin 白名单 ===== */

void test_origin_allowlist(void)
{
    const char *nas = "http://ieomkg.myds.me:20001"; /* 2.26.34：站点基址精确匹配（RC 页面上 NAS 公网） */
    TEST_ASSERT_EQUAL_INT(1, rcOriginAllowed("", NULL));                          /* 无 Origin=curl 放行 */
    TEST_ASSERT_EQUAL_INT(1, rcOriginAllowed("http://192.168.1.23:20001", NULL));
    TEST_ASSERT_EQUAL_INT(1, rcOriginAllowed("http://10.0.0.5", NULL));
    TEST_ASSERT_EQUAL_INT(1, rcOriginAllowed("http://172.16.0.1", NULL));
    TEST_ASSERT_EQUAL_INT(1, rcOriginAllowed("http://172.31.255.255", NULL));
    TEST_ASSERT_EQUAL_INT(1, rcOriginAllowed("http://127.0.0.1:8123", NULL));
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("null", NULL));                      /* file:// 等 */
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("http://ieomkg.myds.me:20001", NULL)); /* 未配置站点基址=域名仍拒 */
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("https://evil.com", NULL));
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("http://172.32.0.1", NULL));         /* 172 段上界外 */
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("http://192.169.1.1", NULL));
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("http://[::1]:8123", NULL));         /* IPv6 字面量拒 */
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("http://300.1.1.1", NULL));          /* 非法 IPv4 */
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("http://nas.local", NULL));          /* 主机名拒 */
    /* nasOrigin 精确匹配放行（2.26.34） */
    TEST_ASSERT_EQUAL_INT(1, rcOriginAllowed("http://ieomkg.myds.me:20001", nas));
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("http://ieomkg.myds.me:20001/", nas)); /* 尾斜杠≠精确匹配 */
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("http://evil.com", nas));            /* 恒拒（白名单不扩恶意源） */
    TEST_ASSERT_EQUAL_INT(0, rcOriginAllowed("https://ieomkg.myds.me:20001", nas)); /* scheme 也参与匹配 */
}

/* ===== 扁平 JSON ===== */

void test_json_int(void)
{
    long v = 0;
    TEST_ASSERT_EQUAL_INT(1, rcJsonInt("{\"v\": 12}", "v", &v));
    TEST_ASSERT_EQUAL_INT(12, v);
    TEST_ASSERT_EQUAL_INT(1, rcJsonInt("{\"adj\":-5}", "adj", &v));
    TEST_ASSERT_EQUAL_INT(-5, v);
    TEST_ASSERT_EQUAL_INT(0, rcJsonInt("{\"v\":\"12\"}", "v", &v)); /* 字符串值不算整数 */
    TEST_ASSERT_EQUAL_INT(0, rcJsonInt("{\"v\":}", "v", &v));
    TEST_ASSERT_EQUAL_INT(0, rcJsonInt("{}", "v", &v));
}

void test_json_str(void)
{
    char b[16];
    TEST_ASSERT_EQUAL_INT(1, rcJsonStr("{\"to\":\"fm\"}", "to", b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("fm", b);
    TEST_ASSERT_EQUAL_INT(1, rcJsonStr("{\"dir\": \"down\"}", "dir", b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("down", b);
    TEST_ASSERT_EQUAL_INT(0, rcJsonStr("{\"to\":\"fm", "to", b, sizeof(b))); /* 闭引号缺失 */
    TEST_ASSERT_EQUAL_INT(0, rcJsonStr("{\"to\":5}", "to", b, sizeof(b)));
}

void test_query_int(void)
{
    long v = 0;
    TEST_ASSERT_EQUAL_INT(1, rcQueryInt("v=2&off=48", "v", &v));
    TEST_ASSERT_EQUAL_INT(2, v);
    TEST_ASSERT_EQUAL_INT(1, rcQueryInt("v=-1&off=0", "v", &v));
    TEST_ASSERT_EQUAL_INT(-1, v);
    TEST_ASSERT_EQUAL_INT(1, rcQueryInt("off=96", "off", &v));
    TEST_ASSERT_EQUAL_INT(96, v);
    TEST_ASSERT_EQUAL_INT(0, rcQueryInt("v=2", "off", &v));
}

/* 天气城市查询分类（五项修复 §3.4；对齐门户 hWeatherSearch 口径） */
void test_city_query_kind(void)
{
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_NONE, rcCityQueryKind(NULL));
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_NONE, rcCityQueryKind(""));
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_NONE, rcCityQueryKind("langfang")); /* 纯 ASCII → 空表 */
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_NONE, rcCityQueryKind("12345"));    /* 5 位=非码长 */
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_CODE, rcCityQueryKind("101010100"));
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_CODE, rcCityQueryKind("101090"));       /* 6 位下界 */
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_CODE, rcCityQueryKind("101010100123")); /* 12 位上界 */
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_NONE, rcCityQueryKind("1010101001234")); /* 13 位非码 */
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_NAME, rcCityQueryKind("\xe5\xbb\x8a\xe5\x9d\x8a")); /* 廊坊 */
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_NAME, rcCityQueryKind("abc \xe5\xbb\x8a\xe5\x9d\x8a"));
    /* 24B 上界内（8 个汉字）；25B（+1 ASCII）→ LONG */
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_NAME,
                          rcCityQueryKind("\xe5\xbb\x8a\xe5\x9d\x8a\xe5\xbb\x8a\xe5\x9d\x8a"
                                          "\xe5\xbb\x8a\xe5\x9d\x8a\xe5\xbb\x8a\xe5\x9d\x8a"));
    TEST_ASSERT_EQUAL_INT(RC_CITY_Q_LONG,
                          rcCityQueryKind("\xe5\xbb\x8a\xe5\x9d\x8a\xe5\xbb\x8a\xe5\x9d\x8a"
                                          "\xe5\xbb\x8a\xe5\x9d\x8a\xe5\xbb\x8a\xe5\x9d\x8a" "a"));
}

/* FM 台名纯文本批量编辑（2026-11-15 用户定案格式） */
void test_fmnames_parse(void)
{
    RcFmNameEntry e[8];
    int n = 0, line = 0;
    char err[64] = {0};
    /* 标准四行：MHz 大小写/空格/无单位 kHz；结果升序 */
    const char *txt =
        "91.1 MHz,\xe5\x8c\x97\xe4\xba\xac\xe6\x96\x87\xe8\x89\xba\n"          /* 北京文艺 */
        "87.8MHz, \xe5\xa4\xa9\xe6\xb4\xa5\xe5\xa8\xb1\xe4\xb9\x90\n"        /* 天津娱乐 */
        "108.0 MHz, \xe5\xbb\x8a\xe5\x9d\x8a\xe6\x88\x8f\xe6\x9b\xb2\n"      /* 廊坊戏曲 */
        "5000,\xe6\x8e\x88\xe6\x97\xb6\xe5\x8f\xb0\n";                        /* 授时台 */
    int pr = rcFmNamesParse(txt, e, 8, &n, &line, err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(0, pr);
    TEST_ASSERT_EQUAL_INT(4, n);
    TEST_ASSERT_EQUAL_UINT32(5000u, e[0].khz);
    TEST_ASSERT_EQUAL_UINT32(87800u, e[1].khz);
    TEST_ASSERT_EQUAL_UINT32(91100u, e[2].khz);
    TEST_ASSERT_EQUAL_UINT32(108000u, e[3].khz);
    TEST_ASSERT_EQUAL_STRING("\xe6\x8e\x88\xe6\x97\xb6\xe5\x8f\xb0", e[0].name);

    /* 全角逗号 + kHz 单位 + 注释/空行 */
    n = 0;
    TEST_ASSERT_EQUAL_INT(0, rcFmNamesParse("# c\n\n91.1MHz\xef\xbc\x8c\xe5\x8c\x97\xe4\xba\xac\n",
                                            e, 8, &n, &line, err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_UINT32(91100u, e[0].khz);
    n = 0;
    TEST_ASSERT_EQUAL_INT(0, rcFmNamesParse("5000 kHz,\xe6\x8e\x88\xe6\x97\xb6\xe5\x8f\xb0\n",
                                            e, 8, &n, &line, err, sizeof(err)));
    TEST_ASSERT_EQUAL_UINT32(5000u, e[0].khz);

    /* 同频后者覆盖 */
    n = 0;
    TEST_ASSERT_EQUAL_INT(0, rcFmNamesParse("91.1,A\n91.1,B\n", e, 8, &n, &line, err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_STRING("B", e[0].name);

    /* 错误路径：缺逗号 / 名称空 / 频率非法 */
    n = 0;
    TEST_ASSERT_NOT_EQUAL(0, rcFmNamesParse("91.1MHz\n", e, 8, &n, &line, err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(1, line);
    n = 0;
    TEST_ASSERT_NOT_EQUAL(0, rcFmNamesParse("91.1MHz,   \n", e, 8, &n, &line, err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(1, line);
    n = 0;
    TEST_ASSERT_NOT_EQUAL(0, rcFmNamesParse("abc,\xe5\x8f\xb0\n", e, 8, &n, &line, err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(1, line);

    /* 名称超 48B 整字截断（不劈 UTF-8） */
    n = 0;
    TEST_ASSERT_EQUAL_INT(0, rcFmNamesParse(
        "91.1,\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80"
        "\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80"
        "\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80\n",
        e, 8, &n, &line, err, sizeof(err)));
    TEST_ASSERT_TRUE(strlen(e[0].name) <= RC_CFG_NAME_MAX);
    TEST_ASSERT_EQUAL_INT(0, (int)(strlen(e[0].name) % 3)); /* 汉字整字 */
}

/* ===== 端点参数校验 ===== */

void test_parse_vol(void)
{
    int a = -1;
    TEST_ASSERT_EQUAL_INT(0, rcParseVol("{\"v\":31}", 0, &a));
    TEST_ASSERT_EQUAL_INT(31, a);
    TEST_ASSERT_EQUAL_INT(0, rcParseVol("{\"v\":0}", 0, &a));
    TEST_ASSERT_EQUAL_INT(0, a);
    TEST_ASSERT_EQUAL_INT(400, rcParseVol("{\"v\":32}", 0, &a));
    TEST_ASSERT_EQUAL_INT(400, rcParseVol("{\"v\":-1}", 0, &a));
    TEST_ASSERT_EQUAL_INT(0, rcParseVol("{\"adj\":5}", 10, &a));
    TEST_ASSERT_EQUAL_INT(15, a);
    TEST_ASSERT_EQUAL_INT(0, rcParseVol("{\"adj\":-20}", 10, &a));
    TEST_ASSERT_EQUAL_INT(0, a); /* 负向钳 0 */
    TEST_ASSERT_EQUAL_INT(0, rcParseVol("{\"adj\":30}", 20, &a));
    TEST_ASSERT_EQUAL_INT(31, a); /* 正向钳 31 */
    TEST_ASSERT_EQUAL_INT(400, rcParseVol("{}", 10, &a)); /* 二者皆无 */
    TEST_ASSERT_EQUAL_INT(400, rcParseVol("{\"adj\":32}", 0, &a));
}

void test_parse_source(void)
{
    uint8_t to = 9;
    TEST_ASSERT_EQUAL_INT(0, rcParseSource("{\"to\":\"fm\"}", &to));
    TEST_ASSERT_EQUAL_UINT8(0, to);
    TEST_ASSERT_EQUAL_INT(0, rcParseSource("{\"to\":\"net\"}", &to));
    TEST_ASSERT_EQUAL_UINT8(1, to);
    TEST_ASSERT_EQUAL_INT(400, rcParseSource("{\"to\":\"dlna\"}", &to)); /* 推送不可主动进入 */
    TEST_ASSERT_EQUAL_INT(400, rcParseSource("{}", &to));
}

void test_parse_khz_dir_index(void)
{
    long k = 0;
    TEST_ASSERT_EQUAL_INT(0, rcParseKhz("{\"khz\":98500}", &k)); /* FM 段（宽域覆盖 108000 上限） */
    TEST_ASSERT_EQUAL_INT(98500, k);
    TEST_ASSERT_EQUAL_INT(0, rcParseKhz("{\"khz\":50000}", &k)); /* 宽域过（非波段内由设备层拒） */
    TEST_ASSERT_EQUAL_INT(400, rcParseKhz("{\"khz\":10}", &k));    /* 宽域下界外 */
    TEST_ASSERT_EQUAL_INT(400, rcParseKhz("{\"khz\":120000}", &k)); /* >110000 */
    int up = -1;
    TEST_ASSERT_EQUAL_INT(0, rcParseDir("{\"dir\":\"up\"}", &up));
    TEST_ASSERT_EQUAL_INT(1, up);
    TEST_ASSERT_EQUAL_INT(400, rcParseDir("{\"dir\":\"left\"}", &up));
    int i = -1;
    TEST_ASSERT_EQUAL_INT(0, rcParseIndex("{\"index\":59}", 60, &i));
    TEST_ASSERT_EQUAL_INT(59, i);
    TEST_ASSERT_EQUAL_INT(400, rcParseIndex("{\"index\":60}", 60, &i));
    TEST_ASSERT_EQUAL_INT(400, rcParseIndex("{\"index\":-1}", 60, &i));
}

void test_parse_net_station_sleep(void)
{
    int v = 9, idx = -1;
    TEST_ASSERT_EQUAL_INT(0, rcParseNetStation("{\"v\":-1,\"idx\":7}", &v, &idx));
    TEST_ASSERT_EQUAL_INT(-1, v);
    TEST_ASSERT_EQUAL_INT(7, idx);
    TEST_ASSERT_EQUAL_INT(400, rcParseNetStation("{\"v\":-2,\"idx\":0}", &v, &idx));
    TEST_ASSERT_EQUAL_INT(400, rcParseNetStation("{\"v\":201,\"idx\":0}", &v, &idx));
    TEST_ASSERT_EQUAL_INT(400, rcParseNetStation("{\"v\":0}", &v, &idx)); /* 缺 idx */
    int m = -1;
    TEST_ASSERT_EQUAL_INT(0, rcParseSleepMin("{\"min\":180}", &m));
    TEST_ASSERT_EQUAL_INT(180, m);
    TEST_ASSERT_EQUAL_INT(0, rcParseSleepMin("{\"min\":0}", &m)); /* 0=取消合法 */
    TEST_ASSERT_EQUAL_INT(400, rcParseSleepMin("{\"min\":181}", &m));
    TEST_ASSERT_EQUAL_INT(400, rcParseSleepMin("{\"min\":-1}", &m));
}

/* ===== JSON 转义 ===== */

void test_json_escape_basics(void)
{
    char out[64];
    /* "a\"b" → 4 字符（a + \" 两字符 + b） */
    TEST_ASSERT_EQUAL_size_t(4, rcJsonEscape("a\"b", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("a\\\"b", out);
    rcJsonEscape("a\\b", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("a\\\\b", out);
    rcJsonEscape("l1\nl2", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("l1\\nl2", out);
    rcJsonEscape("tab\there", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("tab\\there", out);
}

void test_json_escape_ctrl_and_utf8(void)
{
    char out[64];
    /* 控制字符 → \u00XX；C 字面量 "\x01""b" 拆段写（\x 十六进制转义贪吃后续字母） */
    rcJsonEscape("a\x01" "b", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("a\\u0001b", out);
    /* UTF-8 中文原样透传（台名/歌名主场景） */
    const char *cn = "\xe5\x8f\xb0" /* 台 */;
    rcJsonEscape(cn, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING(cn, out);
    /* 空串 */
    TEST_ASSERT_EQUAL_size_t(0, rcJsonEscape("", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", out);
    /* NULL 输入安全 */
    TEST_ASSERT_EQUAL_size_t(0, rcJsonEscape(NULL, out, sizeof(out)));
}

void test_json_escape_truncation_safe(void)
{
    char out[8]; /* cap 含 NUL 位 */
    size_t n = rcJsonEscape("abcdefgh\"ijk", out, sizeof(out));
    TEST_ASSERT_TRUE(n < sizeof(out));
    TEST_ASSERT_EQUAL_UINT8(0, (unsigned char)out[n]); /* 恒 NUL 收尾 */
    TEST_ASSERT_EQUAL_UINT8(0, (unsigned char)out[sizeof(out) - 1]);
}

void test_nas_base(void)
{
    char b[80];
    /* 入口页站点基址推导（方案 §3.4）：截 scheme://host:port，去路径 */
    TEST_ASSERT_EQUAL_INT(1, rcNasBase("http://ieomkg.myds.me:20001/my4732radio", b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("http://ieomkg.myds.me:20001", b);
    TEST_ASSERT_EQUAL_INT(1, rcNasBase("http://192.168.68.5:8088", b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("http://192.168.68.5:8088", b);
    TEST_ASSERT_EQUAL_INT(1, rcNasBase("https://nas.local:20001/a/b?x=1", b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("https://nas.local:20001", b);
    TEST_ASSERT_EQUAL_INT(0, rcNasBase("", b, sizeof(b)));        /* 空=未配置 */
    TEST_ASSERT_EQUAL_INT(0, rcNasBase("ieomkg.myds.me:20001", b, sizeof(b))); /* 无 scheme */
}

/* ===== 配置页二期解析（docs/远程控制配置页二期方案.md §4/§7）===== */

void test_txt_safe(void)
{
    TEST_ASSERT_EQUAL_INT(0, rcTxtSafe("普通台名 105.7"));
    TEST_ASSERT_EQUAL_INT(0, rcTxtSafe(""));
    TEST_ASSERT_EQUAL_INT(422, rcTxtSafe("a\"b")); /* 引号=转义预算风险 */
    TEST_ASSERT_EQUAL_INT(422, rcTxtSafe("a\\b")); /* 反斜杠=粗解码损坏面 */
}

void test_parse_netcat_op(void)
{
    RcNetCatOp o;
    TEST_ASSERT_EQUAL_INT(0, rcParseNetCatOp("{\"act\":\"add\",\"name\":\"新闻台\",\"epoch\":128,\"gen\":7}", &o));
    TEST_ASSERT_EQUAL_INT(0, o.act);
    TEST_ASSERT_EQUAL_STRING("新闻台", o.name);
    TEST_ASSERT_EQUAL_INT(128, o.epoch);
    TEST_ASSERT_EQUAL_INT(7, o.gen);
    TEST_ASSERT_EQUAL_INT(0, rcParseNetCatOp("{\"act\":\"rename\",\"id\":3,\"name\":\"音乐\"}", &o));
    TEST_ASSERT_EQUAL_INT(1, o.act);
    TEST_ASSERT_EQUAL_INT(3, o.id);
    TEST_ASSERT_EQUAL_INT(0, rcParseNetCatOp("{\"act\":\"del\",\"id\":3,\"confirm\":1,\"epoch\":1,\"gen\":2}", &o));
    TEST_ASSERT_EQUAL_INT(2, o.act);
    TEST_ASSERT_EQUAL_INT(1, o.confirm);
    TEST_ASSERT_EQUAL_INT(0, rcParseNetCatOp("{\"act\":\"del\",\"id\":3}", &o)); /* 缺版本=按 0（P1-8 同账） */
    TEST_ASSERT_EQUAL_INT(0, o.epoch);
    TEST_ASSERT_EQUAL_INT(0, o.gen);
    TEST_ASSERT_EQUAL_INT(400, rcParseNetCatOp("{\"act\":\"foo\",\"id\":1}", &o));            /* act 域外 */
    TEST_ASSERT_EQUAL_INT(400, rcParseNetCatOp("{\"act\":\"rename\",\"name\":\"x\"}", &o));   /* rename 缺 id */
    TEST_ASSERT_EQUAL_INT(400, rcParseNetCatOp("{\"act\":\"del\",\"name\":\"x\"}", &o));      /* del 缺 id */
    TEST_ASSERT_EQUAL_INT(422, rcParseNetCatOp("{\"act\":\"add\",\"name\":\"\"}", &o));       /* 空名 */
    TEST_ASSERT_EQUAL_INT(422, rcParseNetCatOp("{\"act\":\"add\",\"name\":\"a\\\"b\"}", &o)); /* 引号（JSON 转义后） */
}

void test_parse_netstn_op(void)
{
    RcNetStnOp o;
    TEST_ASSERT_EQUAL_INT(0, rcParseNetStnOp(
        "{\"act\":\"set\",\"cat\":2,\"idx\":-1,\"name\":\"台A\",\"url\":\"http://x/a.mp3\",\"status\":1,\"epoch\":9,\"gen\":8}", &o));
    TEST_ASSERT_EQUAL_INT(0, o.act);
    TEST_ASSERT_EQUAL_INT(2, o.cat);
    TEST_ASSERT_EQUAL_INT(-1, o.idx); /* -1=追加 */
    TEST_ASSERT_EQUAL_STRING("台A", o.name);
    TEST_ASSERT_EQUAL_STRING("http://x/a.mp3", o.url);
    TEST_ASSERT_EQUAL_INT(1, o.status);
    TEST_ASSERT_EQUAL_INT(0, rcParseNetStnOp("{\"act\":\"set\",\"cat\":2,\"idx\":0,\"name\":\"台\",\"url\":\"http://y\"}", &o));
    TEST_ASSERT_EQUAL_INT(3, o.status); /* 缺 status=untested 缺省 */
    TEST_ASSERT_EQUAL_INT(0, rcParseNetStnOp("{\"act\":\"del\",\"cat\":2,\"idx\":4}", &o));
    TEST_ASSERT_EQUAL_INT(0, rcParseNetStnOp("{\"act\":\"move\",\"cat\":2,\"idx\":4,\"dir\":-1}", &o));
    TEST_ASSERT_EQUAL_INT(2, o.act);
    TEST_ASSERT_EQUAL_INT(-1, o.dir);
    TEST_ASSERT_EQUAL_INT(400, rcParseNetStnOp("{\"act\":\"set\",\"cat\":0,\"idx\":0,\"name\":\"a\",\"url\":\"http://z\"}", &o)); /* cat 从 1 起 */
    TEST_ASSERT_EQUAL_INT(400, rcParseNetStnOp("{\"act\":\"move\",\"cat\":2,\"idx\":4,\"dir\":2}", &o)); /* dir 域外 */
    TEST_ASSERT_EQUAL_INT(400, rcParseNetStnOp("{\"act\":\"del\",\"cat\":2,\"idx\":-1}", &o));           /* del/move 禁 -1 */
    TEST_ASSERT_EQUAL_INT(422, rcParseNetStnOp("{\"act\":\"set\",\"cat\":2,\"idx\":0,\"name\":\"\",\"url\":\"http://z\"}", &o));
    TEST_ASSERT_EQUAL_INT(422, rcParseNetStnOp("{\"act\":\"set\",\"cat\":2,\"idx\":0,\"name\":\"a\",\"url\":\"http://z\\\"q\"}", &o));
}

void test_parse_fmname_op(void)
{
    RcFmNameOp o;
    TEST_ASSERT_EQUAL_INT(0, rcParseFmNameOp("{\"act\":\"add\",\"khz\":105700,\"name\":\"北京交通\"}", &o));
    TEST_ASSERT_EQUAL_INT(0, o.act);
    TEST_ASSERT_EQUAL_INT(105700, o.khz);
    TEST_ASSERT_EQUAL_STRING("北京交通", o.name);
    TEST_ASSERT_EQUAL_INT(0, rcParseFmNameOp("{\"act\":\"set\",\"idx\":3,\"name\":\"改名\"}", &o));
    TEST_ASSERT_EQUAL_INT(1, o.act);
    TEST_ASSERT_EQUAL_INT(0, rcParseFmNameOp("{\"act\":\"set\",\"idx\":3,\"khz\":106100}", &o));
    TEST_ASSERT_EQUAL_INT(0, rcParseFmNameOp("{\"act\":\"del\",\"idx\":2}", &o));
    TEST_ASSERT_EQUAL_INT(2, o.act);
    TEST_ASSERT_EQUAL_INT(400, rcParseFmNameOp("{\"act\":\"del\",\"idx\":-1}", &o));
    TEST_ASSERT_EQUAL_INT(400, rcParseFmNameOp("{\"act\":\"set\",\"idx\":-1,\"name\":\"x\"}", &o));
    TEST_ASSERT_EQUAL_INT(422, rcParseFmNameOp("{\"act\":\"add\",\"khz\":0,\"name\":\"x\"}", &o));  /* 缺频 */
    TEST_ASSERT_EQUAL_INT(422, rcParseFmNameOp("{\"act\":\"add\",\"khz\":105700,\"name\":\"\"}", &o)); /* 缺名 */
    TEST_ASSERT_EQUAL_INT(422, rcParseFmNameOp("{\"act\":\"set\",\"idx\":1}", &o));               /* 什么都不改 */
}

void test_parse_freq_alias(void)
{
    RcFreqAliasReq o;
    TEST_ASSERT_EQUAL_INT(0, rcParseFreqAlias("{\"band\":0,\"khz\":90500,\"name\":\"Music\"}", &o));
    TEST_ASSERT_EQUAL_INT(0, o.band);
    TEST_ASSERT_EQUAL_INT(90500, o.khz);
    TEST_ASSERT_EQUAL_STRING("Music", o.name);
    TEST_ASSERT_EQUAL_INT(0, rcParseFreqAlias("{\"band\":2,\"khz\":639,\"name\":\"\"}", &o)); /* 删除合法 */
    TEST_ASSERT_EQUAL_STRING("", o.name);
    TEST_ASSERT_EQUAL_INT(422, rcParseFreqAlias("{\"band\":20,\"khz\":90500,\"name\":\"x\"}", &o));
    TEST_ASSERT_EQUAL_INT(422, rcParseFreqAlias("{\"band\":0,\"khz\":0,\"name\":\"x\"}", &o));
    TEST_ASSERT_EQUAL_INT(400, rcParseFreqAlias("{\"band\":0,\"khz\":90500}", &o)); /* 缺 name */
    TEST_ASSERT_EQUAL_INT(400, rcParseFreqAlias("{\"band\":0,\"khz\":90500,\"name\":\"a\\\"b\"}", &o)); /* 转义拒绝 */
    TEST_ASSERT_EQUAL_INT(400, rcParseFreqAlias("{\"band\":0,\"khz\":90500,\"name\":\"a\\nb\"}", &o));   /* \n 转义拒绝 */
    TEST_ASSERT_EQUAL_INT(400, rcParseFreqAlias("{\"band\":0,\"khz\":90500,\"name\":\"a\"b\"}", &o));   /* 裸引号 */
    TEST_ASSERT_EQUAL_INT(422, rcParseFreqAlias("{\"band\":0,\"khz\":90500,\"name\":\"   \"}", &o));    /* 全空白 */
    TEST_ASSERT_EQUAL_INT(422, rcParseFreqAlias("{\"band\":0,\"khz\":90500,\"name\":\"\xE0\x80\x80\"}", &o)); /* 过长编码 */
    TEST_ASSERT_EQUAL_INT(0, rcParseFreqAlias("{\"band\":0,\"khz\":90500,\"name\":\"<b>x</b>\"}", &o));
    char body[160], nm[60];
    memset(nm, 'a', 48);
    nm[48] = 0;
    snprintf(body, sizeof(body), "{\"band\":0,\"khz\":90500,\"name\":\"%s\"}", nm);
    TEST_ASSERT_EQUAL_INT(0, rcParseFreqAlias(body, &o)); /* 48B 边界通过 */
    nm[48] = 'a';
    nm[49] = 0;
    snprintf(body, sizeof(body), "{\"band\":0,\"khz\":90500,\"name\":\"%s\"}", nm);
    TEST_ASSERT_EQUAL_INT(422, rcParseFreqAlias(body, &o)); /* 49B 必须拒绝，不截断 */
}

void test_parse_wd_nav_play(void){
    /* WebDAV 页签（docs/远程控制WebDAV页签方案.md §5.2/§5.3 纯逻辑解析） */
    RcWdNavOp n;
    TEST_ASSERT_EQUAL_INT(0, rcParseWdNav("{\"idx\":5}", &n));
    TEST_ASSERT_EQUAL_INT(1, n.hasIdx);
    TEST_ASSERT_EQUAL_INT(5, n.idx);
    TEST_ASSERT_EQUAL_INT(0, rcParseWdNav("{\"act\":\"up\"}", &n));
    TEST_ASSERT_EQUAL_INT(0, n.hasIdx);
    TEST_ASSERT_EQUAL_INT(1, n.act);
    TEST_ASSERT_EQUAL_INT(0, rcParseWdNav("{\"act\":\"root\"}", &n));
    TEST_ASSERT_EQUAL_INT(2, n.act);
    TEST_ASSERT_EQUAL_INT(0, rcParseWdNav("{\"act\":\"reload\"}", &n));
    TEST_ASSERT_EQUAL_INT(3, n.act);
    TEST_ASSERT_EQUAL_INT(400, rcParseWdNav("{}", &n));            /* idx/act 皆无 */
    TEST_ASSERT_EQUAL_INT(400, rcParseWdNav("{\"idx\":-1}", &n));  /* 负 idx */
    TEST_ASSERT_EQUAL_INT(400, rcParseWdNav("{\"act\":\"jump\"}", &n)); /* 未知 act */

    RcWdPlayOp p;
    TEST_ASSERT_EQUAL_INT(0, rcParseWdPlay("{\"idx\":7,\"gen\":42}", &p));
    TEST_ASSERT_EQUAL_INT(7, p.idx);
    TEST_ASSERT_EQUAL_INT(42, p.gen);
    TEST_ASSERT_EQUAL_INT(1, p.hasGen);
    TEST_ASSERT_EQUAL_INT(0, rcParseWdPlay("{\"idx\":3}", &p)); /* gen 缺省=0（老页面兼容） */
    TEST_ASSERT_EQUAL_INT(0, p.hasGen);
    TEST_ASSERT_EQUAL_INT(0, p.gen);
    TEST_ASSERT_EQUAL_INT(400, rcParseWdPlay("{\"gen\":1}", &p));   /* 缺 idx */
    TEST_ASSERT_EQUAL_INT(400, rcParseWdPlay("{\"idx\":-2}", &p));  /* 负 idx */
    TEST_ASSERT_EQUAL_INT(400, rcParseWdPlay("{\"idx\":1,\"gen\":-5}", &p)); /* 负 gen */
}

void test_json_has_str(void)
{
    /* 缺键 vs 空串二义（WebDAV 缺字段=不动该键语义必需） */
    TEST_ASSERT_EQUAL_INT(1, rcJsonHasStr("{\"url\":\"http://a\"}", "url"));
    TEST_ASSERT_EQUAL_INT(1, rcJsonHasStr("{\"url\":\"\"}", "url"));
    TEST_ASSERT_EQUAL_INT(0, rcJsonHasStr("{\"user\":\"x\"}", "url"));
    TEST_ASSERT_EQUAL_INT(0, rcJsonHasStr("{\"url\":5}", "url")); /* 非字符串值 */
    long e = -1, g = -1;
    rcJsonVerOf("{\"epoch\":128}", &e, &g); /* 缺 gen 按 0（P1-8） */
    TEST_ASSERT_EQUAL_INT(128, e);
    TEST_ASSERT_EQUAL_INT(0, g);
}

/* ===== 2.26.49 kind=4 预解析清单（RcTxtLogic.h）===== */

void test_prepared_magic(void)
{
    char h[24];
    /* 标准 LF 收尾 */
    memcpy(h, "#PODPREP 1\n#F x", 15);
    TEST_ASSERT_TRUE(rcPreparedMagicOk(h, 15));
    /* CRLF 收尾 */
    memcpy(h, "#PODPREP 1\r\n#F", 14);
    TEST_ASSERT_TRUE(rcPreparedMagicOk(h, 14));
    /* 恰 10B 裸 magic 无行尾=无内容的空清单：commit 拒（len<11 严格门；
     * importPrepared 集数门同样过不了，两层口径一致） */
    memcpy(h, "#PODPREP 1", 10);
    TEST_ASSERT_FALSE(rcPreparedMagicOk(h, 10));
    /* 版本不符/残缺/杂线开头 */
    memcpy(h, "#PODPREP 2\n", 11);
    TEST_ASSERT_FALSE(rcPreparedMagicOk(h, 11));
    memcpy(h, "#PODPREP\n", 9);
    TEST_ASSERT_FALSE(rcPreparedMagicOk(h, 9));
    memcpy(h, "#PODPREP 12\n", 12);
    TEST_ASSERT_FALSE(rcPreparedMagicOk(h, 12));
    memcpy(h, "E http://a\n#PO", 14);
    TEST_ASSERT_FALSE(rcPreparedMagicOk(h, 14));
    memcpy(h, "#F x\n", 5);
    TEST_ASSERT_FALSE(rcPreparedMagicOk(h, 5));
    /* 太短 */
    memcpy(h, "#PODPREP ", 9);
    TEST_ASSERT_FALSE(rcPreparedMagicOk(h, 9));
    TEST_ASSERT_FALSE(rcPreparedMagicOk(NULL, 0));
    /* 空版本位 */
    memcpy(h, "#PODPREP x\n", 11);
    TEST_ASSERT_FALSE(rcPreparedMagicOk(h, 11));
}

void test_txt_free_min(void)
{
    /* kind=4：512KB 文件 + 1MB slot 余量；其余 kind 不设门 */
    TEST_ASSERT_EQUAL_UINT32((512u * 1024u) + (1024u * 1024u),
                             (unsigned)rcTxtFreeMin(4, 512 * 1024));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned)rcTxtFreeMin(0, 512 * 1024));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned)rcTxtFreeMin(1, 512 * 1024));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned)rcTxtFreeMin(2, 512 * 1024));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned)rcTxtFreeMin(3, 512 * 1024));
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned)rcTxtFreeMin(9, 512 * 1024));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_get_status_line);
    RUN_TEST(test_post_path_query_split);
    RUN_TEST(test_options_and_unknown_method);
    RUN_TEST(test_xrc_origin_expect_markers);
    RUN_TEST(test_content_length_rejects);
    RUN_TEST(test_origin_allowlist);
    RUN_TEST(test_json_int);
    RUN_TEST(test_json_str);
    RUN_TEST(test_query_int);
    RUN_TEST(test_city_query_kind);
    RUN_TEST(test_fmnames_parse);
    RUN_TEST(test_parse_vol);
    RUN_TEST(test_parse_source);
    RUN_TEST(test_parse_khz_dir_index);
    RUN_TEST(test_parse_net_station_sleep);
    RUN_TEST(test_json_escape_basics);
    RUN_TEST(test_json_escape_ctrl_and_utf8);
    RUN_TEST(test_json_escape_truncation_safe);
    RUN_TEST(test_nas_base);
    RUN_TEST(test_txt_safe);
    RUN_TEST(test_parse_netcat_op);
    RUN_TEST(test_parse_netstn_op);
    RUN_TEST(test_parse_fmname_op);
    RUN_TEST(test_parse_freq_alias);
    RUN_TEST(test_parse_wd_nav_play);
    RUN_TEST(test_json_has_str);
    RUN_TEST(test_prepared_magic);
    RUN_TEST(test_txt_free_min);
    return UNITY_END();
}
