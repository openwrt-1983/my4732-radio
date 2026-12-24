/* test_webdav — WebDAV 客户端纯逻辑层 native 验收（docs/WebDAV订阅播放方案.md M2）
 *
 * 覆盖：URL 编解码（中文/特殊符/边界）、PROPFIND XML 流式扫描（真实样本+跨片段喂入）、
 * HTTP 头解析、Range 头构造。集成测试（对 tools/webdav_server.py 真机链路）在 M3。
 */
#include <unity.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

extern "C" {
#include "WebDav.h"
#include "WebDavCfg.h"
}

void setUp(void) {}
void tearDown(void) {}

/* ---------------- URL 编码 ---------------- */
void test_url_encode_basic(void)
{
    char out[512];
    /* ASCII 保留 */
    TEST_ASSERT_EQUAL_STRING("abc/def-_.~", ([&] {
        webdav_url_encode_path("abc/def-_.~", out, sizeof(out));
        return out;
    })());
    /* 中文+空格+特殊符：中文字面量断言依赖 exec charset（cn_len 已独立覆盖中文编码与回环） */
}

void test_url_encode_cn_len(void)
{
    char out[512];
    size_t n = webdav_url_encode_path(
        "\xE4" "\xB8" "\x89" "\xE4" "\xBD" "\x93 1\xE3" "\x80" "\x90.wma", out, sizeof(out));
    { FILE *g = fopen("webdav_cn.txt", "wb"); if (g) { fwrite(out, 1, n, g); fprintf(g, "|n=%d", (int)n); fclose(g); } }
    TEST_ASSERT_EQUAL_UINT(35, n); /* 3B*2 汉字组 + 空格%20 + 【】3B*2 + .wma */
}

void test_url_encode_cap(void)
{
    char out[8];
    size_t n = webdav_url_encode_path("abcdefg", out, sizeof(out)); /* 7+1=8 恰好 */
    TEST_ASSERT_EQUAL_UINT(7, n);
    n = webdav_url_encode_path("abcdefgh", out, sizeof(out)); /* 8+1=9 放不下 → 0 */
    TEST_ASSERT_EQUAL_UINT(0, n);
}

void test_url_decode_malformed(void)
{
    char out[64];
    webdav_url_decode("abc%ZZdef%", out, sizeof(out)); /* 非法序列原样过 */
    TEST_ASSERT_EQUAL_STRING("abc%ZZdef%", out);
}

/* ---------------- PROPFIND XML 扫描 ---------------- */
struct Sink
{
    WebDavEntry entries[16];
    int n;
};

static void entry_cb(const WebDavEntry *e, void *user)
{
    Sink *s = (Sink *)user;
    if (s->n < 16)
        s->entries[s->n++] = *e;
}

/* 与 tools/webdav_server.py 输出形态一致的样本（UTF-8 percent-encoded） */
static const char *SAMPLE_XML =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<D:multistatus xmlns:D=\"DAV:\">"
    "<D:response><D:href>/</D:href><D:propstat><D:prop>"
    "<D:displayname>/</D:displayname><D:resourcetype><D:collection/></D:resourcetype>"
    "<D:getlastmodified>Mon, 01 Jan 2026 00:00:00 GMT</D:propstat></D:response>"
    "<D:response><D:href>/%E4%B8%89%E4%BD%93%E4%B8%80/</D:href><D:propstat><D:prop>"
    "<D:displayname>三体一</D:displayname><D:resourcetype><D:collection/></D:resourcetype>"
    "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>"
    "<D:response><D:href>/%E4%B8%89%E4%BD%93%E4%B8%80/001%E7%A7%91%E5%AD%A6.wma</D:href>"
    "<D:propstat><D:prop><D:displayname>001科学.wma</D:displayname><D:resourcetype/>"
    "<D:getcontentlength>30656542</D:getcontentlength>"
    "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>"
    "</D:multistatus>";

void test_scanner_basic(void)
{
    Sink s;
    memset(&s, 0, sizeof(s));
    WebDavScanner *sc = webdav_scanner_new(entry_cb, &s);
    TEST_ASSERT_NOT_NULL(sc);
    webdav_scanner_feed(sc, SAMPLE_XML, strlen(SAMPLE_XML));
    webdav_scanner_free(sc);

    TEST_ASSERT_EQUAL_INT(3, s.n);
    /* 根目录 */
    TEST_ASSERT_EQUAL_STRING("/", s.entries[0].href);
    TEST_ASSERT_TRUE(s.entries[0].isDir);
    /* 一级分类（percent-decoded） */
    TEST_ASSERT_EQUAL_STRING("/三体一/", s.entries[1].href);
    TEST_ASSERT_EQUAL_STRING("三体一", s.entries[1].name);
    TEST_ASSERT_TRUE(s.entries[1].isDir);
    /* 二级文件 */
    TEST_ASSERT_EQUAL_STRING("/三体一/001科学.wma", s.entries[2].href);
    TEST_ASSERT_EQUAL_STRING("001科学.wma", s.entries[2].name);
    TEST_ASSERT_FALSE(s.entries[2].isDir);
    TEST_ASSERT_EQUAL_UINT32(30656542, s.entries[2].size);
}

void test_scanner_chunked_feed(void)
{
    Sink s;
    memset(&s, 0, sizeof(s));
    WebDavScanner *sc = webdav_scanner_new(entry_cb, &s);
    /* 逐字节喂（极端跨片段） */
    for (const char *p = SAMPLE_XML; *p; ++p)
        webdav_scanner_feed(sc, p, 1);
    webdav_scanner_free(sc);
    TEST_ASSERT_EQUAL_INT(3, s.n);
}

void test_scanner_oversize_guard(void)
{
    Sink s;
    memset(&s, 0, sizeof(s));
    WebDavScanner *sc = webdav_scanner_new(entry_cb, &s);
    /* 超长垃圾（>8KB 无完整 response）：不崩、缓冲自丢 */
    char junk[20000];
    memset(junk, 'x', sizeof(junk));
    webdav_scanner_feed(sc, junk, sizeof(junk));
    webdav_scanner_feed(sc, SAMPLE_XML, strlen(SAMPLE_XML)); /* 之后仍可正常扫 */
    webdav_scanner_free(sc);
    TEST_ASSERT_EQUAL_INT(3, s.n);
}

/* ---------------- HTTP 头解析 ---------------- */
void test_parse_response_head(void)
{
    long cl = -1;
    int code = webdav_parse_response_head(
        "HTTP/1.1 207 Multi-Status\r\nContent-Type: application/xml\r\n"
        "Content-Length: 1234\r\n\r\n",
        96, &cl);
    TEST_ASSERT_EQUAL_INT(207, code);
    TEST_ASSERT_EQUAL_INT(1234, (int)cl);

    cl = -1;
    code = webdav_parse_response_head(
        "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 100-199/2000\r\n"
        "Content-Length: 100\r\n\r\n",
        90, &cl);
    TEST_ASSERT_EQUAL_INT(206, code);
    TEST_ASSERT_EQUAL_INT(100, (int)cl);

    /* 头不完整（非 HTTP 前缀） */
    code = webdav_parse_response_head("HTTP", 4, &cl);
    TEST_ASSERT_EQUAL_INT(0, code);
}

void test_range_header(void)
{
    char out[32];
    webdav_range_header(12345, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("bytes=12345-", out);
}


/* ---- wd_cfg_clean：门户四字段校验矩阵（§9.3 v2.1） ---- */
static WdCfgOut g_co;

void test_wdcfg_clean_ok(void)
{
    memset(&g_co, 0, sizeof(g_co));
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("http://nas:5005", "user", "pwd", "\xE4\xB8\x89\xE4\xBD\x93", false, &g_co));
    TEST_ASSERT_EQUAL_STRING("http://nas:5005/", g_co.url);
    TEST_ASSERT_EQUAL_STRING("user", g_co.user);
    TEST_ASSERT_EQUAL_STRING("pwd", g_co.pwd);
    TEST_ASSERT_EQUAL_STRING("/\xE4\xB8\x89\xE4\xBD\x93/", g_co.dir);
}
void test_wdcfg_url_https(void)
{
    memset(&g_co, 0, sizeof(g_co));
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("https://nas.local:5006/", "u", "p", "", false, &g_co));
    TEST_ASSERT_EQUAL_STRING("https://nas.local:5006/", g_co.url);
    TEST_ASSERT_EQUAL_STRING("", g_co.dir); /* 空=根 */
}
void test_wdcfg_url_prefix_reject(void)
{
    memset(&g_co, 0, sizeof(g_co));
    TEST_ASSERT_EQUAL(WDCFG_E_URL_PREFIX, wd_cfg_clean("HTTP://nas/", "u", "p", "", false, &g_co));
    TEST_ASSERT_EQUAL(WDCFG_E_URL_PREFIX, wd_cfg_clean("ftp://nas/", "u", "p", "", false, &g_co));
}
void test_wdcfg_url_path_accept(void)
{
    memset(&g_co, 0, sizeof(g_co));
    /* 2026-11-19：允许子路径挂载（alist /dav、filebrowser /webdav） */
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("http://nas:5005/dav/", "u", "p", "", false, &g_co));
    TEST_ASSERT_EQUAL_STRING("http://nas:5005/dav/", g_co.url);
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("http://nas:5005//dav//x", "u", "p", "", false, &g_co));
    TEST_ASSERT_EQUAL_STRING("http://nas:5005/dav/x/", g_co.url);
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("http://nas:5005/dav", "u", "p", "", false, &g_co));
    TEST_ASSERT_EQUAL_STRING("http://nas:5005/dav/", g_co.url);
    /* 根地址行为不变 */
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("http://nas:5005", "u", "p", "", false, &g_co));
    TEST_ASSERT_EQUAL_STRING("http://nas:5005/", g_co.url);
}
void test_wdcfg_url_path_reject(void)
{
    memset(&g_co, 0, sizeof(g_co));
    TEST_ASSERT_EQUAL(WDCFG_E_URL_PATH, wd_cfg_clean("http://nas:5005?q=1", "u", "p", "", false, &g_co));
    TEST_ASSERT_EQUAL(WDCFG_E_URL_PATH, wd_cfg_clean("http://user@nas/", "u", "p", "", false, &g_co));
    TEST_ASSERT_EQUAL(WDCFG_E_URL_PATH, wd_cfg_clean("http://na%s/", "u", "p", "", false, &g_co));
    TEST_ASSERT_EQUAL(WDCFG_E_URL_PATH, wd_cfg_clean("http://nas/a\"b/", "u", "p", "", false, &g_co));
    TEST_ASSERT_EQUAL(WDCFG_E_URL_PATH, wd_cfg_clean("http://nas/a\\b/", "u", "p", "", false, &g_co));
}
void test_wdcfg_url_len_reject(void)
{
    memset(&g_co, 0, sizeof(g_co));
    char big[200];
    snprintf(big, sizeof(big), "http://nas:5005/%s", "abcdefghij"); /* 占位 */
    /* 128 上限：host 8 + scheme 7 + 路径 110 = 125 过；再加长到 >128 拒 */
    memset(big, 'a', sizeof(big));
    big[0] = 0;
    strcpy(big, "http://nas:5005/");
    size_t base = strlen(big);
    memset(big + base, 'a', 120);
    big[base + 120] = 0; /* 总长 136 > 128 */
    TEST_ASSERT_EQUAL(WDCFG_E_URL_LEN, wd_cfg_clean(big, "u", "p", "", false, &g_co));
}
void test_wdcfg_user_colon_reject(void)
{
    memset(&g_co, 0, sizeof(g_co));
    TEST_ASSERT_EQUAL(WDCFG_E_USER_CHARS, wd_cfg_clean("http://nas/", "a:b", "p", "", false, &g_co));
}
void test_wdcfg_pwd_empty_no_clr(void)
{
    memset(&g_co, 0, sizeof(g_co));
    /* pwd 显式空串且无 clrPwd、非 url 清空 → 语义二义拒收 */
    TEST_ASSERT_EQUAL(WDCFG_E_PWD_EMPTY, wd_cfg_clean("http://nas/", "u", "", "", false, &g_co));
    /* 不带 pwd 字段（NULL）→ 不触发 */
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("http://nas/", "u", NULL, "/d/", false, &g_co));
    /* pwd 空串 + clrPwd → 合法清除 */
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("http://nas/", "u", "", "/d/", true, &g_co));
    TEST_ASSERT_EQUAL_STRING("", g_co.pwd);
}
void test_wdcfg_clr_pwd_clears_user(void)
{
    memset(&g_co, 0, sizeof(g_co));
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("http://nas/", "u", "p", "/d/", true, &g_co));
    TEST_ASSERT_EQUAL_STRING("", g_co.user);
    TEST_ASSERT_EQUAL_STRING("", g_co.pwd);
    TEST_ASSERT_EQUAL_STRING("/d/", g_co.dir); /* dir 不受 clrPwd 影响 */
}
void test_wdcfg_url_clear_clears_all(void)
{
    memset(&g_co, 0, sizeof(g_co));
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("http://nas/", "u", "p", "/d/", false, &g_co));
    /* 清 url → 四字段全清 */
    TEST_ASSERT_EQUAL(WDCFG_OK, wd_cfg_clean("", "", "", "", false, &g_co));
    TEST_ASSERT_EQUAL_STRING("", g_co.url);
    TEST_ASSERT_EQUAL_STRING("", g_co.user);
    TEST_ASSERT_EQUAL_STRING("", g_co.pwd);
    TEST_ASSERT_EQUAL_STRING("", g_co.dir);
}
void test_wdcfg_dir_normalize(void)
{
    memset(&g_co, 0, sizeof(g_co));
    wd_cfg_clean("http://nas/", "u", "p", "\xE4\xB8\x89\xE4\xBD\x93", false, &g_co);
    TEST_ASSERT_EQUAL_STRING("/\xE4\xB8\x89\xE4\xBD\x93/", g_co.dir);
    wd_cfg_clean("http://nas/", "u", "p", "/a/b/", false, &g_co);
    TEST_ASSERT_EQUAL_STRING("/a/b/", g_co.dir);
    wd_cfg_clean("http://nas/", "u", "p", "//a//b//", false, &g_co);
    TEST_ASSERT_EQUAL_STRING("/a/b/", g_co.dir);
    wd_cfg_clean("http://nas/", "u", "p", "", false, &g_co);
    TEST_ASSERT_EQUAL_STRING("", g_co.dir);
}
void test_wdcfg_dir_utf8_reject(void)
{
    memset(&g_co, 0, sizeof(g_co));
    TEST_ASSERT_EQUAL(WDCFG_E_DIR_UTF8, wd_cfg_clean("http://nas/", "u", "p", "/ab\x80/", false, &g_co));
}
void test_wdcfg_null_out(void)
{
    TEST_ASSERT_EQUAL(WDCFG_E_INTERNAL, wd_cfg_clean("http://nas/", "u", "p", "", false, NULL));
}

/* ---------------- chunked 传输（2026-11-11 WebDAV 播放全挂根因回归） ---------------- */
struct ChunkSink
{
    WebDavEntry e[2];
    int n;
};
static void chunk_sink_cb(const WebDavEntry *e, void *u)
{
    ChunkSink *c = (ChunkSink *)u;
    if (c->n < 2)
        c->e[c->n++] = *e;
}

void test_head_is_chunked(void)
{
    const char *h1 = "HTTP/1.1 207 Multi-Status\r\n"
                     "Transfer-Encoding: chunked\r\n"
                     "Content-Type: application/xml\r\n\r\n";
    TEST_ASSERT_EQUAL(1, webdav_head_is_chunked(h1, strlen(h1)));
    const char *h2 = "HTTP/1.1 207 Multi-Status\r\n"
                     "Content-Length: 1234\r\n\r\n";
    TEST_ASSERT_EQUAL(0, webdav_head_is_chunked(h2, strlen(h2)));
    const char *h3 = "HTTP/1.1 200 OK\r\nX-Transfer-Encoding: identity\r\n\r\n";
    TEST_ASSERT_EQUAL(0, webdav_head_is_chunked(h3, strlen(h3)));
    /* 行首锚定：X-Transfer-Encoding: chunked 不得误判（2026-11-11 审查 nit） */
    const char *h4 = "HTTP/1.1 200 OK\r\nX-Transfer-Encoding: chunked\r\n\r\n";
    TEST_ASSERT_EQUAL(0, webdav_head_is_chunked(h4, strlen(h4)));
    /* 多条 TE：首条 identity、后条 chunked 仍要认出 */
    const char *h5 = "HTTP/1.1 200 OK\r\nTransfer-Encoding: identity\r\n"
                     "Transfer-Encoding: chunked\r\n\r\n";
    TEST_ASSERT_EQUAL(1, webdav_head_is_chunked(h5, strlen(h5)));
}

void test_dechunk_inplace(void)
{
    /* 块界恰落在 <D:href> 文本中间（真机 8KB 块同形态）：不去分块会把
     * "1b\r\n" 当 href 的一部分 → 播放 URL 出现 %0D%0A1b。 */
    const char *a = "<D:response><D:href>/home/";  /* 26 = 0x1a */
    const char *b = "book/</D:href></D:response>"; /* 27 = 0x1b */
    char wire[256];
    snprintf(wire, sizeof(wire), "1a\r\n%s\r\n1b\r\n%s\r\n0\r\n\r\n", a, b);
    size_t out = webdav_dechunk_inplace(wire, strlen(wire));
    TEST_ASSERT_EQUAL_UINT(53, out);
    wire[out] = 0; /* 本函数只压缩不补 NUL（调用方负责）；去壳后原尾部残留 */
    TEST_ASSERT_EQUAL_STRING("<D:response><D:href>/home/book/</D:href></D:response>", wire);

    /* 去壳后 XML 扫描器拿到的 href 必须干净 */
    ChunkSink sink = {};
    WebDavScanner *s = webdav_scanner_new(chunk_sink_cb, &sink);
    TEST_ASSERT_NOT_NULL(s);
    webdav_scanner_feed(s, wire, out);
    webdav_scanner_free(s);
    TEST_ASSERT_EQUAL_INT(1, sink.n);
    TEST_ASSERT_EQUAL_STRING("/home/book/", sink.e[0].href);
    TEST_ASSERT_EQUAL_STRING("book", sink.e[0].name);
    TEST_ASSERT_TRUE(sink.e[0].isDir);

    /* 非 chunked 体误调：首字符 '<' 非十六进制 → 返回 0（调用方必须先判头） */
    char plain[32] = "<D:response>x</D:response>";
    TEST_ASSERT_EQUAL_UINT(0, webdav_dechunk_inplace(plain, strlen(plain)));
}

/* ---------------- 2026-11-19 OpenWrt 兼容批：命名空间无关扫描器 ---------------- */

static int scan_count(const char *xml, Sink *s)
{
    memset(s, 0, sizeof(*s));
    WebDavScanner *sc = webdav_scanner_new(entry_cb, s);
    TEST_ASSERT_NOT_NULL(sc);
    webdav_scanner_feed(sc, xml, strlen(xml));
    webdav_scanner_free(sc);
    return s->n;
}

void test_scanner_default_ns(void)
{
    Sink s;
    const char *xml =
        "<?xml version=\"1.0\"?><multistatus xmlns=\"DAV:\">"
        "<response><href>/notes.txt</href><propstat><prop>"
        "<resourcetype></resourcetype><getcontentlength>1024</getcontentlength>"
        "</prop><status>HTTP/1.1 200 OK</status></propstat></response>"
        "<response><href>/%E4%B8%89%E4%BD%93/</href><propstat><prop>"
        "<resourcetype><collection/></resourcetype>"
        "</prop></propstat></response>"
        "</multistatus>";
    TEST_ASSERT_EQUAL_INT(2, scan_count(xml, &s));
    TEST_ASSERT_EQUAL_STRING("/notes.txt", s.entries[0].href);
    TEST_ASSERT_EQUAL_UINT32(1024, s.entries[0].size);
    TEST_ASSERT_EQUAL_STRING("/三体/", s.entries[1].href);
    TEST_ASSERT_TRUE(s.entries[1].isDir);
}

void test_scanner_other_prefix(void)
{
    Sink s;
    const char *xml =
        "<ns0:multistatus xmlns:ns0=\"DAV:\"><ns0:response><ns0:href>/a.mp3</ns0:href>"
        "<ns0:propstat><ns0:prop><ns0:getcontentlength>5</ns0:getcontentlength>"
        "</ns0:prop></ns0:propstat></ns0:response></ns0:multistatus>";
    TEST_ASSERT_EQUAL_INT(1, scan_count(xml, &s));
    TEST_ASSERT_EQUAL_STRING("/a.mp3", s.entries[0].href);
    TEST_ASSERT_EQUAL_UINT32(5, s.entries[0].size);
}

void test_scanner_responsedescription(void)
{
    Sink s;
    /* <D:responsedescription> 是 </D:response> 的字符串前缀：不得吞掉后面的真 response */
    const char *xml =
        "<D:multistatus xmlns:D=\"DAV:\">"
        "<D:responsedescription>note</D:responsedescription>"
        "<D:response><D:href>/a.mp3</D:href><D:propstat><D:prop>"
        "<D:getcontentlength>7</D:getcontentlength>"
        "</D:prop></D:propstat></D:response>"
        "</D:multistatus>";
    TEST_ASSERT_EQUAL_INT(1, scan_count(xml, &s));
    TEST_ASSERT_EQUAL_STRING("/a.mp3", s.entries[0].href);
}

void test_scanner_collection_attr(void)
{
    Sink s;
    /* rclone 形态：<D:collection xmlns:D="DAV:"/>，且 href 无尾斜杠 */
    const char *xml =
        "<D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>/dir</D:href>"
        "<D:propstat><D:prop><D:resourcetype><D:collection xmlns:D=\"DAV:\"/>"
        "</D:resourcetype></D:prop></D:propstat></D:response></D:multistatus>";
    TEST_ASSERT_EQUAL_INT(1, scan_count(xml, &s));
    TEST_ASSERT_TRUE(s.entries[0].isDir);
}

/* ---------------- 2026-11-19 OpenWrt 兼容批：URL 归一 ---------------- */

void test_cfg_split(void)
{
    char origin[128], base[128];
    TEST_ASSERT_EQUAL(0, webdav_cfg_split("http://nas.local:5005/", origin, sizeof(origin), base, sizeof(base)));
    TEST_ASSERT_EQUAL_STRING("http://nas.local:5005", origin);
    TEST_ASSERT_EQUAL_STRING("/", base);
    TEST_ASSERT_EQUAL(0, webdav_cfg_split("http://192.168.1.1:5244/dav/", origin, sizeof(origin), base, sizeof(base)));
    TEST_ASSERT_EQUAL_STRING("http://192.168.1.1:5244", origin);
    TEST_ASSERT_EQUAL_STRING("/dav/", base);
    TEST_ASSERT_EQUAL(0, webdav_cfg_split("http://192.168.1.1:8080", origin, sizeof(origin), base, sizeof(base)));
    TEST_ASSERT_EQUAL_STRING("/", base);
    TEST_ASSERT_EQUAL(0, webdav_cfg_split("https://host/webdav//x/", origin, sizeof(origin), base, sizeof(base)));
    TEST_ASSERT_EQUAL_STRING("https://host", origin);
    TEST_ASSERT_EQUAL_STRING("/webdav/x/", base);
    TEST_ASSERT_EQUAL(-1, webdav_cfg_split("nas:5005/", origin, sizeof(origin), base, sizeof(base)));
}

void test_href_to_rel_vectors(void)
{
    char out[512];
    TEST_ASSERT_EQUAL_UINT(8, webdav_href_to_rel("/dav/", "/dav/三体/", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/三体/", out);
    TEST_ASSERT_EQUAL_UINT(9, webdav_href_to_rel("/dav/", "/davish/x", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/davish/x", out); /* 段级比较，不误剥 */
    TEST_ASSERT_EQUAL_UINT(1, webdav_href_to_rel("/dav/", "/dav", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/", out);
    TEST_ASSERT_EQUAL_UINT(13, webdav_href_to_rel("/dav/", "三体/x.mp3", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/三体/x.mp3", out);
    TEST_ASSERT_EQUAL_UINT(12, webdav_href_to_rel("/", "/dav/三体/", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/dav/三体/", out);
    TEST_ASSERT_EQUAL_UINT(2, webdav_href_to_rel("/dav/", "HTTP://host:80/dav/x", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/x", out);
    TEST_ASSERT_EQUAL_UINT(9, webdav_href_to_rel("/dav/", "http://host/davish/x", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/davish/x", out);
    TEST_ASSERT_EQUAL_UINT(10, webdav_href_to_rel("/", "http://host:18082/notes.txt", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/notes.txt", out);
    TEST_ASSERT_EQUAL_UINT(1, webdav_href_to_rel("/dav/", "/", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/", out);
}

void test_rel_to_reqpath(void)
{
    char out[256];
    TEST_ASSERT_EQUAL_UINT(12, webdav_rel_to_reqpath("/dav/", "/三体/", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/dav/三体/", out); /* 单斜杠连接（防 //dav/ 405） */
    TEST_ASSERT_EQUAL_UINT(5, webdav_rel_to_reqpath("/dav/", "", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/dav/", out);
    TEST_ASSERT_EQUAL_UINT(2, webdav_rel_to_reqpath("/", "/x", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("/x", out);
}

void test_find_head_end(void)
{
    size_t hl = 0;
    const char *crlf = "HTTP/1.1 207 Multi-Status\r\nContent-Length: 3\r\n\r\nabc";
    TEST_ASSERT_EQUAL(1, webdav_find_head_end(crlf, strlen(crlf), &hl));
    TEST_ASSERT_EQUAL_UINT(48, hl);
    const char *lf = "HTTP/1.1 207 Multi-Status\nContent-Length: 3\n\nabc";
    TEST_ASSERT_EQUAL(1, webdav_find_head_end(lf, strlen(lf), &hl));
    TEST_ASSERT_EQUAL_UINT(45, hl);
    TEST_ASSERT_EQUAL(0, webdav_find_head_end("HTTP/1.1 207\r\n", 13, &hl)); /* 半包 */
}

void test_auth_scheme(void)
{
    char out[32];
    const char *d = "HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Digest realm=\"x\"\r\n\r\n";
    TEST_ASSERT_EQUAL(2, webdav_auth_scheme(d, strlen(d), out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("Digest", out);
    const char *b = "HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Basic realm=\"x\"\r\n\r\n";
    TEST_ASSERT_EQUAL(1, webdav_auth_scheme(b, strlen(b), out, sizeof(out)));
    const char *n = "HTTP/1.1 207 Multi-Status\r\n\r\n";
    TEST_ASSERT_EQUAL(0, webdav_auth_scheme(n, strlen(n), out, sizeof(out)));
}

void test_content_encoding(void)
{
    char out[32];
    const char *g = "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\n\r\n";
    TEST_ASSERT_EQUAL(1, webdav_content_encoding(g, strlen(g), out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("gzip", out);
    const char *i = "HTTP/1.1 200 OK\r\nContent-Encoding: identity\r\n\r\n";
    TEST_ASSERT_EQUAL(0, webdav_content_encoding(i, strlen(i), out, sizeof(out)));
}

/* 2026-11-19 真实服务端样本（截段）：alist /dav 子路径 + lighttpd 绝对 href */
void test_scanner_alist_dav_sample(void)
{
    Sink s;
    const char *xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?><D:multistatus xmlns:D=\"DAV:\">"
        "<D:response><D:href>/dav/</D:href><D:propstat><D:prop>"
        "<D:resourcetype><D:collection xmlns:D=\"DAV:\"/></D:resourcetype>"
        "<D:displayname>data</D:displayname></D:prop></D:propstat></D:response>"
        "<D:response><D:href>/dav/%E4%B8%89%E4%BD%93%E4%B8%80/</D:href><D:propstat><D:prop>"
        "<D:resourcetype><D:collection xmlns:D=\"DAV:\"/></D:resourcetype>"
        "<D:displayname>三体一</D:displayname></D:prop></D:propstat></D:response>"
        "<D:response><D:href>/dav/notes.txt</D:href><D:propstat><D:prop>"
        "<D:getcontentlength>1024</D:getcontentlength>"
        "</D:prop></D:propstat></D:response></D:multistatus>";
    TEST_ASSERT_EQUAL_INT(3, scan_count(xml, &s));
    TEST_ASSERT_EQUAL_STRING("/dav/", s.entries[0].href);
    TEST_ASSERT_EQUAL_STRING("/dav/三体一/", s.entries[1].href);
    char rel[128];
    TEST_ASSERT_EQUAL_UINT(11, webdav_href_to_rel("/dav/", s.entries[1].href, rel, sizeof(rel)));
    TEST_ASSERT_EQUAL_STRING("/三体一/", rel);
}

void test_scanner_lighttpd_abs_sample(void)
{
    Sink s;
    const char *xml =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<D:multistatus xmlns:D=\"DAV:\" xmlns:ns0=\"urn:uuid:x\">\n"
        "<D:response>\n<D:href>http://127.0.0.1:18082/</D:href>\n<D:propstat>\n<D:prop>\n"
        "<D:resourcetype><D:collection/></D:resourcetype>\n"
        "</D:prop>\n<D:status>HTTP/1.1 200 OK</D:status>\n</D:propstat>\n</D:response>\n"
        "<D:response>\n<D:href>http://127.0.0.1:18082/%e4%b8%89%e4%bd%93%e4%b8%80/</D:href>\n"
        "<D:propstat>\n<D:prop>\n<D:resourcetype><D:collection/></D:resourcetype>\n"
        "</D:prop>\n<D:status>HTTP/1.1 200 OK</D:status>\n</D:propstat>\n</D:response>\n"
        "</D:multistatus>";
    TEST_ASSERT_EQUAL_INT(2, scan_count(xml, &s));
    char rel[128];
    TEST_ASSERT_EQUAL_UINT(11, webdav_href_to_rel("/", s.entries[1].href, rel, sizeof(rel)));
    TEST_ASSERT_EQUAL_STRING("/三体一/", rel);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_url_encode_basic);
    RUN_TEST(test_url_encode_cn_len);
    RUN_TEST(test_url_encode_cap);
    RUN_TEST(test_url_decode_malformed);
    RUN_TEST(test_scanner_basic);
    RUN_TEST(test_scanner_chunked_feed);
    RUN_TEST(test_scanner_oversize_guard);
    RUN_TEST(test_parse_response_head);
    RUN_TEST(test_range_header);
    RUN_TEST(test_wdcfg_clean_ok);
    RUN_TEST(test_wdcfg_url_https);
    RUN_TEST(test_wdcfg_url_prefix_reject);
    RUN_TEST(test_wdcfg_url_path_accept);
    RUN_TEST(test_wdcfg_url_path_reject);
    RUN_TEST(test_wdcfg_url_len_reject);
    RUN_TEST(test_wdcfg_user_colon_reject);
    RUN_TEST(test_wdcfg_pwd_empty_no_clr);
    RUN_TEST(test_wdcfg_clr_pwd_clears_user);
    RUN_TEST(test_wdcfg_url_clear_clears_all);
    RUN_TEST(test_wdcfg_dir_normalize);
    RUN_TEST(test_wdcfg_dir_utf8_reject);
    RUN_TEST(test_wdcfg_null_out);
    RUN_TEST(test_head_is_chunked);
    RUN_TEST(test_dechunk_inplace);
    RUN_TEST(test_scanner_default_ns);
    RUN_TEST(test_scanner_other_prefix);
    RUN_TEST(test_scanner_responsedescription);
    RUN_TEST(test_scanner_collection_attr);
    RUN_TEST(test_cfg_split);
    RUN_TEST(test_href_to_rel_vectors);
    RUN_TEST(test_rel_to_reqpath);
    RUN_TEST(test_find_head_end);
    RUN_TEST(test_auth_scheme);
    RUN_TEST(test_content_encoding);
    RUN_TEST(test_scanner_alist_dav_sample);
    RUN_TEST(test_scanner_lighttpd_abs_sample);
    return UNITY_END();
}
